#pragma once

#include "gles_wire_protocol.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gles_remoting {

/**
 * Callback invoked on eglSwapBuffers with resolved RGBA8888 pixels from ANGLE D3D11.
 */
using FramePresentCallback = std::function<void(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba)>;

/**
 * Host-side EGL/GLES2 remoting server backed by Windows ANGLE (D3D11).
 * Listens on TCP (e.g. 127.0.0.1:7780, forwarded from guest 10.0.2.2:7780 via QEMU guestfwd),
 * executes guest EGL/GLES commands on the Windows GPU, and emits presented frames.
 */
class AngleHostServer {
public:
    AngleHostServer() = default;
    ~AngleHostServer();

    AngleHostServer(const AngleHostServer&) = delete;
    AngleHostServer& operator=(const AngleHostServer&) = delete;

    bool Start(uint16_t port = kDefaultPort, FramePresentCallback onFrame = nullptr);
    void Stop();
    bool IsRunning() const { return m_running.load(); }

private:
    struct SurfaceInfo {
        void* eglSurface{nullptr}; // EGLSurface
        uint32_t width{1080};
        uint32_t height{2340};
    };

    bool InitAngleD3D11();
    void ShutdownAngleD3D11();
    void AcceptLoop();
    void HandleClient(uintptr_t clientSock);
    bool DispatchPacket(const WireHeader& hdr, const std::vector<uint8_t>& req,
                        int32_t& outStatus, std::vector<uint8_t>& outResp);

    uint16_t m_port{kDefaultPort};
    FramePresentCallback m_onFrame;
    std::atomic<bool> m_running{false};
    uintptr_t m_listenSock{static_cast<uintptr_t>(-1)};
    std::thread m_acceptThread;
    std::mutex m_glMutex;

    void* m_eglDisplay{nullptr}; // EGLDisplay
    void* m_eglConfig{nullptr};  // EGLConfig
    uint64_t m_nextHandle{1};
    std::unordered_map<uint64_t, void*> m_contexts;
    std::unordered_map<uint64_t, SurfaceInfo> m_surfaces;
    std::unordered_map<uint32_t, uint32_t> m_shaders;
    std::unordered_map<uint32_t, uint32_t> m_programs;
};

} // namespace gles_remoting
