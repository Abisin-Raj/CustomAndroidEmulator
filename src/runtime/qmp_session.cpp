#include "qmp_session.h"
#include <iostream>
#include <sstream>
#include <algorithm>
#include <cstring>
#include <chrono>
#include <thread>
#include <filesystem>

#if defined(_WIN32) || defined(_WIN64)
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#ifdef ERROR
#undef ERROR
#endif
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
using SOCKET = int;
#endif

namespace emulator::runtime {

static void InitSockets() {
#if defined(_WIN32) || defined(_WIN64)
    static bool initialized = false;
    if (!initialized) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        initialized = true;
    }
#endif
}

QmpSession::QmpSession() {
    InitSockets();
}

QmpSession::~QmpSession() {
    Disconnect();
}

bool QmpSession::Connect(const std::string& host, uint16_t port, int timeout_ms) {
    std::lock_guard<std::recursive_mutex> lock(io_mutex_);
    host_ = host;
    port_ = port;

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        std::cerr << "[-] QmpSession: Failed to create TCP socket\n";
        return false;
    }

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    inet_pton(AF_INET, host.c_str(), &server_addr.sin_addr);

    if (connect(sock, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) == SOCKET_ERROR) {
#if defined(_WIN32) || defined(_WIN64)
        closesocket(sock);
#else
        close(sock);
#endif
        return false;
    }

    socket_handle_ = static_cast<uintptr_t>(sock);
    connected_ = true;
    rx_buffer_.clear();

    // 1. Read QMP greeting banner: {"QMP": {"version": ...}}
    std::string greeting = ReceiveLine(timeout_ms);
    if (greeting.empty() || greeting.find("\"QMP\"") == std::string::npos) {
        std::cerr << "[-] QmpSession: Invalid QMP greeting received: " << greeting << "\n";
        Disconnect();
        return false;
    }

    // 2. Perform capabilities negotiation
    std::string cap_resp = ExecuteCommand("qmp_capabilities", "", timeout_ms);
    if (cap_resp.find("\"return\"") == std::string::npos) {
        std::cerr << "[-] QmpSession: Failed capabilities handshake: " << cap_resp << "\n";
        Disconnect();
        return false;
    }

    std::cout << "[+] QmpSession: Connected and negotiated capabilities with QEMU QMP at "
              << host << ":" << port << "\n";
    return true;
}

void QmpSession::Disconnect() {
    std::lock_guard<std::recursive_mutex> lock(io_mutex_);
    if (connected_) {
        SOCKET sock = static_cast<SOCKET>(socket_handle_);
#if defined(_WIN32) || defined(_WIN64)
        closesocket(sock);
#else
        close(sock);
#endif
        connected_ = false;
        socket_handle_ = static_cast<uintptr_t>(~0ULL);
        rx_buffer_.clear();
    }
}

bool QmpSession::IsConnected() const {
    return connected_;
}

bool QmpSession::SendRaw(const std::string& data) {
    if (!connected_) return false;
    SOCKET sock = static_cast<SOCKET>(socket_handle_);
    int sent = send(sock, data.c_str(), static_cast<int>(data.size()), 0);
    return sent == static_cast<int>(data.size());
}

std::string QmpSession::ReceiveLine(int timeout_ms) {
    if (!connected_) return "";
    SOCKET sock = static_cast<SOCKET>(socket_handle_);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 2000);

    while (std::chrono::steady_clock::now() < deadline) {
        // Check if there is already a full newline-delimited line in rx_buffer_
        size_t nl_pos = rx_buffer_.find('\n');
        if (nl_pos != std::string::npos) {
            std::string line = rx_buffer_.substr(0, nl_pos);
            rx_buffer_.erase(0, nl_pos + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            return line;
        }

        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(sock, &read_fds);
        timeval tv{0, 20000}; // 20ms poll
        int sel = select(static_cast<int>(sock + 1), &read_fds, nullptr, nullptr, &tv);
        if (sel > 0) {
            char chunk[1024];
            int n = recv(sock, chunk, sizeof(chunk), 0);
            if (n <= 0) {
                // Connection closed or error
                Disconnect();
                return "";
            }
            rx_buffer_.append(chunk, n);
        }
    }

    return "";
}

std::string QmpSession::ExecuteCommand(const std::string& command_name,
                                      const std::string& arguments_json,
                                      int timeout_ms) {
    std::lock_guard<std::recursive_mutex> lock(io_mutex_);
    if (!connected_) return "";

    std::ostringstream ss;
    if (arguments_json.empty()) {
        ss << "{\"execute\": \"" << command_name << "\"}\r\n";
    } else {
        ss << "{\"execute\": \"" << command_name << "\", \"arguments\": " << arguments_json << "}\r\n";
    }

    if (!SendRaw(ss.str())) {
        return "";
    }

    // Read responses until we find a reply object (skip asynchronous {"event": ...} packets)
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 2000);
    while (std::chrono::steady_clock::now() < deadline) {
        std::string line = ReceiveLine(timeout_ms);
        if (line.empty()) {
            if (!connected_) break;
            continue;
        }

        if (line.find("\"return\"") != std::string::npos || line.find("\"error\"") != std::string::npos) {
            return line;
        }
    }

    return "";
}

bool QmpSession::PmemSave(uint64_t phys_addr, size_t size, const std::string& filename, int timeout_ms) {
    // Sanitize filename to use forward slashes and absolute path for QEMU compatibility
    std::string safe_path;
    try {
        std::filesystem::path p(filename);
        safe_path = std::filesystem::absolute(p).generic_string();
    } catch (...) {
        safe_path = filename;
        std::replace(safe_path.begin(), safe_path.end(), '\\', '/');
    }

    std::ostringstream args;
    args << "{\"val\": " << phys_addr << ", \"size\": " << size << ", \"filename\": \"" << safe_path << "\"}";

    std::string resp = ExecuteCommand("pmemsave", args.str(), timeout_ms);
    return (resp.find("\"return\"") != std::string::npos);
}

QmpStatus QmpSession::QueryStatus(int timeout_ms) {
    QmpStatus qs;
    std::string resp = ExecuteCommand("query-status", "", timeout_ms);
    if (resp.empty() || resp.find("\"return\"") == std::string::npos) {
        return qs;
    }

    qs.valid = true;
    qs.running = (resp.find("\"running\": true") != std::string::npos || resp.find("\"running\":true") != std::string::npos);
    qs.singlestep = (resp.find("\"singlestep\": true") != std::string::npos || resp.find("\"singlestep\":true") != std::string::npos);

    // Parse status string: "status": "running"
    size_t s_pos = resp.find("\"status\":");
    if (s_pos != std::string::npos) {
        size_t q1 = resp.find('"', s_pos + 9);
        if (q1 != std::string::npos) {
            size_t q2 = resp.find('"', q1 + 1);
            if (q2 != std::string::npos) {
                qs.status = resp.substr(q1 + 1, q2 - q1 - 1);
            }
        }
    }

    return qs;
}

bool QmpSession::Cont(int timeout_ms) {
    std::string resp = ExecuteCommand("cont", "", timeout_ms);
    return (resp.find("\"return\"") != std::string::npos);
}

bool QmpSession::Stop(int timeout_ms) {
    std::string resp = ExecuteCommand("stop", "", timeout_ms);
    return (resp.find("\"return\"") != std::string::npos);
}

std::string QmpSession::QueryCpusFast(int timeout_ms) {
    return ExecuteCommand("query-cpus-fast", "", timeout_ms);
}

} // namespace emulator::runtime
