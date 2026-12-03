#include "guest_input_bridge.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>

#if defined(_WIN32) || defined(_WIN64)
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef ERROR
#undef ERROR
#endif
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
using SOCKET = int;
#endif

namespace emulator::runtime {

namespace {

void EnsureSocketsInitialized() {
#if defined(_WIN32) || defined(_WIN64)
    static bool initialized = false;
    if (!initialized) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        initialized = true;
    }
#endif
}

void CloseSocketHandle(uintptr_t& handle) {
    if (handle == static_cast<uintptr_t>(~0ULL)) return;
    SOCKET s = static_cast<SOCKET>(handle);
#if defined(_WIN32) || defined(_WIN64)
    closesocket(s);
#else
    close(s);
#endif
    handle = static_cast<uintptr_t>(~0ULL);
}

} // namespace

std::vector<uint8_t> GuestInputTranslator::EncodeTouchPacket(int32_t x, int32_t y, bool down) {
    uint16_t ux = static_cast<uint16_t>(std::clamp(x, 0, 65535));
    uint16_t uy = static_cast<uint16_t>(std::clamp(y, 0, 65535));
    return {
        'T',
        static_cast<uint8_t>((ux >> 8) & 0xFF),
        static_cast<uint8_t>(ux & 0xFF),
        static_cast<uint8_t>((uy >> 8) & 0xFF),
        static_cast<uint8_t>(uy & 0xFF),
        static_cast<uint8_t>(down ? 1 : 0)
    };
}

std::string GuestInputTranslator::FormatAndroidTapOrSwipe(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    int32_t dx = std::abs(x1 - x0);
    int32_t dy = std::abs(y1 - y0);
    if (dx + dy < 35) {
        return "input tap " + std::to_string(x1) + " " + std::to_string(y1) + "\n";
    }
    return "input swipe " + std::to_string(x0) + " " + std::to_string(y0) + " " +
           std::to_string(x1) + " " + std::to_string(y1) + " 180\n";
}

int GuestInputTranslator::MapLinuxKeyToAndroidKeyCode(uint16_t linux_key_code) {
    switch (linux_key_code) {
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_VOLUMEUP):   return 24; // KEYCODE_VOLUME_UP
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_VOLUMEDOWN): return 25; // KEYCODE_VOLUME_DOWN
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_POWER):      return 26; // KEYCODE_POWER
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_BACK):       return 4;  // KEYCODE_BACK
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_HOMEPAGE):   return 3;  // KEYCODE_HOME
        default: return -1;
    }
}

char GuestInputTranslator::MapLinuxKeyToInputBridgeChar(uint16_t linux_key_code) {
    switch (linux_key_code) {
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_VOLUMEUP):   return 'U';
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_VOLUMEDOWN): return 'D';
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_POWER):      return 'P';
        case static_cast<uint16_t>(emulator::input::KeyCode::KEY_BACK):       return 'B';
        default: return '\0';
    }
}

void GuestInputTranslator::ProcessEvents(const std::vector<emulator::input::InputEventRecord>& events,
                                         const ShellCallback& send_shell,
                                         const BinaryCallback& send_binary) {
    std::vector<std::vector<uint8_t>> binary_out;
    std::vector<std::string> shell_out;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        for (const auto& ev : events) {
            if (ev.type == static_cast<uint16_t>(emulator::input::EventType::EV_ABS)) {
                if (ev.code == static_cast<uint16_t>(emulator::input::AbsCode::ABS_MT_POSITION_X) ||
                    ev.code == static_cast<uint16_t>(emulator::input::AbsCode::ABS_X)) {
                    cur_x_ = ev.value;
                    if (!touch_down_) down_x_ = cur_x_;
                    move_dirty_ = touch_down_;
                } else if (ev.code == static_cast<uint16_t>(emulator::input::AbsCode::ABS_MT_POSITION_Y) ||
                           ev.code == static_cast<uint16_t>(emulator::input::AbsCode::ABS_Y)) {
                    cur_y_ = ev.value;
                    if (!touch_down_) down_y_ = cur_y_;
                    move_dirty_ = touch_down_;
                }
            } else if (ev.type == static_cast<uint16_t>(emulator::input::EventType::EV_KEY)) {
                if (ev.code == static_cast<uint16_t>(emulator::input::KeyCode::BTN_TOUCH)) {
                    if (ev.value == 1) {
                        touch_down_ = true;
                        down_x_ = cur_x_;
                        down_y_ = cur_y_;
                        move_dirty_ = false;
                        binary_out.push_back(EncodeTouchPacket(cur_x_, cur_y_, true));
                    } else if (ev.value == 0 && touch_down_) {
                        touch_down_ = false;
                        move_dirty_ = false;
                        binary_out.push_back(EncodeTouchPacket(cur_x_, cur_y_, false));
                        shell_out.push_back(FormatAndroidTapOrSwipe(down_x_, down_y_, cur_x_, cur_y_));
                    }
                } else if (ev.value == 1) {
                    char ch = MapLinuxKeyToInputBridgeChar(ev.code);
                    if (ch != '\0') {
                        binary_out.push_back({static_cast<uint8_t>(ch)});
                    }
                    int android_kc = MapLinuxKeyToAndroidKeyCode(ev.code);
                    if (android_kc >= 0) {
                        shell_out.push_back("input keyevent " + std::to_string(android_kc) + "\n");
                    }
                }
            } else if (ev.type == static_cast<uint16_t>(emulator::input::EventType::EV_SYN)) {
                if (touch_down_ && move_dirty_) {
                    binary_out.push_back(EncodeTouchPacket(cur_x_, cur_y_, true));
                    move_dirty_ = false;
                }
            }
        }
    }

    if (send_binary) {
        for (const auto& pkt : binary_out) {
            send_binary(pkt);
        }
    }
    if (send_shell) {
        for (const auto& cmd : shell_out) {
            send_shell(cmd);
        }
    }
}

TcpSerialConsoleClient::~TcpSerialConsoleClient() {
    Stop();
}

void TcpSerialConsoleClient::Start(const std::string& host, uint16_t port, const std::string& log_file_path) {
    Stop();
    EnsureSocketsInitialized();
    host_ = host;
    port_ = port;
    log_path_ = log_file_path;
    running_.store(true);
    worker_ = std::thread(&TcpSerialConsoleClient::WorkerLoop, this);
}

void TcpSerialConsoleClient::Stop() {
    running_.store(false);
    connected_.store(false);
    {
        std::lock_guard<std::mutex> lock(send_mutex_);
        CloseSocketHandle(socket_handle_);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool TcpSerialConsoleClient::SendText(const std::string& text) {
    if (!connected_.load() || text.empty()) return false;
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (socket_handle_ == static_cast<uintptr_t>(~0ULL)) return false;
    SOCKET s = static_cast<SOCKET>(socket_handle_);
    int sent = send(s, text.c_str(), static_cast<int>(text.size()), 0);
    return sent == static_cast<int>(text.size());
}

void TcpSerialConsoleClient::WorkerLoop() {
    std::ofstream log_out;
    if (!log_path_.empty()) {
        log_out.open(log_path_, std::ios::binary | std::ios::trunc);
    }

    while (running_.load()) {
        SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            continue;
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        inet_pton(AF_INET, host_.c_str(), &addr.sin_addr);

        if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            uintptr_t h = static_cast<uintptr_t>(sock);
            CloseSocketHandle(h);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(send_mutex_);
            socket_handle_ = static_cast<uintptr_t>(sock);
            connected_.store(true);
        }

        char buf[2048];
        while (running_.load()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock, &rfds);
            timeval tv{0, 100000};
            int sel = select(static_cast<int>(sock + 1), &rfds, nullptr, nullptr, &tv);
            if (sel < 0) break;
            if (sel == 0) continue;
            int n = recv(sock, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (log_out.is_open()) {
                log_out.write(buf, n);
                log_out.flush();
            }
        }

        connected_.store(false);
        {
            std::lock_guard<std::mutex> lock(send_mutex_);
            CloseSocketHandle(socket_handle_);
        }
        if (running_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
    }
}

} // namespace emulator::runtime
