/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// pong: pipe words assume the diting-style 2x540 split GOP console; 0x237ff and 0x03020001 are unverified on pong (capture `display` on device).
#pragma once
#include "DitingDisplaySnapshot.h"

namespace DitingDisplay {
// Identify the observed Diting split BGRA console and active TE. The pinned
// Xiaomi encoder changes autorefresh only across a disabled/enabled transition,
// with TE disconnected and the previous transfer drained before disabling.
// An enabled count of 60 is an interval, not Hz. DitingDisplayRefresh performs
// the bounded disabled/enabled transition after a completed scanout copy.
static inline bool matchesConsole(const Board &b,const Snapshot &s) {
    if(!valid(b) || s.status!=Ok || s.mdss!=0x80050000 || s.mdp!=0x80050000 ||
       s.dsiVersion!=0x20060000 || !(s.dsiControl&1) ||
       !(s.intf[0].reg[9]&1) || (s.intf[0].reg[10]&0x180000)!=0x180000 ||
       s.intf[0].reg[13]>2412 || !(s.intf[0].reg[14]&0x80000000) ||
       (s.intf[1].reg[9]&1) || s.ctl[0][2]!=2)return false;
    for(unsigned i=0;i<2;++i)
        if(s.pipe[i][0]!=0x096c021c || s.pipe[i][1]!=0xb8000000 ||
           s.pipe[i][2]!=4320 || s.pipe[i][3]!=0x237ff ||
           s.pipe[i][5]!=0x03020001)return false;
    return true;
}
// What the refresh handover and the tear count need: DSI0 on INTF1, tear-checked and refreshing by itself. The pipes do not matter for
// them, and pong's boot loader need not split the picture as diting's does. 0 = ready; the bits name what differs.
static inline uint32_t refreshMismatch(const Board &b,const Snapshot &s) {
    bool routed=false;
    for(const auto &ctl:s.ctl)routed|=ctl[2]==2;
    const auto *r=s.intf[0].reg;
    return uint32_t(!valid(b) || s.status!=Ok) | uint32_t(s.mdss!=0x80050000 || s.mdp!=0x80050000 || s.dsiVersion!=0x20060000)<<1 |
        uint32_t(!(s.dsiControl&1))<<2 | uint32_t(!(r[9]&1))<<3 | uint32_t((r[10]&0x180000)!=0x180000)<<4 |
        uint32_t(r[13]>2412)<<5 | uint32_t(!(r[14]&0x80000000u) || !(r[14]&0xffffu))<<6 |
        uint32_t(s.intf[1].reg[9]&1)<<7 | uint32_t(!routed)<<8;
}
struct CopyDiagnostic {
    uint32_t version=1,bytes=sizeof(CopyDiagnostic),sequence=0,stage=0;
    uint32_t error=0,before=0,after=0,console=0;
    uint64_t us=0,copy=0;
};
static_assert(sizeof(CopyDiagnostic)==48,"Diting display copy snapshot diagnostic ABI");
}
