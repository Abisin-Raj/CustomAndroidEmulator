#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#define OP_AUTH      0
#define OP_LIST      1
#define OP_STAT      2
#define OP_READ      3
#define OP_WRITE     4
#define OP_CREATE    5
#define OP_TRUNCATE  6
#define OP_MKDIR     7
#define OP_UNLINK    8
#define OP_RMDIR     9
#define OP_RENAME    10
#define OP_STATFS    11
#define OP_SET_MTIME 12

#define CREATE_FLAG_EXCL  1U
#define CREATE_FLAG_TRUNC 2U

#define MEDIA_RW_UID     1023
#define MEDIA_RW_GID     1023
#define MAX_BUF          (1024 * 1024)
#define MAX_PATH_LEN     4096
#define ENTRY_VALID_SECS 10
#define ATTR_VALID_SECS  5
#define SLAB_SIZE        (256U * 1024U)
#define SLAB_SLOTS       16

static volatile sig_atomic_t g_stop = 0;
static const char *g_host_ip = NULL;
static int g_port = 0;
static const char *g_mountpoint = NULL;
static int g_readonly = 0;
static char g_token[256];
static int g_sock = -1;
static int g_fuse_fd = -1;

struct inode_entry {
    uint64_t ino;
    char *rel_path;
    uint64_t last_size;
    uint64_t last_mtime;
    uint8_t has_meta;
    uint8_t meta_changed;
};

struct read_slab {
    uint64_t ino;
    uint64_t offset;
    uint32_t len;
    uint64_t lru;
    int valid;
    uint8_t data[SLAB_SIZE];
};

static struct read_slab g_slabs[SLAB_SLOTS];
static uint64_t g_slab_lru_tick = 1;

static struct inode_entry *g_inodes = NULL;
static size_t g_inode_count = 0;
static size_t g_inode_cap = 0;
/* Open-addressed hash index: 0 = empty, value = (index into g_inodes) + 1 */
static size_t *g_inode_ht = NULL;
static size_t g_inode_ht_cap = 0;

struct dir_item {
    uint64_t ino;
    uint64_t size;
    uint64_t mtime;
    uint8_t is_dir;
    char *name;
};

struct dir_handle {
    uint64_t fh;
    uint64_t nodeid;
    struct dir_item *items;
    size_t count;
    int loaded;
};

static struct dir_handle *g_dir_handles = NULL;
static size_t g_dir_handle_count = 0;
static size_t g_dir_handle_cap = 0;
static uint64_t g_next_dir_fh = 1;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t be64(const uint8_t *p) {
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8)  | ((uint64_t)p[7]);
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | ((uint32_t)p[3]);
}

static void put_be64(uint8_t *p, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        p[i] = (uint8_t)(v & 0xff);
        v >>= 8;
    }
}

static void put_be32(uint8_t *p, uint32_t v) {
    for (int i = 3; i >= 0; --i) {
        p[i] = (uint8_t)(v & 0xff);
        v >>= 8;
    }
}

static int send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -EIO;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -EIO;
        }
        got += (size_t)n;
    }
    return 0;
}

static uint64_t hash_u64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static void ht_insert_index(size_t *ht, size_t ht_cap, uint64_t ino, size_t idx) {
    size_t mask = ht_cap - 1;
    size_t pos = (size_t)hash_u64(ino) & mask;
    while (ht[pos] != 0) {
        pos = (pos + 1) & mask;
    }
    ht[pos] = idx + 1;
}

static void rebuild_inode_ht(size_t min_cap) {
    size_t new_cap = g_inode_ht_cap ? g_inode_ht_cap : 256;
    while (new_cap < min_cap || new_cap < g_inode_count * 2 + 16) {
        new_cap *= 2;
    }
    size_t *new_ht = calloc(new_cap, sizeof(*new_ht));
    if (!new_ht) return;
    for (size_t i = 0; i < g_inode_count; ++i) {
        ht_insert_index(new_ht, new_cap, g_inodes[i].ino, i);
    }
    free(g_inode_ht);
    g_inode_ht = new_ht;
    g_inode_ht_cap = new_cap;
}

static size_t find_inode_index(uint64_t ino) {
    if (!g_inode_ht || g_inode_ht_cap == 0) {
        return SIZE_MAX;
    }
    size_t mask = g_inode_ht_cap - 1;
    size_t pos = (size_t)hash_u64(ino) & mask;
    while (g_inode_ht[pos] != 0) {
        size_t idx = g_inode_ht[pos] - 1;
        if (g_inodes[idx].ino == ino) {
            return idx;
        }
        pos = (pos + 1) & mask;
    }
    return SIZE_MAX;
}

static void invalidate_slab_inode(uint64_t ino) {
    for (int i = 0; i < SLAB_SLOTS; ++i) {
        if (g_slabs[i].valid && g_slabs[i].ino == ino) {
            g_slabs[i].valid = 0;
        }
    }
}

static void invalidate_all_slabs(void) {
    for (int i = 0; i < SLAB_SLOTS; ++i) {
        g_slabs[i].valid = 0;
    }
}

static void update_inode_meta(uint64_t ino, uint8_t is_dir, uint64_t size, uint64_t mtime) {
    if (ino == FUSE_ROOT_ID || is_dir) return;
    size_t idx = find_inode_index(ino);
    if (idx == SIZE_MAX) return;
    struct inode_entry *ent = &g_inodes[idx];
    if (ent->has_meta && (ent->last_size != size || ent->last_mtime != mtime)) {
        invalidate_slab_inode(ino);
        ent->meta_changed = 1;
    }
    ent->last_size = size;
    ent->last_mtime = mtime;
    ent->has_meta = 1;
}

static void register_inode(uint64_t ino, const char *rel_path) {
    if (ino == FUSE_ROOT_ID) return;
    size_t existing = find_inode_index(ino);
    if (existing != SIZE_MAX) {
        if (strcmp(g_inodes[existing].rel_path, rel_path) != 0) {
            char *dup = strdup(rel_path);
            if (dup) {
                free(g_inodes[existing].rel_path);
                g_inodes[existing].rel_path = dup;
            }
        }
        return;
    }
    if (g_inode_count == g_inode_cap) {
        size_t new_cap = g_inode_cap ? g_inode_cap * 2 : 128;
        struct inode_entry *arr = realloc(g_inodes, new_cap * sizeof(*arr));
        if (!arr) return;
        g_inodes = arr;
        g_inode_cap = new_cap;
    }
    char *dup = strdup(rel_path);
    if (!dup) return;
    size_t idx = g_inode_count++;
    memset(&g_inodes[idx], 0, sizeof(g_inodes[idx]));
    g_inodes[idx].ino = ino;
    g_inodes[idx].rel_path = dup;
    if (!g_inode_ht || (g_inode_count * 2) >= g_inode_ht_cap) {
        rebuild_inode_ht(g_inode_count * 2 + 16);
    } else {
        ht_insert_index(g_inode_ht, g_inode_ht_cap, ino, idx);
    }
}

static const char *lookup_inode_path(uint64_t ino) {
    if (ino == FUSE_ROOT_ID) return "";
    size_t idx = find_inode_index(ino);
    if (idx != SIZE_MAX) return g_inodes[idx].rel_path;
    return NULL;
}

static void remove_inode_by_path(const char *rel_path) {
    int removed = 0;
    for (size_t i = 0; i < g_inode_count; ) {
        if (strcmp(g_inodes[i].rel_path, rel_path) == 0) {
            invalidate_slab_inode(g_inodes[i].ino);
            free(g_inodes[i].rel_path);
            g_inodes[i] = g_inodes[--g_inode_count];
            removed = 1;
        } else {
            ++i;
        }
    }
    if (removed && g_inode_ht) {
        memset(g_inode_ht, 0, g_inode_ht_cap * sizeof(*g_inode_ht));
        for (size_t i = 0; i < g_inode_count; ++i) {
            ht_insert_index(g_inode_ht, g_inode_ht_cap, g_inodes[i].ino, i);
        }
    }
}

static void rename_inode_prefix(const char *old_path, const char *new_path) {
    size_t old_len = strlen(old_path);
    size_t new_len = strlen(new_path);
    for (size_t i = 0; i < g_inode_count; ++i) {
        const char *cur = g_inodes[i].rel_path;
        if (strcmp(cur, old_path) == 0) {
            char *dup = strdup(new_path);
            if (dup) {
                free(g_inodes[i].rel_path);
                g_inodes[i].rel_path = dup;
            }
        } else if (strncmp(cur, old_path, old_len) == 0 && cur[old_len] == '/') {
            size_t tail_len = strlen(cur + old_len);
            char *updated = malloc(new_len + tail_len + 1);
            if (updated) {
                memcpy(updated, new_path, new_len);
                memcpy(updated + new_len, cur + old_len, tail_len + 1);
                free(g_inodes[i].rel_path);
                g_inodes[i].rel_path = updated;
            }
        }
    }
}

static int join_child_path(const char *parent, const char *name,
                           char *out, size_t out_cap) {
    if (!parent || !name || name[0] == '\0') return -EINVAL;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
        strchr(name, '/') != NULL || strchr(name, '\\') != NULL) {
        return -EINVAL;
    }
    int n;
    if (parent[0] == '\0') {
        n = snprintf(out, out_cap, "%s", name);
    } else {
        n = snprintf(out, out_cap, "%s/%s", parent, name);
    }
    if (n < 0 || (size_t)n >= out_cap) return -ENAMETOOLONG;
    return 0;
}

static int connect_and_auth(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -errno;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct timeval tv;
    tv.tv_sec = 10;
    tv.tv_usec = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_port);
    if (inet_pton(AF_INET, g_host_ip, &addr.sin_addr) != 1) {
        close(s);
        return -EINVAL;
    }
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int err = -errno;
        close(s);
        return err;
    }

    uint32_t tlen = (uint32_t)strlen(g_token);
    uint8_t hdr[17];
    hdr[0] = OP_AUTH;
    put_be32(hdr + 1, tlen);
    put_be64(hdr + 5, 0);
    put_be32(hdr + 13, 0);
    if (send_all(s, hdr, sizeof(hdr)) < 0 || send_all(s, g_token, tlen) < 0) {
        close(s);
        return -EIO;
    }
    uint8_t sbuf[4];
    if (recv_all(s, sbuf, 4) < 0) {
        close(s);
        return -EIO;
    }
    int32_t status = (int32_t)be32(sbuf);
    if (status != 0) {
        close(s);
        return status < 0 ? status : -EACCES;
    }
    g_sock = s;
    return 0;
}

static int ensure_connected(void) {
    if (g_sock >= 0) return 0;
    return connect_and_auth();
}

static void drop_connection(void) {
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
}

static int rpc_send_req(uint8_t op, const char *rel, uint64_t offset,
                        uint32_t length, const void *extra, size_t extra_len) {
    int rc = ensure_connected();
    if (rc < 0) return rc;
    uint32_t plen = (uint32_t)strlen(rel);
    uint8_t hdr[17];
    hdr[0] = op;
    put_be32(hdr + 1, plen);
    put_be64(hdr + 5, offset);
    put_be32(hdr + 13, length);
    if ((rc = send_all(g_sock, hdr, sizeof(hdr))) < 0) return rc;
    if (plen > 0 && (rc = send_all(g_sock, rel, plen)) < 0) return rc;
    if (extra_len > 0 && (rc = send_all(g_sock, extra, extra_len)) < 0) return rc;
    return 0;
}

static int rpc_stat_once(const char *rel, uint8_t *is_dir, uint64_t *size,
                         uint64_t *mtime, uint64_t *ino) {
    int rc = rpc_send_req(OP_STAT, rel, 0, 0, NULL, 0);
    if (rc < 0) return rc;
    uint8_t sbuf[4];
    if ((rc = recv_all(g_sock, sbuf, 4)) < 0) return rc;
    int32_t status = (int32_t)be32(sbuf);
    if (status < 0) return status;
    uint8_t body[25];
    if ((rc = recv_all(g_sock, body, sizeof(body))) < 0) return rc;
    *is_dir = body[0];
    *size = be64(body + 1);
    *mtime = be64(body + 9);
    *ino = be64(body + 17);
    return 0;
}

static int rpc_stat(const char *rel, uint8_t *is_dir, uint64_t *size,
                    uint64_t *mtime, uint64_t *ino) {
    int rc = rpc_stat_once(rel, is_dir, size, mtime, ino);
    if (rc == -EIO) {
        drop_connection();
        usleep(150000);
        rc = rpc_stat_once(rel, is_dir, size, mtime, ino);
        if (rc == -EIO) drop_connection();
    }
    return rc;
}

static int rpc_list_once(const char *rel, struct dir_item **out_items,
                         size_t *out_count) {
    *out_items = NULL;
    *out_count = 0;
    int rc = rpc_send_req(OP_LIST, rel, 0, 0, NULL, 0);
    if (rc < 0) return rc;
    uint8_t hdr[4];
    if ((rc = recv_all(g_sock, hdr, 4)) < 0) return rc;
    int32_t status = (int32_t)be32(hdr);
    if (status < 0) return status;
    uint8_t cbuf[4];
    if ((rc = recv_all(g_sock, cbuf, 4)) < 0) return rc;
    uint32_t count = be32(cbuf);
    struct dir_item *items = count ? calloc(count, sizeof(*items)) : NULL;
    if (count && !items) return -ENOMEM;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t meta[29];
        if ((rc = recv_all(g_sock, meta, sizeof(meta))) < 0) {
            for (uint32_t j = 0; j < i; ++j) free(items[j].name);
            free(items);
            return rc;
        }
        uint32_t nlen = be32(meta + 25);
        char *name = malloc(nlen + 1);
        if (!name) {
            for (uint32_t j = 0; j < i; ++j) free(items[j].name);
            free(items);
            return -ENOMEM;
        }
        if (nlen && (rc = recv_all(g_sock, name, nlen)) < 0) {
            free(name);
            for (uint32_t j = 0; j < i; ++j) free(items[j].name);
            free(items);
            return rc;
        }
        name[nlen] = '\0';
        items[i].is_dir = meta[0];
        items[i].size = be64(meta + 1);
        items[i].mtime = be64(meta + 9);
        items[i].ino = be64(meta + 17);
        items[i].name = name;
    }
    *out_items = items;
    *out_count = count;
    return 0;
}

static int rpc_list(const char *rel, struct dir_item **out_items,
                    size_t *out_count) {
    int rc = rpc_list_once(rel, out_items, out_count);
    if (rc == -EIO) {
        drop_connection();
        usleep(150000);
        rc = rpc_list_once(rel, out_items, out_count);
        if (rc == -EIO) drop_connection();
    }
    return rc;
}

static void free_dir_items(struct dir_item *items, size_t count) {
    for (size_t i = 0; i < count; ++i) free(items[i].name);
    free(items);
}

static uint64_t alloc_dir_handle(uint64_t nodeid) {
    if (g_dir_handle_count == g_dir_handle_cap) {
        size_t new_cap = g_dir_handle_cap ? g_dir_handle_cap * 2 : 16;
        struct dir_handle *arr = realloc(g_dir_handles, new_cap * sizeof(*arr));
        if (!arr) return 0;
        g_dir_handles = arr;
        g_dir_handle_cap = new_cap;
    }
    uint64_t fh = g_next_dir_fh++;
    if (fh == 0) fh = g_next_dir_fh++;
    struct dir_handle *dh = &g_dir_handles[g_dir_handle_count++];
    dh->fh = fh;
    dh->nodeid = nodeid;
    dh->items = NULL;
    dh->count = 0;
    dh->loaded = 0;
    return fh;
}

static struct dir_handle *find_dir_handle(uint64_t fh) {
    if (fh == 0) return NULL;
    for (size_t i = 0; i < g_dir_handle_count; ++i) {
        if (g_dir_handles[i].fh == fh) return &g_dir_handles[i];
    }
    return NULL;
}

static void release_dir_handle(uint64_t fh) {
    for (size_t i = 0; i < g_dir_handle_count; ++i) {
        if (g_dir_handles[i].fh == fh) {
            if (g_dir_handles[i].items) {
                free_dir_items(g_dir_handles[i].items, g_dir_handles[i].count);
            }
            g_dir_handles[i] = g_dir_handles[--g_dir_handle_count];
            return;
        }
    }
}

static void invalidate_dir_handles(uint64_t nodeid) {
    for (size_t i = 0; i < g_dir_handle_count; ++i) {
        if (g_dir_handles[i].nodeid == nodeid) {
            if (g_dir_handles[i].items) {
                free_dir_items(g_dir_handles[i].items, g_dir_handles[i].count);
                g_dir_handles[i].items = NULL;
                g_dir_handles[i].count = 0;
            }
            g_dir_handles[i].loaded = 0;
        }
    }
}

static void free_all_dir_handles(void) {
    for (size_t i = 0; i < g_dir_handle_count; ++i) {
        if (g_dir_handles[i].items) {
            free_dir_items(g_dir_handles[i].items, g_dir_handles[i].count);
        }
    }
    free(g_dir_handles);
    g_dir_handles = NULL;
    g_dir_handle_count = 0;
    g_dir_handle_cap = 0;
}

static int rpc_read_once(const char *rel, uint64_t offset, uint32_t len,
                         uint8_t *dst, uint32_t *out_len) {
    int rc = rpc_send_req(OP_READ, rel, offset, len, NULL, 0);
    if (rc < 0) return rc;
    uint8_t sbuf[4];
    if ((rc = recv_all(g_sock, sbuf, 4)) < 0) return rc;
    int32_t status = (int32_t)be32(sbuf);
    if (status < 0) return status;
    uint8_t lbuf[4];
    if ((rc = recv_all(g_sock, lbuf, 4)) < 0) return rc;
    uint32_t dlen = be32(lbuf);
    if (dlen > len) return -EIO;
    if (dlen && (rc = recv_all(g_sock, dst, dlen)) < 0) return rc;
    *out_len = dlen;
    return 0;
}

static int rpc_read(const char *rel, uint64_t offset, uint32_t len,
                    uint8_t *dst, uint32_t *out_len) {
    int rc = rpc_read_once(rel, offset, len, dst, out_len);
    if (rc == -EIO) {
        drop_connection();
        usleep(150000);
        rc = rpc_read_once(rel, offset, len, dst, out_len);
        if (rc == -EIO) drop_connection();
    }
    return rc;
}

static int rpc_simple_status(uint8_t op, const char *rel, uint64_t offset,
                             uint32_t length, const void *extra, size_t extra_len,
                             int retry_on_io) {
    for (int attempt = 0; attempt < (retry_on_io ? 2 : 1); ++attempt) {
        int rc = rpc_send_req(op, rel, offset, length, extra, extra_len);
        if (rc == 0) {
            uint8_t sbuf[4];
            rc = recv_all(g_sock, sbuf, 4);
            if (rc == 0) {
                return (int32_t)be32(sbuf);
            }
        }
        drop_connection();
        if (attempt == 0 && retry_on_io) usleep(150000);
    }
    return -EIO;
}

static int rpc_write(const char *rel, uint64_t offset, const uint8_t *data,
                     uint32_t len, uint32_t *out_written) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        int rc = rpc_send_req(OP_WRITE, rel, offset, len, data, len);
        if (rc == 0) {
            uint8_t sbuf[4];
            rc = recv_all(g_sock, sbuf, 4);
            if (rc == 0) {
                int32_t status = (int32_t)be32(sbuf);
                if (status < 0) return status;
                uint8_t wbuf[4];
                rc = recv_all(g_sock, wbuf, 4);
                if (rc == 0) {
                    *out_written = be32(wbuf);
                    return 0;
                }
            }
        }
        drop_connection();
        if (attempt == 0) usleep(150000);
    }
    return -EIO;
}

static int rpc_statfs(uint64_t *bsize, uint64_t *blocks,
                      uint64_t *bfree, uint64_t *bavail) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        int rc = rpc_send_req(OP_STATFS, "", 0, 0, NULL, 0);
        if (rc == 0) {
            uint8_t sbuf[4];
            rc = recv_all(g_sock, sbuf, 4);
            if (rc == 0) {
                int32_t status = (int32_t)be32(sbuf);
                if (status < 0) return status;
                uint8_t body[32];
                rc = recv_all(g_sock, body, sizeof(body));
                if (rc == 0) {
                    *bsize = be64(body);
                    *blocks = be64(body + 8);
                    *bfree = be64(body + 16);
                    *bavail = be64(body + 24);
                    return 0;
                }
            }
        }
        drop_connection();
        if (attempt == 0) usleep(150000);
    }
    return -EIO;
}

static void fill_attr(struct fuse_attr *a, uint64_t ino, uint8_t is_dir,
                      uint64_t size, uint64_t mtime) {
    memset(a, 0, sizeof(*a));
    a->ino = ino;
    a->size = is_dir ? 4096 : size;
    a->blocks = (a->size + 511) / 512;
    a->atime = mtime;
    a->mtime = mtime;
    a->ctime = mtime;
    if (g_readonly) {
        a->mode = is_dir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
    } else {
        a->mode = is_dir ? (S_IFDIR | 0775) : (S_IFREG | 0664);
    }
    a->nlink = is_dir ? 2 : 1;
    a->uid = MEDIA_RW_UID;
    a->gid = MEDIA_RW_GID;
    a->blksize = 4096;
}

static void fuse_reply(uint64_t unique, int32_t err, const void *payload,
                       size_t len) {
    struct fuse_out_header oh;
    oh.len = (uint32_t)(sizeof(oh) + len);
    oh.error = err;
    oh.unique = unique;
    struct iovec iov[2];
    iov[0].iov_base = &oh;
    iov[0].iov_len = sizeof(oh);
    iov[1].iov_base = (void *)payload;
    iov[1].iov_len = len;
    ssize_t written = writev(g_fuse_fd, iov, len ? 2 : 1);
    (void)written;
}

static void handle_rename(const struct fuse_in_header *ih, uint64_t newdir,
                          const char *names, size_t names_len) {
    if (g_readonly) {
        fuse_reply(ih->unique, -EROFS, NULL, 0);
        return;
    }
    const char *old_parent = lookup_inode_path(ih->nodeid);
    const char *new_parent = lookup_inode_path(newdir);
    if (!old_parent || !new_parent || names_len < 3) {
        fuse_reply(ih->unique, -ENOENT, NULL, 0);
        return;
    }
    size_t old_nlen = strnlen(names, names_len);
    if (old_nlen == 0 || old_nlen + 1 >= names_len) {
        fuse_reply(ih->unique, -EINVAL, NULL, 0);
        return;
    }
    const char *new_name = names + old_nlen + 1;
    size_t new_nlen = strnlen(new_name, names_len - old_nlen - 1);
    if (new_nlen == 0) {
        fuse_reply(ih->unique, -EINVAL, NULL, 0);
        return;
    }
    char old_rel[MAX_PATH_LEN];
    char new_rel[MAX_PATH_LEN];
    int rc = join_child_path(old_parent, names, old_rel, sizeof(old_rel));
    if (rc == 0) {
        rc = join_child_path(new_parent, new_name, new_rel, sizeof(new_rel));
    }
    if (rc < 0) {
        fuse_reply(ih->unique, rc, NULL, 0);
        return;
    }
    uint32_t new_len = (uint32_t)strlen(new_rel);
    rc = rpc_simple_status(OP_RENAME, old_rel, 0, new_len, new_rel, new_len, 0);
    if (rc == 0) {
        invalidate_all_slabs();
        rename_inode_prefix(old_rel, new_rel);
        invalidate_dir_handles(ih->nodeid);
        if (newdir != ih->nodeid) invalidate_dir_handles(newdir);
    }
    fuse_reply(ih->unique, rc, NULL, 0);
}

static void handle_readdir_common(const struct fuse_in_header *ih,
                                  const struct fuse_read_in *in,
                                  int is_plus) {
    const char *rel = lookup_inode_path(ih->nodeid);
    if (!rel) {
        fuse_reply(ih->unique, -ENOENT, NULL, 0);
        return;
    }

    struct dir_handle *dh = find_dir_handle(in->fh);
    struct dir_item *items = NULL;
    size_t count = 0;
    int owns_items = 0;

    if (dh && dh->nodeid == ih->nodeid) {
        if (!dh->loaded || in->offset == 0) {
            struct dir_item *fresh = NULL;
            size_t fresh_count = 0;
            int rc = rpc_list(rel, &fresh, &fresh_count);
            if (rc < 0) {
                fuse_reply(ih->unique, rc, NULL, 0);
                return;
            }
            if (dh->items) free_dir_items(dh->items, dh->count);
            dh->items = fresh;
            dh->count = fresh_count;
            dh->loaded = 1;
        }
        items = dh->items;
        count = dh->count;
    } else {
        int rc = rpc_list(rel, &items, &count);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            return;
        }
        owns_items = 1;
    }

    size_t max_out = in->size;
    if (max_out > MAX_BUF) max_out = MAX_BUF;
    uint8_t *out = malloc(max_out ? max_out : 1);
    if (!out) {
        if (owns_items) free_dir_items(items, count);
        fuse_reply(ih->unique, -ENOMEM, NULL, 0);
        return;
    }

    size_t pos = 0;
    size_t total = count + 2;
    for (size_t idx = (size_t)in->offset; idx < total; ++idx) {
        const char *name;
        uint64_t ino;
        uint32_t dtype;
        uint8_t is_dir = 1;
        uint64_t fsize = 0;
        uint64_t mtime = 0;
        int is_dot = 0;

        if (idx == 0) {
            name = ".";
            ino = ih->nodeid;
            dtype = 4;
            is_dot = 1;
        } else if (idx == 1) {
            name = "..";
            ino = FUSE_ROOT_ID;
            dtype = 4;
            is_dot = 1;
        } else {
            struct dir_item *it = &items[idx - 2];
            name = it->name;
            ino = it->ino;
            is_dir = it->is_dir;
            fsize = it->size;
            mtime = it->mtime;
            dtype = is_dir ? 4 : 8;
            char child[MAX_PATH_LEN];
            if (join_child_path(rel, name, child, sizeof(child)) == 0) {
                register_inode(ino, child);
                update_inode_meta(ino, is_dir, fsize, mtime);
            }
        }

        uint32_t namelen = (uint32_t)strlen(name);
        if (is_plus) {
            size_t recsize = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + namelen);
            if (pos + recsize > max_out) break;
            struct fuse_direntplus *dp = (struct fuse_direntplus *)(out + pos);
            memset(dp, 0, recsize);
            if (!is_dot) {
                /* Kernel requires entry_out.nodeid == 0 for "." and ".." */
                dp->entry_out.nodeid = ino;
                dp->entry_out.generation = 1;
                dp->entry_out.entry_valid = ENTRY_VALID_SECS;
                dp->entry_out.attr_valid = ATTR_VALID_SECS;
                fill_attr(&dp->entry_out.attr, ino, is_dir, fsize, mtime);
            }
            dp->dirent.ino = ino;
            dp->dirent.off = idx + 1;
            dp->dirent.namelen = namelen;
            dp->dirent.type = dtype;
            memcpy(dp->dirent.name, name, namelen);
            pos += recsize;
        } else {
            size_t recsize = FUSE_DIRENT_ALIGN(sizeof(struct fuse_dirent) + namelen);
            if (pos + recsize > max_out) break;
            struct fuse_dirent *de = (struct fuse_dirent *)(out + pos);
            memset(de, 0, recsize);
            de->ino = ino;
            de->off = idx + 1;
            de->namelen = namelen;
            de->type = dtype;
            memcpy(de->name, name, namelen);
            pos += recsize;
        }
    }

    if (owns_items) free_dir_items(items, count);
    fuse_reply(ih->unique, 0, out, pos);
    free(out);
}

static void handle_fuse_request(const uint8_t *buf, ssize_t nread) {
    if (nread < (ssize_t)sizeof(struct fuse_in_header)) return;
    const struct fuse_in_header *ih = (const struct fuse_in_header *)buf;
    const uint8_t *arg = buf + sizeof(*ih);
    size_t arglen = (size_t)nread - sizeof(*ih);

    switch (ih->opcode) {
    case FUSE_INIT: {
        const struct fuse_init_in *in = (const struct fuse_init_in *)arg;
        struct fuse_init_out out;
        memset(&out, 0, sizeof(out));
        out.major = FUSE_KERNEL_VERSION;
        out.minor = (in->minor < 26) ? in->minor : 26;
        out.max_readahead = in->max_readahead;
        out.flags = (in->flags & FUSE_BIG_WRITES) |
                    (in->flags & FUSE_ASYNC_READ) |
                    (in->flags & FUSE_DO_READDIRPLUS) |
                    (in->flags & FUSE_READDIRPLUS_AUTO);
        out.max_background = 16;
        out.congestion_threshold = 12;
        out.max_write = 131072;
        out.time_gran = 1;
        fuse_reply(ih->unique, 0, &out, sizeof(out));
        fprintf(stderr, "[fuse] INIT negotiated %u.%u (%s, flags=0x%x)\n",
                out.major, out.minor, g_readonly ? "ro" : "rw", out.flags);
        break;
    }
    case FUSE_DESTROY:
        fuse_reply(ih->unique, 0, NULL, 0);
        g_stop = 1;
        break;
    case FUSE_FORGET:
    case FUSE_BATCH_FORGET:
        break;
    case FUSE_GETATTR: {
        const char *rel = lookup_inode_path(ih->nodeid);
        if (!rel) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        uint8_t is_dir = 0;
        uint64_t size = 0, mtime = 0, ino = 0;
        int rc = rpc_stat(rel, &is_dir, &size, &mtime, &ino);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        update_inode_meta(ih->nodeid, is_dir, size, mtime);
        struct fuse_attr_out ao;
        memset(&ao, 0, sizeof(ao));
        ao.attr_valid = ATTR_VALID_SECS;
        fill_attr(&ao.attr, ih->nodeid, is_dir, size, mtime);
        fuse_reply(ih->unique, 0, &ao, sizeof(ao));
        break;
    }
    case FUSE_SETATTR: {
        if (g_readonly) {
            fuse_reply(ih->unique, -EROFS, NULL, 0);
            break;
        }
        const char *rel = lookup_inode_path(ih->nodeid);
        if (!rel) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        const struct fuse_setattr_in *in = (const struct fuse_setattr_in *)arg;
        int rc = 0;
        if (in->valid & FATTR_SIZE) {
            invalidate_slab_inode(ih->nodeid);
            rc = rpc_simple_status(OP_TRUNCATE, rel, in->size, 0, NULL, 0, 1);
        }
        if (rc == 0 && (in->valid & (FATTR_MTIME | FATTR_MTIME_NOW))) {
            uint64_t mtime = (in->valid & FATTR_MTIME_NOW)
                                 ? (uint64_t)time(NULL)
                                 : in->mtime;
            (void)rpc_simple_status(OP_SET_MTIME, rel, mtime, 0, NULL, 0, 1);
        }
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        uint8_t is_dir = 0;
        uint64_t size = 0, mtime = 0, ino = 0;
        rc = rpc_stat(rel, &is_dir, &size, &mtime, &ino);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        struct fuse_attr_out ao;
        memset(&ao, 0, sizeof(ao));
        ao.attr_valid = ATTR_VALID_SECS;
        fill_attr(&ao.attr, ih->nodeid, is_dir, size, mtime);
        fuse_reply(ih->unique, 0, &ao, sizeof(ao));
        break;
    }
    case FUSE_LOOKUP: {
        const char *parent = lookup_inode_path(ih->nodeid);
        if (!parent || arglen == 0) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        char name[512];
        size_t nlen = strnlen((const char *)arg, arglen);
        if (nlen == 0 || nlen >= sizeof(name)) {
            fuse_reply(ih->unique, -ENAMETOOLONG, NULL, 0);
            break;
        }
        memcpy(name, arg, nlen);
        name[nlen] = '\0';
        char child[MAX_PATH_LEN];
        int rc = join_child_path(parent, name, child, sizeof(child));
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        uint8_t is_dir = 0;
        uint64_t size = 0, mtime = 0, ino = 0;
        rc = rpc_stat(child, &is_dir, &size, &mtime, &ino);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        register_inode(ino, child);
        update_inode_meta(ino, is_dir, size, mtime);
        struct fuse_entry_out eo;
        memset(&eo, 0, sizeof(eo));
        eo.nodeid = ino;
        eo.generation = 1;
        eo.entry_valid = ENTRY_VALID_SECS;
        eo.attr_valid = ATTR_VALID_SECS;
        fill_attr(&eo.attr, ino, is_dir, size, mtime);
        fuse_reply(ih->unique, 0, &eo, sizeof(eo));
        break;
    }
    case FUSE_OPENDIR: {
        struct fuse_open_out oo;
        memset(&oo, 0, sizeof(oo));
        oo.fh = alloc_dir_handle(ih->nodeid);
        fuse_reply(ih->unique, 0, &oo, sizeof(oo));
        break;
    }
    case FUSE_RELEASEDIR: {
        if (arglen >= sizeof(struct fuse_release_in)) {
            const struct fuse_release_in *in = (const struct fuse_release_in *)arg;
            release_dir_handle(in->fh);
        }
        fuse_reply(ih->unique, 0, NULL, 0);
        break;
    }
    case FUSE_RELEASE:
    case FUSE_FLUSH:
    case FUSE_FSYNC:
    case FUSE_FSYNCDIR:
        fuse_reply(ih->unique, 0, NULL, 0);
        break;
    case FUSE_READDIR: {
        const struct fuse_read_in *in = (const struct fuse_read_in *)arg;
        handle_readdir_common(ih, in, 0);
        break;
    }
    case FUSE_READDIRPLUS: {
        const struct fuse_read_in *in = (const struct fuse_read_in *)arg;
        handle_readdir_common(ih, in, 1);
        break;
    }
    case FUSE_OPEN: {
        const struct fuse_open_in *in = (const struct fuse_open_in *)arg;
        const int acc = in->flags & O_ACCMODE;
        if (g_readonly && acc != O_RDONLY) {
            fuse_reply(ih->unique, -EROFS, NULL, 0);
            break;
        }
        const char *rel = lookup_inode_path(ih->nodeid);
        if (!rel) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        if (!g_readonly && (in->flags & O_TRUNC)) {
            invalidate_slab_inode(ih->nodeid);
            int rc = rpc_simple_status(OP_TRUNCATE, rel, 0, 0, NULL, 0, 1);
            if (rc < 0) {
                fuse_reply(ih->unique, rc, NULL, 0);
                break;
            }
        }
        struct fuse_open_out oo;
        memset(&oo, 0, sizeof(oo));
        oo.fh = ih->nodeid;
        oo.open_flags = 0;
        if (acc == O_RDONLY) {
            size_t idx = find_inode_index(ih->nodeid);
            if (idx != SIZE_MAX) {
                if (g_inodes[idx].meta_changed) {
                    g_inodes[idx].meta_changed = 0;
                } else {
                    oo.open_flags = FOPEN_KEEP_CACHE;
                }
            } else {
                oo.open_flags = FOPEN_KEEP_CACHE;
            }
        } else {
            invalidate_slab_inode(ih->nodeid);
        }
        fuse_reply(ih->unique, 0, &oo, sizeof(oo));
        break;
    }
    case FUSE_CREATE: {
        if (g_readonly) {
            fuse_reply(ih->unique, -EROFS, NULL, 0);
            break;
        }
        if (arglen <= sizeof(struct fuse_create_in)) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        const struct fuse_create_in *in = (const struct fuse_create_in *)arg;
        const char *raw_name = (const char *)(arg + sizeof(*in));
        size_t max_nlen = arglen - sizeof(*in);
        size_t nlen = strnlen(raw_name, max_nlen);
        char name[512];
        if (nlen == 0 || nlen >= sizeof(name)) {
            fuse_reply(ih->unique, -ENAMETOOLONG, NULL, 0);
            break;
        }
        memcpy(name, raw_name, nlen);
        name[nlen] = '\0';
        const char *parent = lookup_inode_path(ih->nodeid);
        char child[MAX_PATH_LEN];
        int rc = parent ? join_child_path(parent, name, child, sizeof(child))
                        : -ENOENT;
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        uint32_t cflags = 0;
        if (in->flags & O_EXCL) cflags |= CREATE_FLAG_EXCL;
        if (in->flags & O_TRUNC) cflags |= CREATE_FLAG_TRUNC;
        rc = rpc_simple_status(OP_CREATE, child, 0, cflags, NULL, 0, 0);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        uint8_t is_dir = 0;
        uint64_t size = 0, mtime = 0, ino = 0;
        rc = rpc_stat(child, &is_dir, &size, &mtime, &ino);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        register_inode(ino, child);
        invalidate_slab_inode(ino);
        invalidate_dir_handles(ih->nodeid);
        struct {
            struct fuse_entry_out entry;
            struct fuse_open_out open;
        } resp;
        memset(&resp, 0, sizeof(resp));
        resp.entry.nodeid = ino;
        resp.entry.generation = 1;
        resp.entry.entry_valid = ENTRY_VALID_SECS;
        resp.entry.attr_valid = ATTR_VALID_SECS;
        fill_attr(&resp.entry.attr, ino, is_dir, size, mtime);
        resp.open.fh = ino;
        fuse_reply(ih->unique, 0, &resp, sizeof(resp));
        break;
    }
    case FUSE_READ: {
        const struct fuse_read_in *in = (const struct fuse_read_in *)arg;
        const char *rel = lookup_inode_path(ih->nodeid);
        if (!rel) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        uint32_t rlen = in->size;
        if (rlen > MAX_BUF) rlen = MAX_BUF;
        uint8_t *data = malloc(rlen ? rlen : 1);
        if (!data) {
            fuse_reply(ih->unique, -ENOMEM, NULL, 0);
            break;
        }
        if (rlen > 0 && rlen <= SLAB_SIZE) {
            uint32_t copied = 0;
            int err = 0;
            while (copied < rlen) {
                uint64_t cur_off = in->offset + copied;
                uint64_t slab_off = cur_off & ~((uint64_t)SLAB_SIZE - 1ULL);
                uint32_t in_slab_off = (uint32_t)(cur_off - slab_off);
                uint32_t want = rlen - copied;
                if (want > SLAB_SIZE - in_slab_off) want = SLAB_SIZE - in_slab_off;

                int slot = -1;
                int victim = 0;
                uint64_t best_lru = UINT64_MAX;
                for (int i = 0; i < SLAB_SLOTS; ++i) {
                    if (g_slabs[i].valid && g_slabs[i].ino == ih->nodeid &&
                        g_slabs[i].offset == slab_off) {
                        slot = i;
                        break;
                    }
                    if (!g_slabs[i].valid) {
                        victim = i;
                        best_lru = 0;
                    } else if (g_slabs[i].lru < best_lru) {
                        best_lru = g_slabs[i].lru;
                        victim = i;
                    }
                }
                if (slot < 0) {
                    uint32_t slab_got = 0;
                    int rrc = rpc_read(rel, slab_off, SLAB_SIZE, g_slabs[victim].data, &slab_got);
                    if (rrc < 0) {
                        err = rrc;
                        break;
                    }
                    g_slabs[victim].ino = ih->nodeid;
                    g_slabs[victim].offset = slab_off;
                    g_slabs[victim].len = slab_got;
                    g_slabs[victim].valid = 1;
                    slot = victim;
                }
                g_slabs[slot].lru = g_slab_lru_tick++;
                if (in_slab_off >= g_slabs[slot].len) {
                    break;
                }
                uint32_t avail = g_slabs[slot].len - in_slab_off;
                uint32_t take = (want < avail) ? want : avail;
                memcpy(data + copied, g_slabs[slot].data + in_slab_off, take);
                copied += take;
                if (take < want || g_slabs[slot].len < SLAB_SIZE) {
                    break;
                }
            }
            if (err < 0) fuse_reply(ih->unique, err, NULL, 0);
            else fuse_reply(ih->unique, 0, data, copied);
            free(data);
            break;
        }
        uint32_t got = 0;
        int rc = rpc_read(rel, in->offset, rlen, data, &got);
        if (rc < 0) fuse_reply(ih->unique, rc, NULL, 0);
        else fuse_reply(ih->unique, 0, data, got);
        free(data);
        break;
    }
    case FUSE_WRITE: {
        if (g_readonly) {
            fuse_reply(ih->unique, -EROFS, NULL, 0);
            break;
        }
        if (arglen < sizeof(struct fuse_write_in)) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        const struct fuse_write_in *in = (const struct fuse_write_in *)arg;
        const uint8_t *data = arg + sizeof(*in);
        size_t avail = arglen - sizeof(*in);
        if (in->size > avail || in->size > MAX_BUF) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        const char *rel = lookup_inode_path(ih->nodeid);
        if (!rel) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        uint32_t written = 0;
        invalidate_slab_inode(ih->nodeid);
        int rc = rpc_write(rel, in->offset, data, in->size, &written);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        struct fuse_write_out wo;
        memset(&wo, 0, sizeof(wo));
        wo.size = written;
        fuse_reply(ih->unique, 0, &wo, sizeof(wo));
        break;
    }
    case FUSE_MKDIR: {
        if (g_readonly) {
            fuse_reply(ih->unique, -EROFS, NULL, 0);
            break;
        }
        if (arglen <= sizeof(struct fuse_mkdir_in)) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        const char *raw_name = (const char *)(arg + sizeof(struct fuse_mkdir_in));
        size_t max_nlen = arglen - sizeof(struct fuse_mkdir_in);
        size_t nlen = strnlen(raw_name, max_nlen);
        char name[512];
        if (nlen == 0 || nlen >= sizeof(name)) {
            fuse_reply(ih->unique, -ENAMETOOLONG, NULL, 0);
            break;
        }
        memcpy(name, raw_name, nlen);
        name[nlen] = '\0';
        const char *parent = lookup_inode_path(ih->nodeid);
        char child[MAX_PATH_LEN];
        int rc = parent ? join_child_path(parent, name, child, sizeof(child))
                        : -ENOENT;
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        rc = rpc_simple_status(OP_MKDIR, child, 0, 0, NULL, 0, 0);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        uint8_t is_dir = 1;
        uint64_t size = 0, mtime = 0, ino = 0;
        rc = rpc_stat(child, &is_dir, &size, &mtime, &ino);
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        register_inode(ino, child);
        invalidate_slab_inode(ino);
        invalidate_dir_handles(ih->nodeid);
        struct fuse_entry_out eo;
        memset(&eo, 0, sizeof(eo));
        eo.nodeid = ino;
        eo.generation = 1;
        eo.entry_valid = ENTRY_VALID_SECS;
        eo.attr_valid = ATTR_VALID_SECS;
        fill_attr(&eo.attr, ino, is_dir, size, mtime);
        fuse_reply(ih->unique, 0, &eo, sizeof(eo));
        break;
    }
    case FUSE_UNLINK:
    case FUSE_RMDIR: {
        if (g_readonly) {
            fuse_reply(ih->unique, -EROFS, NULL, 0);
            break;
        }
        const char *parent = lookup_inode_path(ih->nodeid);
        if (!parent || arglen == 0) {
            fuse_reply(ih->unique, -ENOENT, NULL, 0);
            break;
        }
        char name[512];
        size_t nlen = strnlen((const char *)arg, arglen);
        if (nlen == 0 || nlen >= sizeof(name)) {
            fuse_reply(ih->unique, -ENAMETOOLONG, NULL, 0);
            break;
        }
        memcpy(name, arg, nlen);
        name[nlen] = '\0';
        char child[MAX_PATH_LEN];
        int rc = join_child_path(parent, name, child, sizeof(child));
        if (rc < 0) {
            fuse_reply(ih->unique, rc, NULL, 0);
            break;
        }
        uint8_t op = (ih->opcode == FUSE_UNLINK) ? OP_UNLINK : OP_RMDIR;
        rc = rpc_simple_status(op, child, 0, 0, NULL, 0, 0);
        if (rc == 0) {
            remove_inode_by_path(child);
            invalidate_dir_handles(ih->nodeid);
        }
        fuse_reply(ih->unique, rc, NULL, 0);
        break;
    }
    case FUSE_RENAME: {
        if (arglen < sizeof(struct fuse_rename_in)) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        const struct fuse_rename_in *in = (const struct fuse_rename_in *)arg;
        handle_rename(ih, in->newdir, (const char *)(arg + sizeof(*in)),
                      arglen - sizeof(*in));
        break;
    }
    case FUSE_RENAME2: {
        if (arglen < sizeof(struct fuse_rename2_in)) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        const struct fuse_rename2_in *in = (const struct fuse_rename2_in *)arg;
        if (in->flags != 0) {
            fuse_reply(ih->unique, -EINVAL, NULL, 0);
            break;
        }
        handle_rename(ih, in->newdir, (const char *)(arg + sizeof(*in)),
                      arglen - sizeof(*in));
        break;
    }
    case FUSE_ACCESS: {
        const struct fuse_access_in *in = (const struct fuse_access_in *)arg;
        if (g_readonly && (in->mask & W_OK)) fuse_reply(ih->unique, -EROFS, NULL, 0);
        else fuse_reply(ih->unique, 0, NULL, 0);
        break;
    }
    case FUSE_STATFS: {
        uint64_t bsize = 4096, blocks = 1024 * 1024, bfree = 512 * 1024, bavail = 512 * 1024;
        (void)rpc_statfs(&bsize, &blocks, &bfree, &bavail);
        struct fuse_statfs_out so;
        memset(&so, 0, sizeof(so));
        so.st.bsize = bsize ? (uint32_t)bsize : 4096;
        so.st.frsize = so.st.bsize;
        so.st.blocks = blocks;
        so.st.bfree = bfree;
        so.st.bavail = bavail;
        so.st.files = 1000000;
        so.st.ffree = 900000;
        so.st.namelen = 255;
        fuse_reply(ih->unique, 0, &so, sizeof(so));
        break;
    }
    default:
        fuse_reply(ih->unique, -ENOSYS, NULL, 0);
        break;
    }
}

int main(int argc, char **argv) {
    if (argc < 4 || argc > 5) {
        fprintf(stderr, "usage: %s <host_ip> <port> <mountpoint> [--readonly]\n", argv[0]);
        return 2;
    }
    g_host_ip = argv[1];
    g_port = atoi(argv[2]);
    g_mountpoint = argv[3];
    if (argc == 5 && strcmp(argv[4], "--readonly") == 0) {
        g_readonly = 1;
    }

    if (!fgets(g_token, sizeof(g_token), stdin)) {
        fprintf(stderr, "[fuse] missing auth token on stdin\n");
        return 2;
    }
    size_t tlen = strlen(g_token);
    while (tlen > 0 && (g_token[tlen - 1] == '\n' || g_token[tlen - 1] == '\r')) {
        g_token[--tlen] = '\0';
    }
    if (tlen < 16) {
        fprintf(stderr, "[fuse] auth token too short\n");
        return 2;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    int rc = connect_and_auth();
    if (rc < 0) {
        fprintf(stderr, "[fuse] connect/auth to %s:%d failed: %s\n",
                g_host_ip, g_port, strerror(-rc));
        return 1;
    }
    fprintf(stderr, "[fuse] connected & authenticated to %s:%d\n", g_host_ip, g_port);

    g_fuse_fd = open("/dev/fuse", O_RDWR);
    if (g_fuse_fd < 0) {
        fprintf(stderr, "[fuse] open /dev/fuse failed: %s\n", strerror(errno));
        drop_connection();
        return 1;
    }

    char opts[256];
    snprintf(opts, sizeof(opts),
             "fd=%d,rootmode=040000,user_id=0,group_id=0,allow_other",
             g_fuse_fd);
    unsigned long mflags = MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOATIME;
    if (g_readonly) mflags |= MS_RDONLY;
    if (mount("hostshared", g_mountpoint, "fuse", mflags, opts) < 0) {
        fprintf(stderr, "[fuse] mount on %s failed: %s\n",
                g_mountpoint, strerror(errno));
        close(g_fuse_fd);
        drop_connection();
        return 1;
    }
    fprintf(stderr, "[fuse] mounted %s on %s\n",
            g_readonly ? "read-only" : "read-write", g_mountpoint);

    uint8_t *buf = malloc(MAX_BUF + 4096);
    if (!buf) {
        umount2(g_mountpoint, MNT_DETACH);
        close(g_fuse_fd);
        drop_connection();
        return 1;
    }

    while (!g_stop) {
        ssize_t n = read(g_fuse_fd, buf, MAX_BUF + 4096);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == ENODEV) break;
            fprintf(stderr, "[fuse] read /dev/fuse error: %s\n", strerror(errno));
            break;
        }
        handle_fuse_request(buf, n);
    }

    free(buf);
    free_all_dir_handles();
    free(g_inode_ht);
    for (size_t i = 0; i < g_inode_count; ++i) free(g_inodes[i].rel_path);
    free(g_inodes);
    umount2(g_mountpoint, MNT_DETACH);
    close(g_fuse_fd);
    drop_connection();
    fprintf(stderr, "[fuse] unmounted and exited cleanly\n");
    return 0;
}
