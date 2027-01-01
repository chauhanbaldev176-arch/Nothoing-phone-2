/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The file service the modem keeps its EFS in (QMI service 14), served from four buffers in RAM. Message shapes from UniXNU_marble's
 * MarbleModem.cpp. It holds no device, no path to one and no callback: what the modem writes changes the RAM copy and is gone at the
 * next start. Every number in a request is untrusted. */
#ifndef PONG_RMTFS_H
#define PONG_RMTFS_H
#include <stdbool.h>
#include <string.h>
#include "ipa/coachz_ipa_qmi.h"

enum { PongRmtfsParts = 4, PongRmtfsShared = 0x280000 };  /* the shared buffer's size: rmtfs_sharedmem in pong's FDT */
enum { PongRmtfsOpen = 1, PongRmtfsClose, PongRmtfsIovec, PongRmtfsAlloc, PongRmtfsError, PongRmtfsSync };
enum { PongQmiInvalidArgument = 0x30, PongQmiNotSupported = 0x5e };
static const char *const pong_rmtfs_path[PongRmtfsParts] = {"/boot/modem_fs1", "/boot/modem_fs2", "/boot/modem_fsg", "/boot/modem_fsc"};
struct PongRmtfs {
    uint8_t *copy[PongRmtfsParts];   /* modemst1, modemst2, fsg, fsc; NULL: not there */
    uint32_t bytes[PongRmtfsParts];
    uint8_t *shared;                 /* PongRmtfsShared bytes the modem sees too, coherent */
    uint64_t shared_physical;
    uint32_t opens, reads, writes, refused, wanted;  /* wanted: the buffer it asked for, in bytes */
};

/* Moves nothing unless every piece fits. */
static inline bool pong_rmtfs_move(struct PongRmtfs *r, uint32_t part, bool write, const uint8_t *list, uint32_t n) {
    const uint32_t count = n ? list[0] : 0;
    if (!count || n != 1 + count * 12) return false;
    for (unsigned pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *e = list + 1 + i * 12;
            const uint64_t at = ci_le32(e) * UINT64_C(512), bytes = ci_le32(e + 8) * UINT64_C(512);
            uint64_t offset = ci_le32(e + 4);
            if (offset >= r->shared_physical) offset -= r->shared_physical;  /* some send the address, some the offset */
            if (at + bytes > r->bytes[part] || offset + bytes > PongRmtfsShared) return false;
            if (!pass) continue;
            if (write) memcpy(r->copy[part] + at, r->shared + offset, (size_t)bytes);
            else memcpy(r->shared + offset, r->copy[part] + at, (size_t)bytes);
        }
    return true;
}

/* The answer's length, 0 for what is not a request. */
static inline uint32_t pong_rmtfs_answer(struct PongRmtfs *r, const uint8_t *request, uint32_t n, uint8_t *out, uint32_t room) {
    struct ci_msg m;
    struct ci_buf b = {out, room, 0, 0};
    uint16_t size = 0, list_size = 0;
    uint32_t error = 0, part = PongRmtfsParts;
    if (!ci_parse(request, n, &m) || m.type != CI_QMI_REQUEST) return 0;
    const uint8_t *first = ci_find(&m, 1, &size);
    if (m.id == PongRmtfsOpen) {
        while (first && size && !first[size - 1]) --size;  /* a sender may count the terminating zero */
        for (part = 0; part < PongRmtfsParts; ++part)
            if (first && r->copy[part] && strlen(pong_rmtfs_path[part]) == size && !memcmp(first, pong_rmtfs_path[part], size)) break;
        if (part == PongRmtfsParts) error = PongQmiInvalidArgument; else r->opens++;
    } else if (m.id == PongRmtfsIovec) {
        part = first && size == 4 ? ci_le32(first) - 1 : PongRmtfsParts;
        const uint8_t *direction = ci_find(&m, 2, &size), *list = ci_find(&m, 3, &list_size);
        if (part >= PongRmtfsParts || !r->copy[part] || !direction || size != 1 || direction[0] > 1 || !list ||
            !pong_rmtfs_move(r, part, direction[0] == 1, list, list_size)) error = PongQmiInvalidArgument;
        else if (direction[0]) r->writes++;
        else r->reads++;
    } else if (m.id == PongRmtfsAlloc) {
        const uint8_t *want = ci_find(&m, 2, &size);
        r->wanted = want && size == 4 ? ci_le32(want) : 0;
        if (r->wanted > PongRmtfsShared) error = PongQmiInvalidArgument;  /* past the buffer it would fault, and that resets the phone */
    } else if (m.id < PongRmtfsOpen || m.id > PongRmtfsSync) error = PongQmiNotSupported;
    if (error) r->refused++;
    ci_header(&b, CI_QMI_RESPONSE, m.txn, m.id);
    ci_u8(&b, 2); ci_u16(&b, 4); ci_u16(&b, error != 0); ci_u16(&b, (uint16_t)error);
    if (!error && m.id == PongRmtfsOpen) ci_tlv_u32(&b, 0x10, part + 1);
    if (!error && m.id == PongRmtfsAlloc) ci_tlv_pair(&b, 0x10, (uint32_t)r->shared_physical, (uint32_t)(r->shared_physical >> 32));
    if (!error && m.id == PongRmtfsError) ci_tlv_u32(&b, 0x10, 0);
    return (uint32_t)ci_finish(&b);
}
#endif
