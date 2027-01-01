/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The modem's QRTR side: answers its HELLO, records the servers it announces, announces the services the caller offers and hands
 * over the data sent to them. Host-tested (tests/test_pong_modem.c). */
#ifndef PONG_MODEM_SERVICES_H
#define PONG_MODEM_SERVICES_H
#include "../PongSensors/PongQrtr.h"

enum { PongModemMaxServices = 128 };
struct PongModemOffer { uint32_t service, instance, port; };
struct PongModemServices {
    int (*send)(void *context, const uint8_t *data, uint32_t length);  /* one QRTR datagram; 0 when queued */
    void *context;
    struct { uint32_t service, instance, node, port; } at[PongModemMaxServices];
    uint32_t count, dropped, malformed, unsent;
    bool greeted;
    uint32_t modem_node;  /* the HELLO's sender */
    const struct PongModemOffer *offers;
    uint32_t offer_count;
    void (*data)(void *context, uint32_t to, uint32_t from, const uint8_t *data, uint32_t length);  /* ports: ours, the modem's */
};

static inline void pong_modem_control(struct PongModemServices *s, uint32_t type, uint32_t from, uint32_t node, uint32_t port, const uint32_t words[4]) {
    uint8_t body[20], out[52];
    pong_put32(body, type);
    for (unsigned i = 0; i < 4; ++i) pong_put32(body + 4 + 4 * i, words[i]);
    if (s->send(s->context, out, pong_qrtr_build(out, sizeof out, type, from, node, port, body, sizeof body))) s->unsent++;
}

static inline void pong_modem_input(struct PongModemServices *s, const uint8_t *data, uint32_t length) {
    struct PongQrtrPacket p;
    if (!pong_qrtr_parse(data, length, &p)) { s->malformed++; return; }
    if (p.type == PongQrtrHello) {
        const uint8_t hello[20] = {PongQrtrHello};
        uint8_t out[52];
        if (s->greeted) return;
        const uint32_t n = pong_qrtr_build(out, sizeof out, PongQrtrHello, PONG_QRTR_CONTROL, p.node, PONG_QRTR_CONTROL, hello, sizeof hello);
        s->greeted = !s->send(s->context, out, n);
        s->modem_node = p.node;
        for (uint32_t i = 0; s->greeted && i < s->offer_count; ++i) {
            const uint32_t words[4] = {s->offers[i].service, s->offers[i].instance, PONG_QRTR_NODE, s->offers[i].port};
            pong_modem_control(s, PongQrtrNewServer, PONG_QRTR_CONTROL, p.node, PONG_QRTR_CONTROL, words);
        }
        return;
    }
    if (p.type == PongQrtrData && s->data) {
        const uint32_t words[4] = {PONG_QRTR_NODE, p.to};
        if (s->greeted && p.node == s->modem_node) s->data(s->context, p.to, p.port, p.data, p.size);
        if (p.confirm) pong_modem_control(s, PongQrtrResumeTx, p.to, p.node, p.port, words);  /* it holds its next packets back until then */
        return;
    }
    if (p.type != PongQrtrNewServer && p.type != PongQrtrDelServer) return;
    if (p.size < 20) { s->malformed++; return; }
    const uint32_t service = pong_le32(p.data + 4), instance = pong_le32(p.data + 8), node = pong_le32(p.data + 12), port = pong_le32(p.data + 16);
    uint32_t i = 0;
    if (!service) return;  /* the end of a lookup */
    while (i < s->count && (s->at[i].service != service || s->at[i].node != node || s->at[i].port != port)) i++;
    if (p.type == PongQrtrDelServer) {
        if (i < s->count) { s->at[i] = s->at[s->count - 1]; s->count--; }
    } else if (i < s->count) {
        s->at[i].instance = instance;
    } else if (s->count == PongModemMaxServices) {
        s->dropped++;
    } else {
        s->at[i].service = service; s->at[i].instance = instance; s->at[i].node = node; s->at[i].port = port;
        s->count++;
    }
}
#endif
