/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The requests that take the modem online and open one IPv4 data session: DMS (operating mode), UIM (is the SIM ready), NAS (is it
 * registered), DPM and WDA (the IPA port and its framing) and WDS (the session). One request is in flight at a time. Message numbers and
 * shapes from UniXNU_marble (MarbleRadioStatus.h, QcomModemWdsSession.h), QcomSdx70Baseband (coachz_bb_data.h) and libqmi.
 * No transport, no clock and no log here: host-tested (tests/test_pong_modem.c). Every answer is untrusted.
 * Nothing that names the owner is kept or can be shown: no IMEI, ICCID, IMSI, number or network name is asked for, and the SIM's
 * application id lives only until it is sent back. */
#ifndef PONG_MODEM_CLIENTS_H
#define PONG_MODEM_CLIENTS_H
#include <stdbool.h>
#include <string.h>
#include "ipa/coachz_ipa_qmi.h"

enum { PongWds = 1, PongDms = 2, PongNas = 3, PongUim = 11, PongWda = 0x1a, PongDpm = 0x2f };
enum PongCellStep {
    PongCellMode, PongCellCard, PongCellProvision, PongCellOnline, PongCellRegister, PongCellPort, PongCellFormat, PongCellMux, PongCellFamily,
    PongCellProfile, PongCellStart, PongCellRead, PongCellActive, PongCellStop, PongCellSteps
};
/* In the enum's order. */
static const struct { uint16_t message; uint8_t service; const char *name; } pong_cell_step[PongCellSteps] = {
    {0x2d, PongDms, "reading the radio's mode"}, {0x2f, PongUim, "waiting for the SIM"},
    {0x38, PongUim, "selecting the SIM"}, {0x2e, PongDms, "going online"},
    {0x24, PongNas, "waiting for a network"}, {0x20, PongDpm, "opening the data port"},
    {0x20, PongWda, "setting the data format"}, {0xa2, PongWds, "binding the session"},
    {0x4d, PongWds, "asking for IPv4"}, {0x49, PongWds, "finding the default access point"},
    {0x20, PongWds, "starting the session"}, {0x2d, PongWds, "reading its settings"},
    {0x22, PongWds, "connected"}, {0x21, PongWds, "ending the session"}};
enum { PongCellIpaTx = 2, PongCellIpaRx = 23, PongCellMuxId = 1, PongCellFrame = 2048 };  /* the IPA's AP endpoints; one QMAP packet a frame */
struct PongCellPeer { uint32_t node, port; };
struct PongCellSettings { uint32_t address, dns1, dns2, mtu; };  /* host order */
struct PongCell {
    /* One QMI message to the service; the answer comes to pong_cell_input. 0 when queued. */
    int (*send)(void *context, uint32_t service, struct PongCellPeer peer, const uint8_t *data, uint32_t n);
    struct PongCellPeer (*find)(void *context, uint32_t service);  /* port 0: not announced */
    void (*session)(void *context, const struct PongCellSettings *now);  /* NULL: it ended */
    void *context;
    bool want_data;           /* false: stop at PongCellRegister */
    char apn[64];             /* empty: what the network and the SIM's profile give */
    enum PongCellStep step;
    struct PongCellPeer peer; /* asked last */
    uint32_t next, deadline, tries, refusals, handle;
    uint16_t txn;
    bool waiting, started, port_set, up, dead_profile;
    uint8_t slot, aid_size, aid[32], profile;
    bool low;                 /* the next mode to ask for is low power, not online */
    /* for the console */
    uint32_t mode, card, app, registered, attached, cs, roaming, radio, error, end_reason;
    uint32_t mode_at, reason, restricted, modes;                /* why it is not online: DMS TLVs 0x10 and 0x11, ~0 not told */
    struct { uint32_t mode, at; } seen[8];                      /* every change of mode, the newest at modes - 1 */
    uint32_t sets, set_mode, set_error, set_at, card_error;     /* our last request for a mode, and its answer */
    uint8_t uim[2][7];        /* per slot: card state, card error, applications; the first one's type, state, personalization, PIN 1 state */
    struct PongCellSettings settings;
};

/* Every TLV whole and none twice; the lookups below are exact because of it. */
static inline bool pong_qmi_whole(const uint8_t *p, uint32_t n, struct ci_msg *m) {
    uint32_t seen[8] = {0};
    if (!ci_parse(p, n, m) || (uint32_t)m->tlv_len + CI_QMI_HDR != n) return false;
    for (uint32_t at = 0; at < m->tlv_len;) {
        if (m->tlv_len - at < 3) return false;
        const uint32_t type = m->tlv[at], size = m->tlv[at + 1] | (uint32_t)m->tlv[at + 2] << 8;
        if (size > m->tlv_len - at - 3 || seen[type / 32] & 1u << type % 32) return false;
        seen[type / 32] |= 1u << type % 32;
        at += 3 + size;
    }
    return true;
}
static inline const uint8_t *pong_qmi_field(const struct ci_msg *m, uint8_t type, uint32_t size) {
    uint16_t n = 0;
    const uint8_t *p = ci_find(m, type, &n);
    return p && n == size ? p : 0;
}

/* The first card whose USIM (or SIM) application is there. 0 no card, 1 a card without a usable application, 2 found. */
static inline int pong_uim_card(const uint8_t *p, uint32_t n, uint8_t *slot, uint8_t *state, uint8_t *aid, uint8_t *aid_size, bool *provisioned,
                                uint8_t raw[2][7]) {
    uint32_t at = 9;
    int found = 0;
    if (n < 9) return -1;
    *provisioned = p[0] != 0xff || p[1] != 0xff;  /* the primary subscription's card and application */
    for (uint32_t card = 0; card < p[8]; ++card) {
        if (n - at < 6) return -1;
        const uint32_t apps = p[at + 5];
        const bool present = p[at] == 1;
        if (card < 2) { raw[card][0] = p[at]; raw[card][1] = p[at + 4]; raw[card][2] = p[at + 5]; }
        at += 6;
        if (present && !found) found = 1;
        for (uint32_t a = 0; a < apps; ++a) {
            if (n - at < 7) return -1;
            const uint32_t type = p[at], length = p[at + 6];
            if (n - at < 7 + length + 7) return -1;
            if (card < 2 && !a) { memcpy(raw[card] + 3, p + at, 3); raw[card][6] = p[at + 7 + length + 1]; }
            if (present && found < 2 && (type == 1 || type == 2) && length <= 32) {
                found = 2;
                *slot = (uint8_t)(card + 1); *state = p[at + 1]; *aid_size = (uint8_t)length;
                memcpy(aid, p + at + 7, length);
            }
            at += 7 + length + 7;
        }
    }
    return at == n ? found : -1;
}
static inline bool pong_wds_settings(const struct ci_msg *m, struct PongCellSettings *s) {
    const uint8_t *address = pong_qmi_field(m, 0x1e, 4), *dns1 = pong_qmi_field(m, 0x15, 4), *dns2 = pong_qmi_field(m, 0x16, 4),
                  *mtu = pong_qmi_field(m, 0x29, 4);
    if (!address) return false;
    s->address = ci_le32(address);
    s->dns1 = dns1 ? ci_le32(dns1) : 0; s->dns2 = dns2 ? ci_le32(dns2) : 0;
    s->mtu = mtu ? ci_le32(mtu) : 1500;
    if (s->mtu < 576 || s->mtu > 1500) s->mtu = 1500;
    return s->address >> 24 && s->address >> 24 != 127 && s->address >> 24 < 224;
}

static inline uint32_t pong_cell_request(const struct PongCell *c, uint8_t *out, uint32_t room) {
    struct ci_buf b = {out, room, 0, 0};
    ci_header(&b, CI_QMI_REQUEST, c->txn, pong_cell_step[c->step].message);
    switch (c->step) {
    case PongCellProvision:  /* the primary subscription on this card's application */
        ci_u8(&b, 1); ci_u16(&b, 2); ci_u8(&b, 0); ci_u8(&b, 1);
        ci_u8(&b, 0x10); ci_u16(&b, (uint16_t)(2 + c->aid_size)); ci_u8(&b, c->slot); ci_u8(&b, c->aid_size); ci_put(&b, c->aid, c->aid_size);
        break;
    case PongCellOnline: ci_tlv_u8(&b, 1, c->low); break;
    case PongCellPort:  /* one hardware port: embedded, interface 1, the modem's receiving and sending endpoints */
        ci_u8(&b, 0x11); ci_u16(&b, 17); ci_u8(&b, 1);
        ci_u32(&b, 4); ci_u32(&b, 1); ci_u32(&b, PongCellIpaTx); ci_u32(&b, PongCellIpaRx);
        break;
    case PongCellFormat:  /* raw IP in QMAP both ways, one packet a frame, no quality-of-service header */
        ci_tlv_u8(&b, 0x10, 0); ci_tlv_u32(&b, 0x11, 2); ci_tlv_u32(&b, 0x12, 5); ci_tlv_u32(&b, 0x13, 5);
        ci_tlv_u32(&b, 0x15, 1); ci_tlv_u32(&b, 0x16, PongCellFrame); ci_tlv_pair(&b, 0x17, 4, 1);
        ci_tlv_u32(&b, 0x1b, 1); ci_tlv_u32(&b, 0x1c, PongCellFrame);
        break;
    case PongCellMux: ci_tlv_pair(&b, 0x10, 4, 1); ci_tlv_u8(&b, 0x11, PongCellMuxId); break;
    case PongCellFamily: ci_tlv_u8(&b, 1, 4); break;
    case PongCellProfile: ci_u8(&b, 1); ci_u16(&b, 2); ci_u8(&b, 0); ci_u8(&b, 0); break;  /* 3GPP, the embedded one */
    case PongCellStart:
        if (c->apn[0]) { const size_t n = strlen(c->apn); ci_u8(&b, 0x14); ci_u16(&b, (uint16_t)n); ci_put(&b, c->apn, n); }
        ci_tlv_u8(&b, 0x19, 4); ci_tlv_u8(&b, 0x30, 1);  /* IPv4, 3GPP */
        if (!c->apn[0] && c->profile) ci_tlv_u8(&b, 0x31, c->profile);
        ci_tlv_u8(&b, 0x35, 1);
        break;
    case PongCellRead: ci_tlv_u32(&b, 0x10, 0xa310); break;  /* DNS, address, gateway, MTU, family */
    case PongCellStop: ci_tlv_u32(&b, 1, c->handle); break;
    default: break;
    }
    return (uint32_t)ci_finish(&b);
}
static inline void pong_cell_go(struct PongCell *c, enum PongCellStep step, uint32_t when) {
    if (step != c->step) c->tries = 0;
    c->step = step; c->next = when; c->waiting = false;
}
static inline void pong_cell_ended(struct PongCell *c, uint32_t now) {
    const bool was = c->up;
    c->up = c->started = false; c->handle = 0;
    memset(&c->settings, 0, sizeof c->settings);
    if (was) c->session(c->context, 0);
    pong_cell_go(c, PongCellRegister, now + 2000);
}
/* The same step again after 2, 4, 8 .. 64 s; a session the network refuses after up to four minutes, so that it is not pestered. */
static inline void pong_cell_again(struct PongCell *c, uint32_t now) {
    /* "Not ready" (52) is what an early modem says; by way of low power it may agree (hackios's dms.c), so the two take turns. */
    if (c->step == PongCellOnline) { c->set_error = c->error; c->low = c->error == 52 && !c->low; pong_cell_go(c, PongCellMode, now + 5000); return; }
    if (c->step == PongCellCard && c->mode == 5) { pong_cell_go(c, PongCellOnline, now); return; }
    if (c->step == PongCellActive || c->step == PongCellStop || (c->step == PongCellRead && c->tries > 4)) { pong_cell_ended(c, now); return; }
    c->waiting = false;
    c->next = now + (1000u << (c->tries < 6 ? c->tries : 6));
    if (c->step != PongCellStart) return;
    c->refusals++;
    c->dead_profile = !c->dead_profile;  /* it may be the profile's access point: next without it, then with it again */
    pong_cell_go(c, PongCellRegister, now + (1000u << (c->refusals < 8 ? c->refusals : 8)));
}
/* False for what is no access point name. An open session ends and starts again with it. */
static inline bool pong_cell_apn(struct PongCell *c, const char *name, uint32_t now) {
    size_t n = 0;
    for (; name[n]; ++n)
        if (n + 1 >= sizeof c->apn || !((name[n] >= '0' && name[n] <= '9') || ((name[n] | 32) >= 'a' && (name[n] | 32) <= 'z') || name[n] == '.' || name[n] == '-')) return false;
    memcpy(c->apn, name, n + 1);
    c->refusals = 0;
    if (c->up) pong_cell_go(c, PongCellStop, now);
    return true;
}
static inline void pong_cell_poll(struct PongCell *c, uint32_t now) {
    uint8_t message[160];
    if (c->waiting) {
        if ((int32_t)(now - c->deadline) < 0) return;
        c->error = 0x10000;  /* no answer */
        pong_cell_again(c, now);
        return;
    }
    if ((int32_t)(now - c->next) < 0) return;
    if (c->step == PongCellProfile && (c->apn[0] || c->dead_profile)) { c->profile = 0; pong_cell_go(c, PongCellStart, now); }
    c->peer = c->find(c->context, pong_cell_step[c->step].service);
    c->next = now + 1000;
    if (!c->peer.port) { if (c->up) pong_cell_ended(c, now); return; }
    if (!++c->txn) c->txn = 1;
    const uint32_t n = pong_cell_request(c, message, sizeof message);
    c->tries++;
    if (c->step == PongCellOnline) { c->sets++; c->set_mode = c->low; c->set_error = 0x10002; c->set_at = now; }  /* not answered yet */
    if (!n || c->send(c->context, pong_cell_step[c->step].service, c->peer, message, n)) return;
    c->waiting = true;
    c->deadline = now + (c->step == PongCellStart ? 60000 : c->step == PongCellOnline ? 20000 : 5000);
}
static inline void pong_cell_input(struct PongCell *c, uint32_t service, uint32_t node, uint32_t port, const uint8_t *p, uint32_t n, uint32_t now) {
    struct ci_msg m;
    const uint8_t *v, *result;
    uint16_t size = 0;
    if (!pong_qmi_whole(p, n, &m) || node != c->peer.node) return;
    if (m.type == CI_QMI_INDICATION) {  /* the session's packet service status: 1 disconnected */
        if (service == PongWds && port == c->peer.port && m.id == 0x22 && c->started && (v = pong_qmi_field(&m, 1, 2)) && v[0] == 1) pong_cell_ended(c, now);
        return;
    }
    if (m.type != CI_QMI_RESPONSE || !c->waiting || service != pong_cell_step[c->step].service || port != c->peer.port || m.txn != c->txn ||
        m.id != pong_cell_step[c->step].message || !(result = pong_qmi_field(&m, 2, 4))) return;
    c->error = result[0] | result[1] ? result[2] | (uint32_t)result[3] << 8 : 0;
    if (c->step == PongCellCard) c->card_error = c->error;
    if (result[0] | result[1]) {
        if (c->step == PongCellStart && (v = pong_qmi_field(&m, 0x10, 2))) c->end_reason = v[0] | (uint32_t)v[1] << 8;
        if (c->step == PongCellStart && (v = pong_qmi_field(&m, 0x11, 4))) c->end_reason = ci_le32(v);  /* its kind, and the reason << 16 */
        if (c->error == 26 && c->step != PongCellRead && c->step != PongCellProfile) c->error = 0;  /* no effect: already so */
        else if (c->step == PongCellProfile) { c->profile = 0; pong_cell_go(c, PongCellStart, now); return; }
        else { pong_cell_again(c, now); return; }
    }
    c->waiting = false;
    switch (c->step) {
    case PongCellMode:
        if (!(v = pong_qmi_field(&m, 1, 1))) break;
        c->mode = v[0]; c->mode_at = now;
        if (!c->modes || c->seen[(c->modes - 1) % 8].mode != v[0]) { c->seen[c->modes % 8].mode = v[0]; c->seen[c->modes++ % 8].at = now; }
        c->reason = (v = pong_qmi_field(&m, 0x10, 2)) ? v[0] | (uint32_t)v[1] << 8 : ~0u;
        c->restricted = (v = pong_qmi_field(&m, 0x11, 1)) ? v[0] : ~0u;
        /* Online, low power, offline, and 5, "shutting down": pong's modem says it from its start on, and does not leave it unasked, so there
         * the request does not wait for the SIM. No other mode is changed. */
        if (c->mode < 2 || c->mode == 3 || c->mode == 5) { pong_cell_go(c, PongCellCard, now); return; }
        break;
    case PongCellCard: {
        uint8_t state = 0;
        bool provisioned = false;
        v = ci_find(&m, 0x10, &size);
        const int found = v ? pong_uim_card(v, size, &c->slot, &state, c->aid, &c->aid_size, &provisioned, c->uim) : -1;
        c->card = found < 0 ? 0 : (uint32_t)found; c->app = found == 2 ? state : 0;
        if (found == 2 && state == 7) { memset(c->aid, 0, sizeof c->aid); pong_cell_go(c, c->mode ? PongCellOnline : PongCellRegister, now); return; }
        if (found == 2 && state == 1 && !provisioned && c->mode != 5) { pong_cell_go(c, PongCellProvision, now); return; }
        memset(c->aid, 0, sizeof c->aid);
        break;
    }
    case PongCellProvision: memset(c->aid, 0, sizeof c->aid); pong_cell_go(c, PongCellCard, now + 2000); return;
    case PongCellOnline: c->set_error = 0; c->low = false; pong_cell_go(c, PongCellMode, now + (c->sets > 1 ? 5000 : 2000)); return;
    case PongCellRegister:
        if ((v = ci_find(&m, 1, &size)) && size >= 5 && size == 5u + v[4]) {
            c->registered = v[0] == 1; c->attached = v[2] == 1; c->cs = v[1] == 1; c->radio = v[4] ? v[5] : 0;
        } else c->registered = c->attached = c->cs = c->radio = 0;
        c->roaming = (v = pong_qmi_field(&m, 0x10, 1)) ? v[0] != 1 : 0;
        if (c->registered && c->attached && c->want_data && !c->roaming) {  /* no data while roaming: it may cost */
            pong_cell_go(c, c->port_set ? PongCellProfile : PongCellPort, now);
            return;
        }
        if (!c->registered && now - c->mode_at >= 30000) { pong_cell_go(c, PongCellMode, now); return; }  /* it may have gone offline */
        c->tries = 1;  /* it may take as long as it takes */
        break;
    case PongCellPort: pong_cell_go(c, PongCellFormat, now); return;
    case PongCellFormat: {
        const uint8_t *link = pong_qmi_field(&m, 0x11, 4), *up = pong_qmi_field(&m, 0x12, 4), *down = pong_qmi_field(&m, 0x13, 4);
        if (!link || !up || !down || ci_le32(link) != 2 || ci_le32(up) != 5 || ci_le32(down) != 5) { c->error = 0x10001; break; }
        pong_cell_go(c, PongCellMux, now);
        return;
    }
    case PongCellMux: pong_cell_go(c, PongCellFamily, now); return;
    case PongCellFamily: c->port_set = true; pong_cell_go(c, PongCellProfile, now); return;
    case PongCellProfile: c->profile = (v = pong_qmi_field(&m, 1, 1)) ? v[0] : 0; pong_cell_go(c, PongCellStart, now); return;
    case PongCellStart:
        c->handle = (v = pong_qmi_field(&m, 1, 4)) ? ci_le32(v) : 0;  /* none when it was still open */
        c->started = true; c->end_reason = 0;
        pong_cell_go(c, PongCellRead, now);
        return;
    case PongCellRead:
        if (!pong_wds_settings(&m, &c->settings)) break;
        c->up = true; c->refusals = 0;
        c->session(c->context, &c->settings);
        pong_cell_go(c, PongCellActive, now + 30000);
        return;
    case PongCellActive:
        if (!(v = pong_qmi_field(&m, 1, 1)) || v[0] == 1) break;
        c->next = now + 30000;
        return;
    case PongCellStop: pong_cell_ended(c, now); return;
    default: break;
    }
    pong_cell_again(c, now);
}
#endif
