// SPDX-License-Identifier: BSD-2-Clause-Patent
// Brings the IPA up for the modem and moves packets through it. Included by PongModem27.cpp inside its namespace, and run on its thread
// alone. Sequence and values from UniXNU_marble's MarbleModem.cpp and MarbleWan.inc; differences: our memory is write-combined instead of
// cached and cleaned, SMMU faults are polled, and the receiving buffers are checked the same way.
// The modem must not run yet when ipaStart is called. Nothing is undone after a failure: its clock stays on, and it is not offered to the modem.
struct Ipa {
    Window config, gsi;
    volatile uint8_t *bank;         // its SMMU context
    MarbleGsiRing ring[4];          // command, LAN, sending, receiving
    uint8_t *arena;
    uint32_t smem;                  // the shared item's address
    ci_handshake hand;
    MarbleFilterCache *filters;
    uint32_t used[4], published;    // the rules' sizes, and the generation in the IPA
    uint32_t subscriber, modemPort; // the modem's ports: its client, its service
    bool up, configured, accepted, open;
    uint64_t txIn, txOut, rxIn, rxOut;
    uint32_t txMoved;               // when a sent packet last left the ring, or an empty one was filled
    uint32_t received, sent, bad;
    uint32_t globalClears;
    const char *state;
    uint32_t step, context, answer; // the last ring command: its opcode, 256 more for an event ring; its context; its completion bits
    uint32_t seen[9];               // the GSI at the first failure, for the console: no addresses in it
} ipa;

// FSR[10:9] only name the table format and read 0x400 on an idle AArch64 context, so they are no fault.
uint32_t ipaFsr() {return ipa.bank ? *reinterpret_cast<volatile uint32_t *>(ipa.bank + 0x58) : 0;}
const char *ipaFail(const char *why) {
    ipa.state = why;
    if (ipa.gsi.va && !ipa.seen[0]) {  // its clock is on whenever it is mapped
        const unsigned at[] = {MGStatus, MGParam2, MGParam4, 0x25088, 0x25200, 0x25240};  // state, sizes, interrupt mask, global interrupt, error log
        for (unsigned i = 0; i < 6; ++i) ipa.seen[1 + i] = rd(ipa.gsi, at[i]);
        ipa.seen[7] = ipa.context ? rd(ipa.gsi, ipa.context) : 0;
        ipa.seen[8] = ipaFsr();
        ipa.seen[0] = 1;
    }
    IOLog("PongModem: IPA: %s (st=%x mask=%x global=%x err=%x ctx=%x fsr=%x tx=%llu/%llu rx=%llu/%llu sent=%u rxed=%u bad=%u)\n",
          why, ipa.seen[1], ipa.seen[4], ipa.seen[5], ipa.seen[6], ipa.seen[7], ipa.seen[8],
          (unsigned long long)ipa.txIn, (unsigned long long)ipa.txOut,
          (unsigned long long)ipa.rxIn, (unsigned long long)ipa.rxOut,
          ipa.sent, ipa.received, ipa.bad);
    return why;
}
bool ipaFaulted() {
    return (ipaFsr() & 0xc00001fe) || (rd(ipa.gsi, 0x25200) & 1);
}
template <typename F> bool ipaWait(F done) {
    for (unsigned i = 0; i < 500; ++i) {if (done()) return true; if (i < 20) IODelay(10); else IOSleep(1);}
    return done();
}

// ---- its firmware ----
const char *ipaFirmware() {
    static Image &file = gDtbImage;  // the modem has no second image
    int rc = openImage(file, "ipa_fws.mbn");
    if (!rc && qcom_mdt_span(&file.mdt) > PONG_IPA_FIRMWARE_BYTES) rc = -7;
    if (!rc) rc = authenticatePas(file, PONG_IPA_PAS, PONG_IPA_METADATA, PONG_IPA_METADATA_BYTES, PONG_IPA_FIRMWARE);
    if (!rc) rc = loadSegments(file, PONG_IPA_FIRMWARE, PONG_IPA_FIRMWARE_BYTES);
    release(file);
    if (rc) return "its firmware is missing or refused";
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), PONG_IPA_PAS, 0, 0))) return "TrustZone refused its firmware";
    return ipaWait([] {return rd(ipa.gsi, MGStatus) & 1;}) ? nullptr : "its firmware did not start";
}

// ---- memory both see ----
const char *ipaMemory() {
    if (!lockSmem()) return "shared memory is locked";
    const int fresh = qcom_smem_alloc(&gSmem, &gPart, PONG_IPA_SMEM_ITEM, PONG_IPA_SMEM_BYTES);
    unlockSmem();
    uint32_t bytes = 0;
    volatile uint8_t *shared = item(PONG_IPA_SMEM_ITEM, &bytes);
    if (fresh || !shared || bytes != PONG_IPA_SMEM_BYTES) return "its shared memory is not free";
    ipa.smem = uint32_t(kSmem + (shared - gSmemW.va));
    if (marble_ipa_stats_init(reinterpret_cast<volatile uint32_t *>(shared), bytes)) return "its shared memory is in use";
    uint64_t physical = 0;
    ipa.arena = static_cast<uint8_t *>(pongContiguous(PongIpaArena, &physical));
    ipa.filters = static_cast<MarbleFilterCache *>(IOMallocZeroData(sizeof *ipa.filters));
    if (!ipa.arena || !ipa.filters) return "no memory";
    const uint64_t page = ipa.smem & ~4095u, end = (uint64_t(ipa.smem) + bytes + 4095) & ~UINT64_C(4095);
    const unsigned rw = ArmSmmu4KRead | ArmSmmu4KWrite;
    const ArmSmmu4KRange ranges[] = {{PONG_IPA_IMEM, PONG_IPA_IMEM, PONG_IPA_IMEM_BYTES, rw, 0, 2}, {PONG_IPA_IOVA, physical, PongIpaArena, rw, 0, 2},
                                     {page, page, end - page, rw, 0, 2}};
    return pongSmmuMap(PONG_IPA_STREAM, ranges, 3, end, &ipa.bank);
}

// ---- rings ----
// An allocate or start command, done when its completion bit and the wanted state are both there.
bool gsiCommand(bool event, unsigned id, unsigned command, unsigned context, unsigned state) {
    ipa.step = command | (event ? 256 : 0);
    ipa.context = context;
    const unsigned source = event ? 0x2509c : 0x25090;  // completion bits, then enable, then clear
    const uint32_t bit = 1u << id, mask = rd(ipa.gsi, 0x25088), enabled = rd(ipa.gsi, source + 4);
    wr(ipa.gsi, 0x25088, mask & ~(event ? 2u : 1u));  // polled: no interrupt for it
    wr(ipa.gsi, source + 8, bit);
    wr(ipa.gsi, source + 4, enabled | bit);
    wr(ipa.gsi, event ? MGEvCmd : MGChCmd, command << 24 | id);
    const bool done = ipaWait([&] {return (rd(ipa.gsi, source) & bit) && marble_gsi_state(rd(ipa.gsi, context)) == state;});
    ipa.answer = rd(ipa.gsi, source);
    wr(ipa.gsi, source + 8, bit);
    wr(ipa.gsi, source + 4, enabled);
    wr(ipa.gsi, 0x25088, mask);
    return done && !ipaFaulted();
}
bool ipaContext(unsigned base, const uint32_t words[4]) {
    for (unsigned k = 0; k < 4; ++k) wr(ipa.gsi, base + 4 * k, words[k]);
    for (unsigned k = 0; k < 4; ++k) if ((rd(ipa.gsi, base + 4 * k) ^ words[k]) & (k ? ~0u : 0xff0000ffu)) return false;
    return true;
}
const char *ipaRings() {
    const uint32_t channels = rd(ipa.gsi, MGParam2) & 255, events = rd(ipa.gsi, MGParam4) & 255;
    if (channels != 28) return "not the GSI this was written for";
    for (unsigned i = 0; i < 4; ++i)
        if (marble_gsi_ring(&ipa.ring[i], i, channels, events, PongIpaArena) || marble_gsi_state(rd(ipa.gsi, ipa.ring[i].ev_context)) ||
            marble_gsi_state(rd(ipa.gsi, ipa.ring[i].ch_context))) return "its channels are in use";
    wr(ipa.gsi, 0x25240, 0);  // as Linux: an error from before us is not ours
    wr(ipa.gsi, 0x25208, 1);
    for (const MarbleGsiRing &r : ipa.ring) {
        if (!gsiCommand(true, r.event, 0, r.ev_context, 1) || !ipaContext(r.ev_context, r.completion)) return "an event ring";
        if (!gsiCommand(false, r.channel, 0, r.ch_context, 1) || !ipaContext(r.ch_context, r.transfer)) return "a channel";
        wr(ipa.gsi, r.ch_context + 0x48, marble_gsi_qos(&r));
        wr(ipa.gsi, r.ev_context + 0x20, 1u << 16);
        for (unsigned o = 0x24; o <= 0x34; o += 4) wr(ipa.gsi, r.ev_context + o, 0);
        wr(ipa.gsi, r.ev_db + 4, 0);
        wr(ipa.gsi, r.ev_db, marble_gsi_event_prime(&r));
    }
    return nullptr;
}

// ---- commands ----
volatile uint32_t *ipaRam() {return reinterpret_cast<volatile uint32_t *>(ipa.config.va + 0x10000);}
bool ipaSet(unsigned offset, uint32_t value) {wr(ipa.config, offset, value); return rd(ipa.config, offset) == value;}
// Slot n of the command ring, its descriptor written already: rings, waits, checks the event and the guards around the IPA's tables.
bool ipaSubmit(unsigned slot) {
    const MarbleGsiRing &r = ipa.ring[0];
    barrier();
    wr(ipa.gsi, r.ch_db, r.transfer[2] + 16 * (slot + 1));
    if (!ipaWait([&] {return rd(ipa.gsi, r.ev_context + 0x10) == r.completion[2] + 16 * (slot + 1) || ipaFaulted();}) || ipaFaulted()) return false;
    uint32_t event[4];
    memcpy(event, ipa.arena + 4096 + 16 * slot, 16);
    if (!pong_ipa_done(&r, event, slot)) return false;
    wr(ipa.gsi, r.ev_db, r.completion[2] + 16 * slot);
    return !marble_ipa_sram_guards(ipaRam(), 0x5000, rd(ipa.config, 0), rd(ipa.config, 0x40), 0);
}
const char *ipaTables() {
    const MarbleGsiRing &r = ipa.ring[0];
    uint32_t *a = reinterpret_cast<uint32_t *>(ipa.arena);
    if (marble_ipa_sram_guards(ipaRam(), 0x5000, rd(ipa.config, 0), rd(ipa.config, 0x40), 1)) return "its memory does not take a write";
    const uint32_t divider = rd(ipa.config, 0x4b0) & 0x1ff;
    if (!ipaSet(0x4ac, PongIpaTimestamp) || !ipaSet(0x4b4, PongIpaGranularity)) return "its clocks";
    wr(ipa.config, 0x4b0, divider);
    if (!ipaSet(0x4b0, divider | 1u << 31)) return "its clocks";
    for (unsigned i = 0; i < 5; ++i) for (unsigned j = 0; j < 3; ++j) if (!ipaSet(0x500 + i * 32 + j * 4, pong_ipa_source[i][j])) return "its resources";
    for (unsigned i = 0; i < 3; ++i) for (unsigned j = 0; j < 4; ++j) if (!ipaSet(0x600 + i * 32 + j * 4, pong_ipa_destination[i][j])) return "its resources";
    wr(ipa.config, 0x6a0, 0x41); wr(ipa.config, 0x6a4, 0x10);
    const unsigned endpoint = 0x1000 + 128 * r.endpoint;  // commands: DMA mode, answered to our LAN endpoint
    const unsigned plain[] = {8, 12, 16, 20, 32, 36, 52, 56, 60, 64};
    for (unsigned o : plain) wr(ipa.config, endpoint + o, o == 32 ? 0x103 : 0);
    if ((rd(ipa.config, endpoint + 32) & 0xff7) != 0x103) return "its command endpoint";
    if (!gsiCommand(false, r.channel, 1, r.ch_context, 2)) return "its command channel";
    wr(ipa.gsi, r.ch_db + 4, 0);
    a[0] = r.transfer[2] + 0x8000; a[1] = 0; a[2] = 12; a[3] = 0x30600;  // a register write under a zero mask: nothing, as the first try
    if (!ipaSubmit(0)) return "it does not run commands";
    MarbleIpaImmediate command[7] = {};
    if (marble_ipa_tables(reinterpret_cast<uint64_t *>(a), PongIpaArena, command)) return "its tables";
    for (unsigned slot = 1; slot <= 7; ++slot) {
        if (marble_ipa_table_tre(a, PongIpaArena, slot, &command[slot - 1]) || !ipaSubmit(slot)) return "its tables were refused";
        if (slot == 2) wr(ipa.config, 0x478, 0x1b40);
    }
    return nullptr;
}

// Everything on our side, before the modem starts. nullptr, or why not.
const char *ipaStart() {
    ipa.state = "starting";
    // Without its clock a read of its registers hangs the bus, so the vote's success comes first.
    static uint8_t *db;
    QcomRpmhResource clock = {};
    db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    const bool found = db && readCmdDb(db) && !qcom_cmd_db_find(db, kCmdDbSize, "IP0", &clock) && clock.address;
    if (db) IOFreeData(db, kCmdDbSize);
    const uint32_t on = 1u << 30 | 1u << 29 | 1;  // a bus clock manager's vote: commit, valid, the lowest level
    if (!found || !diting_rpmh_consumer_vote_many(kRpmhConsumer, &clock.address, &on, 1)) return ipaFail("no clock for it");
    if (!mapWindow(ipa.config, PONG_IPA_CONFIG, PONG_IPA_CONFIG_BYTES) || !mapWindow(ipa.gsi, PONG_IPA_GSI, PONG_IPA_GSI_BYTES)) return ipaFail("no mapping");
    if (rd(ipa.config, 0) != PONG_IPA_VERSION || rd(ipa.config, 0x40) != 0xa00) return ipaFail("not the IPA this was written for");
    if (rd(ipa.gsi, MGStatus) & 1) return ipaFail("it is already running");
    const char *why = ipaFirmware();
    if (!why) why = ipaMemory();
    if (!why) why = ipaRings();
    if (!why) why = ipaTables();
    if (why) return ipaFail(why);
    ci_setup(&ipa.hand);
    ipa.up = true;
    ipa.state = "ready, waiting for the modem";
    IOLog("PongModem: IPA: ready\n");
    return nullptr;
}

// ---- the agreement with the modem (QMI service 0x31, both ways) ----
bool ipaSend(uint32_t from, uint32_t port, const uint8_t *message, size_t n) {return n && !qrtrData(from, services.modem_node, port, message, uint32_t(n));}
void ipaReady() {
    uint8_t message[32];
    if (!ipa.subscriber || !ci_ready_step(&ipa.hand).send_init_complete) return;
    if (ipaSend(PongPortIpa, ipa.subscriber, message, ci_init_complete_ind(message, sizeof message, 1))) ci_indication_sent(&ipa.hand);
}
void ipaModemService(uint32_t port) {
    uint8_t message[208];
    if (!ipa.up || ipa.modemPort) return;
    if (ipaSend(PongPortIpaClient, port, message, marble_ipa_init_request(message, sizeof message, 1, PONG_IPA_VERSION, 0xa00, CI_PLATFORM_MSM_ANDROID,
                                                                          PONG_IPA_SMEM_BYTES, ipa.smem))) ipa.modemPort = port;
}
// The modem asks us.
void ipaRequest(uint32_t port, const uint8_t *data, uint32_t n) {
    ci_msg m;
    uint8_t reply[18 + 4 * MarbleRuleMax];
    uint16_t size = 0;
    if (!ipa.up || !ci_parse(data, n, &m) || n != CI_QMI_HDR + uint32_t(m.tlv_len) || m.type != CI_QMI_REQUEST) return;
    size_t bytes = ci_success_rsp(reply, sizeof reply, m.txn, m.id);
    if (m.id == CI_INDICATION_REGISTER) {
        if (ipaSend(PongPortIpa, port, reply, bytes)) {ipa.subscriber = port; ci_on_indication_register_answered(&ipa.hand);}
    } else if (m.id == CI_DRIVER_INIT_COMPLETE) {
        const uint8_t *status = ci_find(&m, 1, &size);
        if (ipaSend(PongPortIpa, port, reply, bytes) && status && size == 1 && status[0] == 1) ci_on_driver_init_complete_answered(&ipa.hand);
    } else if (m.id == 0x27) {
        MarbleIpaConfig config;
        if (!marble_ipa_config(&m, &config) && ipaSend(PongPortIpa, port, reply, bytes)) ipa.configured = true;
    } else if (m.id == 0x23 && !ipa.published) {  // its filter rules for what we send; once they are in the IPA they are not replaced
        const int rc = marble_stage_filters(ipa.filters, &m);
        if (rc == -3) {ipaSend(PongPortIpa, port, reply, bytes); return;}
        if (rc) {ipa.bad++; return;}
        if (marble_ipa_rule_tables(ipa.filters, ipa.arena + 0xc000, 0x4000, ipa.used)) {ipa.filters->count = 0; ipaFail("a filter rule it does not know"); return;}
        ipaSend(PongPortIpa, port, reply, marble_filter_reply(ipa.filters, m.txn, reply, sizeof reply));
    } else ipa.bad++;
    ipaReady();
}
// The modem answers us.
void ipaAnswer(uint32_t port, const uint8_t *data, uint32_t n) {
    ci_msg m;
    ci_init_driver_rsp answer = {};
    if (!ipa.up || port != ipa.modemPort) return;
    const int rc = ipa.published ? marble_ipa_notify_reply(data, n) : -2;
    if (rc != -2) {ipa.accepted = !rc; ipa.state = rc ? "the modem refused the rules" : "agreed with the modem"; return;}
    if (!ci_parse(data, n, &m) || m.txn != 1 || !ci_init_driver_rsp_parse(&m, &answer)) return;
    if (answer.ok) {ci_on_init_driver_success(&ipa.hand); ipa.state = "the modem has its side";}
    else ipaFail("the modem refused the IPA's layout");
    ipaReady();
}
// Once: the modem's rules go into the IPA for our sending endpoint, and the modem is told.
void ipaPublish() {
    uint32_t *a = reinterpret_cast<uint32_t *>(ipa.arena);
    if (!ipa.up || ipa.published || !ipa.hand.indication_sent || !ipa.configured || !ipa.filters->count || packetCount) return;
    ipa.published = ipa.filters->generation;
    volatile uint32_t *ram = ipaRam();
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned at = marble_wan_header(i) / 4;
        if (ram[at - 4] != 0x94e6 || ram[at - 3] || ram[at] != 0x10001 || ram[at + 1]) {ipaFail("its filter tables are not as we left them"); return;}
    }
    MarbleIpaImmediate command[5] = {};
    if (marble_wan_commands(reinterpret_cast<uint64_t *>(a), PongIpaArena, ipa.used, command)) {ipaFail("the rules do not fit"); return;}
    for (unsigned i = 0; i < 5; ++i)
        if (marble_ipa_table_tre(a, PongIpaArena, 8 + i, &command[i]) || !ipaSubmit(8 + i)) {ipaFail("the rules were refused"); return;}
    const int32_t done[12] = {1, 1, 0, 0, 0, 0, 0, 0, 5, 4, int32_t(ipa.published), 0};
    uint8_t message[27 + 4 * MarbleRuleMax];
    if (!ipaSend(PongPortIpaClient, ipa.modemPort, message, marble_ipa_notify(ipa.filters, done, message, sizeof message))) ipaFail("no notice to the modem");
}

// ---- packets ----
bool ipaEndpoint(const MarbleGsiRing &r, const PongIpaRegister *list, unsigned count) {
    for (unsigned i = 0; i < count; ++i) if (!ipaSet(0x1000 + 128 * r.endpoint + list[i].offset, list[i].value)) return false;
    return true;
}
void ipaPost() {
    const MarbleGsiRing &r = ipa.ring[3];
    const uint64_t before = ipa.rxIn;
    for (; ipa.rxIn - ipa.rxOut < PongIpaRxSlots; ++ipa.rxIn) {
        const uint32_t slot = PongIpaRxAt + PongIpaRxSlot * uint32_t(ipa.rxIn % PongIpaRxSlots);
        const uint32_t tre[4] = {PONG_IPA_IOVA + slot, 0, PongIpaRxBytes, 0x20700};
        ipa.arena[slot + PongIpaRxBytes] = PongIpaGuard;
        memcpy(ipa.arena + pong_ipa_ring(r.transfer[2] - PONG_IPA_IOVA, ipa.rxIn), tre, 16);
    }
    if (before != ipa.rxIn) {barrier(); wr(ipa.gsi, r.ch_db, pong_ipa_ring(r.transfer[2], ipa.rxIn));}
}
const char *ipaOpen() {
    const MarbleGsiRing &tx = ipa.ring[2], &rx = ipa.ring[3];
    if (!ipaEndpoint(tx, pong_ipa_tx, sizeof pong_ipa_tx / sizeof *pong_ipa_tx) || !ipaEndpoint(rx, pong_ipa_rx, sizeof pong_ipa_rx / sizeof *pong_ipa_rx))
        return ipaFail("a packet endpoint");
    if (!gsiCommand(false, rx.channel, 1, rx.ch_context, 2) || !gsiCommand(false, tx.channel, 1, tx.ch_context, 2)) return ipaFail("a packet channel");
    if (rd(ipa.gsi, rx.ev_context + 0x10) != rx.completion[2] || rd(ipa.gsi, tx.ev_context + 0x10) != tx.completion[2])
        return ipaFail("a packet event ring");
    wr(ipa.gsi, rx.ch_db + 4, 0); wr(ipa.gsi, tx.ch_db + 4, 0);
    ipaPost();
    ipa.open = true;
    ipa.state = "open";
    return nullptr;
}
bool ipaBad(const char *why, const MarbleGsiRing &r, uint32_t a, uint32_t b) {
    IOLog("PongModem: IPA: channel %u: %s (%x %x), sent %u received %u\n", unsigned(r.channel), why, a, b, ipa.sent, ipa.received);
    return false;
}
// The finished transfers of one pipe. False: the pipe is not to be trusted any more.
bool ipaDrain(const MarbleGsiRing &r, uint64_t in, uint64_t *out) {
    const uint32_t at = rd(ipa.gsi, r.ev_context + 0x10);
    if (at == pong_ipa_ring(r.completion[2], *out)) return true;
    if (at - r.completion[2] >= 4096 || at & 15) return ipaBad("read pointer", r, at, uint32_t(*out));
    barrier();
    for (; at != pong_ipa_ring(r.completion[2], *out); ++*out) {
        uint32_t event[4];
        if (*out == in) return ipaBad("more finished than given", r, at, uint32_t(in));
        memcpy(event, ipa.arena + pong_ipa_ring(r.completion[2] - PONG_IPA_IOVA, *out), 16);
        if (pong_ipa_cut(&r, event, *out)) {ipa.bad++; continue;}
        if (!pong_ipa_done(&r, event, *out)) return ipaBad("event", r, event[2], event[3]);
        if (r.tx) continue;
        const uint8_t *slot = ipa.arena + PongIpaRxAt + PongIpaRxSlot * uint32_t(*out % PongIpaRxSlots), *packet = nullptr;
        const uint32_t n = event[2] & 0xffff;
        uint32_t where = 0, bytes = 0;
        uint8_t mux = 0;
        int more;
        if (slot[PongIpaRxBytes] != PongIpaGuard) return ipaBad("guard", r, slot[PongIpaRxBytes], n);
        while ((more = pong_qmap_next(slot, n, &where, &mux, &packet, &bytes)) > 0)
            if (mux == PongCellMuxId && pong_ip_family(packet, bytes) == 4) {pong_cell_net_receive(packet, bytes); ipa.received++;} else if (mux != 5 && mux != 6) ipa.bad++;  // 5, 6: IMS, which the modem itself consumes
        if (more < 0) ipa.bad++;
    }
    wr(ipa.gsi, r.ev_db, pong_ipa_ring(r.completion[2], *out - 1));
    return true;
}
// Returns whether anything moved.
bool ipaPackets() {
    const MarbleGsiRing &tx = ipa.ring[2];
    const uint64_t before = ipa.txIn + ipa.rxOut, left = ipa.txOut;
    if (!ipa.open) return false;
    const bool sound = ipaDrain(tx, ipa.txIn, &ipa.txOut);
    const uint32_t now = milliseconds();
    if (left != ipa.txOut || ipa.txIn == ipa.txOut) ipa.txMoved = now;
    // The modem holds packets back while there is no signal, or data waits for a 2G or 3G call: no fault, they leave afterwards.
    if (now - ipa.txMoved > 30000) {ipa.txMoved = now; IOLog("PongModem: IPA: the modem took nothing for 30 s\n");}
    bool faulted = ipaFaulted();
    if (faulted) {
        const uint32_t fsr = ipaFsr(), global = rd(ipa.gsi, 0x25200), err = rd(ipa.gsi, 0x25240);
        // Transient GSI global error with clean SMMU: log, clear and allow up to 3 recoveries before closing en1.
        if (!(fsr & 0xc00001fe) && (global & 1) && ipa.globalClears < 3) {
            ++ipa.globalClears;
            IOLog("PongModem: IPA: clearing GSI global error #%u (global=%x err=%x fsr=%x)\n", ipa.globalClears, global, err, fsr);
            wr(ipa.gsi, 0x25240, 0);
            wr(ipa.gsi, 0x25208, 1);
            faulted = ipaFaulted();
        }
    }
    const bool rxOk = sound && !faulted && ipaDrain(ipa.ring[3], ipa.rxIn, &ipa.rxOut);
    if (!sound || faulted || !rxOk) {
        ipa.open = false;
        ipaFail(!sound ? "tx drain failed and path closed" : faulted ? "the packet path faulted and is closed" : "rx drain failed and path closed");
        pong_cell_net_down();
        return false;
    }
    ipaPost();
    const uint64_t txBefore = ipa.txIn;
    while (ipa.txIn - ipa.txOut < PongIpaTxSlots) {
        const uint32_t slot = PongIpaTxAt + PongIpaTxSlot * uint32_t(ipa.txIn % PongIpaTxSlots);
        const uint32_t n = pong_cell_net_take(ipa.arena + slot + 4, PongIpaMtu);
        if (!n) break;
        const uint32_t tre[4] = {PONG_IPA_IOVA + slot, 0, n + 4, 0x20600};
        pong_qmap_header(ipa.arena + slot, PongCellMuxId, n);
        memcpy(ipa.arena + pong_ipa_ring(tx.transfer[2] - PONG_IPA_IOVA, ipa.txIn), tre, 16);
        ++ipa.txIn; ++ipa.sent;
    }
    if (ipa.txIn != txBefore) {barrier(); wr(ipa.gsi, tx.ch_db, pong_ipa_ring(tx.transfer[2], ipa.txIn));}
    return ipa.txIn + ipa.rxOut != before;
}
