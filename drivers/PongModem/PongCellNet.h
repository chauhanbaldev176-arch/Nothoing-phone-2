// SPDX-License-Identifier: APSL-2.0
// en1, called by the modem's thread alone. A packet is one whole IPv4 packet.
#ifndef PONG_CELL_NET_H
#define PONG_CELL_NET_H
#include <stdint.h>
struct PongCellNetState {
    uint32_t in, out, dropped, arp, dhcp, dhcp_answered;  // frames
    uint32_t ioctls, configd, media, refused;             // interface requests: all, configd's, for the link state; the last one refused
    uint32_t flags, link, taken, configured;              // 1: configd took it as pre-configured; 1: it has an IPv4 address
    uint32_t metered, marks, limit;                       // the options; how often a mark had to be set (2: once each)
    uint64_t bytes_in, bytes_out;                         // IP packets of the modem's
};
extern "C" {
bool pong_cell_net_up(uint32_t address, uint32_t dns1, uint32_t dns2, uint32_t mtu);  // host order; again after a change
void pong_cell_net_down(void);
void pong_cell_net_poll(uint32_t now);  // keeps the marks and the limit, milliseconds
uint32_t pong_cell_net_take(uint8_t *to, uint32_t room);  // the next packet for the modem, 0: none
void pong_cell_net_receive(const uint8_t *ip, uint32_t bytes);
void pong_cell_net_state(struct PongCellNetState *to);
}
#endif
