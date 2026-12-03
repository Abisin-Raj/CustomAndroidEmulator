#pragma once

#include <string>
#include <mutex>
#include <vector>
#include <cstdint>
#include <memory>
#include <chrono>

namespace emulator::runtime {

struct QmpStatus {
    bool running{false};
    bool singlestep{false};
    std::string status;
    bool valid{false};
};

class QmpSession {
public:
    QmpSession();
    virtual ~QmpSession();

    // Connects to QEMU's QMP TCP server and performs capabilities negotiation
    virtual bool Connect(const std::string& host = "127.0.0.1", uint16_t port = 4444, int timeout_ms = 3000);
    virtual void Disconnect();
    virtual bool IsConnected() const;

    // Execute arbitrary QMP command (JSON formatted) and receive response
    virtual std::string ExecuteCommand(const std::string& command_name,
                                       const std::string& arguments_json = "",
                                       int timeout_ms = 2000);

    // High-performance physical memory dump directly to file (calls QMP pmemsave)
    virtual bool PmemSave(uint64_t phys_addr, size_t size, const std::string& filename, int timeout_ms = 3000);

    // Query VM status
    virtual QmpStatus QueryStatus(int timeout_ms = 1000);

    // Execution control
    virtual bool Cont(int timeout_ms = 1000);
    virtual bool Stop(int timeout_ms = 1000);

    // Query guest CPU registers / status
    virtual std::string QueryCpusFast(int timeout_ms = 1000);

    const std::string& GetHost() const { return host_; }
    uint16_t GetPort() const { return port_; }

protected:
    bool SendRaw(const std::string& data);
    std::string ReceiveLine(int timeout_ms = 2000);

private:
    mutable std::recursive_mutex io_mutex_;
    uintptr_t socket_handle_{static_cast<uintptr_t>(~0ULL)};
    bool connected_{false};
    std::string host_{"127.0.0.1"};
    uint16_t port_{4444};
    std::string rx_buffer_;
};

} // namespace emulator::runtime
