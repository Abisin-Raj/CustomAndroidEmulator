#include "angle_host_server.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <GLES2/gl2.h>
#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

template <typename T>
void Push(std::vector<uint8_t>& buf, const T& v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

bool RpcCall(SOCKET s, gles_remoting::WireOpcode op, uint32_t seq,
             const std::vector<uint8_t>& req, std::vector<uint8_t>& resp) {
    gles_remoting::WireHeader hdr{
        gles_remoting::kWireMagic,
        static_cast<uint32_t>(op),
        seq,
        static_cast<uint32_t>(req.size()),
    };
    if (send(s, reinterpret_cast<const char*>(&hdr), sizeof(hdr), 0) != sizeof(hdr)) return false;
    if (!req.empty() && send(s, reinterpret_cast<const char*>(req.data()), static_cast<int>(req.size()), 0) != static_cast<int>(req.size())) {
        return false;
    }

    gles_remoting::WireReplyHeader rep{};
    int got = 0;
    while (got < static_cast<int>(sizeof(rep))) {
        int n = recv(s, reinterpret_cast<char*>(&rep) + got, static_cast<int>(sizeof(rep)) - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    if (rep.magic != gles_remoting::kWireMagic || rep.status != 0) return false;
    resp.resize(rep.payload_bytes);
    got = 0;
    while (got < static_cast<int>(rep.payload_bytes)) {
        int n = recv(s, reinterpret_cast<char*>(resp.data()) + got, static_cast<int>(rep.payload_bytes) - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}

} // namespace

int main() {
    uint32_t gotW = 0, gotH = 0;
    std::vector<uint8_t> gotRgba;

    gles_remoting::AngleHostServer server;
    if (!server.Start(17780, [&](uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
            gotW = w;
            gotH = h;
            gotRgba = rgba;
        })) {
        std::cerr << "[FAIL] AngleHostServer::Start failed\n";
        return 1;
    }

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(17780);
    if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        std::cerr << "[FAIL] TCP connect failed\n";
        return 1;
    }

    std::vector<uint8_t> req, resp;
    uint32_t seq = 1;

    assert(RpcCall(s, gles_remoting::WireOpcode::OP_HELLO, seq++, req, resp));
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_EGL_GET_DISPLAY, seq++, req, resp));
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_EGL_INITIALIZE, seq++, req, resp));
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_EGL_CREATE_CONTEXT, seq++, req, resp));
    uint64_t ctx = 0;
    std::memcpy(&ctx, resp.data(), sizeof(ctx));
    assert(ctx != 0);

    req.clear();
    Push<uint32_t>(req, 64);
    Push<uint32_t>(req, 64);
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_EGL_CREATE_PBUFFER_SURFACE, seq++, req, resp));
    uint64_t surf = 0;
    std::memcpy(&surf, resp.data(), sizeof(surf));
    assert(surf != 0);

    req.clear();
    Push<uint64_t>(req, surf);
    Push<uint64_t>(req, surf);
    Push<uint64_t>(req, ctx);
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_EGL_MAKE_CURRENT, seq++, req, resp));

    req.clear();
    Push<int32_t>(req, 0);
    Push<int32_t>(req, 0);
    Push<int32_t>(req, 64);
    Push<int32_t>(req, 64);
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_GL_VIEWPORT, seq++, req, resp));

    req.clear();
    Push<float>(req, 0.2f);
    Push<float>(req, 0.6f);
    Push<float>(req, 0.9f);
    Push<float>(req, 1.0f);
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_GL_CLEAR_COLOR, seq++, req, resp));

    req.clear();
    Push<uint32_t>(req, GL_COLOR_BUFFER_BIT);
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_GL_CLEAR, seq++, req, resp));

    req.clear();
    Push<uint64_t>(req, surf);
    assert(RpcCall(s, gles_remoting::WireOpcode::OP_EGL_SWAP_BUFFERS, seq++, req, resp));

    closesocket(s);
    server.Stop();

    assert(gotW == 64 && gotH == 64 && gotRgba.size() == 64 * 64 * 4);
    std::cout << "[PASS] ANGLE D3D11 remoting rendered 64x64 RGBA pixel[0]=("
              << int(gotRgba[0]) << "," << int(gotRgba[1]) << ","
              << int(gotRgba[2]) << "," << int(gotRgba[3]) << ")\n";
    assert(gotRgba[0] >= 48 && gotRgba[0] <= 54);
    assert(gotRgba[1] >= 150 && gotRgba[1] <= 156);
    assert(gotRgba[2] >= 226 && gotRgba[2] <= 233);
    assert(gotRgba[3] == 255);
    return 0;
}
