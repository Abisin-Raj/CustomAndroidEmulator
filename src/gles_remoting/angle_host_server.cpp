#include "angle_host_server.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_angle.h>
#include <GLES2/gl2.h>

#include <cstring>
#include <iostream>

namespace gles_remoting {

namespace {

bool RecvExact(SOCKET s, void* dst, size_t bytes) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < bytes) {
        int n = recv(s, reinterpret_cast<char*>(p + got), static_cast<int>(bytes - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool SendExact(SOCKET s, const void* src, size_t bytes) {
    const uint8_t* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    while (sent < bytes) {
        int n = send(s, reinterpret_cast<const char*>(p + sent), static_cast<int>(bytes - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

template <typename T>
void AppendVal(std::vector<uint8_t>& buf, const T& v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

template <typename T>
bool ReadVal(const std::vector<uint8_t>& buf, size_t& off, T& out) {
    if (off + sizeof(T) > buf.size()) return false;
    std::memcpy(&out, buf.data() + off, sizeof(T));
    off += sizeof(T);
    return true;
}

} // namespace

AngleHostServer::~AngleHostServer() {
    Stop();
}

bool AngleHostServer::InitAngleD3D11() {
    PFNEGLGETPLATFORMDISPLAYEXTPROC getPlatformDisplay =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));

    EGLDisplay dpy = EGL_NO_DISPLAY;
    if (getPlatformDisplay) {
        const EGLint d3d11Attrs[] = {
            EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
            EGL_PLATFORM_ANGLE_ENABLE_AUTOMATIC_TRIM_ANGLE, EGL_TRUE,
            EGL_NONE,
        };
        dpy = getPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, EGL_DEFAULT_DISPLAY, d3d11Attrs);
    }
    if (dpy == EGL_NO_DISPLAY) {
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    }
    if (dpy == EGL_NO_DISPLAY) {
        std::cerr << "[AngleHostServer] eglGetDisplay failed\n";
        return false;
    }
    EGLint major = 0, minor = 0;
    if (!eglInitialize(dpy, &major, &minor)) {
        std::cerr << "[AngleHostServer] eglInitialize failed: 0x" << std::hex << eglGetError() << std::dec << "\n";
        return false;
    }

    const EGLint cfgAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_NONE,
    };
    EGLConfig cfg = nullptr;
    EGLint numCfg = 0;
    if (!eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &numCfg) || numCfg < 1) {
        std::cerr << "[AngleHostServer] eglChooseConfig failed\n";
        eglTerminate(dpy);
        return false;
    }
    m_eglDisplay = dpy;
    m_eglConfig = cfg;
    std::cout << "[AngleHostServer] Initialized ANGLE D3D11 EGL " << major << "." << minor << "\n";
    return true;
}

void AngleHostServer::ShutdownAngleD3D11() {
    std::lock_guard<std::mutex> lock(m_glMutex);
    EGLDisplay dpy = static_cast<EGLDisplay>(m_eglDisplay);
    if (dpy != EGL_NO_DISPLAY && dpy != nullptr) {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        for (auto& [_, surf] : m_surfaces) {
            eglDestroySurface(dpy, static_cast<EGLSurface>(surf.eglSurface));
        }
        for (auto& [_, ctx] : m_contexts) {
            eglDestroyContext(dpy, static_cast<EGLContext>(ctx));
        }
        eglTerminate(dpy);
    }
    m_surfaces.clear();
    m_contexts.clear();
    m_eglDisplay = nullptr;
    m_eglConfig = nullptr;
}

bool AngleHostServer::Start(uint16_t port, FramePresentCallback onFrame) {
    if (m_running.load()) return true;
    if (!InitAngleD3D11()) return false;

#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        ShutdownAngleD3D11();
        return false;
    }
    int opt = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(ls, 8) != 0) {
        closesocket(ls);
        ShutdownAngleD3D11();
        return false;
    }
    m_listenSock = static_cast<uintptr_t>(ls);
#endif

    m_port = port;
    m_onFrame = std::move(onFrame);
    m_running.store(true);
    m_acceptThread = std::thread(&AngleHostServer::AcceptLoop, this);
    return true;
}

void AngleHostServer::Stop() {
    m_running.store(false);
#ifdef _WIN32
    if (m_listenSock != static_cast<uintptr_t>(-1)) {
        closesocket(static_cast<SOCKET>(m_listenSock));
        m_listenSock = static_cast<uintptr_t>(-1);
    }
#endif
    if (m_acceptThread.joinable()) {
        m_acceptThread.join();
    }
    ShutdownAngleD3D11();
}

void AngleHostServer::AcceptLoop() {
#ifdef _WIN32
    SOCKET ls = static_cast<SOCKET>(m_listenSock);
    while (m_running.load()) {
        SOCKET cl = accept(ls, nullptr, nullptr);
        if (cl == INVALID_SOCKET) break;
        std::thread(&AngleHostServer::HandleClient, this, static_cast<uintptr_t>(cl)).detach();
    }
#endif
}

void AngleHostServer::HandleClient(uintptr_t clientSock) {
#ifdef _WIN32
    SOCKET s = static_cast<SOCKET>(clientSock);
    while (m_running.load()) {
        WireHeader hdr{};
        if (!RecvExact(s, &hdr, sizeof(hdr))) break;
        if (hdr.magic != kWireMagic || hdr.payload_bytes > (32u * 1024u * 1024u)) break;

        std::vector<uint8_t> req(hdr.payload_bytes);
        if (hdr.payload_bytes > 0 && !RecvExact(s, req.data(), req.size())) break;

        int32_t status = 0;
        std::vector<uint8_t> resp;
        DispatchPacket(hdr, req, status, resp);

        WireReplyHeader rep{kWireMagic, hdr.seq_id, status, static_cast<uint32_t>(resp.size())};
        if (!SendExact(s, &rep, sizeof(rep))) break;
        if (!resp.empty() && !SendExact(s, resp.data(), resp.size())) break;
    }
    closesocket(s);
#endif
}

bool AngleHostServer::DispatchPacket(const WireHeader& hdr, const std::vector<uint8_t>& req,
                                     int32_t& outStatus, std::vector<uint8_t>& outResp) {
    std::lock_guard<std::mutex> lock(m_glMutex);
    EGLDisplay dpy = static_cast<EGLDisplay>(m_eglDisplay);
    size_t off = 0;
    outStatus = 0;

    switch (static_cast<WireOpcode>(hdr.opcode)) {
    case WireOpcode::OP_HELLO:
        AppendVal<uint32_t>(outResp, 1); // protocol v1
        return true;

    case WireOpcode::OP_EGL_GET_DISPLAY:
        AppendVal<uint64_t>(outResp, 1);
        return true;

    case WireOpcode::OP_EGL_INITIALIZE:
        AppendVal<int32_t>(outResp, 1);
        AppendVal<int32_t>(outResp, 4);
        return true;

    case WireOpcode::OP_EGL_CREATE_CONTEXT: {
        const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        EGLContext ctx = eglCreateContext(dpy, static_cast<EGLConfig>(m_eglConfig), EGL_NO_CONTEXT, ctxAttrs);
        uint64_t h = (ctx != EGL_NO_CONTEXT) ? m_nextHandle++ : 0;
        if (h) m_contexts[h] = ctx;
        AppendVal<uint64_t>(outResp, h);
        return true;
    }

    case WireOpcode::OP_EGL_CREATE_PBUFFER_SURFACE:
    case WireOpcode::OP_EGL_CREATE_WINDOW_SURFACE: {
        uint32_t w = 1080, h = 2340;
        ReadVal(req, off, w);
        ReadVal(req, off, h);
        const EGLint pbAttrs[] = {EGL_WIDTH, static_cast<EGLint>(w), EGL_HEIGHT, static_cast<EGLint>(h), EGL_NONE};
        EGLSurface surf = eglCreatePbufferSurface(dpy, static_cast<EGLConfig>(m_eglConfig), pbAttrs);
        uint64_t handle = (surf != EGL_NO_SURFACE) ? m_nextHandle++ : 0;
        if (handle) m_surfaces[handle] = SurfaceInfo{surf, w, h};
        AppendVal<uint64_t>(outResp, handle);
        return true;
    }

    case WireOpcode::OP_EGL_MAKE_CURRENT: {
        uint64_t drawH = 0, readH = 0, ctxH = 0;
        ReadVal(req, off, drawH);
        ReadVal(req, off, readH);
        ReadVal(req, off, ctxH);
        EGLSurface drawS = m_surfaces.count(drawH) ? static_cast<EGLSurface>(m_surfaces[drawH].eglSurface) : EGL_NO_SURFACE;
        EGLSurface readS = m_surfaces.count(readH) ? static_cast<EGLSurface>(m_surfaces[readH].eglSurface) : EGL_NO_SURFACE;
        EGLContext ctx = m_contexts.count(ctxH) ? static_cast<EGLContext>(m_contexts[ctxH]) : EGL_NO_CONTEXT;
        EGLBoolean ok = eglMakeCurrent(dpy, drawS, readS, ctx);
        AppendVal<int32_t>(outResp, ok ? 1 : 0);
        return true;
    }

    case WireOpcode::OP_EGL_SWAP_BUFFERS: {
        uint64_t surfH = 0;
        ReadVal(req, off, surfH);
        auto it = m_surfaces.find(surfH);
        if (it != m_surfaces.end()) {
            eglSwapBuffers(dpy, static_cast<EGLSurface>(it->second.eglSurface));
            if (m_onFrame) {
                std::vector<uint8_t> rgba(static_cast<size_t>(it->second.width) * it->second.height * 4);
                glReadPixels(0, 0, static_cast<GLsizei>(it->second.width), static_cast<GLsizei>(it->second.height),
                             GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                m_onFrame(it->second.width, it->second.height, rgba);
            }
            AppendVal<int32_t>(outResp, 1);
        } else {
            AppendVal<int32_t>(outResp, 0);
        }
        return true;
    }

    case WireOpcode::OP_GL_VIEWPORT: {
        int32_t x = 0, y = 0, w = 0, h = 0;
        ReadVal(req, off, x);
        ReadVal(req, off, y);
        ReadVal(req, off, w);
        ReadVal(req, off, h);
        glViewport(x, y, w, h);
        return true;
    }

    case WireOpcode::OP_GL_CLEAR_COLOR: {
        float r = 0, g = 0, b = 0, a = 1;
        ReadVal(req, off, r);
        ReadVal(req, off, g);
        ReadVal(req, off, b);
        ReadVal(req, off, a);
        glClearColor(r, g, b, a);
        return true;
    }

    case WireOpcode::OP_GL_CLEAR: {
        uint32_t mask = 0;
        ReadVal(req, off, mask);
        glClear(mask);
        return true;
    }

    case WireOpcode::OP_GL_FLUSH:
        glFlush();
        return true;

    case WireOpcode::OP_GL_FINISH:
        glFinish();
        return true;

    case WireOpcode::OP_GL_GET_ERROR:
        AppendVal<uint32_t>(outResp, static_cast<uint32_t>(glGetError()));
        return true;

    case WireOpcode::OP_GL_GET_STRING: {
        uint32_t name = 0;
        ReadVal(req, off, name);
        const char* s = reinterpret_cast<const char*>(glGetString(name));
        std::string str = s ? s : "";
        uint32_t len = static_cast<uint32_t>(str.size());
        AppendVal<uint32_t>(outResp, len);
        outResp.insert(outResp.end(), str.begin(), str.end());
        return true;
    }

    case WireOpcode::OP_GL_GET_INTEGERV: {
        uint32_t pname = 0;
        ReadVal(req, off, pname);
        GLint val = 0;
        glGetIntegerv(pname, &val);
        AppendVal<int32_t>(outResp, static_cast<int32_t>(val));
        return true;
    }

    case WireOpcode::OP_GL_CREATE_SHADER: {
        uint32_t type = 0;
        ReadVal(req, off, type);
        GLuint sh = glCreateShader(type);
        AppendVal<uint32_t>(outResp, sh);
        return true;
    }

    case WireOpcode::OP_GL_SHADER_SOURCE: {
        uint32_t sh = 0, len = 0;
        ReadVal(req, off, sh);
        ReadVal(req, off, len);
        if (off + len > req.size()) { outStatus = -1; return false; }
        std::string src(reinterpret_cast<const char*>(req.data() + off), len);
        const char* p = src.c_str();
        GLint slen = static_cast<GLint>(len);
        glShaderSource(sh, 1, &p, &slen);
        return true;
    }

    case WireOpcode::OP_GL_COMPILE_SHADER: {
        uint32_t sh = 0;
        ReadVal(req, off, sh);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        AppendVal<int32_t>(outResp, ok);
        return true;
    }

    case WireOpcode::OP_GL_CREATE_PROGRAM:
        AppendVal<uint32_t>(outResp, glCreateProgram());
        return true;

    case WireOpcode::OP_GL_ATTACH_SHADER: {
        uint32_t prog = 0, sh = 0;
        ReadVal(req, off, prog);
        ReadVal(req, off, sh);
        glAttachShader(prog, sh);
        return true;
    }

    case WireOpcode::OP_GL_LINK_PROGRAM: {
        uint32_t prog = 0;
        ReadVal(req, off, prog);
        glLinkProgram(prog);
        GLint ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        AppendVal<int32_t>(outResp, ok);
        return true;
    }

    case WireOpcode::OP_GL_USE_PROGRAM: {
        uint32_t prog = 0;
        ReadVal(req, off, prog);
        glUseProgram(prog);
        return true;
    }

    case WireOpcode::OP_GL_GEN_BUFFERS: {
        uint32_t n = 1;
        ReadVal(req, off, n);
        if (n > 256) n = 256;
        std::vector<GLuint> ids(n);
        glGenBuffers(static_cast<GLsizei>(n), ids.data());
        for (uint32_t id : ids) AppendVal<uint32_t>(outResp, id);
        return true;
    }

    case WireOpcode::OP_GL_BIND_BUFFER: {
        uint32_t target = 0, buf = 0;
        ReadVal(req, off, target);
        ReadVal(req, off, buf);
        glBindBuffer(target, buf);
        return true;
    }

    case WireOpcode::OP_GL_BUFFER_DATA: {
        uint32_t target = 0, size = 0, usage = 0;
        ReadVal(req, off, target);
        ReadVal(req, off, size);
        ReadVal(req, off, usage);
        if (off + size > req.size()) { outStatus = -1; return false; }
        glBufferData(target, static_cast<GLsizeiptr>(size), size ? (req.data() + off) : nullptr, usage);
        return true;
    }

    case WireOpcode::OP_GL_GEN_TEXTURES: {
        uint32_t n = 1;
        ReadVal(req, off, n);
        if (n > 256) n = 256;
        std::vector<GLuint> ids(n);
        glGenTextures(static_cast<GLsizei>(n), ids.data());
        for (uint32_t id : ids) AppendVal<uint32_t>(outResp, id);
        return true;
    }

    case WireOpcode::OP_GL_BIND_TEXTURE: {
        uint32_t target = 0, tex = 0;
        ReadVal(req, off, target);
        ReadVal(req, off, tex);
        glBindTexture(target, tex);
        return true;
    }

    case WireOpcode::OP_GL_TEX_IMAGE_2D: {
        uint32_t target = 0, internalFmt = 0, fmt = 0, type = 0, dataBytes = 0;
        int32_t level = 0, w = 0, h = 0, border = 0;
        ReadVal(req, off, target);
        ReadVal(req, off, level);
        ReadVal(req, off, internalFmt);
        ReadVal(req, off, w);
        ReadVal(req, off, h);
        ReadVal(req, off, border);
        ReadVal(req, off, fmt);
        ReadVal(req, off, type);
        ReadVal(req, off, dataBytes);
        if (off + dataBytes > req.size()) { outStatus = -1; return false; }
        glTexImage2D(target, level, static_cast<GLint>(internalFmt), w, h, border, fmt, type,
                     dataBytes ? (req.data() + off) : nullptr);
        return true;
    }

    case WireOpcode::OP_GL_ENABLE_VERTEX_ATTRIB_ARRAY: {
        uint32_t idx = 0;
        ReadVal(req, off, idx);
        glEnableVertexAttribArray(idx);
        return true;
    }

    case WireOpcode::OP_GL_VERTEX_ATTRIB_POINTER: {
        uint32_t idx = 0, type = 0, ptrOffset = 0;
        int32_t size = 0, stride = 0;
        uint8_t normalized = 0;
        ReadVal(req, off, idx);
        ReadVal(req, off, size);
        ReadVal(req, off, type);
        ReadVal(req, off, normalized);
        ReadVal(req, off, stride);
        ReadVal(req, off, ptrOffset);
        glVertexAttribPointer(idx, size, type, normalized, stride,
                              reinterpret_cast<const void*>(static_cast<uintptr_t>(ptrOffset)));
        return true;
    }

    case WireOpcode::OP_GL_DRAW_ARRAYS: {
        uint32_t mode = 0;
        int32_t first = 0, count = 0;
        ReadVal(req, off, mode);
        ReadVal(req, off, first);
        ReadVal(req, off, count);
        glDrawArrays(mode, first, count);
        return true;
    }

    case WireOpcode::OP_GL_DRAW_ELEMENTS: {
        uint32_t mode = 0, type = 0, ptrOffset = 0;
        int32_t count = 0;
        ReadVal(req, off, mode);
        ReadVal(req, off, count);
        ReadVal(req, off, type);
        ReadVal(req, off, ptrOffset);
        glDrawElements(mode, count, type,
                       reinterpret_cast<const void*>(static_cast<uintptr_t>(ptrOffset)));
        return true;
    }

    default:
        outStatus = -1;
        return false;
    }
}

} // namespace gles_remoting
