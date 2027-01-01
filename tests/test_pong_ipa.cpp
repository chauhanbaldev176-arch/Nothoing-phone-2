// SPDX-License-Identifier: BSD-2-Clause-Patent
// drivers/PongModem/PongIpa27.h against a fake IPA: bring-up, the agreement with the modem, packets through rings that wrap, and faults.
// The fake does what UniXNU_marble's driver relies on; it does not prove that pong's IPA does the same.
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <vector>
#include "../drivers/PongModem/PongIpa.h"
#include "../drivers/PongModem/PongModemClients.h"

// ---- the kernel's part, stubbed ----
struct Window {uint8_t *va;};
struct Image {struct {int x;} mdt;};
struct ScmResult {int64_t x0; uint64_t x1;};
struct QcomRpmhResource {uint32_t address;};
struct ArmSmmu4KRange {uint64_t iova, physical, bytes; unsigned rights, shared, attribute;};
enum {ArmSmmu4KRead = 1, ArmSmmu4KWrite = 2, QCOM_SCM_PAS_AUTH_AND_RESET = 5};
enum {PongPortIpa = 0x4002, PongPortIpaClient};
constexpr uint64_t kSmem = 0x80900000;
constexpr size_t kCmdDbSize = 4096;
constexpr int kRpmhConsumer = 1;
static Image gDtbImage;
static int gSmem, gPart;
static uint32_t smemWords[PONG_IPA_SMEM_BYTES / 4];
static Window gSmemW = {reinterpret_cast<uint8_t *>(smemWords)};
static struct {uint32_t modem_node;} services;
static uint32_t packetCount;
static std::vector<uint8_t> config(PONG_IPA_CONFIG_BYTES), gsi(PONG_IPA_GSI_BYTES);
static uint8_t *arena;
static uint32_t faultBank[64];
static bool clockOn, clockMissing, smemUsed, stuck, wrongEvent;
static int firmware;
static void barrier() {}
static void IOLog(const char *, ...) {}
static void IODelay(unsigned) {}
static void IOSleep(unsigned) {}
static void *IOMallocData(size_t n) {return malloc(n);}
static void *IOMallocZeroData(size_t n) {return calloc(1, n);}
static void IOFreeData(void *p, size_t) {free(p);}
static bool readCmdDb(uint8_t *) {return true;}
static int qcom_cmd_db_find(const uint8_t *, size_t, const char *name, QcomRpmhResource *r) {assert(!strcmp(name, "IP0")); r->address = 0x50030; return clockMissing;}
static bool diting_rpmh_consumer_vote_many(int, const uint32_t *a, const uint32_t *v, unsigned n) {assert(*a == 0x50030 && *v == 0x60000001 && n == 1); return clockOn = true;}
static bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    w.va = base == PONG_IPA_CONFIG ? config.data() : gsi.data();
    assert((base == PONG_IPA_CONFIG && size == config.size()) || (base == PONG_IPA_GSI && size == gsi.size()));
    return true;
}
static int openImage(Image &, const char *name) {assert(!strcmp(name, "ipa_fws.mbn")); return firmware;}
static uint64_t qcom_mdt_span(const void *) {return 0x9000;}
static int authenticatePas(Image &, uint32_t pas, uint64_t meta, uint64_t, uint64_t base) {assert(pas == 15 && meta == 0x8b900000 && base == 0x8b910000); return 0;}
static int loadSegments(Image &, uint64_t base, uint64_t) {assert(base == 0x8b910000); return 0;}
static void release(Image &) {}
static uint32_t qcom_scm_args(unsigned, unsigned, unsigned, unsigned) {return 0;}
static ScmResult scm(uint32_t command, uint32_t, uint64_t pas, uint64_t, uint64_t) {assert(command == 5 && pas == 15); gsi[MGStatus] |= 1; return {0, 0};}
static bool scmOk(const ScmResult &r) {return !r.x0 && !r.x1;}
static bool lockSmem() {return true;}
static void unlockSmem() {}
static int qcom_smem_alloc(int *, int *, uint32_t item, uint32_t bytes) {assert(item == 497 && bytes == 0x9000); return smemUsed;}
static volatile uint8_t *item(uint32_t, uint32_t *bytes) {*bytes = PONG_IPA_SMEM_BYTES; return gSmemW.va;}
static void *pongContiguous(size_t n, uint64_t *physical) {arena = static_cast<uint8_t *>(aligned_alloc(4096, n)); memset(arena, 0, n); *physical = 0x90000000; return arena;}
static const char *pongSmmuMap(uint16_t stream, const ArmSmmu4KRange *r, unsigned n, uint64_t end, volatile uint8_t **bank) {
    assert(stream == 0x5c0 && n == 3 && end == r[2].iova + r[2].bytes && r[1].physical == 0x90000000);
    for (unsigned i = 0; i < n; ++i) assert(!((r[i].iova | r[i].physical | r[i].bytes) & 4095) && (!i || r[i].iova >= r[i - 1].iova + r[i - 1].bytes));
    *bank = reinterpret_cast<uint8_t *>(faultBank);
    return nullptr;
}
static struct Sent {uint32_t from, port; std::vector<uint8_t> data;} lastSent;
static unsigned sends;
static int qrtrData(uint32_t from, uint32_t, uint32_t port, const uint8_t *data, uint32_t n) {lastSent = {from, port, {data, data + n}}; ++sends; return 0;}
static std::deque<std::vector<uint8_t>> toModem, fromModem;
static bool netDown, silent;
static uint32_t clock27;
static uint32_t milliseconds() {return clock27;}
static uint32_t pong_cell_net_take(uint8_t *to, uint32_t room) {
    if (toModem.empty()) return 0;
    const auto p = toModem.front(); toModem.pop_front();
    assert(p.size() <= room); memcpy(to, p.data(), p.size());
    return uint32_t(p.size());
}
static void pong_cell_net_receive(const uint8_t *ip, uint32_t n) {fromModem.emplace_back(ip, ip + n);}
static void pong_cell_net_down() {netDown = true;}

// ---- the fake IPA ----
static uint32_t &reg(std::vector<uint8_t> &w, uint64_t at) {assert(at + 4 <= w.size() && !(at & 3)); return *reinterpret_cast<uint32_t *>(w.data() + at);}
static uint32_t rd(const Window &w, uint64_t at) {assert(clockOn); return reg(w.va == config.data() ? config : gsi, at);}
static struct Pipe {uint64_t done, posted; uint32_t slots[256][2];} pipes[32];
static uint32_t eventOf(unsigned channel) {return reg(gsi, 0x14000 + 128 * channel + 4) >> 24;}
static void complete(unsigned channel, uint32_t length) {
    Pipe &p = pipes[channel];
    const uint32_t event = 0x1c000 + 128 * eventOf(channel), ring = reg(gsi, event + 8), base = reg(gsi, 0x14000 + 128 * channel + 8);
    const uint32_t e[4] = {base + 16 * uint32_t(p.done % 256) + (wrongEvent ? 16 : 0), 0, 2u << 24 | length, channel << 24};
    memcpy(arena + (ring - PONG_IPA_IOVA) + 16 * (p.done % 256), e, 16);
    ++p.done;
    reg(gsi, event + 0x10) = ring + 16 * uint32_t(p.done % 256);
}
static void copyIn(uint32_t local, uint64_t from, uint32_t n) {assert(local + n <= 0x5000 && from - PONG_IPA_IOVA + n <= PongIpaArena); memcpy(config.data() + 0x10000 + local, arena + (from - PONG_IPA_IOVA), n);}
static void command(const uint32_t *tre) {
    uint64_t d[3];
    memcpy(d, arena + (tre[0] - PONG_IPA_IOVA), 24);
    const uint32_t op = tre[2] & 255;
    if (op == 19) copyIn(uint32_t(d[0] >> 32), d[1], uint32_t(d[0] >> 16) & 0xffff);
    else if (op == 9) copyIn(uint32_t(d[1] >> 12) & 0xffff, d[0], d[1] & 0xfff);
    else if ((op >= 7 && op <= 10) || (op >= 1 && op <= 4)) {copyIn(uint32_t(d[1] >> 12) & 0xffff, d[0], d[1] & 0xfff); copyIn(uint32_t(d[1] >> 40) & 0xffff, d[2], uint32_t(d[1] >> 28) & 0xfff);}
    else assert(op == 12);
}
static void wr(const Window &w, uint64_t at, uint32_t v) {
    assert(clockOn);
    if (w.va == config.data()) {reg(config, at) = v; return;}
    if (at == MGChCmd || at == MGEvCmd) {
        const unsigned id = v & 255, op = v >> 24;
        uint32_t &context = reg(gsi, (at == MGEvCmd ? 0x1c000 : 0x14000) + 128 * id);
        const unsigned state = context >> 20 & 15;
        if (stuck) return;
        assert(op ? state == 1 : !state);  // start an allocated one, allocate a free one
        context = (context & ~0xf00000u) | (op ? 2u : 1u) << 20;
        reg(gsi, at == MGEvCmd ? 0x2509c : 0x25090) |= 1u << id;
        return;
    }
    if (at == 0x25098) {reg(gsi, 0x25090) &= ~v; return;}
    if (at == 0x250a4) {reg(gsi, 0x2509c) &= ~v; return;}
    if (at == 0x25208) {reg(gsi, 0x25200) &= ~v; return;}
    if (at >= 0x14000 && at < 0x1d000 && !(at & 127)) {reg(gsi, at) = (v & ~0xf00000u) | (reg(gsi, at) & 0xf00000u); return;}
    reg(gsi, at) = v;
    if (at >= 0x1c000 && at < 0x1d000 && (at & 127) == 8) reg(gsi, at + 8) = v;  // an event ring starts empty
    if (at < 0x24000 || at >= 0x24000 + 8 * 32 || at & 4) return;
    const unsigned channel = unsigned(at - 0x24000) / 8;  // a channel's doorbell
    Pipe &p = pipes[channel];
    const uint32_t base = reg(gsi, 0x14000 + 128 * channel + 8);
    assert(v >= base && v < base + 4096 && (reg(gsi, 0x14000 + 128 * channel) >> 20 & 15) == 2);
    while (base + 16 * uint32_t(p.posted % 256) != v) {
        uint32_t tre[4];
        memcpy(tre, arena + (base - PONG_IPA_IOVA) + 16 * (p.posted % 256), 16);
        assert(tre[0] >= PONG_IPA_IOVA && !tre[1]);
        ++p.posted;
        assert(p.posted - p.done < 256);
        if (channel == 1) {assert(tre[2] == 65535 && tre[3] == 0x20700); memcpy(p.slots[(p.posted - 1) % 256], tre, 8); continue;}
        if (channel == 12) {assert(tre[3] == 0x30600); command(tre); complete(12, 0); continue;}
        assert(channel == 11 && tre[3] == 0x20600);
        const uint8_t *q = arena + (tre[0] - PONG_IPA_IOVA);
        assert(!q[0] && q[1] == 1 && (q[2] << 8 | q[3]) == int(tre[2] - 4));
        fromModem.emplace_back(q + 4, q + tre[2]);  // this modem sends every packet back
        if (!silent) complete(11, tre[2]);
    }
}
static bool deliver(const std::vector<uint8_t> &d) {
    Pipe &p = pipes[1];
    if (p.done == p.posted) return false;
    memcpy(arena + (p.slots[p.done % 256][0] - PONG_IPA_IOVA), d.data(), d.size());
    complete(1, uint32_t(d.size()));
    return true;
}
#include "../drivers/PongModem/PongIpa27.h"

static std::vector<uint8_t> ip(uint32_t n, uint8_t fill) {std::vector<uint8_t> p(n, fill); p[0] = 0x45; p[2] = uint8_t(n >> 8); p[3] = uint8_t(n); return p;}
static std::vector<uint8_t> qmap(const std::vector<uint8_t> &p, uint8_t mux = 1) {std::vector<uint8_t> q(4); pong_qmap_header(q.data(), mux, uint32_t(p.size())); q.insert(q.end(), p.begin(), p.end()); return q;}
static void fresh() {
    free(arena); arena = nullptr; free(ipa.filters);
    ipa = {}; memset(pipes, 0, sizeof pipes); memset(faultBank, 0, sizeof faultBank); faultBank[0x58 / 4] = 0x400; memset(smemWords, 0, sizeof smemWords);
    std::fill(config.begin(), config.end(), 0); std::fill(gsi.begin(), gsi.end(), 0);
    reg(config, 0) = 0x10141024; reg(config, 0x40) = 0xa00; reg(gsi, MGParam2) = 28; reg(gsi, MGParam4) = 20;
    clockOn = clockMissing = smemUsed = stuck = wrongEvent = netDown = silent = false; firmware = 0; sends = 0; toModem.clear(); fromModem.clear();
}
template <typename F> static void ask(uint16_t id, F body, uint32_t port = 77) {
    std::vector<uint8_t> q(12000); ci_buf b = {q.data(), q.size(), 0, 0}; ci_header(&b, CI_QMI_REQUEST, 5, id); body(b);
    q.resize(ci_finish(&b)); q.shrink_to_fit(); ipaRequest(port, q.data(), uint32_t(q.size()));
}
static void filters(ci_buf &b, unsigned count, uint32_t route) {
    ci_u8(&b, 0x15); ci_u16(&b, uint16_t(1 + count * MarbleRuleSize)); ci_u8(&b, uint8_t(count));
    for (unsigned i = 0; i < count; ++i) {
        uint8_t r[MarbleRuleSize] = {};
        r[4] = 2; r[8] = 1; r[9] = 17;  // IPv4, UDP
        r[154] = 1; r[158] = 1; r[159] = uint8_t(route); r[168] = uint8_t(i + 1); r[172] = i & 1;
        ci_put(&b, r, sizeof r);
    }
}
static void agree() {
    uint8_t reply[14] = {CI_QMI_RESPONSE, 1, 0, uint8_t(CI_INIT_DRIVER), 0, 7, 0, 2, 4};
    ipaModemService(500);
    assert(lastSent.from == PongPortIpaClient && lastSent.port == 500 && lastSent.data.size() == 189 && ipa.modemPort == 500);
    ipaAnswer(501, reply, 14); assert(!ipa.hand.modem_ready);
    for (unsigned cut = 0; cut < 14; ++cut) ipaAnswer(500, reply, cut);
    assert(!ipa.hand.modem_ready);
    ipaAnswer(500, reply, 14); assert(ipa.hand.modem_ready);
    ask(CI_INDICATION_REGISTER, [](ci_buf &b) {ci_tlv_u8(&b, 0x12, 1);});
    ask(CI_DRIVER_INIT_COMPLETE, [](ci_buf &b) {ci_tlv_u8(&b, 1, 1);});
    assert(ipa.hand.indication_sent && lastSent.port == 77);
    ask(0x27, [](ci_buf &b) {ci_tlv_u32(&b, 0x12, 1);}); assert(ipa.configured);
    ipaPublish(); assert(!ipa.published);
    ask(0x23, [](ci_buf &b) {filters(b, 3, 40);}); assert(!ipa.filters->count);  // a route that does not exist
    ask(0x23, [](ci_buf &b) {filters(b, 3, 4);}); assert(ipa.filters->count == 3 && lastSent.data[3] == 0x23);
    ipaPublish(); assert(ipa.published && lastSent.data[3] == 0x24 && lastSent.port == 500);
    const uint32_t *ram = reinterpret_cast<uint32_t *>(config.data() + 0x10000);
    assert(ram[marble_wan_header(0) / 4] == 0x2000c000 && ram[marble_wan_header(1) / 4] == 0x2000d000 && ram[marble_wan_header(2) / 4] == 0x10001);
    ask(0x23, [](ci_buf &b) {filters(b, 1, 4);}); assert(ipa.filters->count == 3);  // no change once they are in use
    reply[1] = 2; reply[3] = 0x24;
    ipaAnswer(500, reply, 14); assert(ipa.accepted && ipa.bad == 1); ipa.bad = 0;
}
int main() {
    {   // a packet cut short is not a fault of the ring, on the receiving pipe only; anything else still is
        MarbleGsiRing r = {}; r.transfer[2] = 0x1000; r.channel = 7;
        uint32_t cut[4] = {0x1010, 0, 3u << 24 | 2048, 7u << 24};
        assert(!pong_ipa_done(&r, cut, 1) && pong_ipa_cut(&r, cut, 1) && !pong_ipa_cut(&r, cut, 2));
        cut[2] = 5u << 24; assert(!pong_ipa_cut(&r, cut, 1));
        cut[2] = 4u << 24; r.tx = true; assert(!pong_ipa_cut(&r, cut, 1));
    }
    // Every refusal on the way leaves it off.
    fresh(); clockMissing = true; assert(ipaStart() && !clockOn && !ipa.up);
    fresh(); reg(config, 0) = 1; assert(ipaStart() && !ipa.up);
    fresh(); gsi[MGStatus] = 1; assert(ipaStart() && !ipa.up);
    fresh(); firmware = -5; assert(ipaStart() && !ipa.up);
    fresh(); smemUsed = true; assert(ipaStart() && !ipa.up);
    fresh(); smemWords[3] = 1; assert(ipaStart() && !ipa.up);
    fresh(); reg(gsi, MGParam2) = 20; assert(ipaStart() && !ipa.up);
    fresh(); stuck = true; assert(ipaStart() && !ipa.up && ipa.step == 256 && !ipa.answer && ipa.seen[0] && ipa.seen[1] == 1 && ipa.seen[8] == 0x400);
    fresh(); wrongEvent = true; assert(ipaStart() && !ipa.up);
    fresh(); faultBank[0x58 / 4] = 0x402; assert(ipaStart() && !ipa.up);

    fresh(); reg(gsi, 0x25200) = 1; reg(gsi, 0x25240) = 7; assert(!ipaStart() && !reg(gsi, 0x25240));  // an old error
    fresh(); assert(!ipaStart() && ipa.up && smemWords[0] == 12);
    assert(!ipaPackets());
    agree();
    assert(!ipaOpen() && ipa.open && pipes[1].posted == 16);
    assert(reg(config, 0x1000 + 128 * 2 + 16) == 0x44 && reg(config, 0x1000 + 128 * 23 + 0x30) == 0x11f);
    // 3000 packets each way: every ring wraps more than ten times. Nothing is lost or changed.
    srand(1);
    for (unsigned round = 0; round < 1000; ++round) {
        std::vector<std::vector<uint8_t>> all;
        for (unsigned i = rand() % 7; i; --i) {all.push_back(ip(20 + rand() % 1481, uint8_t(rand()))); toModem.push_back(all.back());}
        ipaPackets();
        assert(fromModem.size() == all.size());
        for (size_t i = 0; i < all.size(); ++i) assert(fromModem[i] == all[i]);
        fromModem.clear(); all.clear();
        for (unsigned i = rand() % 7; i; --i) {
            auto joined = std::vector<uint8_t>();
            for (unsigned k = 1 + rand() % 3; k; --k) {all.push_back(ip(20 + rand() % 1481, uint8_t(rand()))); const auto q = qmap(all.back()); joined.insert(joined.end(), q.begin(), q.end());}
            assert(deliver(joined));
        }
        ipaPackets();
        assert(fromModem.size() == all.size() && ipa.open);
        for (size_t i = 0; i < all.size(); ++i) assert(fromModem[i] == all[i]);
        fromModem.clear();
    }
    assert(ipa.sent > 2560 && !ipa.bad && pipes[1].posted - pipes[1].done == 16);
    // More waiting than there is room for: 32 at a time. Another session's, a command and a malformed one are counted, not passed on.
    for (unsigned i = 0; i < 40; ++i) toModem.push_back(ip(100, 1));
    ipaPackets(); assert(fromModem.size() == 32); ipaPackets(); assert(fromModem.size() == 40); fromModem.clear();
    auto odd = qmap(ip(60, 1), 2); assert(deliver(odd)); odd = qmap(ip(60, 1)); odd[0] = 0x80; assert(deliver(odd)); odd = qmap(ip(60, 1)); odd[3] = 200; assert(deliver(odd));
    ipaPackets(); assert(fromModem.empty() && ipa.open && ipa.bad == 3);
    // A write past a buffer, an event for another transfer or an SMMU fault: the path closes and en1 goes down.
    for (int fault = 0; fault < 3; ++fault) {
        fresh(); assert(!ipaStart()); agree(); assert(!ipaOpen());
        if (fault == 0) {arena[PongIpaRxAt + PongIpaRxBytes] = 0; deliver(qmap(ip(60, 1)));}
        if (fault == 1) {wrongEvent = true; deliver(qmap(ip(60, 1)));}
        if (fault == 2) faultBank[0x58 / 4] = 0x402;
        assert(!ipaPackets() && !ipa.open && netDown && fromModem.empty());
    }
    // Nothing taken for minutes (no signal, a 2G call) is no fault: the path stays (calls-21 lost calls and messages to such a one, or another).
    fresh(); assert(!ipaStart()); agree(); assert(!ipaOpen());
    silent = true; toModem.push_back(ip(60, 1)); ipaPackets(); fromModem.clear(); clock27 += 100000; ipaPackets(); assert(ipa.open && !netDown);
    // Malformed requests, from an exact-size copy.
    fresh(); assert(!ipaStart());
    for (int i = 0; i < 100000; ++i) {
        uint8_t q[64]; for (uint8_t &b : q) b = uint8_t(rand());
        const uint32_t n = 7 + rand() % 57; static const uint8_t ids[] = {0x20, 0x21, 0x22, 0x23, 0x24, 0x27, 0x35};
        q[0] = uint8_t(rand() & 2); q[3] = ids[rand() % 7]; q[4] = 0; q[5] = uint8_t(n - 7); q[6] = 0;
        std::vector<uint8_t> e(q, q + n); e.shrink_to_fit(); ipaRequest(77, e.data(), n); ipaAnswer(0, e.data(), n);
    }
    fresh();
    puts("PongModem IPA tests: PASS");
}
