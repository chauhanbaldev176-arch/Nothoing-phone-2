#!/usr/bin/env python3
"""Compare the A730 driver's constants with pong's captured FDT and run its firmware planners on pong's own files.

Host only: compiles the CPU-side planners with cc in a temporary directory. Neither input is ever committed.
  check-pong-gpu.py --fdt work/phone-facts/fdt.dts --firmware work/phone-facts/firmware/vendor/firmware [--runtime runtime2.txt]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/DitingAdreno'
# Pong's live table is one RPMh corner lower than the stock pong, diting and mayfly tables at these levels. The driver keeps the stock
# corners because it runs with ACD off (docs/gpu.md, "Voltage corners").
LIVE_LEVELS = [0x180, 0x140, 0x100, 0xe0, 0xc0, 0x90, 0x80, 0x80, 0x50, 0x40, 0x38, 0x30, 0x30]

HOST = r'''
#include <stdio.h>
#include <stdlib.h>
#include "DitingAdrenoGmu.h"
#include "DitingAdrenoZap.h"
#include "AdrenoFirmware.h"
static uint8_t *load(const char *p,size_t *n){FILE *f=fopen(p,"rb");if(!f)exit(3);fseek(f,0,SEEK_END);*n=(size_t)ftell(f);rewind(f);
    uint8_t *b=malloc(*n);if(!b || fread(b,1,*n,f)!=*n)exit(3);fclose(f);return b;}
int main(int c,char **v){
    if(c!=3)return 3;
    for(int i=0;i<DitingAdrenoPowerLevelCount;i++){const DitingPowerLevel *l=&DitingAdrenoPowerLevels[i];
        printf("level%d=%u %u %u %u %u %u %u\n",i,l->hz,l->level,l->cx_level,l->bus,l->bus_min,l->bus_max,l->acd);}
    printf("ddr=");for(int i=0;i<DitingAdrenoBandwidthCount;i++)printf("%u ",DitingAdrenoDdrBandwidth[i]);
    printf("\nirq=%d %d %d\nchip=%d\nhbb=%d\ngmusid=%d %d\nzapmem=%u %u\n",DitingAdrenoGpuIrq,DitingAdrenoHfiIrq,DitingAdrenoGmuIrq,
        DitingAdrenoChipId,DitingAdrenoHighestBankBit,DitingAdrenoGmuSid,DitingAdrenoGmuStreamMask,
        (unsigned)DitingZapReservedPhysical,(unsigned)DitingZapReservedBytes);
    size_t n,m,count=0;uint8_t *gmu=load(v[1],&n),*mdt=load(v[2],&m);
    /* The regions and capacity DitingAdrenoGmu.c uses. */
    const AdrenoFirmwareRegion r[]={{0,0x4000,1},{0x4000,0xffc000,2},{0x10004000,0x4000,3}};AdrenoFirmwareBlock b[32];
    int g=AdrenoFirmwarePlanGmu(gmu,n,r,3,b,32,&count);
    printf("gmuplan=%d %zu\n",g,count);
    for(size_t i=0;i<count;i++)printf("block%zu=%u %u %u %u\n",i,b[i].address,b[i].bytes,b[i].type,b[i].region_identifier);
    DitingZapPlan p={0};int z=DitingAdrenoPlanZap(mdt,m,&p);
    printf("zapplan=%d %u %u %u %u %u %zu\n",z,p.load_file_index,p.signature_file_index,p.segment_bytes,p.image_span,p.relocation_base,p.signature_bytes);
    return 0;}
'''


def node(lines, name):
    """First and last line index of the first node called name."""
    start = next(i for i, l in enumerate(lines) if re.match(r'\s*' + re.escape(name) + r'\s*\{', l))
    indent = re.match(r'\s*', lines[start])[0]
    return start, next(i for i in range(start + 1, len(lines)) if lines[i].startswith(indent + '};'))


def prop(lines, name, key):
    """(line number, cells) of a node's own property; subnodes come after properties in dtc output."""
    a, b = node(lines, name)
    for i in range(a, b):
        m = re.match(r'\s*' + re.escape(key) + r' = <([^>]*)>;', lines[i])
        if m:
            return i + 1, [int(x, 16) for x in m[1].split()]
    raise KeyError(name + ' ' + key)


def planner_facts(firmware):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'host.c').write_text(HOST)
        subprocess.run(['cc', '-std=gnu11', '-I', DRIVER, tmp / 'host.c',
                        *[DRIVER / n for n in ('DitingAdrenoPower.c', 'DitingAdrenoZap.c', 'AdrenoFirmware.c')],
                        '-o', tmp / 'host'], check=True)
        text = subprocess.check_output([tmp / 'host', firmware / 'gmu_gen70000.bin', firmware / 'a730_zap.mdt'], text=True)
    facts = {k: [int(x) for x in v.split()] for k, v in (l.split('=') for l in text.splitlines())}
    # DitingAdrenoGmu.c refuses to compile off AArch64, so its window table is read as text.
    table = re.search(r'DitingAdrenoWindows\[\w+\]=\{(.*?)\n\};', (DRIVER / 'DitingAdrenoGmu.c').read_text(), re.S)[1]
    for i, window in enumerate(re.findall(r'\{(0x\w+),(0x\w+)\}', table)):
        facts[f'window{i}'] = [int(x, 16) for x in window]
    return facts


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--fdt', type=Path, required=True)
    p.add_argument('--firmware', type=Path, required=True)
    p.add_argument('--runtime', type=Path, help='kgsl/regulator/interrupt dump of the running phone')
    a = p.parse_args()
    lines = a.fdt.read_text().splitlines()
    facts, failed = planner_facts(a.firmware), []

    def check(what, got, want, line=''):
        ok = got == want
        print(('PASS ' if ok else 'FAIL ') + what + (f' (fdt line {line})' if line else '') + ('' if ok else f': driver {got}, pong {want}'))
        if not ok:
            failed.append(what)

    kgsl, gmu = 'qcom,kgsl-3d0@3d00000', 'qcom,gmu@3d69000'
    line, reg = prop(lines, kgsl, 'reg')
    for window, at in ((0, 0), (2, 4), (4, 8)):   # core, RSCC, CX misc
        check(f'window {window}', facts[f'window{window}'], reg[at:at + 2], line)
    line, reg = prop(lines, gmu, 'reg')
    for window, at in ((1, 0), (3, 2), (7, 4)):   # GMU, PDC, always-on
        check(f'window {window}', facts[f'window{window}'], reg[at:at + 2], line)
    line, reg = prop(lines, 'kgsl-smmu@3da0000', 'reg')
    check('SMMU window', facts['window6'], reg[:2], line)
    line, irq = prop(lines, kgsl, 'interrupts')
    line2, girq = prop(lines, gmu, 'interrupts')
    check('GPU, HFI, GMU INTIDs', facts['irq'], [irq[1] + 32, girq[1] + 32, girq[4] + 32], f'{line}, {line2}')
    line, chip = prop(lines, kgsl, 'qcom,chipid')
    check('chip id', facts['chip'], chip, line)
    # GCC clock ids of the GMU node: 0x19 = GCC_DDRSS_GPU_AXI_CLK, CBCR 0x81154 (gcc-waipio.c).
    line, clocks = prop(lines, gmu, 'clocks')
    check('GMU AXI clock is enabled', 0x19 in clocks and 'DitingClockGcc,0x81154,' in (DRIVER / 'DitingAdrenoClocks.c').read_text(), True, line)
    line, sid = prop(lines, gmu, 'iommus')
    check('GMU stream', facts['gmusid'], sid[1:3], line)
    for i, name in enumerate(('gfx3d_user', 'gfx3d_lpac', 'gfx3d_secure')):
        line, sid = prop(lines, name, 'iommus')
        check(name + ' stream', [i, 0x400], sid[1:3], line)
    line, actlr = prop(lines, 'kgsl-smmu@3da0000', 'qcom,actlr')
    check('SMMU ACTLR', [int(re.search(r'actlr=(0x\w+);', (DRIVER / 'DitingAdrenoCp.cpp').read_text())[1], 16)], actlr[2:], line)
    line, ddr = prop(lines, kgsl, 'qcom,bus-table-ddr')
    check('GPU DDR votes', facts['ddr'], ddr, line)
    line, zap = prop(lines, 'gpu_micro_code_region@8b91a000', 'reg')
    check('ZAP region', facts['zapmem'], [zap[1], zap[3]], line)
    line = next(i for i, l in enumerate(lines) if 'qcom,sde-highest-bank-bit' in l)
    bank = [int(x, 16) for x in re.search('<(.*)>', lines[line])[1].split()]
    ram = next(int(re.search('<(.*)>', l)[1], 16) for l in lines if 'ddr_device_type' in l)
    check('highest bank bit', facts['hbb'], [dict(zip(bank[::2], bank[1::2]))[ram] + 13], line + 1)
    policy = (ROOT / 'drivers/DitingPower/DitingMemoryPolicy.h').read_text()
    tiers = re.findall(r'\{(\d+), (\d+)\}', policy[policy.index('Profiles['):])[:4]
    for column, table in enumerate(('ddr-freq-table', 'llcc-freq-table')):
        line, freq = prop(lines, table, 'qcom,freq-tbl')
        check(table + ' tiers', [int(t[column]) for t in tiers if int(t[column]) not in freq], [], line)
    keys = ('qcom,gpu-freq', 'qcom,level', 'qcom,cx-level', 'qcom,bus-freq', 'qcom,bus-min', 'qcom,bus-max', 'qcom,acd-level')
    for i in range(13):
        cells = [prop(lines, f'qcom,gpu-pwrlevel@{i}', k) for k in keys]
        mine, theirs = facts[f'level{i}'], [c[1][0] for c in cells]
        check(f'pwrlevel {i} without gfx corner', mine[:1] + mine[2:], theirs[:1] + theirs[2:], cells[0][0])
        check(f'pwrlevel {i} live gfx corner is the recorded one', LIVE_LEVELS[i], theirs[1], cells[1][0])
        check(f'pwrlevel {i} gfx corner is not below pong', mine[1] >= theirs[1], True, cells[1][0])

    size = {n: (a.firmware / n).stat().st_size for n in ('a730_sqe.fw', 'a730_zap.b01', 'a730_zap.b02')}
    room = int(re.search(r'sizes\[\]=\{(0x\w+)', (DRIVER / 'DitingAdrenoCp.cpp').read_text())[1], 16)
    check('SQE fits its buffer', size['a730_sqe.fw'] - 4 <= room, True)
    check('GMU image plan', facts['gmuplan'][0], 0)
    zap = facts['zapplan']
    check('ZAP plan: load b01, signature b02, sizes, span, relocation', zap,
          [0, 1, 2, size['a730_zap.b01'], 0x1000, 0x1000, size['a730_zap.b02']])
    if a.runtime:
        live = a.runtime.read_text()
        check('live KGSL frequencies', [facts[f'level{i}'][0] for i in range(13)],
              [int(x) for x in re.search(r'gpu_available_frequencies: (.*)', live)[1].split()])
        check('live interrupt owners', facts['irq'],
              [int(re.search(r'GICv3 (\d+) Level\s+' + n + r'$', live, re.M)[1]) for n in ('kgsl_3d0_irq', 'hfi', 'gmu')])
    if failed:
        raise SystemExit(f'{len(failed)} mismatches')
    print(f"PASS all; GMU blocks {facts['gmuplan'][1]}")


if __name__ == '__main__':
    main()
