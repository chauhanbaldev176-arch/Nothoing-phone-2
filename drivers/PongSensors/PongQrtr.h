/* SPDX-License-Identifier: APSL-2.0 */
/* QRTR datagrams (Qualcomm IPC router) as they travel on a GLINK "IPCRTR" channel. Shapes adapted from edge30-port's
 * kernel/drivers/board/qrtr_frame.h. No XNU dependency, no allocation. No length in a received packet is trusted. */
#ifndef PONG_QRTR_H
#define PONG_QRTR_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { PongQrtrData = 1, PongQrtrHello = 2, PongQrtrBye = 3, PongQrtrNewServer = 4, PongQrtrDelServer = 5, PongQrtrDelClient = 6, PongQrtrResumeTx = 7 };
#define PONG_QRTR_CONTROL 0xfffffffeu
#define PONG_QRTR_NODE 1u

static inline uint32_t pong_le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void pong_put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }

/* A version 1 datagram from our node; returns its padded length, 0 when it does not fit. */
static inline uint32_t pong_qrtr_build(uint8_t *out, uint32_t room, uint32_t type, uint32_t from, uint32_t node, uint32_t port,
                                       const uint8_t *data, uint32_t n) {
    const uint32_t header[8] = {1, type, PONG_QRTR_NODE, from, 0, n, node, port};
    if (room < 32 || n > ((room - 32) & ~3u)) return 0;
    const uint32_t total = 32 + ((n + 3) & ~3u);
    memset(out, 0, total);
    for (unsigned i = 0; i < 8; ++i) pong_put32(out + 4 * i, header[i]);
    memcpy(out + 32, data, n);
    return total;
}

struct PongQrtrPacket { uint32_t type, node, port, to, confirm, size; const uint8_t *data; };
/* Version 1 and 3 headers. */
static inline bool pong_qrtr_parse(const uint8_t *data, uint32_t length, struct PongQrtrPacket *p) {
    uint32_t at;
    if (length >= 32 && data[0] == 1) {
        p->type = pong_le32(data + 4); p->node = pong_le32(data + 8); p->port = pong_le32(data + 12); p->confirm = pong_le32(data + 16);
        p->size = pong_le32(data + 20); p->to = pong_le32(data + 28); at = 32;
    } else if (length >= 16 && data[0] == 3) {
        p->type = data[1]; p->confirm = data[2] & 1; at = 16u + data[3]; p->size = pong_le32(data + 4);
        p->node = data[8] | (uint32_t)data[9] << 8; p->port = data[10] | (uint32_t)data[11] << 8; p->to = data[14] | (uint32_t)data[15] << 8;
        if (p->port == 0xfffe) p->port = PONG_QRTR_CONTROL;
        if (p->to == 0xfffe) p->to = PONG_QRTR_CONTROL;
    } else return false;
    if (at > length || p->size > length - at) return false;
    p->data = data + at;
    return true;
}
#endif
