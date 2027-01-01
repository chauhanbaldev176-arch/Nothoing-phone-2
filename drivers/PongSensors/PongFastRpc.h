/* SPDX-License-Identifier: APSL-2.0 */
/* The sensor hub reads its registry and configuration from the phone's file system through FastRPC. This serves them, read only, from
 * a ustar archive in RAM. Protocol and call shapes adapted from edge30-port's kernel/drivers/board/fastrpc.c. No XNU dependency.
 * Everything the DSP hands us is untrusted: no length or handle is used unchecked. */
#ifndef PONG_FASTRPC_H
#define PONG_FASTRPC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PONG_FRPC_CALL_BYTES (512u * 1024)  /* the pool's first part: one call's arguments; the rest is given to the DSP on request */
#define PONG_FRPC_PROCESS 0x5a5a
#define PONG_FRPC_SENSORS_PD 2u
enum { PongFrpcArgs = 8, PongFrpcFiles = 16, PongFrpcNextIn = 4096, PongFrpcMaxRead = 64 * 1024, PongFrpcNextOut = 68 * 1024 };
enum { PongAeeFailed = 1, PongAeeNoMemory = 2, PongAeeBadParm = 14, PongAeeUnsupported = 20 };

struct PongFrpc {
    uint8_t *pool; uint32_t pool_bytes, pool_used;  /* memory the DSP sees too, coherent; pool_used starts at PONG_FRPC_CALL_BYTES */
    uint64_t dsp_base;                              /* the pool's address for the DSP, stream bits included */
    const uint8_t *tar; size_t tar_bytes;
    /* Sends the 40-byte message and waits for the DSP's answer to message[8..15]; 0 and *value, or nonzero to stop serving. */
    int (*exchange)(void *context, const uint8_t message[40], int32_t *value);
    void (*log)(void *context, const char *what, const char *name);
    void *context;
    uint8_t sequence;
    uint32_t calls, opens, reads, missing, refused;
    struct { uint8_t used, dir; const uint8_t *data; uint64_t size, at; char path[160]; } file[PongFrpcFiles];
    uint8_t packed_out[PongFrpcNextOut], packed_in[PongFrpcNextIn];
};
struct PongFrpcArg { void *data; uint32_t length; };
struct PongFrpcIn { uint32_t n; struct { const uint8_t *data; uint32_t length; } b[PongFrpcArgs]; };
#define PONG_FRPC_SCALARS(method, in, out) ((uint32_t)(method) << 24 | (uint32_t)(in) << 16 | (uint32_t)(out) << 8)

/* ---- the archive ---- */
/* The regular file at *at: its path into name (tar's prefix joined), its bytes; *at moves to the next header. False at the end. */
static inline bool pong_tar_next(const uint8_t *tar, size_t bytes, size_t *at, char name[257], const uint8_t **data, uint64_t *size) {
    while (*at <= bytes && bytes - *at >= 512) {
        const uint8_t *h = tar + *at;
        uint64_t n = 0;
        if (!h[0] || memcmp(h + 257, "ustar", 5)) return false;
        for (unsigned i = 124; i < 135; ++i) { if (h[i] < '0' || h[i] > '7') return false; n = n << 3 | (uint64_t)(h[i] - '0'); }
        if (n > bytes - *at - 512) return false;
        *at += 512 + (size_t)((n + 511) & ~UINT64_C(511));
        if (h[156] != '0' && h[156] != 0) continue;
        const size_t prefix = strnlen((const char *)h + 345, 155), base = strnlen((const char *)h, 100);
        memcpy(name, h + 345, prefix);
        if (prefix) name[prefix] = '/';
        memcpy(name + prefix + (prefix ? 1 : 0), h, base);
        name[prefix + (prefix ? 1 : 0) + base] = 0;
        *data = h + 512; *size = n;
        return true;
    }
    return false;
}
/* The DSP's path as the archive's. A bare name is one on the DSP's library path. Archive paths have no leading slash. */
static inline bool pong_frpc_path(const char *theirs, char ours[200]) {
    const char *prefix = theirs[0] == '/' ? "" : "usr/lib/qcom/adsp/";
    while (*theirs == '/') ++theirs;
    if (!strncmp(theirs, "persist/", 8)) prefix = "mnt/vendor/";
    else if (!strncmp(theirs, "system/vendor/", 14)) theirs += 7;
    const size_t p = strlen(prefix), n = strlen(theirs);
    if (p + n >= 158) return false;
    memcpy(ours, prefix, p); memcpy(ours + p, theirs, n + 1);
    for (const char *c = ours; *c; ++c) if (c[0] == '.' && c[1] == '.') return false;
    return true;
}
static inline const uint8_t *pong_frpc_find(const struct PongFrpc *f, const char *path, uint64_t *size) {
    char name[257]; const uint8_t *data; size_t at = 0;
    while (pong_tar_next(f->tar, f->tar_bytes, &at, name, &data, size)) if (!strcmp(name, path)) return data;
    return NULL;
}
static inline bool pong_frpc_is_dir(const struct PongFrpc *f, const char *dir) {  /* dir ends in a slash, or is empty */
    char name[257]; const uint8_t *data; uint64_t size; size_t at = 0;
    while (pong_tar_next(f->tar, f->tar_bytes, &at, name, &data, &size)) if (!strncmp(name, dir, strlen(dir))) return true;
    return false;
}

/* ---- our calls into the DSP ---- */
static inline uint64_t pong_frpc_dsp(const struct PongFrpc *f, uint32_t offset) { return f->dsp_base + offset; }
/* kernel: a call of the process itself, which the DSP takes as from process 0. The argument area is laid out as Linux's fastrpc has it:
 * remote_arg {pv, len}, then invoke_buf {pages, index}, then smq_phy_page {addr, size}, then 16 fds, 64 crc words and a poll word. */
static inline int pong_frpc_call_tid(struct PongFrpc *f, uint32_t handle, uint32_t scalars, const struct PongFrpcArg *args, bool kernel, int32_t thread_id, int32_t *value) {
    const uint32_t in = scalars >> 16 & 0xff, n = in + (scalars >> 8 & 0xff);
    uint32_t at = (40 * n + 8 * 16 + 4 * 64 + 4 + 127) & ~127u, where[PongFrpcArgs] = {0};
    if (n > PongFrpcArgs) return -1;
    memset(f->pool, 0, at);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t list[2] = {args[i].length ? 1u : 0u, i};
        memcpy(f->pool + 16 * n + 8 * i, list, 8);
        if (!args[i].length) continue;
        at = (at + 127) & ~127u;
        if (args[i].length > PONG_FRPC_CALL_BYTES - at) return -1;
        const uint64_t address = pong_frpc_dsp(f, at), page = address & ~UINT64_C(4095);
        const uint64_t remote[2] = {address, args[i].length}, pages[2] = {page, ((address + args[i].length - 1) & ~UINT64_C(4095)) - page + 4096};
        memcpy(f->pool + 16 * i, remote, 16); memcpy(f->pool + 24 * n + 16 * i, pages, 16);
        if (i < in) memcpy(f->pool + at, args[i].data, args[i].length); else memset(f->pool + at, 0, args[i].length);
        where[i] = at; at += args[i].length;
    }
    if (!++f->sequence) f->sequence = 1;
    struct { int32_t process, thread; uint64_t context; uint32_t handle, scalars; uint64_t address, size; } m = {
        kernel ? 0 : PONG_FRPC_PROCESS, thread_id, (uint64_t)f->sequence << 4 | PONG_FRPC_SENSORS_PD, handle, scalars, pong_frpc_dsp(f, 0), (at + 4095) & ~4095u};
    _Static_assert(sizeof m == 40, "FastRPC message");
    uint8_t raw[40]; memcpy(raw, &m, 40);
    if (f->exchange(f->context, raw, value)) return -1;
    for (uint32_t i = in; i < n; ++i) if (args[i].length) memcpy(args[i].data, f->pool + where[i], args[i].length);
    return 0;
}
static inline int pong_frpc_call(struct PongFrpc *f, uint32_t handle, uint32_t scalars, const struct PongFrpcArg *args, bool kernel, int32_t *value) {
    return pong_frpc_call_tid(f, handle, scalars, args, kernel, PONG_FRPC_PROCESS + 1, value);
}

/* ---- the DSP's calls into us ---- */
static inline uint32_t pong_frpc_word(const struct PongFrpcIn *in, uint32_t at) {
    uint32_t w = 0;
    if (in->n && in->b[0].length >= 4 && at <= in->b[0].length - 4) memcpy(&w, in->b[0].data + at, 4);
    return w;
}
static inline bool pong_frpc_string(const struct PongFrpcIn *in, uint32_t i, char *to, uint32_t room) {
    if (i >= in->n || !in->b[i].length || in->b[i].length > room || in->b[i].data[in->b[i].length - 1]) return false;
    memcpy(to, in->b[i].data, in->b[i].length);
    return true;
}
static inline int pong_frpc_slot(struct PongFrpc *f) {
    for (int i = 0; i < PongFrpcFiles; ++i) if (!f->file[i].used) { memset(&f->file[i], 0, sizeof f->file[i]); return i; }
    return -1;
}
static inline uint32_t pong_frpc_missing(struct PongFrpc *f, const char *name) { if (f->missing++ < 24) f->log(f->context, "not in the archive", name); return PongAeeFailed; }
static inline void pong_put_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
/* The next name in directory slot d: each file, and each subdirectory once (at its first file). */
static inline bool pong_frpc_readdir(struct PongFrpc *f, uint32_t d, char out[256]) {
    char name[257], before[257]; const uint8_t *data; uint64_t size;
    size_t at = (size_t)f->file[d].at;
    const size_t n = strlen(f->file[d].path);
    while (pong_tar_next(f->tar, f->tar_bytes, &at, name, &data, &size)) {
        f->file[d].at = at;
        if (strncmp(name, f->file[d].path, n) || !name[n]) continue;
        const char *slash = strchr(name + n, '/');
        const size_t k = slash ? (size_t)(slash - (name + n)) : strlen(name + n);
        if (!k) continue;
        if (slash) {  /* said already at an earlier file? */
            bool first = true; const size_t whole = n + k + 1; uint64_t s2; size_t here = 0; const uint8_t *d2;
            while (first && pong_tar_next(f->tar, f->tar_bytes, &here, before, &d2, &s2) && d2 != data) first = strncmp(before, name, whole) != 0;
            if (!first) continue;
        }
        memcpy(out, name + n, k); out[k] = 0;
        return true;
    }
    return false;
}
static inline uint32_t pong_frpc_std(struct PongFrpc *f, uint32_t method, const struct PongFrpcIn *in, uint8_t **out) {
    char theirs[200], ours[200], mode[8];
    const uint32_t fd = pong_frpc_word(in, 0);
    const bool open = fd < PongFrpcFiles && f->file[fd].used, file = open && !f->file[fd].dir;
    uint64_t size = 0; int slot;
    switch (method) {
    case 2: return 0;                                                       /* fflush */
    case 3: case 27: if (open) f->file[fd].used = 0; return 0;              /* fclose, closedir */
    case 4: {                                                               /* fread {fd, size} -> {read, eof}, bytes */
        const uint32_t want = pong_frpc_word(in, 4);
        if (!file) return PongAeeBadParm;
        const uint64_t left = f->file[fd].at < f->file[fd].size ? f->file[fd].size - f->file[fd].at : 0;
        const uint32_t n = want < left ? want : (uint32_t)left;
        memcpy(out[1], f->file[fd].data + f->file[fd].at, n);
        f->file[fd].at += n; f->reads++;
        pong_put_u32(out[0], n); pong_put_u32(out[0] + 4, n < want);
        return 0;
    }
    case 9: {                                                               /* fseek {fd, offset, whence} */
        const uint32_t whence = pong_frpc_word(in, 8);
        if (!file || whence > 2) return PongAeeBadParm;
        const int64_t to = (whence == 0 ? 0 : whence == 1 ? (int64_t)f->file[fd].at : (int64_t)f->file[fd].size) + (int32_t)pong_frpc_word(in, 4);
        if (to < 0) return PongAeeBadParm;
        f->file[fd].at = (uint64_t)to;
        return 0;
    }
    case 19: {                                                              /* fopen_with_env {}, variable, delimiter, name, mode -> fd */
        if (!pong_frpc_string(in, 3, theirs, sizeof theirs) || !pong_frpc_string(in, 4, mode, sizeof mode)) return PongAeeBadParm;
        f->opens++;
        if (mode[0] != 'r' || strchr(mode, '+')) { if (f->refused++ < 16) f->log(f->context, "refused to open for writing", theirs); return PongAeeUnsupported; }
        if (!pong_frpc_path(theirs, ours)) return PongAeeFailed;
        const uint8_t *data = pong_frpc_find(f, ours, &size);
        if (!data) return pong_frpc_missing(f, theirs);
        if ((slot = pong_frpc_slot(f)) < 0) return PongAeeFailed;
        f->file[slot].used = 1; f->file[slot].data = data; f->file[slot].size = size;
        pong_put_u32(out[0], (uint32_t)slot);
        return 0;
    }
    case 26:                                                                /* opendir {}, name -> u64 */
    case 31: {                                                              /* stat {}, name -> 96 bytes */
        if (!pong_frpc_string(in, 1, theirs, sizeof theirs)) return PongAeeBadParm;
        if (!pong_frpc_path(theirs, ours)) return PongAeeFailed;
        const bool regular = method == 31 && pong_frpc_find(f, ours, &size);
        size_t n = strlen(ours);
        if (!regular) {
            if (n && ours[n - 1] != '/') { ours[n] = '/'; ours[n + 1] = 0; }
            if (!pong_frpc_is_dir(f, ours)) return pong_frpc_missing(f, theirs);
        }
        if (method == 31) {
            pong_put_u32(out[0] + 24, regular ? 0100444 : 040555); pong_put_u32(out[0] + 28, 1);
            if (regular) memcpy(out[0] + 40, &size, 8);
            return 0;
        }
        if ((slot = pong_frpc_slot(f)) < 0) return PongAeeFailed;
        f->file[slot].used = f->file[slot].dir = 1; memcpy(f->file[slot].path, ours, sizeof f->file[slot].path);
        pong_put_u32(out[0], (uint32_t)slot);
        return 0;
    }
    case 28:                                                                /* readdir dir -> {inode, name[256], eof} */
        if (!open || !f->file[fd].dir) return PongAeeBadParm;
        pong_put_u32(out[0] + 260, !pong_frpc_readdir(f, fd, (char *)out[0] + 4));
        return 0;
    default: return PongAeeUnsupported;
    }
}
/* apps_mem request_map64 {heap, local flags, remote flags, -, vin, length} -> {ours, the DSP's}: heap pages for the hub, from the pool. */
static inline uint32_t pong_frpc_mem(struct PongFrpc *f, const struct PongFrpcIn *in, uint8_t **out) {
    uint64_t length = 0, address = 0;
    if (in->n && in->b[0].length >= 32) memcpy(&length, in->b[0].data + 24, 8);
    if (!(pong_frpc_word(in, 8) & 0x1000)) return PongAeeUnsupported;
    if (!length || length > f->pool_bytes) return PongAeeNoMemory;
    length = (length + 4095) & ~UINT64_C(4095);
    if (length > f->pool_bytes - f->pool_used) { f->log(f->context, "out of memory for the DSP", ""); return PongAeeNoMemory; }
    struct { int32_t process; uint32_t flags; uint64_t vaddr; int32_t num, pad; } request = {PONG_FRPC_PROCESS, 0x1000, 0, 16, 0};
    uint64_t pages[2] = {pong_frpc_dsp(f, f->pool_used), length};
    const struct PongFrpcArg args[3] = {{&request, sizeof request}, {pages, sizeof pages}, {&address, sizeof address}};
    int32_t value = -1;
    if (pong_frpc_call(f, 1, PONG_FRPC_SCALARS(4, 2, 1), args, true, &value) || value) return PongAeeFailed;
    f->pool_used += (uint32_t)length;
    address &= 0xffffffffu;
    memcpy(out[0] + 8, &address, 8);
    return 0;
}
/* One call of the DSP's: its packed inputs in packed_in, our packed outputs into packed_out (*packed bytes). */
static inline uint32_t pong_frpc_dispatch(struct PongFrpc *f, uint32_t handle, uint32_t scalars, uint32_t in_bytes, uint32_t *packed) {
    struct PongFrpcIn in = {};
    const uint32_t n_in = scalars >> 16 & 0xff, n_out = scalars >> 8 & 0xff;
    uint32_t method = scalars >> 24 & 0x1f, at = 0, size[PongFrpcArgs] = {0};
    uint8_t *out[PongFrpcArgs] = {0};
    *packed = 0;
    if (n_in > PongFrpcArgs || n_out > 2 || (scalars & 0xff) || in_bytes > PongFrpcNextIn) return PongAeeBadParm;
    for (uint32_t i = 0; i < n_in; ++i) {  /* {length, padding to 8, bytes} each */
        uint32_t n;
        if (in_bytes < 4 || at > in_bytes - 4) return PongAeeBadParm;
        memcpy(&n, f->packed_in + at, 4); at += 4;
        if (n) at = (at + 7) & ~7u;
        if (at > in_bytes || n > in_bytes - at) return PongAeeBadParm;
        in.b[i].data = f->packed_in + at; in.b[i].length = n; at += n; in.n++;
    }
    if (method == 31 && in.n && in.b[0].length >= 4) { method = pong_frpc_word(&in, 0); in.b[0].data += 4; in.b[0].length -= 4; }  /* extended methods carry their number */
    /* The outputs' sizes (QAIC: primary words first, then the sequences whose lengths the primary input gives). */
    const uint32_t key = handle << 8 | method;
    static const struct { uint16_t key; uint8_t count; uint16_t primary; } shape[] = {
        {0x000, 2, 8}, {0x001, 2, 4}, {0x102, 0, 0}, {0x103, 0, 0}, {0x104, 2, 8}, {0x109, 0, 0}, {0x113, 1, 4},
        {0x11a, 1, 8}, {0x11b, 0, 0}, {0x11c, 1, 264}, {0x11f, 1, 96}, {0x202, 1, 16}};
    unsigned k = 0;
    while (k < sizeof shape / sizeof *shape && !(shape[k].key == key && shape[k].count == n_out && handle <= 2 && method < 256)) ++k;
    if (k == sizeof shape / sizeof *shape) { if (f->refused++ < 16) f->log(f->context, "refused an unknown call", ""); return PongAeeUnsupported; }
    size[0] = shape[k].primary;
    if (n_out == 2) size[1] = pong_frpc_word(&in, 4);
    if (size[1] > PongFrpcMaxRead) return PongAeeBadParm;
    at = 0;
    for (uint32_t i = 0; i < n_out; ++i) {
        memset(f->packed_out + at, 0, 12);  /* the length, and its padding */
        pong_put_u32(f->packed_out + at, size[i]); at += 4;
        if (size[i]) { at = (at + 7) & ~7u; out[i] = f->packed_out + at; memset(out[i], 0, size[i]); at += size[i]; }
    }
    uint32_t result = 0;
    if (handle == 1) result = pong_frpc_std(f, method, &in, out);
    else if (handle == 2) result = pong_frpc_mem(f, &in, out);
    else if (method == 0) {  /* remotectl open: {handle, error} */
        char name[64];
        if (!pong_frpc_string(&in, 1, name, sizeof name)) return PongAeeBadParm;
        const uint32_t given = !strcmp(name, "apps_std") ? 1 : !strcmp(name, "apps_mem") ? 2 : 0;
        if (!given) { f->log(f->context, "no such interface", name); result = (uint32_t)-5; }
        pong_put_u32(out[0], given); pong_put_u32(out[0] + 4, result);
    }
    if (!result) *packed = at;
    return result;
}
/* Attaches to the hub's protection domain and serves it until exchange fails. Returns the step that ended it. */
static inline int pong_frpc_serve(struct PongFrpc *f) {
    static const char listener_name[] = "adsp_default_listener";
    int32_t process = PONG_FRPC_PROCESS, value = 0;
    uint32_t open_in[2] = {sizeof listener_name, 64}, open_out[2] = {0}, last_context = 0, last_result = 0xffffffffu, packed = 0;
    char name[sizeof listener_name], error[64];
    memcpy(name, listener_name, sizeof name);
    const struct PongFrpcArg attach[1] = {{&process, 4}}, open[4] = {{open_in, 8}, {name, sizeof name}, {open_out, 8}, {error, sizeof error}};
    if (pong_frpc_call(f, 1, PONG_FRPC_SCALARS(0, 1, 0), attach, true, &value) || value) return 1;
    if (pong_frpc_call(f, 0, PONG_FRPC_SCALARS(0, 2, 2), open, false, &value) || value || open_out[1]) return 2;
    if (pong_frpc_call(f, open_out[0], PONG_FRPC_SCALARS(0, 0, 0), NULL, false, &value) || value) return 3;
    /* Match ZizhanSlpi.cpp:990,1026: listener init2/next2 run on their own thread id so DSP workers never queue behind next2. */
    if (pong_frpc_call_tid(f, 3, PONG_FRPC_SCALARS(3, 0, 0), NULL, false, PONG_FRPC_PROCESS + 0x100, &value) || value) return 4;
    f->log(f->context, "serving the sensor hub", "");
    for (;;) {
        uint32_t next_in[4] = {last_context, last_result, packed, PongFrpcNextIn}, next_out[4] = {0};
        const struct PongFrpcArg next[4] = {{next_in, 16}, {f->packed_out, packed}, {next_out, 16}, {f->packed_in, PongFrpcNextIn}};
        if (pong_frpc_call_tid(f, 3, PONG_FRPC_SCALARS(4, 2, 2), next, false, PONG_FRPC_PROCESS + 0x100, &value) || value) return 5;
        f->calls++;
        last_context = next_out[0];
        last_result = pong_frpc_dispatch(f, next_out[1], next_out[2], next_out[3], &packed);
    }
}
#endif
