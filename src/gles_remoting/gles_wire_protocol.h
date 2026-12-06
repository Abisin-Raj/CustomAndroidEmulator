#pragma once

#include <cstdint>

namespace gles_remoting {

constexpr uint32_t kWireMagic = 0x474C5231; // 'GLR1'
constexpr uint16_t kDefaultPort = 7780;

enum class WireOpcode : uint32_t {
    // Lifecycle & handshake
    OP_HELLO = 0x0001,

    // EGL 1.4 / 1.5 subset
    OP_EGL_GET_DISPLAY = 0x0100,
    OP_EGL_INITIALIZE = 0x0101,
    OP_EGL_CHOOSE_CONFIG = 0x0102,
    OP_EGL_CREATE_CONTEXT = 0x0103,
    OP_EGL_CREATE_PBUFFER_SURFACE = 0x0104,
    OP_EGL_CREATE_WINDOW_SURFACE = 0x0105,
    OP_EGL_MAKE_CURRENT = 0x0106,
    OP_EGL_SWAP_BUFFERS = 0x0107,
    OP_EGL_DESTROY_SURFACE = 0x0108,
    OP_EGL_DESTROY_CONTEXT = 0x0109,
    OP_EGL_GET_ERROR = 0x010A,

    // GLESv2 core subset
    OP_GL_GET_ERROR = 0x0200,
    OP_GL_GET_STRING = 0x0201,
    OP_GL_GET_INTEGERV = 0x0202,
    OP_GL_VIEWPORT = 0x0203,
    OP_GL_CLEAR_COLOR = 0x0204,
    OP_GL_CLEAR = 0x0205,
    OP_GL_CREATE_SHADER = 0x0206,
    OP_GL_SHADER_SOURCE = 0x0207,
    OP_GL_COMPILE_SHADER = 0x0208,
    OP_GL_CREATE_PROGRAM = 0x0209,
    OP_GL_ATTACH_SHADER = 0x020A,
    OP_GL_LINK_PROGRAM = 0x020B,
    OP_GL_USE_PROGRAM = 0x020C,
    OP_GL_GEN_BUFFERS = 0x020D,
    OP_GL_BIND_BUFFER = 0x020E,
    OP_GL_BUFFER_DATA = 0x020F,
    OP_GL_GEN_TEXTURES = 0x0210,
    OP_GL_BIND_TEXTURE = 0x0211,
    OP_GL_TEX_IMAGE_2D = 0x0212,
    OP_GL_ENABLE_VERTEX_ATTRIB_ARRAY = 0x0213,
    OP_GL_VERTEX_ATTRIB_POINTER = 0x0214,
    OP_GL_DRAW_ARRAYS = 0x0215,
    OP_GL_DRAW_ELEMENTS = 0x0216,
    OP_GL_FLUSH = 0x0217,
    OP_GL_FINISH = 0x0218,
};

#pragma pack(push, 1)
struct WireHeader {
    uint32_t magic;
    uint32_t opcode;
    uint32_t seq_id;
    uint32_t payload_bytes;
};

struct WireReplyHeader {
    uint32_t magic;
    uint32_t seq_id;
    int32_t status; // 0 = OK, <0 = transport/host error
    uint32_t payload_bytes;
};
#pragma pack(pop)

} // namespace gles_remoting
