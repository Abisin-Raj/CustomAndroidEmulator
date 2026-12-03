#pragma once

#include "src/input/input_event_record.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace emulator::runtime {

// Translates DisplayWindow / DisplayViewport InputEventRecords into both
// binary input_bridge packets and Android shell 'input' commands.
class GuestInputTranslator {
public:
    using ShellCallback = std::function<void(const std::string&)>;
    using BinaryCallback = std::function<void(const std::vector<uint8_t>&)>;

    void ProcessEvents(const std::vector<emulator::input::InputEventRecord>& events,
                       const ShellCallback& send_shell,
                       const BinaryCallback& send_binary);

    static std::vector<uint8_t> EncodeTouchPacket(int32_t x, int32_t y, bool down);
    static std::string FormatAndroidTapOrSwipe(int32_t x0, int32_t y0, int32_t x1, int32_t y1);
    static int MapLinuxKeyToAndroidKeyCode(uint16_t linux_key_code);
    static char MapLinuxKeyToInputBridgeChar(uint16_t linux_key_code);

private:
    std::mutex state_mutex_;
    bool touch_down_{false};
    int32_t down_x_{540};
    int32_t down_y_{1170};
    int32_t cur_x_{540};
    int32_t cur_y_{1170};
    bool move_dirty_{false};
};

// Connects to QEMU's TCP serial port (-serial tcp:127.0.0.1:<port>,server,nowait),
// logs console output to a file, and sends guest shell input commands.
class TcpSerialConsoleClient {
public:
    TcpSerialConsoleClient() = default;
    ~TcpSerialConsoleClient();

    void Start(const std::string& host, uint16_t port, const std::string& log_file_path);
    void Stop();
    bool IsConnected() const { return connected_.load(); }
    bool SendText(const std::string& text);

private:
    void WorkerLoop();

    std::string host_{"127.0.0.1"};
    uint16_t port_{4445};
    std::string log_path_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    mutable std::mutex send_mutex_;
    uintptr_t socket_handle_{static_cast<uintptr_t>(~0ULL)};
    std::thread worker_;
};

} // namespace emulator::runtime
