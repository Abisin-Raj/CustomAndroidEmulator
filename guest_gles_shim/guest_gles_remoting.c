/*
 * Guest ARM64 EGL/GLESv2 remoting transport stub (Option 1).
 * Connects to host AngleHostServer at 10.0.2.2:7780 (QEMU SLIRP guestfwd)
 * and serializes EGL/GLES calls using the GLR1 binary wire protocol.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define GLR_MAGIC 0x474C5231u
#define GLR_HOST_IP "10.0.2.2"
#define GLR_HOST_PORT 7780

enum {
    OP_HELLO = 0x0001,
    OP_EGL_GET_DISPLAY = 0x0100,
    OP_EGL_INITIALIZE = 0x0101,
    OP_EGL_CREATE_CONTEXT = 0x0103,
    OP_EGL_CREATE_WINDOW_SURFACE = 0x0105,
    OP_EGL_MAKE_CURRENT = 0x0106,
    OP_EGL_SWAP_BUFFERS = 0x0107,
    OP_GL_VIEWPORT = 0x0203,
    OP_GL_CLEAR_COLOR = 0x0204,
    OP_GL_CLEAR = 0x0205,
    OP_GL_FLUSH = 0x0217,
    OP_GL_FINISH = 0x0218,
};

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t opcode;
    uint32_t seq_id;
    uint32_t payload_bytes;
} GlrWireHeader;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t seq_id;
    int32_t status;
    uint32_t payload_bytes;
} GlrWireReply;

static int g_sock = -1;
static uint32_t g_seq = 1;

static int glr_connect(void) {
    if (g_sock >= 0) return g_sock;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(GLR_HOST_PORT);
    addr.sin_addr.s_addr = inet_addr(GLR_HOST_IP);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(s);
        return -1;
    }
    g_sock = s;
    return s;
}

static int glr_rpc(uint32_t opcode, const void *req, uint32_t req_len,
                   void *resp, uint32_t resp_cap, uint32_t *out_len) {
    int s = glr_connect();
    if (s < 0) return -1;
    GlrWireHeader hdr = { GLR_MAGIC, opcode, g_seq++, req_len };
    if (write(s, &hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) return -1;
    if (req_len > 0 && write(s, req, req_len) != (ssize_t)req_len) return -1;

    GlrWireReply rep;
    if (read(s, &rep, sizeof(rep)) != (ssize_t)sizeof(rep) || rep.magic != GLR_MAGIC) return -1;
    if (rep.payload_bytes > 0) {
        uint32_t take = rep.payload_bytes < resp_cap ? rep.payload_bytes : resp_cap;
        if (take > 0 && read(s, resp, take) != (ssize_t)take) return -1;
    }
    if (out_len) *out_len = rep.payload_bytes;
    return rep.status;
}
