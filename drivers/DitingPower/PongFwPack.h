/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* pong RAM-only firmware: the PFW1 pack built by tools/fwpack, carried in the PONGFAT1 boot volume
 * and published by the loader as /chosen/memory-map/PongFirmware = {u64 pa, u64 bytes} inside the
 * XNU window. No storage is read. The parser is host-testable (tools/fwpack/test_pack.c). */
#ifndef PONG_FW_PACK_H
#define PONG_FW_PACK_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum { PongFwPackHeader = 16, PongFwPackEntry = 48, PongFwPackName = 32, PongFwPackMaxCount = 1024 };
#define PONG_FW_PACK_MAX_RAW (128u << 20)  /* modem.mbn is 107 MB */

struct PongFwPackItem { const uint8_t *packed; uint32_t packed_bytes, bytes; };

static inline uint32_t pong_fwpack_u32(const uint8_t *p)
{ return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* 1 when name is in the pack (size bytes at pack); same checks as fwpack.py unpack(). */
static inline int pong_fwpack_find(const uint8_t *pack, size_t size, const char *name, struct PongFwPackItem *out)
{
    if (!pack || !name || !out || size < PongFwPackHeader || memcmp(pack, "PFW1", 4)) return 0;
    const uint32_t count = pong_fwpack_u32(pack + 4), total = pong_fwpack_u32(pack + 8);
    if (total > size || count > PongFwPackMaxCount || PongFwPackHeader + (uint64_t)PongFwPackEntry * count > total) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = pack + PongFwPackHeader + (size_t)PongFwPackEntry * i;
        if (!memchr(e, 0, PongFwPackName) || strcmp((const char *)e, name)) continue;
        const uint32_t off = pong_fwpack_u32(e + 32), packed = pong_fwpack_u32(e + 36), raw = pong_fwpack_u32(e + 40);
        if (off > total || packed > total - off || !packed || !raw || raw > PONG_FW_PACK_MAX_RAW) return 0;
        out->packed = pack + off; out->packed_bytes = packed; out->bytes = raw;
        return 1;
    }
    return 0;
}

#ifdef KERNEL
#include <libkern/zlib.h>
#include <pexpert/device_tree.h>
#include <IOKit/IOLib.h>
#include <sys/errno.h>
#include <machine/machine_routines.h>
__BEGIN_DECLS
extern unsigned long gPhysBase, gPhysSize;
vm_offset_t ml_static_ptovirt(vm_offset_t);
__END_DECLS

/* The loader's range, or NULL. Boot memory belongs to the loader/kernel: never freed here. */
static inline const uint8_t *pong_fwpack_memory(size_t *size)
{
    DTEntry map; const void *prop = NULL; unsigned int n = 0; uint64_t r[2];
    if (SecureDTLookupEntry(NULL, "/chosen/memory-map", &map) != kSuccess ||
        SecureDTGetProperty(map, "PongFirmware", &prop, &n) != kSuccess || !prop || n != sizeof r) return NULL;
    memcpy(r, prop, sizeof r);
    if (!r[1] || r[1] > (256u << 20) || r[0] < gPhysBase || r[1] > gPhysSize || r[0] - gPhysBase > gPhysSize - r[1]) {
        IOLog("PongFwPack: PongFirmware range %llx+%llx outside XNU RAM\n", (unsigned long long)r[0], (unsigned long long)r[1]);
        return NULL;
    }
    *size = (size_t)r[1];
    return (const uint8_t *)ml_static_ptovirt((vm_offset_t)r[0]);
}

static voidpf pong_fwpack_zalloc(voidpf opaque, uInt items, uInt size)
{
    (void)opaque;
    if (size && items > (1u << 20) / size) return Z_NULL;
    size_t bytes = (size_t)items * size + 16;
    unsigned char *p = (unsigned char *)IOMallocData(bytes); if (!p) return Z_NULL;
    memcpy(p, &bytes, sizeof bytes); return p + 16;
}
static void pong_fwpack_zfree(voidpf opaque, voidpf address)
{
    (void)opaque; if (!address) return;
    unsigned char *p = (unsigned char *)address - 16; size_t bytes = 0;
    memcpy(&bytes, p, sizeof bytes); IOFreeData(p, bytes);
}

/* Inflates name into a new IOMallocData buffer of *bytes bytes (caller frees with IOFreeData).
 * Returns 0, ENOENT (no pack or no entry), ENOMEM or EFTYPE (corrupt stream or adler32). Entries are never empty. */
static inline int pong_fwpack_load(const char *name, uint8_t **data, size_t *bytes)
{
    size_t size = 0; struct PongFwPackItem item;
    const uint8_t *pack = pong_fwpack_memory(&size);
    if (!pack || !pong_fwpack_find(pack, size, name, &item)) return ENOENT;
    uint8_t *out = (uint8_t *)IOMallocData(item.bytes);
    if (!out) return ENOMEM;
    z_stream s; memset(&s, 0, sizeof s);
    s.zalloc = pong_fwpack_zalloc; s.zfree = pong_fwpack_zfree;
    s.next_in = (Bytef *)(uintptr_t)item.packed; s.avail_in = item.packed_bytes;
    s.next_out = out; s.avail_out = item.bytes;
    int ok = inflateInit(&s) == Z_OK;
    if (ok) {
        ok = inflate(&s, Z_FINISH) == Z_STREAM_END && s.total_out == item.bytes && !s.avail_in;
        ok = (inflateEnd(&s) == Z_OK) && ok;
    }
    if (!ok) { IOFreeData(out, item.bytes); IOLog("PongFwPack: %s corrupt\n", name); return EFTYPE; }
    IOLog("PongFwPack: %s bytes=%u from RAM pack\n", name, item.bytes);
    *data = out; *bytes = item.bytes; return 0;
}
#endif
#endif
