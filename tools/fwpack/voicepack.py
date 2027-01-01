#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""voice.cal for the firmware pack: what the audio DSP needs for a call (drivers/PongAudio/PongVoice.h), out of the phone's
own QRD_acdb_cal.acdb. fwpack.py calls voice_cal(); nothing of the result may be committed.

The earpiece downlink and the one-microphone uplink of a voice call are chosen by the ACDB's own graph keys. One change to
the vendor's data: the last gain module of the downlink is on, at -9 dB (LIMIT), in every calibration the DSP can choose.

Layout (little endian): "PVOICE01", u32 blobs, u32 bytes, blobs x {u32 offset, u32 bytes}; each blob on a 64-byte boundary:
downlink open, uplink open, device calibration, downlink subgraphs, uplink subgraphs, five voice calibrations.
"""
import struct
from collections import Counter

DOWNLINK = {0xA1000000: 0xA1000010, 0xA2000000: 0xA2000004, 0xAC000000: 0xAC000005, 0xAF000000: 0xAF000001, 0xB3000000: 0xB3000001}
UPLINK = {0xA3000000: 0xA3000004, 0xAD000000: 0xAD000008, 0xB1000000: 0xB1000007, 0xB3000000: 0xB3000001}
VOICE = (0xB0000044, 0xB0000041, 0xB0000040, 0xB000003F, 0xB000003E)    # the subgraphs with voice calibration
GAIN, PID_GAIN, PID_ENABLE = 0x41DA, 0x08001006, 0x08001026             # Q13: 0x2000 is 0 dB
LIMIT = {(GAIN, PID_GAIN): struct.pack('<2H', 0x0B5A, 0), (GAIN, PID_ENABLE): struct.pack('<I', 1)}


def need(ok, why):
    if not ok:
        raise ValueError(why)


def words(*v):
    return struct.pack('<%dI' % len(v), *v)


def block(iid, pid, payload):
    return words(iid, pid, len(payload), 0) + payload + bytes(-len(payload) % 8)


class Acdb:
    def __init__(self, data):
        self.data, self.at, at = data, {}, 12
        need(data[:4] == b'ACDB' and struct.unpack_from('<I', data, 8)[0] + 12 == len(data), 'not an ACDB file')
        while at < len(data):
            self.at[data[at:at + 4].decode('latin-1')] = at + 8
            at += 8 + self.u32(at + 4)

    def words(self, off, n):
        return struct.unpack_from('<%dI' % n, self.data, off)

    def u32(self, off):
        return self.words(off, 1)[0]

    def pool(self, off):
        at = self.at['POOL'] + off
        return self.data[at + 4:at + 4 + self.u32(at)]

    def pairs(self, defs, data, d, o):
        """parameter blocks from a list of {instance, parameter} and one of pool offsets"""
        d, o = self.at[defs] + d, self.at[data] + o
        n = self.u32(d)
        need(n == self.u32(o), 'parameter lists differ')
        return b''.join(block(*self.words(d + 4 + 8 * i, 2), self.pool(self.u32(o + 4 + 4 * i))) for i in range(n))

    def graph(self, keys):
        """(subgraph ids with their successors, open properties by subgraph)"""
        names, at = sorted(keys), self.at['GKVT'] + 4
        for _ in range(self.u32(at - 4)):
            nk, ne = self.words(at, 2)
            for e in range(ne):
                row = self.words(at + 8 + e * (4 * nk + 4), nk + 1)
                if list(row[:nk]) != names:
                    continue
                lut = self.at['GKVL'] + row[nk]
                for i in range(self.u32(lut + 4)):
                    values = self.words(lut + 8 + i * (4 * nk + 8), nk + 2)
                    if list(values[:nk]) == [keys[k] for k in names]:
                        return self.subgraphs(values[nk]), self.properties(values[nk + 1])
            at += 8 + ne * (4 * nk + 4)
        raise ValueError('the call graph is not in this ACDB')

    def subgraphs(self, off):
        at, out = self.at['POOL'] + off + 8, []
        for _ in range(self.u32(at - 4)):
            sg, n = self.words(at, 2)
            out.append((sg, self.words(at + 8, n)))
            at += 8 + 4 * n
        return out

    def properties(self, off):
        at, out = self.at['POOL'] + off + 8, {}
        for _ in range(self.u32(at - 4)):
            sg, size, driver = self.words(at, 3)
            spf = at + 12 + driver
            p, end, blocks = spf + 4, spf + 4 + self.u32(spf), b''
            while p + 12 <= end:
                iid, pid, n = self.words(p, 3)
                blocks += block(iid, pid, self.data[p + 12:p + 12 + n])
                p += 12 + n + -n % 8
            out[sg] = blocks
            at += 8 + size
        return out

    def connection(self, src, dst):
        lut = self.at['SCLU']
        for i in range(self.u32(lut)):
            s, t, d, o = self.words(lut + 4 + 16 * i, 4)
            if (s, t) == (src, dst):
                return self.pairs('SCDE', 'SCDO', d, o)
        raise ValueError('no connection %#x -> %#x' % (src, dst))

    def device_cal(self, sg):
        """the ordinary calibration of one subgraph; the device subgraphs have only tables without keys"""
        at = self.at['CSLU'] + 4
        for _ in range(self.u32(at - 4)):
            s, n = self.words(at, 2)
            if s == sg:
                out = b''
                for i in range(n):
                    keys, lut = self.words(at + 8 + 8 * i, 2)
                    lut += self.at['CDLU']
                    need(self.u32(self.at['CAKT'] + keys) == 0 and self.words(lut, 2) == (0, 1), 'keys in the calibration of %#x' % sg)
                    out += self.pairs('CDDE', 'CDDO', *self.words(lut + 8, 2))
                return out
            at += 8 + 8 * n
        return b''

    def voice_tables(self, sg):
        """((major, minor), master keys, [(keys, [(values, [(instance, parameter, payload)])])])"""
        at = self.at['VCCD'] + 12
        need(self.words(at - 12, 2) == (4, 0x08001163), 'not the voice calibration this was written for')
        for _ in range(self.u32(at - 4)):
            s, size, major, minor, master, tables = self.words(at, 6)
            if s == sg:
                break
            at += 8 + size
        else:
            raise ValueError('no voice calibration for subgraph %#x' % sg)
        m = self.at['VCMK'] + master
        master = [self.words(m + 4 + 8 * i, 2) for i in range(self.u32(m))]
        out, at = [], at + 24
        for _ in range(tables):
            size, keys, _, objects = self.words(at, 4)
            k, p, rows = self.at['VCKT'] + keys, at + 16, []
            for _ in range(objects):
                lut, defs, n = self.words(p, 3)
                l = self.at['VCLU'] + lut
                count = self.u32(l)
                rows.append((self.words(l + 8, count) if count else (),
                             [(*self.words(self.at['VCDE'] + defs + 4 + 8 * i, 2), self.pool(self.u32(p + 12 + 4 * i))) for i in range(n)]))
                p += 12 + 4 * n
            need(p == at + 4 + size, 'voice calibration table of %#x' % sg)
            out.append((self.words(k + 4, self.u32(k)), rows))
            at = p
        return (major, minor), master, out

    def persistent(self, sg):
        """APM_CMD_REGISTER_CFG's payload for one subgraph: one parameter for the voice manager with five parts, the
        subgraph's tables, master keys, key names, key values and data. The table without keys comes last, without what the
        first row of the other tables already has for the same module, as the vendor's library (acdb_command.c) sends it."""
        version, master, tables = self.voice_tables(sg)
        need([not k for k, _ in tables] == [True] + [False] * (len(tables) - 1), 'default table of %#x' % sg)
        persist = self.words(self.at['PPTC'] + 4, self.u32(self.at['PPTC']))
        taken = Counter(iid for _, rows in tables[1:] for iid, _, _ in rows[0][1])
        rest = []
        for iid, pid, data in tables[0][1][0][1]:
            if taken[iid]:
                taken[iid] -= 1
            else:
                rest.append((iid, pid, data))
        need(len(tables[0][1]) == 1, 'default table of %#x' % sg)
        tables = tables[1:] + ([((), [((), rest)])] if rest else [])
        info, names, values, pool = b'', b'', b'', b''
        for keys, rows in tables:
            body = b''
            for vals, params in rows:
                body += words(len(values), len(params))
                values += words(len(vals), *vals)
                for iid, pid, data in params:
                    body += words(len(pool), int(pid in persist))
                    pool += block(iid, pid, LIMIT.get((iid, pid), data))
            info += words(12 + len(body), len(names), len(body), len(rows)) + body
            names += words(len(keys), *keys)
        used = [m for m in master if any(m[0] in keys for keys, _ in tables)]
        out = words(1, sg, 16 + len(info), *version, 0, len(tables)) + info
        for part in (words(len(used), *(w for m in used for w in m)), names, values, pool):
            out += words(len(part)) + part
        return block(4, 0x08001163, out)


def opening(a, graph):
    sgs, props = graph
    return b''.join(props[sg] for sg, _ in sgs) + b''.join(a.connection(sg, t) for sg, to in sgs for t in to)


def sg_list(graph):
    ids = [sg for sg, _ in graph[0]]
    return block(1, 0x08001005, words(len(ids), *ids))


def voice_cal(acdb):
    a = Acdb(acdb)
    down, up = a.graph(DOWNLINK), a.graph(UPLINK)
    ids = [sg for g in (down, up) for sg, _ in g[0]]
    need(len(down[0]) == 5 and len(up[0]) == 3 and set(VOICE) < set(ids), 'other subgraphs than expected')
    need(words(0x07001002, GAIN) in down[1][0xB0000044], 'no gain module at the end of the downlink')
    # The limit must be in every row that names the gain module, and the module's own default must not come back.
    rows = [[(i, p) for i, p, _ in params] for keys, rows in a.voice_tables(0xB0000044)[2] for _, params in rows]
    need(all(set(LIMIT) <= set(r) for r in rows if any(i == GAIN for i, _ in r)) and any(set(LIMIT) <= set(r) for r in rows),
         'the gain module cannot be limited')
    blobs = [opening(a, down), opening(a, up), b''.join(a.device_cal(sg) for sg in ids if sg not in VOICE), sg_list(down), sg_list(up)]
    blobs += [a.persistent(sg) for sg in VOICE]
    out, table = bytearray(128), b''
    for b in blobs:
        table += words(len(out), len(b))
        out += b + bytes(-len(b) % 64)
    out[:16 + len(table)] = b'PVOICE01' + words(len(blobs), len(out)) + table
    return bytes(out)
