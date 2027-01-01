/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A fake modem's QRTR packets against drivers/PongModem/PongModemServices.h. */
#include "../drivers/PongModem/PongModemServices.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static uint8_t sent[128];
static uint32_t sent_bytes, sends;
static int refuse;
static int fake_send(void *c, const uint8_t *d, uint32_t n) { (void)c; if (refuse) return -1; assert(n && n <= sizeof sent); memcpy(sent, d, n); sent_bytes = n; sends++; return 0; }
/* From an exact-size heap copy, so ASan sees any read past the end. */
static void input(struct PongModemServices *s, const uint8_t *d, uint32_t n) { uint8_t *p = malloc(n ? n : 1); memcpy(p, d, n); pong_modem_input(s, p, n); free(p); }
static uint32_t control(uint8_t *o, int v3, uint32_t type, uint32_t service, uint32_t instance, uint32_t port, uint32_t size) {
    const uint32_t body[5] = {type, service, instance, 0, port}, at = v3 ? 16 : 32;
    memset(o, 0, 64);
    if (v3) { o[0] = 3; o[1] = (uint8_t)type; pong_put32(o + 4, size); o[10] = o[14] = 0xfe; o[11] = o[15] = 0xff; }
    else { const uint32_t h[8] = {1, type, 0, PONG_QRTR_CONTROL, 0, size, 1, PONG_QRTR_CONTROL}; for (int i = 0; i < 8; ++i) pong_put32(o + 4 * i, h[i]); }
    for (int i = 0; i < 5; ++i) pong_put32(o + at + 4 * i, body[i]);
    return at + 20;
}
static uint32_t got_to, got_from, got_bytes;
static void got(void *c, uint32_t to, uint32_t from, const uint8_t *d, uint32_t n) { (void)c; got_to = to; got_from = from; got_bytes = n; for (uint32_t i = 0; i < n; ++i) assert(d[i] == i); }
int main(void) {
    struct PongModemServices s = {.send = fake_send};
    uint8_t p[64];
    for (int v3 = 0; v3 < 2; ++v3) {
        memset(&s, 0, sizeof s); s.send = fake_send; sends = 0;
        refuse = 1; input(&s, p, control(p, v3, PongQrtrHello, 0, 0, 0, 20)); assert(!s.greeted);  /* queue full: answer the next one */
        refuse = 0; input(&s, p, control(p, v3, PongQrtrHello, 0, 0, 0, 20)); input(&s, p, control(p, v3, PongQrtrHello, 0, 0, 0, 20));
        assert(s.greeted && sends == 1 && sent_bytes == 52 && pong_le32(sent + 4) == PongQrtrHello && pong_le32(sent + 28) == PONG_QRTR_CONTROL && pong_le32(sent + 32) == PongQrtrHello);
        input(&s, p, control(p, v3, PongQrtrNewServer, 43, 0x1202, 5, 20));
        input(&s, p, control(p, v3, PongQrtrNewServer, 66, 0xb401, 6, 20));
        input(&s, p, control(p, v3, PongQrtrNewServer, 66, 0xb402, 6, 20));  /* again: updated, not added */
        input(&s, p, control(p, v3, PongQrtrNewServer, 0, 0, 0, 20));
        assert(s.count == 2 && s.at[0].service == 43 && s.at[1].instance == 0xb402 && s.at[1].port == 6);
        input(&s, p, control(p, v3, PongQrtrDelServer, 43, 0x1202, 5, 20)); input(&s, p, control(p, v3, PongQrtrDelServer, 99, 0, 9, 20));
        assert(s.count == 1 && s.at[0].service == 66 && !s.malformed && sends == 1);  /* nothing but the HELLO is ever sent */
        const uint32_t n = control(p, v3, PongQrtrNewServer, 7, 1, 1, 20);
        for (uint32_t cut = 0; cut < n; ++cut) input(&s, p, cut);
        assert(s.count == 1 && s.malformed == n);
        input(&s, p, control(p, v3, PongQrtrNewServer, 7, 1, 1, 19)); input(&s, p, control(p, v3, PongQrtrNewServer, 7, 1, 1, 0xffffffffu));
        assert(s.count == 1 && s.malformed == n + 2);
    }
    /* What we offer follows the HELLO; data is handed over, and answered with RESUME_TX when the modem asks for it. */
    static const struct PongModemOffer offers[] = {{64, 0x101, 1}, {4096, 1, 0x4300}};
    struct PongModemServices one = s;
    memset(&s, 0, sizeof s); s.send = fake_send; s.offers = offers; s.offer_count = 2; s.data = got; sends = 0;
    input(&s, p, control(p, 0, PongQrtrHello, 0, 0, 0, 20));
    assert(sends == 3 && pong_le32(sent + 4) == PongQrtrNewServer && pong_le32(sent + 32) == PongQrtrNewServer && pong_le32(sent + 36) == 4096 && pong_le32(sent + 40) == 1 &&
           pong_le32(sent + 44) == PONG_QRTR_NODE && pong_le32(sent + 48) == 0x4300);
    const uint8_t body[6] = {0, 1, 2, 3, 4, 5}; uint32_t size = pong_qrtr_build(p, sizeof p, PongQrtrData, 9, PONG_QRTR_NODE, 0x4300, body, 6);
    pong_put32(p + 8, 0); input(&s, p, size); assert(got_to == 0x4300 && got_from == 9 && got_bytes == 6 && sends == 3);
    p[16] = 1; input(&s, p, size); assert(sends == 4 && pong_le32(sent + 4) == PongQrtrResumeTx && pong_le32(sent + 12) == 0x4300 && pong_le32(sent + 28) == 9 &&
           pong_le32(sent + 32) == PongQrtrResumeTx && pong_le32(sent + 36) == PONG_QRTR_NODE && pong_le32(sent + 40) == 0x4300);
    got_bytes = 0; pong_put32(p + 8, 5); input(&s, p, size); assert(!got_bytes);  /* another node */
    s = one;
    for (uint32_t i = 0; i < 200; ++i) input(&s, p, control(p, 0, PongQrtrNewServer, 1000 + i, 0, i + 1, 20));
    assert(s.count == PongModemMaxServices && s.dropped == 200 - (PongModemMaxServices - 1));
    srand(1);
    for (int i = 0; i < 200000; ++i) { uint8_t r[64]; for (unsigned k = 0; k < sizeof r; ++k) r[k] = (uint8_t)rand(); r[0] = rand() & 1 ? 1 : 3; if (rand() & 1) r[1] &= 7, r[5] = r[6] = r[7] = 0; input(&s, r, (uint32_t)rand() % 65); assert(s.count <= PongModemMaxServices); }
    puts("PongModem host tests: PASS");
    return 0;
}
