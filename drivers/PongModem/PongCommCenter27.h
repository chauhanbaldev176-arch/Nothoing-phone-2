// SPDX-License-Identifier: BSD-2-Clause-Patent
// The board side of sdx70/ (QcomSdx70Baseband's CommCenter bridge) on this driver's QRTR, for pong_cell_ui=1: iOS gets the modem's name,
// signal and network from it, with pong_cell_sms SMS and with pong_cell_voice calls (no sound yet). Data stays on en1. Included by PongModem27.cpp; everything here runs on the modem's thread.
#include <libkern/c++/OSMetaClass.h>
#include "PongCommCenterGate.h"
#include "sdx70/commcenter/MarbleSimSlots.h"
#include "sdx70/commcenter/XiguaModemUimPolicy.h"
#include "sdx70/commcenter/XiguaBasebandTx.h"
#include "sdx70/commcenter/XiguaBasebandPorts.h"
#include "sdx70/ims/XiguaImsDcmActivation.h"
#include "sdx70/ims/QcomModemWdsSession.h"

namespace {unsigned cellUi, cellVoice, cellSms;}
extern "C" {
extern kmod_info_t g_kernel_kmod_info;
int coachz_baseband_enabled(void);
void coachz_baseband_configure(int (*)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), int (*)(uint32_t));
void coachz_baseband_new_server(uint32_t, uint32_t, uint32_t, uint32_t);
void coachz_baseband_del_server(uint32_t, uint32_t, uint32_t);
int coachz_baseband_qrtr(uint32_t, uint32_t, uint32_t, const void *, uint32_t);
void coachz_baseband_poll(void);
void coachz_baseband_static_init(void);
extern volatile uint32_t native_xigua_call_ui[16], native_xigua_end_last[3];
void xigua_baseband_control_context(uint64_t, unsigned, uint64_t);
// The bridge's switches and counters, which its own transport defines. The first word turns a part on: only the network state (nas) and
// the SIM slots are, and voice and IMS by option (start()); its data sessions (data, wds, dds, link) stay off. Modem reset (abp) must be on:
// without its "reset detected" notice iOS's old crash watcher outlives a restart, its cancellation reads as a crash, and iOS restarts the modem forever.
volatile int32_t native_xigua_nas[16] = {1}, native_xigua_nas2[16] = {1}, native_xigua_sim_slots[48] = {1}, native_xigua_uim[12], native_xigua_nas_routes[2][12];
volatile uint32_t native_xigua_abp[24] = {1}, native_xigua_data[24], native_xigua_dds[24], native_xigua_timers[16], native_xigua_wan[32], native_xigua_voice_events[12],
    native_xigua_voice_events2[12];
volatile int32_t native_xigua_auto[8], native_xigua_ims[36], native_xigua_dcm[20], native_xigua_link[32], native_xigua_lte[8], native_xigua_packets[20], native_xigua_pref[8],
    native_xigua_recheck[20], native_xigua_reinsert[20], native_xigua_service[28], native_xigua_voice[40], native_xigua_voice2[40], native_xigua_wds[32],
    native_xigua_bbfw[8], native_radio_status[4][8], native_ipa_init[20], native_ipa_complete[18];
volatile uint64_t marble_system_sleep[24];
void marble_cell_config_set(const struct MarbleCellConfig *) {}
void marble_voice_demand(uint64_t) {}
volatile unsigned pong_call_busy;  // a call rings or talks now; the count in native_xigua_voice[24] keeps ended ones
void marble_voice_occupied(bool busy) {pong_call_busy=busy;}
void marble_wan_publication(unsigned) {}
void coachz_modem_data_receiver(void (*)(uint32_t, const uint8_t *, uint32_t, uint32_t)) {}
unsigned xigua_baseband_tx_capacity(void) {return 0;}  // pdp_ip0..3 carry nothing
int xigua_baseband_tx_batch(uint32_t, const XiguaBasebandTxPacket *, unsigned) {return ENETDOWN;}
void xigua_baseband_tx_kick(void) {wake(kEvSend);}
}

namespace commcenter {
constexpr uint32_t kRadioPort = 0x4180, kCardPort = kRadioPort + 1;  // free beside the bridge's 0x4100..0x417f; the slots use kRadioPort + 5
static_assert(PongPortTftp + PongTftpSessions < 0x4311, "QRTR ports overlap");
static_assert(XIGUA_BB_QMUX_PORT_BASE + XIGUA_BB_QMUX_WIDE_CLIENTS <= kRadioPort && kRadioPort + 5 < PongPortCell, "QRTR ports overlap");
constexpr uint32_t QCOM_QRTR_DATA = PongQrtrData;
struct RadioPeer {uint32_t node, port;} radioPeers[4];  // 1: the card service, 3: WDS
uint32_t gRemoteNode, gTxCount;
uint64_t xiguaEpoch;
bool up, xiguaAdmitted, hostOff, cardWaiting, cardChanged;
uint16_t cardTxn;
uint32_t cardNext, cardDeadline, refusals, smsRefusals, smsSent, smsIn, announced;
decltype(services.at) known;
uint32_t mft_ms() {return milliseconds();}
int qrtrEmit(uint32_t, uint32_t from, uint32_t node, uint32_t port, const uint8_t *data, uint32_t n) {return qrtrData(from, node, port, data, n);}
#include "sdx70/commcenter/MarbleSimSlots.inc"
int endClient(uint32_t port);
// The bearer of the modem's own IMS (calls and SMS over 4G and 5G): it asks here for the IMS session, and uses it itself.
constexpr uint32_t kImsDcmPort = 0x4006, QCOM_QRTR_PORT_CTRL = PONG_QRTR_CONTROL, QCOM_QRTR_NODE_BROADCAST = 0xffffffff;
void basebandQrtrDelClient(uint32_t port) {endClient(port);}
#include "sdx70/ims/QcomImsBearer.inc"

int send(uint32_t from, uint32_t node, uint32_t port, const void *data, uint32_t n) {
    const auto *p = static_cast<const uint8_t *>(data);
    uint32_t service = 0;
    for (uint32_t i = 0; i < services.count && !service; ++i)
        if (services.at[i].node == node && services.at[i].port == port) service = services.at[i].service;
    if (!service) return -EPIPE;
    const bool sending = service == PongHostWms && pong_host_whole(p, n) && !pong_host_receives(p[3] | uint32_t(p[4]) << 8);
    if (pong_host_refused(service, p, n, cellVoice, cellSms)) {
        uint8_t answer[14];
        refusals++;
        if (sending) smsRefusals++;
        if (pong_host_whole(p, n) && !p[0]) coachz_baseband_qrtr(from, node, port, answer, pong_host_refusal(p, answer));
        return 0;
    }
    if (packetCount + 8 > kPackets) return -EAGAIN;  // room for the file and IPA answers
    const int rc = qrtrData(from, node, port, p, n) ? -EAGAIN : 0, mode = pong_host_mode(service, p, n);
    if (!rc && sending && (p[3] | uint32_t(p[4]) << 8) == 0x20) smsSent++;  // RAW_SEND
    if (!rc && mode >= 0) hostOff = mode != 0;
    return rc;
}
int endClient(uint32_t port) {
    if (packetCount + 8 > kPackets) return -EAGAIN;
    const uint32_t words[4] = {PONG_QRTR_NODE, port};
    pong_modem_control(&services, PongQrtrDelClient, port, services.modem_node, PONG_QRTR_CONTROL, words);
    return 0;
}
bool imsWanted() {return cellUi && (cellVoice || cellSms);}
void start() {
    if (!cellUi || !coachz_baseband_enabled()) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    coachz_baseband_static_init();
    native_xigua_dcm[0] = native_xigua_ims[0] = native_xigua_ims2[0] = imsWanted();
    volatile int32_t *const lines[] = {native_xigua_voice, native_xigua_voice2};
    for (auto *v : lines) {
        v[0] = v[36] = cellVoice != 0;
        for (unsigned i = 7; i < 28; ++i) v[i] = -1;
        v[37] = -1;
    }
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return;
    coachz_baseband_configure(send, endClient);
    up = xiguaAdmitted = true;
}
void end() {
    if (!up) return;
    for (uint32_t i = 0; i < announced; ++i) coachz_baseband_del_server(known[i].service, known[i].node, known[i].port);
    announced = 0;
    xiguaAdmitted = false;
    xigua_baseband_control_context(++xiguaEpoch, 0, 0);
    msReset();
}
void card(uint32_t node, uint32_t port, const uint8_t *p, uint32_t n) {
    uint32_t values[5];
    QmStatus u = {};
    if (!cardWaiting || node != radioPeers[1].node || port != radioPeers[1].port) return;
    const int rc = marble_radio_decode(1, cardTxn, p, n, values);
    if (rc == -2) return;
    cardWaiting = false;
    if (!rc && marble_uim_view(p, n, &u, nullptr)) msSample(u);
    else msDropCards();
}
// True: the data is for the bridge or for its SIM slots.
bool input(uint32_t to, uint32_t from, const uint8_t *data, uint32_t n) {
    if (!up) return false;
    if (to == kImsDcmPort || (to >= qcomIms::firstPort && to <= qcomIms::lastPort)) {
        QmQrtrQmiMessage m;
        if (to != kImsDcmPort) qcomIms::receive(to, services.modem_node, from, data, n);
        else if (marbleQmiView(data, n, m) && m.type == QM_ROUTER_QMI_REQUEST) qcomIms::request(services.modem_node, from, m);
        return true;
    }
    if (to < XIGUA_BB_QMUX_PORT_BASE || to >= PongPortCell) return false;
    if (to == kCardPort) card(services.modem_node, from, data, n);
    else if (to == kSimPort) msReply(services.modem_node, from, data, n);
    else {
        if (n >= 7 && data[0] == 4 && data[3] == 1 && !data[4] && cellFind(nullptr, PongHostWms).port == from) smsIn++;  // MT message, once per client
        coachz_baseband_qrtr(to, services.modem_node, from, data, n);
    }
    return true;
}
void poll(uint32_t now) {
    if (!up || !services.greeted) return;
    gRemoteNode = services.modem_node;
    gTxCount = packetCount;
    if (!xiguaEpoch) xigua_baseband_control_context(++xiguaEpoch, 1, 0);
    // The bridge gets the difference to what it was told: first what went, then what came.
    for (uint32_t i = 0; i < announced;) {
        uint32_t j = 0;
        while (j < services.count && memcmp(&services.at[j], &known[i], sizeof known[i])) j++;
        if (j < services.count) {i++; continue;}
        coachz_baseband_del_server(known[i].service, known[i].node, known[i].port);
        known[i] = known[--announced];
    }
    for (uint32_t i = 0; i < services.count; ++i) {
        uint32_t j = 0;
        while (j < announced && memcmp(&services.at[i], &known[j], sizeof known[j])) j++;
        if (j < announced || announced == PongModemMaxServices) continue;
        known[announced++] = services.at[i];
        coachz_baseband_new_server(services.at[i].service, services.at[i].instance, services.at[i].node, services.at[i].port);
    }
    const PongCellPeer uim = cellFind(nullptr, 11);
    if (uim.port != radioPeers[1].port || uim.node != radioPeers[1].node) {radioPeers[1] = {uim.node, uim.port}; cardWaiting = false; cardNext = now; msReset();}
    if (cardWaiting && int32_t(now - cardDeadline) >= 0) {cardWaiting = false; msDropCards();}
    if (uim.port && !cardWaiting && (cardChanged || int32_t(now - cardNext) >= 0)) {
        if (!++cardTxn) ++cardTxn;
        const uint8_t request[7] = {0, uint8_t(cardTxn), uint8_t(cardTxn >> 8), 0x2f};  // Get Card Status
        cardChanged = false;
        cardNext = now + (ms.cards.readyMask ? 10000 : 2000);
        cardDeadline = now + 5000;
        cardWaiting = !qrtrData(kCardPort, uim.node, uim.port, request, sizeof request);
    }
    msPoll();
    const PongCellPeer wds = cellFind(nullptr, PongHostWds);
    radioPeers[3] = {wds.node, wds.port};
    native_xigua_wds[1] = cell.port_set;  // en1's client opened the data port and set its format
    native_xigua_dcm[1] = native_xigua_dcm[0] && wds.port;
    if (native_xigua_ims[0]) qcomIms::poll();
    coachz_baseband_poll();
}
}  // namespace commcenter
extern "C" void marble_uim_changed(const uint8_t *, unsigned) {commcenter::cardChanged = true;}
