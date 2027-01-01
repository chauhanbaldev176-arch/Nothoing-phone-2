/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test: a scripted DSP on the other side of the shared pool. The archive is a real one made by Python's tarfile (argv[1]). */
#include "../PongFastRpc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

enum { Pool = 1 << 20 };
static const uint64_t Base = UINT64_C(0x1a0000000);
static struct PongFrpc *f;
static int step; static uint32_t logs;
static void say(void *c, const char *a, const char *b) { (void)c; (void)a; (void)b; logs++; }

/* The DSP's view of argument i of the message. */
static uint8_t *arg(const uint8_t *m, uint32_t i, uint32_t *n) {
    uint64_t a[2], base; memcpy(&base, m + 24, 8); assert(base == Base); memcpy(a, f->pool + 16 * i, 16); *n = (uint32_t)a[1];
    if (!a[1]) return NULL;
    assert(a[0] >= Base && a[0] + a[1] <= Base + PONG_FRPC_CALL_BYTES); return f->pool + (a[0] - Base);
}
/* ---- the script: calls the hub makes, then checks of our answers ---- */
static uint32_t sc_in[8], n_in; static uint8_t in_data[8][300];
static uint8_t reply[PongFrpcNextOut]; static uint32_t reply_n, reply_result;
static void put(const void *d, uint32_t n) { assert(n <= 300); memcpy(in_data[n_in], d, n); sc_in[n_in++] = n; }
static void puts_(const char *s) { put(s, strlen(s) + 1); }
static uint32_t queue_handle, queue_scalars; static int stop_after;
static int dsp(void *c, const uint8_t *m, int32_t *value) {
    uint32_t handle, sc, n; int32_t process; uint8_t *p; (void)c;
    memcpy(&process, m, 4); memcpy(&handle, m + 16, 4); memcpy(&sc, m + 20, 4); *value = 0;
    assert((m[8] & 0xf) == PONG_FRPC_SENSORS_PD);
    if (handle == 1 && sc >> 24 == 4) {  /* our mmap for it */
        uint64_t pages[2]; assert(!process); p = arg(m, 1, &n); assert(n == 16); memcpy(pages, p, 16);
        assert(pages[0] == Base + PONG_FRPC_CALL_BYTES && pages[1] == 8192);
        const uint64_t at = UINT64_C(0xf00001000); p = arg(m, 2, &n); assert(n == 8); memcpy(p, &at, 8); return 0;
    }
    switch (step) {
    case 0: assert(handle == 1 && !process && sc == PONG_FRPC_SCALARS(0, 1, 0)); break;
    case 1: { const uint32_t o[2] = {0x77, 0}; assert(handle == 0 && process == PONG_FRPC_PROCESS); p = arg(m, 1, &n); assert(n == 22 && !strcmp((char *)p, "adsp_default_listener")); memcpy(arg(m, 2, &n), o, 8); break; }
    case 2: assert(handle == 0x77 && !sc); break;
    case 3: assert(handle == 3 && sc == PONG_FRPC_SCALARS(3, 0, 0)); break;
    default: {
        assert(handle == 3 && sc == PONG_FRPC_SCALARS(4, 2, 2)); uint32_t w[4], o[4] = {99, queue_handle, queue_scalars, 0};
        memcpy(w, arg(m, 0, &n), 16); reply_result = w[1]; reply_n = w[2]; p = arg(m, 1, &n); assert(n == reply_n); if (n) memcpy(reply, p, n);
        if (stop_after-- == 0) return -1;
        p = arg(m, 3, &n); assert(n == PongFrpcNextIn);
        for (uint32_t i = 0; i < n_in; ++i) { memcpy(p + o[3], &sc_in[i], 4); o[3] += 4; if (sc_in[i]) { o[3] = (o[3] + 7) & ~7u; memcpy(p + o[3], in_data[i], sc_in[i]); o[3] += sc_in[i]; } }
        memcpy(arg(m, 2, &n), o, 16); return 0; }
    }
    step++; return 0;
}
/* One call of the hub's through the whole path: serve() delivers it, answers it, and is stopped at the answer. */
static uint32_t hub(uint32_t handle, uint32_t method, unsigned outs) {
    queue_handle = handle; queue_scalars = PONG_FRPC_SCALARS(method, n_in, outs); step = 0; stop_after = 1; reply_n = 0;
    assert(pong_frpc_serve(f) == 5); n_in = 0; return reply_result;
}
static uint32_t w32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint32_t open_file(const char *path, const char *mode) { const uint32_t z[4] = {0}; put(z, 16); puts_("ADSP_LIBRARY_PATH"); puts_(";"); puts_(path); puts_(mode); return hub(1, 19, 1); }
static uint32_t name_call(uint32_t method, const char *path) {
    const uint32_t ext[2] = {method, 0}; put(ext, 8); puts_(path); return hub(1, 31, 1);
}

int main(int argc, char **argv) {
    assert(argc == 2); FILE *h = fopen(argv[1], "rb"); assert(h); uint8_t *tar = malloc(1 << 20); const size_t tar_n = fread(tar, 1, 1 << 20, h); fclose(h);
    uint8_t *exact = malloc(tar_n); memcpy(exact, tar, tar_n);
    f = calloc(1, sizeof *f); f->pool = malloc(Pool); f->pool_bytes = Pool; f->pool_used = PONG_FRPC_CALL_BYTES; f->dsp_base = Base;
    f->tar = exact; f->tar_bytes = tar_n; f->exchange = dsp; f->log = say;

    { const uint32_t p[2] = {9, 256}; put(p, 8); puts_("apps_std"); assert(!hub(0, 0, 2) && w32(reply) == 8 && w32(reply + 8) == 1); }
    { const uint32_t p[2] = {9, 256}; put(p, 8); puts_("nonsense"); assert(hub(0, 0, 2) == (uint32_t)-5 && !reply_n); }
    assert(!open_file("/persist/sensors/registry/registry/big", "r")); const uint32_t fd = w32(reply + 8); assert(reply_n == 12);
    uint32_t total = 0;
    for (;;) { const uint32_t p[2] = {fd, 600}; put(p, 8); assert(!hub(1, 4, 2)); const uint32_t n = w32(reply + 8); for (uint32_t i = 0; i < n; ++i) assert(reply[24 + i] == (uint8_t)(total + i)); total += n; if (w32(reply + 12)) break; }
    assert(total == 1500);
    { const uint32_t p[3] = {fd, (uint32_t)-1, 2}, r[2] = {fd, 4}; put(p, 12); assert(!hub(1, 9, 0)); put(r, 8); assert(!hub(1, 4, 2) && w32(reply + 8) == 1 && reply[24] == (uint8_t)1499); }
    { const uint32_t p[3] = {fd, (uint32_t)-9999, 0}, r[2] = {fd, 70000}; put(p, 12); assert(hub(1, 9, 0) == PongAeeBadParm); put(r, 8); assert(hub(1, 4, 2) == PongAeeBadParm); }
    { const uint32_t p[3] = {fd, 0x7fffffff, 0}, r[2] = {fd, 8}; put(p, 12); assert(!hub(1, 9, 0)); put(r, 8); assert(!hub(1, 4, 2) && !w32(reply + 8)); }  /* past the end */
    put(&fd, 4); assert(!hub(1, 3, 0)); { const uint32_t r[2] = {fd, 4}; put(r, 8); assert(hub(1, 4, 2) == PongAeeBadParm); }
    { const uint32_t r[2] = {0xffffffff, 4}; put(r, 8); assert(hub(1, 4, 2) == PongAeeBadParm); }
    assert(open_file("/vendor/etc/sensors/none", "r") == PongAeeFailed); assert(open_file("/vendor/etc/sensors/../sensors/a.json", "r") == PongAeeFailed);
    assert(open_file("/vendor/etc/sensors/a.json", "w") == PongAeeUnsupported && open_file("/vendor/etc/sensors/a.json", "r+") == PongAeeUnsupported);
    assert(!open_file("/system/vendor/etc/sensors/a.json", "r")); { const uint32_t a = w32(reply + 8); put(&a, 4); hub(1, 3, 0); }

    assert(!name_call(31, "/vendor/etc/sensors/a.json") && reply_n == 104 && w32(reply + 8 + 24) == 0100444 && w32(reply + 8 + 40) == 2);
    assert(!name_call(31, "/vendor/etc/sensors") && w32(reply + 8 + 24) == 040555);
    assert(!name_call(26, "/vendor/etc/sensors")); uint64_t dir; memcpy(&dir, reply + 8, 8);
    char names[200] = ""; for (;;) { put(&dir, 8); assert(!hub(1, 28, 1)); if (w32(reply + 8 + 260)) break; strcat(names, (char *)reply + 12); strcat(names, " "); }
    assert(!strcmp(names, "a.json config hals.conf "));
    { const uint32_t r[2] = {(uint32_t)dir, 4}; put(r, 8); assert(hub(1, 4, 2) == PongAeeBadParm); } put(&dir, 8); assert(!hub(1, 27, 0));
    for (int i = 0; i < PongFrpcFiles; ++i) assert(!open_file("/vendor/etc/sensors/a.json", "r"));
    assert(open_file("/vendor/etc/sensors/a.json", "r") == PongAeeFailed);  /* no slot left */

    { uint32_t p[8] = {0, 0, 0x1000, 0, 0, 0, 5000, 0}; put(p, 32); assert(!hub(2, 2, 1)); uint64_t a; memcpy(&a, reply + 16, 8); assert(a == 0x1000 && f->pool_used == PONG_FRPC_CALL_BYTES + 8192);
      p[6] = 0xfffff000; p[7] = 0xffffffff; put(p, 32); assert(hub(2, 2, 1) == PongAeeNoMemory); p[6] = Pool; p[7] = 0; put(p, 32); assert(hub(2, 2, 1) == PongAeeNoMemory); }
    assert(hub(7, 1, 0) == PongAeeUnsupported && hub(1, 5, 0) == PongAeeUnsupported);

    { uint64_t z; const char *big = "mnt/vendor/persist/sensors/registry/registry/big"; const uint8_t *d = pong_frpc_find(f, big, &z);  /* cut inside a file: that file is gone, not short */
      assert(d && z == 1500); f->tar_bytes = (size_t)(d - exact) + 1499; assert(!pong_frpc_find(f, big, &z)); f->tar_bytes = tar_n; }

    /* Hostile: random calls with random packed bytes, on every handle; a corrupted archive. */
    srand(1); f->exchange = dsp; step = 4;
    for (int i = 0; i < 300000; ++i) {
        uint32_t packed, n = rand() % 200; for (uint32_t j = 0; j < n; ++j) f->packed_in[j] = rand() % 3 ? 0 : rand();
        if (n >= 8) f->packed_in[0] = rand() % 40;
        pong_frpc_dispatch(f, rand() % 3, PONG_FRPC_SCALARS(rand() % 32, rand() % 6, rand() % 3), rand() % 8 ? n : PongFrpcNextIn + 1, &packed); assert(packed <= PongFrpcNextOut);
        f->pool_used = PONG_FRPC_CALL_BYTES;
    }
    for (int i = 0; i < 3000; ++i) { memcpy(exact, tar, tar_n); for (int j = 0; j < 8; ++j) exact[rand() % tar_n] = rand(); uint64_t z; pong_frpc_find(f, "zzz", &z); pong_frpc_is_dir(f, "zzz/"); f->tar_bytes = rand() % (tar_n + 1); uint8_t *cut = malloc(f->tar_bytes + 1); memcpy(cut, exact, f->tar_bytes); f->tar = cut; pong_frpc_find(f, "zzz", &z); free(cut); f->tar = exact; f->tar_bytes = tar_n; }
    free(f->pool); free(f); free(exact); free(tar);
    puts("PongFastRpc host tests: PASS");
}
