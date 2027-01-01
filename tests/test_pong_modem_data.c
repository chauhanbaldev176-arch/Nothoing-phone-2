/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the modem is given and asked, against a fake modem and malformed messages: EFS from RAM, locator, files, the way online, the data
 * session, QMAP, ARP and DHCP. argv[1]: optionally modem_pr.tar made from the phone's firmware. */
#include "../drivers/PongModem/PongRmtfs.h"
#include "../drivers/PongModem/PongModemFiles.h"
#include "../drivers/PongModem/PongModemClients.h"
#include "../drivers/PongModem/PongIpa.h"
#include "../drivers/PongModem/PongCell.h"
#include "../drivers/PongModem/PongCommCenterGate.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static uint8_t *exact(const uint8_t *d, uint32_t n) { uint8_t *p = malloc(n ? n : 1); if (n) memcpy(p, d, n); return p; }  /* so ASan sees any read past the end */
static struct ci_buf begin(uint8_t *p, uint32_t room, uint8_t type, uint16_t txn, uint16_t id) { struct ci_buf b = {p, room, 0, 0}; ci_header(&b, type, txn, id); return b; }
static void bytes(struct ci_buf *b, uint8_t t, const void *d, uint32_t n) { ci_u8(b, t); ci_u16(b, (uint16_t)n); ci_put(b, d, n); }
static void okay(struct ci_buf *b, uint16_t error) { ci_u8(b, 2); ci_u16(b, 4); ci_u16(b, error != 0); ci_u16(b, error); }

/* ---- EFS ---- */
static struct PongRmtfs fs;
static uint8_t out[8192];
static uint32_t ask(const uint8_t *q, uint32_t n) { uint8_t *p = exact(q, n); const uint32_t r = pong_rmtfs_answer(&fs, p, n, out, 256); free(p); return r; }
static uint32_t rmtfs_error(void) { assert(out[0] == CI_QMI_RESPONSE && out[7] == 2); return out[10] | (uint32_t)out[12] << 8 | (uint32_t)out[13] << 16; }
static uint32_t rmtfs_move(uint32_t id, uint8_t write, uint32_t count, const uint32_t (*pieces)[3], uint32_t extra) {
    uint8_t q[512], list[1 + 12 * 20] = {(uint8_t)count};
    struct ci_buf b = begin(q, sizeof q, CI_QMI_REQUEST, 9, PongRmtfsIovec);
    for (uint32_t i = 0; i < count && i < 20; ++i) for (unsigned k = 0; k < 3; ++k) pong_put_u32(list + 1 + 12 * i + 4 * k, pieces[i][k]);
    ci_tlv_u32(&b, 1, id); ci_tlv_u8(&b, 2, write); bytes(&b, 3, list, 1 + 12 * count + extra);
    assert(ask(q, (uint32_t)ci_finish(&b)) == 14);
    return rmtfs_error();
}
static void test_rmtfs(void) {
    static const uint32_t size[4] = {65536, 65536, 65536, 4096};
    uint8_t q[256];
    fs.shared = malloc(PongRmtfsShared); memset(fs.shared, 0, PongRmtfsShared);
    fs.shared_physical = 0x9ee10000;
    for (int i = 0; i < 4; ++i) { fs.bytes[i] = size[i]; fs.copy[i] = malloc(size[i]); memset(fs.copy[i], 0x10 + i, size[i]); }
    for (uint32_t i = 0; i < 4; ++i) for (uint32_t zero = 0; zero < 2; ++zero) {
        struct ci_buf b = begin(q, sizeof q, CI_QMI_REQUEST, 7, PongRmtfsOpen);
        bytes(&b, 1, pong_rmtfs_path[i], (uint32_t)strlen(pong_rmtfs_path[i]) + zero);
        assert(ask(q, (uint32_t)ci_finish(&b)) == 21 && !rmtfs_error() && out[14] == 0x10 && ci_le32(out + 17) == i + 1 && out[1] == 7);
    }
    const char *wrong[] = {"", "/boot/modem_fs", "/boot/modem_fs3", "/boot/modem_fs12", "/dev/block/by-name/persist", "/boot/modem_fs1\0x"};
    for (unsigned i = 0; i < 6; ++i) {
        struct ci_buf b = begin(q, sizeof q, CI_QMI_REQUEST, 7, PongRmtfsOpen);
        bytes(&b, 1, wrong[i], i == 5 ? 17 : (uint32_t)strlen(wrong[i]));
        assert(ask(q, (uint32_t)ci_finish(&b)) == 14 && rmtfs_error() == (1 | PongQmiInvalidArgument << 8));
    }
    struct ci_buf b = begin(q, sizeof q, CI_QMI_REQUEST, 8, PongRmtfsAlloc); ci_tlv_u32(&b, 1, 1); ci_tlv_u32(&b, 2, PongRmtfsShared);
    assert(ask(q, (uint32_t)ci_finish(&b)) == 25 && ci_le32(out + 17) == 0x9ee10000 && !ci_le32(out + 21));
    b = begin(q, sizeof q, CI_QMI_REQUEST, 8, PongRmtfsAlloc); ci_tlv_u32(&b, 1, 1); ci_tlv_u32(&b, 2, PongRmtfsShared + 1);
    assert(ask(q, (uint32_t)ci_finish(&b)) == 14 && rmtfs_error() == (1 | PongQmiInvalidArgument << 8) && fs.wanted == PongRmtfsShared + 1);  /* more than there is */

    const uint32_t two[][3] = {{8, 0, 2}, {0, 0x9ee10000 + 4096, 1}};
    assert(!rmtfs_move(2, 0, 2, two, 0) && fs.shared[0] == 0x11 && fs.shared[1023] == 0x11 && !fs.shared[1024] && fs.shared[4096] == 0x11);
    memset(fs.shared, 0xee, 1024);
    assert(!rmtfs_move(2, 1, 1, two, 0) && fs.copy[1][4096] == 0xee && fs.copy[1][5119] == 0xee && fs.copy[1][5120] == 0x11 && fs.copy[1][4095] == 0x11);
    memset(fs.shared, 0, 1024);
    assert(!rmtfs_move(2, 0, 1, two, 0) && fs.shared[5] == 0xee);  /* it reads back what it wrote */
    /* Nothing outside the copy or the buffer, and nothing at all when one piece is bad. */
    const uint32_t bad[][3] = {{128, 0, 1}, {127, 0, 2}, {0, 0, 129}, {0xffffffff, 0, 1}, {1, 0, 0xffffffff}, {0, PongRmtfsShared, 1}, {0, PongRmtfsShared - 511, 1},
                               {0, 0x9ee0ffff, 1}, {0, 0xffffffff, 1}, {0x800000, 0, 0x800000}};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) for (uint8_t write = 0; write < 2; ++write) {
        const uint32_t pair[][3] = {{0, 0, 1}, {bad[i][0], bad[i][1], bad[i][2]}};
        memset(fs.shared, 0x77, 512);
        assert(rmtfs_move(1, write, 2, pair, 0) && fs.shared[0] == 0x77 && fs.copy[0][0] == 0x10);
    }
    assert(rmtfs_move(0, 0, 1, two, 0) && rmtfs_move(5, 0, 1, two, 0) && rmtfs_move(1, 2, 1, two, 0) && rmtfs_move(1, 0, 0, two, 0) && rmtfs_move(1, 0, 1, two, 3));
    uint8_t *kept = fs.copy[3]; fs.copy[3] = NULL; assert(rmtfs_move(4, 0, 1, two, 0) && rmtfs_move(4, 1, 1, two, 0)); fs.copy[3] = kept;
    b = begin(q, sizeof q, CI_QMI_REQUEST, 8, 77);
    assert(ask(q, (uint32_t)ci_finish(&b)) == 14 && rmtfs_error() == (1 | PongQmiNotSupported << 8));
    b = begin(q, sizeof q, CI_QMI_RESPONSE, 8, PongRmtfsOpen); assert(!ask(q, (uint32_t)ci_finish(&b)) && !ask(q, 3));
    srand(2);
    for (int i = 0; i < 200000; ++i) {
        uint8_t r[64]; for (unsigned k = 0; k < sizeof r; ++k) r[k] = (uint8_t)rand();
        const uint32_t n = 7 + (uint32_t)rand() % 57; r[0] = 0; r[3] = (uint8_t)(rand() % 7); r[4] = 0; r[5] = (uint8_t)(n - 7); r[6] = 0;
        if (rand() & 1) { r[7] = 1; r[8] = 4; r[9] = 0; r[10] = (uint8_t)(rand() % 6); r[11] = r[12] = r[13] = 0; r[14] = 2; r[15] = 1; r[16] = 0; r[17] &= 1; r[18] = 3; r[19] = 13; r[20] = 0; r[21] = 1; if (rand() & 1) r[24] = r[25] = r[27] = r[28] = r[29] = r[32] = r[33] = 0; }
        ask(r, n);
    }
    for (int i = 0; i < 4; ++i) free(fs.copy[i]);
    free(fs.shared);
}

/* ---- locator ---- */
static uint32_t locate(const char *name, uint32_t offset, uint32_t *total) {  /* the instances in the list, added */
    uint8_t q[128]; uint16_t n = 0; struct ci_msg m; uint32_t sum = 0, at = 1;
    struct ci_buf b = begin(q, sizeof q, CI_QMI_REQUEST, 3, PongLocatorList); bytes(&b, 1, name, (uint32_t)strlen(name)); ci_tlv_u32(&b, 0x10, offset);
    const uint32_t size = pong_locator_answer(q, (uint32_t)ci_finish(&b), out, 256); assert(size && pong_qmi_whole(out, size, &m));
    const uint8_t *t = ci_find(&m, 0x10, &n); assert(n == 2); *total = t[0];
    if (!(t = ci_find(&m, 0x12, &n))) return 0;
    for (unsigned i = 0; i < t[0]; ++i) { assert(!strncmp((const char *)t + at + 1, "msm/", 4)); at += 1u + t[at]; sum += ci_le32(t + at); at += 9; }
    assert(at == n);
    return sum;
}
static void test_locator(void) {
    uint32_t total;
    assert(locate("tms/servreg", 0, &total) == 74 + 74 + 76 + 180 && total == 4 && locate("tms/servreg", 3, &total) == 180 && total == 4);
    assert(locate("avs/audio", 0, &total) == 74 && total == 1 && locate("gps/gps_service", 0, &total) == 180 && !locate("gps", 0, &total) && !total);
    uint8_t q[64]; struct ci_buf b = begin(q, sizeof q, CI_QMI_REQUEST, 3, PongLocatorList); bytes(&b, 1, "tms/servreg", 11);
    const uint32_t n = (uint32_t)ci_finish(&b);
    for (uint32_t cut = 0; cut < n; ++cut) { uint8_t *p = exact(q, cut); assert(!pong_locator_answer(p, cut, out, 256)); free(p); }
    assert(!pong_locator_answer(q, n, out, 40));  /* no room: no answer rather than half of one */
}

/* ---- files ---- */
static uint8_t *tar; static size_t tar_bytes;
static void tar_add(const char *name, const uint8_t *data, uint32_t n) {
    const size_t size = 512 + ((n + 511) & ~511u);
    tar = realloc(tar, tar_bytes + size); uint8_t *h = tar + tar_bytes; memset(h, 0, size);
    strncpy((char *)h, name, 100); sprintf((char *)h + 124, "%011o", n); h[156] = '0'; memcpy(h + 257, "ustar", 5); if (n) memcpy(h + 512, data, n);
    tar_bytes += size;
}
static struct { uint32_t session, n; uint8_t data[PongTftpBlock + 4]; } box[16];
static uint32_t boxes; static int full;
static int tftp_send(void *c, uint32_t session, uint32_t peer, const uint8_t *d, uint32_t n) {
    (void)c; assert(peer && n <= PongTftpBlock + 4); if (full) return -1; assert(boxes < 16);
    box[boxes].session = session; box[boxes].n = n; memcpy(box[boxes++].data, d, n); return 0;
}
static struct PongTftp t; static uint32_t now;
static void feed(uint32_t session, uint32_t peer, const uint8_t *d, uint32_t n) { uint8_t *p = exact(d, n); boxes = 0; pong_tftp_input(&t, session, peer, p, n, now); free(p); }
static uint32_t request(uint8_t *q, uint8_t op, const char *path, const char *options) {  /* options: "blksize=512 wsize=4" */
    uint32_t n = 2; q[0] = 0; q[1] = op;
    n += (uint32_t)sprintf((char *)q + n, "%s", path) + 1; n += (uint32_t)sprintf((char *)q + n, "octet") + 1;
    for (const char *p = options; *p; ++p) q[n++] = *p == '=' || *p == ' ' ? 0 : (uint8_t)*p;
    if (*options) q[n++] = 0;
    return n;
}
static void ack(uint32_t session, uint32_t peer, uint32_t id) { const uint8_t a[4] = {0, 4, (uint8_t)(id >> 8), (uint8_t)id}; feed(session, peer, a, 4); }
static uint32_t get(const char *path, const char *options, uint32_t block, uint8_t *to) {  /* the file's bytes; UINT32_MAX: an error */
    uint8_t q[1200]; uint32_t got = 0, id = 0;
    feed(0, 77, q, request(q, 1, path, options));
    assert(boxes);
    if (box[0].data[1] == 5) { assert(boxes == 1); return UINT32_MAX; }
    const uint32_t s = box[0].session; assert(s);
    if (*options) { assert(boxes == 1 && box[0].data[1] == 6); ack(s, 77, 0); }
    for (;;) {
        uint32_t last = block; assert(boxes);
        for (uint32_t i = 0; i < boxes; ++i) {
            assert(box[i].data[1] == 3 && last == block); ++id; last = box[i].n - 4; assert((box[i].data[2] << 8 | box[i].data[3]) == (int)(id & 65535) && last <= block);
            memcpy(to + got, box[i].data + 4, last); got += last;
        }
        ack(s, 77, id);
        if (last < block) { assert(!boxes && !t.at[s - 1].peer); return got; }
    }
}
static void test_files(const char *archive) {
    static uint8_t big[70000], to[1 << 24]; uint8_t q[1200]; char path[400];
    static const uint32_t sizes[] = {0, 1, 511, 512, 513, 7680, 30720, 30721, 70000};
    for (unsigned i = 0; i < sizeof big; ++i) big[i] = (uint8_t)(i * 7 + i / 251);
    for (unsigned i = 0; i < 9; ++i) { sprintf(path, "modem_pr/mcfg/%u.mbn", sizes[i]); tar_add(path, big, sizes[i]); }
    t.tar = tar; t.tar_bytes = tar_bytes; t.send = tftp_send; t.frame = malloc(PongTftpBlock + 4);
    for (unsigned i = 0; i < 9; ++i) {
        sprintf(path, "/readonly/firmware/image/modem_pr/MCFG/%u.MBN", sizes[i]);
        assert(get(path, "", 512, to) == sizes[i] && !memcmp(to, big, sizes[i]));
        assert(get(path, "blksize=7680 timeoutms=1000 tsize=0 wsize=4", 7680, to) == sizes[i] && !memcmp(to, big, sizes[i]));
        assert(get(path, "blksize=100000 wsize=99", 7680, to) == sizes[i] && !memcmp(to, big, sizes[i]));
    }
    assert(get("/readonly/firmware/image/modem_pr/mcfg/70000.mbn", "blksize=1024 seek=1000 rsize=5000", 1024, to) == 5000 && !memcmp(to, big + 1000, 5000));
    feed(0, 5, q, request(q, 1, "/readonly/firmware/image/modem_pr/mcfg/513.mbn", "tsize=0 blksize=512"));
    assert(box[0].n == 2 + 8 + 4 + 6 + 4 && !memcmp(box[0].data, "\0\6blksize\0" "512\0tsize\0" "513", 24)); pong_tftp_end(&t, box[0].session - 1);
    const char *none[] = {"/readonly/firmware/image/modem_pr/none", "/readonly/firmware/image/", "/etc/passwd", "/readonly/firmware/image/../../x", "/persist/x", "modem_pr/mcfg/1.mbn"};
    for (unsigned i = 0; i < 6; ++i) assert(get(none[i], "", 512, to) == UINT32_MAX);
    assert(t.nos);
    feed(0, 5, q, request(q, 2, "/readonly/firmware/image/modem_pr/mcfg/1.mbn", "")); assert(box[0].data[1] == 5 && box[0].data[3] == PongTftpDenied);
    feed(0, 5, q, request(q, 2, "/readwrite/mcfg.tmp", "")); assert(box[0].data[1] == 5);
    assert(get("/readonly/firmware/image/modem_pr/mcfg/1.mbn", "blksize=0", 512, to) == UINT32_MAX && get("/readonly/firmware/image/modem_pr/mcfg/1.mbn", "seek=2", 512, to) == UINT32_MAX);
    /* The modem's own check: it writes a small file and reads it back, in RAM. */
    const char *check = "/readwrite/server_check.txt";
    assert(get(check, "", 512, to) == UINT32_MAX);
    feed(0, 9, q, request(q, 2, check, "")); assert(boxes == 1 && box[0].data[1] == 4); const uint32_t w = box[0].session;
    feed(w, 9, (const uint8_t *)"\0\3\0\1hello", 9); assert(boxes == 1 && box[0].data[1] == 4 && box[0].data[3] == 1);
    assert(get(check, "", 512, to) == 5 && !memcmp(to, "hello", 5));
    feed(0, 9, q, request(q, 2, check, "")); memset(q, 0, 700); q[1] = 3; q[3] = 1; feed(box[0].session, 9, q, 517); assert(box[0].data[1] == 5);
    /* Four peers at once, the fifth is told to wait, a silent one ends after 15 s, a stranger's ACK moves nothing. */
    for (uint32_t peer = 1; peer <= 5; ++peer) { feed(0, peer, q, request(q, 1, "/readonly/firmware/image/modem_pr/mcfg/70000.mbn", "")); assert(box[0].data[1] == (peer < 5 ? 3 : 5)); }
    ack(1, 2, 1); assert(!boxes); ack(1, 1, 9); assert(!boxes); ack(1, 1, 1); assert(boxes == 1);
    now += PongTftpExpireMs; pong_tftp_poll(&t, now); for (unsigned i = 0; i < 4; ++i) assert(!t.at[i].peer);
    full = 1; feed(0, 1, q, request(q, 1, "/readonly/firmware/image/modem_pr/mcfg/1.mbn", "")); full = 0; assert(!t.at[0].peer);
    srand(3);
    for (int i = 0; i < 300000; ++i) {
        uint8_t r[300]; uint32_t n = request(r, 1 + (rand() & 1), rand() & 1 ? check : "/readonly/firmware/image/modem_pr/mcfg/513.mbn", rand() & 1 ? "blksize=8 wsize=4 seek=3 rsize=9" : "");
        for (int k = rand() % 4; k; --k) r[(uint32_t)rand() % n] = (uint8_t)rand();
        n = rand() & 3 ? n : (uint32_t)rand() % (n + 1);
        if (rand() & 1) { r[0] = 0; r[1] = (uint8_t)(rand() % 6); r[2] = 0; r[3] &= 3; n = (uint32_t)rand() % 60; feed(1 + (uint32_t)rand() % 5, 1 + (uint32_t)rand() % 5, r, n); }
        else feed(0, 1 + (uint32_t)rand() % 5, r, n);
        assert(t.probe_bytes <= PongTftpProbe);
    }
    for (uint32_t i = 0; i < PongTftpSessions; ++i) pong_tftp_end(&t, i);
    if (archive) {
        FILE *f = fopen(archive, "rb"); assert(f); fseek(f, 0, SEEK_END); const size_t n = (size_t)ftell(f); rewind(f);
        uint8_t *real = malloc(n); assert(fread(real, 1, n, f) == n); fclose(f); t.tar = real; t.tar_bytes = n;
        char name[257]; const uint8_t *data; uint64_t size; size_t at = 0; unsigned files = 0;
        while (pong_tar_next(real, n, &at, name, &data, &size)) {
            snprintf(path, sizeof path, "/readonly/firmware/image/%s", name); ++files;
            assert(size <= sizeof to && get(path, "blksize=7680 tsize=0 wsize=4", 7680, to) == size && !memcmp(to, data, size));
        }
        printf("%u files of the phone's modem_pr served\n", files); assert(files > 200); free(real);
    }
    free(t.frame); free(tar);
}

/* ---- going online and the session ---- */
static struct PongCell c; static uint8_t sent[256]; static uint32_t sent_n, sent_service, sends, ups, downs, absent;
static struct PongCellSettings given;
static int cell_send(void *x, uint32_t s, struct PongCellPeer p, const uint8_t *d, uint32_t n) { (void)x; assert(p.node == 0 && p.port == 100 + s && n <= sizeof sent); memcpy(sent, d, n); sent_n = n; sent_service = s; sends++; return 0; }
static struct PongCellPeer cell_find(void *x, uint32_t s) { (void)x; return (struct PongCellPeer){0, s == absent ? 0 : 100 + s}; }
static void cell_session(void *x, const struct PongCellSettings *s) { (void)x; if (s) { ups++; given = *s; } else downs++; }
/* What a working modem answers to the request just sent. */
static uint32_t not_ready, mode, card_state, provisioned, registered, roaming, refuse_start;
static uint32_t answer(uint8_t *p) {
    struct ci_msg q; assert(pong_qmi_whole(sent, sent_n, &q) && q.type == CI_QMI_REQUEST && q.id == pong_cell_step[c.step].message && sent_service == pong_cell_step[c.step].service);
    struct ci_buf b = begin(p, 256, CI_QMI_RESPONSE, q.txn, q.id); uint16_t n = 0; const uint8_t *v;
    const bool early = c.step == PongCellOnline && not_ready;
    okay(&b, c.step == PongCellStart && refuse_start ? 14 : early ? 52 : 0);
    if (early) { v = ci_find(&q, 1, &n); assert(n == 1 && v[0] == (not_ready & 1 ? 1 : 0)); not_ready--; return (uint32_t)ci_finish(&b); }  /* online and low power in turn */
    switch (c.step) {
    case PongCellMode: ci_tlv_u8(&b, 1, (uint8_t)mode); break;
    case PongCellCard: {
        const uint8_t aid[4] = {0xa0, 0, 0, 0x87}; uint8_t s[64]; struct ci_buf u = {s, sizeof s, 0, 0};
        for (int i = 0; i < 4; ++i) ci_u16(&u, i || !provisioned ? 0xffff : 0x0100);
        ci_u8(&u, 2);
        ci_u8(&u, 0); ci_u32(&u, 0); ci_u8(&u, 0);  /* slot 1: empty */
        ci_u8(&u, 1); ci_u32(&u, 0); ci_u8(&u, 1); ci_u8(&u, 2); ci_u8(&u, (uint8_t)card_state); ci_u32(&u, 0); ci_u8(&u, 4); ci_put(&u, aid, 4); for (int i = 0; i < 7; ++i) ci_u8(&u, 0);
        bytes(&b, 0x10, s, (uint32_t)u.len);
        break;
    }
    case PongCellProvision: v = ci_find(&q, 0x10, &n); assert(n == 6 && v[0] == 2 && v[1] == 4 && v[2] == 0xa0); provisioned = 1; card_state = 7; break;
    case PongCellOnline: v = ci_find(&q, 1, &n); assert(n == 1 && v[0] < 2); mode = v[0]; break;
    case PongCellRegister: { const uint8_t s[6] = {(uint8_t)registered, 1, 1, 2, 1, 8}; bytes(&b, 1, s, 6); ci_tlv_u8(&b, 0x10, roaming ? 0 : 1); break; }
    case PongCellPort: v = ci_find(&q, 0x11, &n); assert(n == 17 && v[0] == 1 && ci_le32(v + 1) == 4 && ci_le32(v + 9) == 2 && ci_le32(v + 13) == 23); break;
    case PongCellFormat: ci_tlv_u32(&b, 0x11, 2); ci_tlv_u32(&b, 0x12, 5); ci_tlv_u32(&b, 0x13, 5); break;
    case PongCellProfile: ci_tlv_u8(&b, 1, 3); break;
    case PongCellStart: if (refuse_start) { ci_u8(&b, 0x10); ci_u16(&b, 2); ci_u16(&b, 33); } else ci_tlv_u32(&b, 1, 0x1234); break;
    case PongCellRead: ci_tlv_u32(&b, 0x1e, 0x0a010203); ci_tlv_u32(&b, 0x15, 0x08080808); ci_tlv_u32(&b, 0x16, 0x01010101); ci_tlv_u32(&b, 0x29, 1430); break;
    case PongCellActive: ci_tlv_u8(&b, 1, 2); break;
    case PongCellStop: v = ci_find(&q, 1, &n); assert(n == 4 && ci_le32(v) == 0x1234); break;
    default: break;
    }
    return (uint32_t)ci_finish(&b);
}
static void give(struct PongCell *to, const uint8_t *d, uint32_t n) { uint8_t *p = exact(d, n); pong_cell_input(to, sent_service, 0, 100 + sent_service, p, n, now); free(p); }
static bool step(void) { const uint32_t before = sends; pong_cell_poll(&c, now); return sends != before; }
static void until(enum PongCellStep want) {
    uint8_t p[256];
    for (int i = 0; i < 4000 && c.step != want; ++i) { if (step()) give(&c, p, answer(p)); now += 500; }
    assert(c.step == want);
}
static void sending(enum PongCellStep want) { uint8_t p[256]; for (;; now += 500) if (step()) { if (c.step == want) return; give(&c, p, answer(p)); } }
static void start_modem(void) { memset(&c, 0, sizeof c); c.send = cell_send; c.find = cell_find; c.session = cell_session; c.want_data = true; mode = 1; card_state = 1; provisioned = registered = roaming = refuse_start = 0; ups = downs = 0; now = 0xfffff000u; c.next = now; }
static void test_cell(void) {
    uint8_t p[256], bad[256];
    start_modem(); until(PongCellRegister); assert(!mode && provisioned && c.card == 2 && c.app == 7 && !ups);
    for (unsigned i = 0; i < sizeof c.aid; ++i) assert(!c.aid[i]);  /* the SIM's application id is not kept */
    for (int i = 0; i < 100; ++i) { if (step()) give(&c, p, answer(p)); now += 500; }
    assert(c.step == PongCellRegister && !c.registered);
    registered = 1; roaming = 1; for (int i = 0; i < 100; ++i) { if (step()) give(&c, p, answer(p)); now += 500; }
    assert(c.step == PongCellRegister && c.roaming && !ups);  /* registered, but no data while roaming */
    roaming = 0; until(PongCellActive);
    assert(ups == 1 && given.address == 0x0a010203 && given.dns1 == 0x08080808 && given.mtu == 1430 && c.port_set);
    for (int i = 0; i < 300; ++i) { if (step()) give(&c, p, answer(p)); now += 500; }
    assert(c.step == PongCellActive && ups == 1 && !downs);
    /* The network ends it: said once, and it starts again without binding a second time. */
    struct ci_buf b = begin(p, sizeof p, CI_QMI_INDICATION, 0, 0x22); ci_u8(&b, 1); ci_u16(&b, 2); ci_u16(&b, 1); sent_service = PongWds; give(&c, p, (uint32_t)ci_finish(&b));
    assert(downs == 1 && c.step == PongCellRegister && !c.settings.address); until(PongCellActive); assert(ups == 2);
    assert(!pong_cell_apn(&c, "in\"ternet", now) && !pong_cell_apn(&c, "0123456789012345678901234567890123456789012345678901234567890123", now) && pong_cell_apn(&c, "internet.example", now));
    sending(PongCellStart); assert(downs == 2);
    struct ci_msg q; uint16_t n; assert(pong_qmi_whole(sent, sent_n, &q)); const uint8_t *v = ci_find(&q, 0x14, &n); assert(n == 16 && !memcmp(v, "internet.example", 16) && !ci_find(&q, 0x31, &n));
    give(&c, p, answer(p)); until(PongCellActive);
    /* A refused session is tried ever more seldom, with and without the profile. */
    refuse_start = 1; pong_cell_apn(&c, "", now); uint32_t with = 0, starts = 0; const uint32_t from = now;
    while (now - from < 3600000) { if (step()) { if (c.step == PongCellStart) { assert(pong_qmi_whole(sent, sent_n, &q)); starts++; with += ci_find(&q, 0x31, &n) != NULL; } give(&c, p, answer(p)); } now += 500; }
    assert(starts > 10 && starts < 30 && with >= starts / 2 && with < starts && c.end_reason == 33); refuse_start = 0; until(PongCellActive);
    /* No service, then no answer: it waits, and goes on. */
    start_modem(); absent = PongDms; for (int i = 0; i < 100; ++i) { assert(!step()); now += 500; }
    absent = 0; assert(step()); now += 5000; assert(!step() && c.error == 0x10000 && !c.waiting); registered = 1; until(PongCellActive);
    /* Pong's: 5 until asked, no SIM ready yet, and "not ready" for a while. It gets there through low power, and every mode is kept. */
    start_modem(); mode = 5; card_state = 2; not_ready = 6;
    for (int i = 0; i < 400 && not_ready; ++i) { if (step()) give(&c, p, answer(p)); now += 100; }
    assert(!not_ready && c.sets == 6 && c.set_error == 52 && !c.low && c.uim[1][0] == 1 && c.uim[1][4] == 2);
    card_state = 7; registered = 1; until(PongCellActive);
    assert(!mode && c.modes == 2 && c.seen[0].mode == 5 && c.seen[1].mode == 0 && c.sets == 7 && !c.set_error);
    /* A mode the phone maker uses (factory test 2, persistent low power 6) is left alone. */
    for (uint32_t m = 2; m < 7; m += 4) { start_modem(); mode = m; for (int i = 0; i < 100; ++i) { if (step()) give(&c, p, answer(p)); now += 500; } assert(c.step == PongCellMode && mode == m); }
    /* Every step's answer cut at every byte, and with bytes changed. A cut one never counts. */
    srand(4);
    for (enum PongCellStep s = 0; s < PongCellSteps; ++s) {
        start_modem(); registered = 1;
        if (s == PongCellStop) { until(PongCellActive); pong_cell_apn(&c, "", now); }
        sending(s);
        const uint32_t size = answer(p); const struct PongCell saved = c;
        for (uint32_t cut = 0; cut < size; ++cut) { struct PongCell x = saved; give(&x, p, cut); assert(x.waiting && x.step == s); }
        for (int i = 0; i < 60000; ++i) { struct PongCell x = saved; memcpy(bad, p, size); for (int k = 1 + rand() % 3; k; --k) bad[(uint32_t)rand() % size] = (uint8_t)rand(); give(&x, bad, size); assert(x.step < PongCellSteps && x.aid_size <= 32); }
        struct PongCell x = saved; pong_cell_input(&x, sent_service, 0, 5, p, size, now); assert(x.waiting);  /* another port */
    }
}

/* ---- QMAP ---- */
static void test_qmap(void) {
    uint8_t p[200] = {0}, mux; const uint8_t *ip; uint32_t at = 0, n;
    pong_qmap_header(p, 1, 20); p[4] = 0x45; p[7] = 20; p[24] = 3; p[25] = 1; p[27] = 24; p[28 + 0] = 0x45; p[31] = 21; p[52] = 0x80; p[53] = 1; p[55] = 4;
    assert(pong_qmap_next(p, 60, &at, &mux, &ip, &n) == 1 && mux == 1 && n == 20 && ip == p + 4 && pong_ip_family(ip, n) == 4);
    assert(pong_qmap_next(p, 60, &at, &mux, &ip, &n) == 1 && n == 21 && pong_ip_family(ip, n) == 4 && !pong_ip_family(ip, 20));
    assert(pong_qmap_next(p, 60, &at, &mux, &ip, &n) == 1 && !mux && !pong_qmap_next(p, 60, &at, &mux, &ip, &n));
    srand(5);
    for (int i = 0; i < 300000; ++i) { uint8_t r[80]; const uint32_t size = (uint32_t)rand() % 81; for (unsigned k = 0; k < 80; ++k) r[k] = (uint8_t)(rand() & (rand() & 1 ? 0xff : 0x0f)); uint8_t *e = exact(r, size); at = 0; while (pong_qmap_next(e, size, &at, &mux, &ip, &n) > 0) { assert(ip + n <= e + size && n); pong_ip_family(ip, n); } free(e); }
}

/* ---- the link ---- */
static uint32_t checksum(const uint8_t *p, uint32_t n) { uint32_t s = 0; for (uint32_t i = 0; i < n; i += 2) s += pong_be16(p + i); while (s >> 16) s = (s & 65535) + (s >> 16); return s; }
static uint32_t dhcp(uint8_t *f, uint8_t type, uint32_t wanted, uint32_t to) {
    memset(f, 0, 400); memset(f, 0xff, 6); memcpy(f + 6, pong_cell_mac, 6); f[12] = 8; uint8_t *ip = f + 14, *b = ip + 28;
    ip[0] = 0x45; ip[9] = 17; pong_put_be32(ip + 16, to); pong_put_be32(ip + 20, 68u << 16 | 67);
    b[0] = 1; b[1] = 1; b[2] = 6; b[4] = 0xaa; memcpy(b + 28, pong_cell_mac, 6); pong_put_be32(b + 236, 0x63825363);
    uint8_t *o = b + 240; *o++ = 53; *o++ = 1; *o++ = type; if (wanted) o = pong_cell_option(o, 50, wanted); *o++ = 255;
    pong_put_be16(ip + 2, (uint32_t)(o - ip)); return (uint32_t)(o - f);
}
static const uint8_t *option(const uint8_t *f, uint8_t code) { for (const uint8_t *o = f + 282; *o != 255; o += 2 + o[1]) if (*o == code) return o + 2; return NULL; }
static void test_link(void) {
    struct PongCellLink l = pong_cell_link(0x0a010203, 0x08080808, 0x01010101, 1430); uint8_t f[1600], r[PongCellReply]; uint32_t n = 0;
    assert(l.mask == 0xffffff00 && l.router == 0x0a010201);
    for (uint32_t a = 0x0a0100fe; a < 0x0a010203; ++a) { const struct PongCellLink x = pong_cell_link(a, 0, 0, 1500); assert(x.router != a && !((x.router ^ a) & x.mask) && a & ~x.mask && ~(a | x.mask)); }
    assert(pong_cell_frame(&l, f, dhcp(f, 1, 0, 0xffffffff), r, &n) == PongCellAnswer);
    assert(!pong_cell_spent(~0ull, 0) && !pong_cell_spent(4999999999ull, 5000) && pong_cell_spent(5000000000ull, 5000));
    assert(pong_cell_asks_dhcp(f, 38) && !pong_cell_asks_dhcp(f, 37) && !pong_cell_asks_dhcp(r, n));
    assert(n == 342 && option(r, 53)[0] == 2 && pong_be32(r + 42 + 16) == l.address && pong_be32(option(r, 1)) == l.mask && pong_be32(option(r, 3)) == l.router);
    assert(option(r, 6)[-1] == 8 && pong_be32(option(r, 6)) == l.dns1 && pong_be32(option(r, 6) + 4) == l.dns2 && pong_be16(option(r, 26)) == 1430 && checksum(r + 14, 20) == 65535 && r[46] == 0xaa);
    pong_cell_frame(&l, f, dhcp(f, 3, l.address, 0xffffffff), r, &n); assert(option(r, 53)[0] == 5);
    pong_cell_frame(&l, f, dhcp(f, 3, l.address + 1, l.router), r, &n); assert(option(r, 53)[0] == 6 && !option(r, 3));  /* an old lease */
    assert(pong_cell_frame(&l, f, dhcp(f, 7, 0, l.router), r, &n) == PongCellDrop);
    memset(f, 0, 60); memset(f, 0xff, 6); memcpy(f + 6, pong_cell_mac, 6); f[12] = 8; f[13] = 6; pong_put_be32(f + 14, 0x00010800); pong_put_be32(f + 18, 0x06040001); pong_put_be32(f + 28, l.address); pong_put_be32(f + 38, l.router);
    assert(pong_cell_frame(&l, f, 42, r, &n) == PongCellAnswer && n == 42 && r[21] == 2 && pong_be32(r + 28) == l.router && !memcmp(r + 22, pong_cell_router, 6) && !memcmp(r, pong_cell_mac, 6));
    pong_put_be32(f + 38, l.address); assert(pong_cell_frame(&l, f, 42, r, &n) == PongCellDrop); pong_put_be32(f + 38, l.router); pong_put_be32(f + 28, 1); assert(pong_cell_frame(&l, f, 42, r, &n) == PongCellDrop);
    memset(f, 0, 60); memcpy(f, pong_cell_router, 6); f[12] = 8; f[14] = 0x45; f[17] = 30; pong_put_be32(f + 30, 0x08080808);
    assert(pong_cell_frame(&l, f, 60, r, &n) == PongCellForward && n == 30);  /* the frame's padding stays behind */
    assert(pong_cell_frame(&l, f, 43, r, &n) == PongCellDrop); f[0] = 1; assert(pong_cell_frame(&l, f, 60, r, &n) == PongCellDrop); f[0] = 2;
    const uint32_t local[] = {0xe00000fb, 0xffffffff, 0x0a0102ff}; for (int i = 0; i < 3; ++i) { pong_put_be32(f + 30, local[i]); assert(pong_cell_frame(&l, f, 60, r, &n) == PongCellDrop); }
    f[12] = 0x86; f[13] = 0xdd; assert(pong_cell_frame(&l, f, 60, r, &n) == PongCellDrop);
    const struct PongCellLink none = {0}; assert(pong_cell_frame(&none, f, dhcp(f, 1, 0, 0xffffffff), r, &n) == PongCellDrop);
    srand(6);
    for (int i = 0; i < 300000; ++i) { uint32_t size = dhcp(f, 1 + (rand() & 2), rand() & 1 ? l.address : 0, 0xffffffff); for (int k = rand() % 5; k; --k) f[(uint32_t)rand() % size] = (uint8_t)rand(); for (int k = rand() % 3; k; --k) f[282 + rand() % 12] = (uint8_t)rand(); if (rand() & 1) size = (uint32_t)rand() % (size + 1); uint8_t *e = exact(f, size), *a = malloc(PongCellReply); if (pong_cell_frame(&l, e, size, a, &n) == PongCellAnswer) assert(n <= PongCellReply); free(a); free(e); }
}
static void test_gate(void) {  /* no call, SMS or USSD leaves without pong_cell_voice, and no second data session */
    uint8_t m[11] = {0, 7, 0, 0x20, 0, 4, 0, 1, 1, 0, 0}, answer[14];
    assert(pong_host_refused(PongHostVoice, m, 11, false, 0) && pong_host_refused(PongHostWms, m, 11, false, 0) && pong_host_refused(PongHostWms, m, 11, true, 0) && pong_host_refused(PongHostWms, m, 11, true, 1) && !pong_host_refused(PongHostWms, m, 11, false, 2));
    assert(pong_host_refused(PongHostWds, m, 11, true, 0) && !pong_host_refused(3, m, 11, false, 0) && pong_host_refused(3, m, 10, true, 0) && pong_host_refused(3, m, 3, true, 0));
    assert(pong_host_refusal(m, answer) == 14 && answer[0] == 2 && answer[1] == 7 && answer[3] == 0x20 && answer[10] == 1 && answer[12] == 94);
    for (uint32_t i = 0; i < 65536; ++i) {  /* pong_cell_sms=1: the acknowledgement passes, no sending does (0x20, 0x42, 0x59 to 0x5b), nor anything unknown */
        m[3] = (uint8_t)i; m[4] = (uint8_t)(i >> 8);
        const bool no = pong_host_refused(PongHostWms, m, 11, true, 1);
        assert(no || i < 0x59 || i == 0x5c); if (i == 0x37 || i == 0x22) assert(!no); if (i == 0x20 || i == 0x42) assert(no);
    }
    m[3] = 0x20; m[4] = 0;
    assert(pong_host_mode(PongHostDms, m, 11) == -1); m[3] = 0x2e;
    assert(pong_host_mode(PongHostDms, m, 11) == 0 && pong_host_mode(3, m, 11) == -1); m[10] = 1; assert(pong_host_mode(PongHostDms, m, 11) == 1);
}
int main(int argc, char **argv) {
    test_rmtfs(); test_locator(); test_files(argc > 1 ? argv[1] : NULL); test_cell(); test_qmap(); test_link(); test_gate();
    puts("PongModem data tests: PASS");
    return 0;
}
