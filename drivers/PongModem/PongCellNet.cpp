// SPDX-License-Identifier: APSL-2.0
// en1: the modem's data session as an interface iOS gets its address, route and DNS from by DHCP, as it does on Wi-Fi's en0
// (DitingWifi/DitingWifiNet.cpp, whose way of making an interface this follows). It appears with the first session.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <sys/kern_event.h>
#include <sys/kpi_socket.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/if_ether.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <net/if_types.h>
#if defined(DITING_GUEST_24B156) && defined(XNU_KERNEL_PRIVATE)
#undef XNU_KERNEL_PRIVATE
#include <sys/mbuf.h>
#define XNU_KERNEL_PRIVATE 1
#else
#include <sys/mbuf.h>
#endif
#include <sys/systm.h>
#include "PongCell.h"
#include "PongCellNet.h"
extern "C" int diting_kev_post(struct kev_msg *) __asm__("_kev_post_msg");

namespace {
enum : uint32_t { kPacket = 1500, kPackets = 64, kFrame = 14 + kPacket };
struct Packet {uint32_t bytes; uint8_t data[kPacket];};
ifnet_t gIf;
IOLock *gLock;
Packet *gQueue;                 // kPackets, on their way to the modem
uint32_t gHead, gCount;
PongCellLink gLink;
PongCellNetState gState;
IOService *gService;
uint32_t gMetered, gLimit;  // pong_cell_metered, pong_cell_mb

void deliver(const uint8_t *frame, uint32_t length) {
    // Two bytes ahead of the Ethernet header put the IP header on a 4-byte boundary.
    mbuf_t m = nullptr;
    if (mbuf_allocpacket(MBUF_DONTWAIT, length + 2, nullptr, &m) || !m) {gState.dropped++; return;}
    uint32_t done = 0;
    for (mbuf_t n = m; n; n = mbuf_next(n)) {
        size_t room = mbuf_maxlen(n) - mbuf_leadingspace(n);
        if (n == m) {if (room < 16) break; mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + mbuf_leadingspace(n) + 2, 0); room -= 2;}
        const size_t take = length - done < room ? length - done : room;
        memcpy(mbuf_data(n), frame + done, take);
        mbuf_setlen(n, take);
        done += uint32_t(take);
    }
    if (done != length) {gState.dropped++; mbuf_freem(m); return;}
    mbuf_pkthdr_setlen(m, length);
    mbuf_pkthdr_setrcvif(m, gIf);
    mbuf_pkthdr_setheader(m, mbuf_data(m));
    mbuf_adj(m, 14);  // the stack wants the Ethernet header apart from the payload
    bpf_tap_in(gIf, DLT_EN10MB, m, const_cast<uint8_t *>(frame), 14);
    struct ifnet_stat_increment_param more = {};
    more.packets_in = 1; more.bytes_in = length;
    if (ifnet_input(gIf, m, &more)) gState.dropped++; else gState.in++;
}
errno_t output(ifnet_t, mbuf_t m) {
    uint8_t frame[kFrame], reply[PongCellReply];
    const size_t length = mbuf_pkthdr_len(m);
    uint32_t bytes = 0;
    PongCellVerdict what = PongCellDrop;
    if (length >= 14 && length <= sizeof frame && !mbuf_copydata(m, 0, length, frame)) {
        gState.arp += pong_be16(frame + 12) == 0x0806;
        const bool dhcp = pong_cell_asks_dhcp(frame, uint32_t(length));
        IOLockLock(gLock);
        what = pong_cell_frame(&gLink, frame, uint32_t(length), reply, &bytes);
        if (what == PongCellForward && gCount == kPackets) what = PongCellDrop;
        if (what == PongCellForward) {
            Packet &p = gQueue[(gHead + gCount++) % kPackets];
            p.bytes = bytes;
            memcpy(p.data, frame + 14, bytes);
            gState.bytes_out += bytes;
        }
        IOLockUnlock(gLock);
        gState.dhcp += dhcp;
        gState.dhcp_answered += dhcp && what == PongCellAnswer;
    }
    if (what == PongCellDrop) gState.dropped++;
    else {
        bpf_tap_out(gIf, DLT_EN10MB, m, nullptr, 0);
        ifnet_stat_increment_out(gIf, 1, uint32_t(length), 0);
        gState.out++;
    }
    mbuf_freem(m);
    if (what == PongCellAnswer) deliver(reply, bytes);
    return 0;
}
errno_t control(ifnet_t, unsigned long command, void *data) {
    char caller[16] = {};
    proc_selfname(caller, sizeof caller);
    gState.ioctls++;
    gState.configd += !strncmp(caller, "configd", sizeof caller);
    switch (command) {
    case SIOCGIFMEDIA: {
        gState.media++;
        auto *m = static_cast<struct ifmediareq *>(data);
        const int medium = IFM_ETHER | IFM_AUTO, room = m->ifm_count;
        m->ifm_current = m->ifm_active = medium;
        m->ifm_mask = 0;
        m->ifm_status = IFM_AVALID | (gLink.address ? IFM_ACTIVE : 0);
        m->ifm_count = 1;
        return room > 0 && m->ifm_ulist ? copyout(&medium, (user_addr_t)m->ifm_ulist, sizeof medium) : 0;
    }
    case SIOCSIFFLAGS: case SIOCSIFMTU: case SIOCADDMULTI: case SIOCDELMULTI: case SIOCSIFADDR: case SIOCSIFMEDIA: case SIOCDIFADDR: return 0;
    default: gState.refused = uint32_t(command); return EOPNOTSUPP;
    }
}
void event(ifnet_t, const struct kev_msg *) {}

void postLink(bool up) {
    ifnet_set_flags(gIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
    struct {struct net_event_data data;} payload = {};
    payload.data.if_family = IFNET_FAMILY_ETHERNET;
    payload.data.if_unit = 1;
    strlcpy(payload.data.if_name, "en", sizeof payload.data.if_name);
    struct kev_msg message = {};
    message.vendor_code = KEV_VENDOR_APPLE; message.kev_class = KEV_NETWORK_CLASS; message.kev_subclass = KEV_DL_SUBCLASS;
    message.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
    message.dv[0].data_length = sizeof payload; message.dv[0].data_ptr = &payload;
    diting_kev_post(&message);
}
// Mobile data costs money: marked expensive and constrained (Low Data Mode), iOS holds back its own downloads. The interface's requests
// are the only way that also tells the running clients. False: en1 is not marked. Again after somebody took a mark away.
bool mark() {
    static const unsigned long marks[2][2] = {{SIOCGIFEXPENSIVE, SIOCSIFEXPENSIVE}, {SIOCGIFCONSTRAINED, SIOCSIFCONSTRAINED}};
    socket_t s = nullptr;
    if (!gMetered) return true;
    errno_t e = sock_socket(AF_INET, SOCK_DGRAM, 0, nullptr, nullptr, &s);
    if (!e) {
        for (const auto &one : marks) {
            struct ifreq r = {};
            strlcpy(r.ifr_name, "en1", sizeof r.ifr_name);
            if ((e = sock_ioctl(s, one[0], &r))) break;
            if (r.ifr_intval) continue;
            r.ifr_intval = 1;
            if ((e = sock_ioctl(s, one[1], &r))) break;
            gState.marks++;
        }
        sock_close(s);
    }
    if (e) IOLog("PongModem: en1: not marked as metered (%d), so not used; without pong_cell_metered=1 it is\n", e);
    return !e;
}
// What the network configuration lists interfaces by. The class is DitingWifiNet's.
bool publish() {
    OSObject *object = OSMetaClass::allocClassWithName("IONetworkInterface");
    IOService *service = OSDynamicCast(IOService, object), *platform = IOService::getPlatform();
    if (!service || !platform || !service->init()) {OSSafeReleaseNULL(object); return false;}
    service->setProperty("IOInterfaceName", "en1");
    service->setProperty("BSD Name", "en1");
    service->setProperty("IOInterfaceNamePrefix", "en");
    service->setProperty("IOInterfaceUnit", 1, 32);
    service->setProperty("IOInterfaceType", IFT_ETHER, 32);
    service->setProperty("IOMACAddress", const_cast<uint8_t *>(pong_cell_mac), 6);
    service->setProperty("IOBuiltin", true);
    // iOS makes network services for new interfaces on its first boot only. For a built-in interface with this property its configd adds
    // one with DHCP whenever the interface appears (InterfaceNamer's "pre-configured"), after Wi-Fi in the order and never saved.
    service->setProperty("HiddenConfiguration", true);
    service->setName("PongCell");
    if (!service->attach(platform)) {service->release(); return false;}
    if (!service->start(platform)) {service->detach(platform); service->release(); return false;}
    service->registerService();
    gService = service;
    return true;
}
bool attach() {
    static const uint8_t everyone[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    if (gIf) return true;
    PE_parse_boot_argn("pong_cell_metered", &gMetered, sizeof gMetered);
    PE_parse_boot_argn("pong_cell_mb", &gLimit, sizeof gLimit);
    if (!gLock) gLock = IOLockAlloc();
    if (!gQueue) gQueue = static_cast<Packet *>(IOMallocData(sizeof(Packet) * kPackets));
    if (!gLock || !gQueue) return false;
    struct ifnet_init_eparams p = {};
    p.ver = IFNET_INIT_CURRENT_VERSION; p.len = sizeof p; p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "en"; p.unit = 1; p.family = IFNET_FAMILY_ETHERNET; p.type = IFT_ETHER;
    p.output = output; p.demux = ether_demux; p.add_proto = ether_add_proto; p.del_proto = ether_del_proto; p.check_multi = ether_check_multi;
    p.framer = ether_frameout; p.ioctl = control; p.event = event; p.broadcast_addr = everyone; p.broadcast_len = 6;
    ifnet_t made = nullptr;
    errno_t e = ifnet_allocate_extended(&p, &made);
    if (e || !made) {IOLog("PongModem: en1: not allocated (%d)\n", e); return false;}
    ifnet_set_mtu(made, 1500);
    ifnet_set_flags(made, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff);
    ifnet_set_hdrlen(made, 14);
    ifnet_set_addrlen(made, 6);
    if ((e = ifnet_attach(made, nullptr))) {IOLog("PongModem: en1: not attached (%d)\n", e); ifnet_release(made); return false;}
    ifnet_set_lladdr(made, pong_cell_mac, 6);
    if ((e = bpf_attach(made, DLT_EN10MB, 14, nullptr, nullptr))) IOLog("PongModem: en1: no packet filter, so no DHCP (%d)\n", e);
    gIf = made;
    ifnet_set_flags(made, IFF_UP, IFF_UP);
    if (!publish()) IOLog("PongModem: en1: no registry entry\n");
    return true;
}
}  // namespace

extern "C" bool pong_cell_net_up(uint32_t address, uint32_t dns1, uint32_t dns2, uint32_t mtu) {
    if (!attach() || pong_cell_spent(gState.bytes_in + gState.bytes_out, gLimit) || !mark()) return false;
    ifnet_set_mtu(gIf, mtu);
    IOLockLock(gLock);
    gLink = pong_cell_link(address, dns1, dns2, mtu);
    gCount = 0;
    IOLockUnlock(gLock);
    postLink(true);
    return true;
}
extern "C" void pong_cell_net_down(void) {
    if (!gIf || !gLink.address) return;
    IOLockLock(gLock);
    gLink = {};
    gCount = 0;
    IOLockUnlock(gLock);
    postLink(false);
}
extern "C" void pong_cell_net_poll(uint32_t now) {
    static uint32_t marked;
    if (!gIf || !gLink.address) return;
    if (pong_cell_spent(gState.bytes_in + gState.bytes_out, gLimit)) {
        IOLog("PongModem: en1: pong_cell_mb=%u is used up, the link is down until a restart\n", gLimit);
        pong_cell_net_down();
    } else if (now - marked >= 1000) {
        marked = now;
        if (!mark()) pong_cell_net_down();
    }
}
extern "C" uint32_t pong_cell_net_take(uint8_t *to, uint32_t room) {
    uint32_t bytes = 0;
    if (!gIf) return 0;
    IOLockLock(gLock);
    if (gCount) {
        const Packet &p = gQueue[gHead];
        if (p.bytes <= room) {bytes = p.bytes; memcpy(to, p.data, bytes);}
        gHead = (gHead + 1) % kPackets;
        --gCount;
    }
    IOLockUnlock(gLock);
    return bytes;
}
extern "C" void pong_cell_net_receive(const uint8_t *ip, uint32_t bytes) {
    uint8_t frame[kFrame];
    gState.bytes_in += bytes;  // paid for, wanted or not
    if (!gIf || !gLink.address || bytes > kPacket) return;
    memcpy(frame, pong_cell_mac, 6);
    memcpy(frame + 6, pong_cell_router, 6);
    pong_put_be16(frame + 12, 0x0800);
    memcpy(frame + 14, ip, bytes);
    deliver(frame, 14 + bytes);
}
extern "C" void pong_cell_net_state(PongCellNetState *to) {
    *to = gState;
    if (!gIf) return;
    to->flags = ifnet_flags(gIf);
    to->metered = gMetered;
    to->limit = gLimit;
    to->link = gLink.address != 0;
    // configd's InterfaceNamer asks to be told about an interface it took as pre-configured; nothing else is known to do so.
    to->taken = gService && gService->getProperty(gIOGeneralInterest);
    ifaddr_t *list = nullptr;
    if (!ifnet_get_address_list_family(gIf, &list, AF_INET) && list) {
        to->configured = list[0] != nullptr;
        ifnet_free_address_list(list);
    }
}
