#!/usr/bin/env python3
"""Package an iOS 27 arm64e prelinked kernel with DarwinBoot into a RAM-only `fastboot boot` image for pong.

Full boot (default): PongStage.efi receives the root image into the XNU window (md0, /chosen/memory-map/
RAMDisk), the entry's initrd is the DBRDISK1 Data seed (PackedRAMDisk, NativeRamBlock) and the firmware pack
is published as PongFirmware. --window-test: only the UEFI template, PongStage (`window-test`, no USB),
DarwinBoot and the kernel; no root, seed or firmware pack, so XNU should stop waiting for root.

The image is only ever sent with `fastboot boot`; nothing here flashes a partition or writes UFS.
The ufshc node is left out of the ADT by default (pass --ufs-readonly-probe to publish it read-only).
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import tomllib
import uuid
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from pong_memory import DEFAULT_MEMORY_MAP, load_memory_map
from pong_panel_contract import adt_panel_properties
from pong_platform_identity import platform_identity
import pong_paths


def adt_node(name, properties=(), children=()):
    properties = [('name', name.encode() + b'\0'), *properties]
    result = struct.pack('<II', len(properties), len(children))
    for key, data in properties:
        result += struct.pack('<32sI', key.encode(), len(data))
        result += data + bytes(-len(data) % 4)
    return result + b''.join(children)


def empty_nvram_proxy():
    """Encode the volatile CHRP bank consumed by IODTNVRAM."""
    def header(name, size):
        raw = bytearray(struct.pack('<BBH12s', 0x70, 0, size // 16, name))
        checksum = sum(raw)
        while checksum > 255:
            checksum = (checksum & 255) + (checksum >> 8)
        raw[1] = checksum
        return raw

    image = bytearray(8192)
    image[:16] = header(b'nvram', 32)
    image[32:48] = header(b'common', 16 + 2048)
    free_at = 32 + 16 + 2048
    image[free_at:free_at + 16] = header(b'free', len(image) - free_at)
    struct.pack_into('<I', image, 16, zlib.adler32(image[20:]))
    return [('nvram-bank-size', struct.pack('<I', len(image))),
            ('nvram-bank-count', struct.pack('<I', 1)),
            ('nvram-current-bank', struct.pack('<I', 0)),
            ('nvram-proxy-data', bytes(image))]


def load_fdt(hardware_dtb):
    spec = importlib.util.spec_from_file_location('diting_fdt', ROOT / 'scripts/prepare-pong-wifi.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.fdt_nodes(Path(hardware_dtb).read_bytes()), module.cells


def hands_over_bluetooth(kernel_args):
    """pong_bt=3 gives the controller to bluetoothd, which needs the profile's text fixups then and at no other time."""
    return [a for a in kernel_args if a.startswith('pong_bt=')][-1:] == ['pong_bt=3']


def shows_cellular(kernel_args):
    """pong_cell_ui=1 (drivers/PongModem) tells iOS of a baseband; without the driver's bridge CommCenter would wait for one."""
    return [a for a in kernel_args if a.startswith('pong_cell_ui=')][-1:] == ['pong_cell_ui=1']


def text_fixups(entries):
    """/chosen/text-fixups, by the kernel's own limits (cs_text_fixup_init): it only logs an entry it cannot use."""
    if len(entries) > 64:
        raise ValueError('More than 64 text fixups')
    for entry in entries:
        name, offset, original, replacement = entry.split(',')
        size = len(bytes.fromhex(original))
        if not (0 < len(name) < 64 and len(entry) < 160 and 0 < size <= 16 and size == len(bytes.fromhex(replacement))
                and int(offset, 16) % 0x4000 + size <= 0x4000):
            raise ValueError('Bad text fixup ' + entry)
    return b''.join(entry.encode('ascii') + b'\0' for entry in entries)


def build_ios27_adt(hardware_dtb, profile, board, memory_map, dram_size, window_size, cpus,
                    unique_chip_id, root_uuid, development_debug, ufs_probe, trust_cache_bytes=0,
                    gpu_addon_bytes=0, live_dtb=None, platform_uuid=None, ram_root=False, restore_root=False, fwpack_bytes=0, emulator=False, storage_map=None, rtc_offset=0, bluetooth=False, cellular=False, astc=False):
    memory, dram, allocatable = load_memory_map(memory_map, hardware_dtb)
    if dram_size is None:
        dram_size = memory['physical_bytes']
    if dram_size != memory['physical_bytes']:
        raise ValueError('--dram-size differs from selected RAM profile')

    nodes, u32_cells = load_fdt(hardware_dtb)
    u32_val = lambda p, k: int.from_bytes(p[k], 'big')
    apss_base, apss_size = 0x17000000, 0x02000000
    gic = next(p for p in nodes.values() if p.get('compatible') == b'arm,gic-v3\0')
    gic_regs = u32_cells(gic, 'reg')
    gic_dist = (gic_regs[0] << 32) | gic_regs[1]
    gic_dist_size = (gic_regs[2] << 32) | gic_regs[3]
    gic_redist = (gic_regs[4] << 32) | gic_regs[5]
    gic_redist_size = (gic_regs[6] << 32) | gic_regs[7]
    gic_stride = u32_val(gic, 'redistributor-stride')
    timebase = u32_val(nodes['/cpus'], 'timebase-frequency')
    cpu_props = [p for n, p in nodes.items() if n.startswith('/cpus/cpu@') and
                 p.get('status', b'okay\0') in (b'okay\0', b'ok\0')]
    affinities = sorted(u32_val(p, 'reg') for p in cpu_props)
    if len(affinities) != 8 or affinities[0] != 0:
        raise ValueError('Expected 8 CPU nodes in hardware DTB')
    if emulator:   # QEMU virt,gic-version=3: its interrupt controller, core numbers and PSCI call
        apss_base, gic_stride, affinities = 0x08000000, 0x20000, list(range(8))
        gic_dist, gic_dist_size, gic_redist, gic_redist_size = 0x08000000, 0x10000, 0x080A0000, 0xF60000
    ufs = next(p for p in nodes.values() if b'qcom,sm8475-ufshc\0' in p.get('compatible', b''))
    ufs_hc = int.from_bytes(ufs['reg'][:8], 'big')
    ufs_hc_size = int.from_bytes(ufs['reg'][8:16], 'big')
    gcc_ufs_page = u32_val(ufs, 'diting,gcc-ufs-page')
    ufs_stream_id = u32_val(ufs, 'diting,smmu-stream-id')
    ufs_spi = u32_val(ufs, 'diting,ufs-spi')
    dram_base = dram[0][0]

    display = json.loads((ROOT / 'configs/pong-display-sm8475.json').read_text())
    backlight, timing = display['brightness'], display['timing']

    # Profile ADT overrides for iOS 27.2.1 (24B156 / V54AP / iPhone18,2)
    adt_cfg = profile.get('adt', {})
    chosen_str = adt_cfg.get('chosen', {}).get('string', {})
    chosen_u32 = adt_cfg.get('chosen', {}).get('u32', {})
    root_str = adt_cfg.get('root', {}).get('string', {})
    product_str = adt_cfg.get('product', {}).get('string', {})
    product_u32 = adt_cfg.get('product', {}).get('u32', {})
    defaults_u32 = adt_cfg.get('defaults', {}).get('u32', {})
    buttons_u32 = adt_cfg.get('buttons', {}).get('u32', {})

    chosen = [
        # xnu-12377 requires 256 bytes of random-seed (4 x 64).
        ('random-seed', os.urandom(256)),
        ('osenvironment', (chosen_str.get('osenvironment', 'main') + '\0').encode()),
        # com.apple.security.Image4 panics without one. A local label: no Apple manifest was checked.
        ('boot-manifest-hash', hashlib.sha384(b'pong-ios27 local boot, not an Apple manifest').digest()),
        ('crypto-hash-method', (chosen_str.get('crypto-hash-method', 'sha2-384') + '\0').encode()),
        ('display-scale', struct.pack('<I', int(os.environ.get('PONG_DISPLAY_SCALE', '3')))),
        ('display-rotation', struct.pack('<I', 0)),
        ('diting-dsi-backlight', struct.pack('<Q6I',
            int(backlight['controller'], 0), backlight['register_bytes'],
            backlight['maximum'], backlight['minimum_nonzero'],
            int(backlight['bl_inverted_dbv']), backlight['channel'], backlight['version'])),
        # Read by the console's `display`; only the boot option pong_hz makes the driver write to the panel.
        *([('diting-dpu-timing', struct.pack('<3Q4I',
            int(timing['mdp'], 0), int(timing['dispcc'], 0), int(timing['dsi0'], 0),
            timing['mdp_register_bytes'], timing['dispcc_register_bytes'],
            timing['dsi0_register_bytes'], timing['version']))] if not emulator else []),
        *adt_panel_properties(live_dtb),
        ('diting-audio-dma', bytes(16)),
        ('darwinboot-memory-ranges', bytes(32 + 64 * 16)),
        ('diting-dram-ranges', b''.join(struct.pack('<QQ', b, s) for b, s in dram)),
        ('diting-allocatable-ram', b''.join(struct.pack('<QQ', b, s) for b, s in allocatable)),
        ('boot-epoch', struct.pack('<Q', int(time.time()))),
        ('pong-rtc-offset', struct.pack('<Q', rtc_offset)),
        ('debug-enabled', struct.pack('<I', int(development_debug))),
        ('mix-n-match-prevention-status', struct.pack('<I', 0)),
        ('dram-base', struct.pack('<Q', dram_base)),
        ('dram-size', struct.pack('<Q', dram_size)),
        ('darwinboot-memory-size', struct.pack('<Q', window_size)),
        ('psci-method', b'smc\0'),
        *empty_nvram_proxy(),
    ]
    if cellular:
        chosen.append(('coachz-baseband', struct.pack('<I', 1)))
    chosen.append(('text-fixups', text_fixups(profile['sound_clock']['text_fixups'] + profile['screen']['text_fixups'] + profile['flashlight']['text_fixups'] + profile['call_mute']['text_fixups'] + profile['location']['text_fixups'] +
                                              (profile['bluetooth']['text_fixups'] if bluetooth else []))))
    for key, val in chosen_u32.items():
        chosen.append((key, struct.pack('<I', int(val))))
    if platform_uuid is not None:
        chosen.append(('diting-platform-uuid', platform_identity(platform_uuid)))
    if unique_chip_id is not None:
        chip_id = int(profile['ipsw']['chip_id'])
        chosen.append(('unique-chip-id', struct.pack('<Q', unique_chip_id)))
        chosen.append(('chip-id', struct.pack('<I', chip_id)))
    if root_uuid:
        vol = str(uuid.UUID(root_uuid)).upper()
        chosen.append(('root-matching', (
            '<dict><key>IOProviderClass</key><string>IOMedia</string>'
            '<key>IOPropertyMatch</key><dict><key>UUID</key><string>' + vol +
            '</string></dict></dict>\0').encode()))

    memory_map_entries = []
    if trust_cache_bytes:
        memory_map_entries.append(('TrustCache', bytes(16)))
    if gpu_addon_bytes:
        memory_map_entries.append(('GpuAddon', bytes(16)))
    if restore_root:
        memory_map_entries.append(('RAMDisk', bytes(16)))   # filled by DarwinBoot from PongStage's image
    if ram_root:
        # Patch ramroot/0001: RAMDisk = PongStage's resident root (md0), PackedRAMDisk = the initrd seed.
        memory_map_entries += [('RAMDisk', bytes(16)), ('PackedRAMDisk', bytes(16))]
    if fwpack_bytes:
        memory_map_entries.append(('PongFirmware', bytes(16)))  # {pa, bytes} of kernel.macho.fwpack

    cpu_nodes = [adt_node(f'cpu{i}', [
        ('state', b'running\0' if i == 0 else b'waiting\0'),
        ('reg', struct.pack('<I', affinities[i])),
        ('device_type', b'cpu\0'),
        ('compatible', b'qcom,kryo\0'),
        ('timebase-frequency', struct.pack('<I', timebase)),
        # SM8475: cores 0-3 are the slow A510s. XNU reads one character as an integer (patches/xnu-ios27/pong-speed.patch).
        ('cluster-type', struct.pack('<I', ord('E' if i < 4 else 'P'))),
    ]) for i in range(cpus)]

    psci_node = adt_node('psci', [
        ('compatible', b'arm,psci-1.0\0arm,psci-0.2\0'),
        ('method', b'hvc\0' if emulator else b'smc\0'),
    ])

    gic_node = adt_node('intc', [
        ('compatible', b'arm,gic-v3\0'),
        ('reg', struct.pack('<4Q', gic_dist - apss_base, gic_dist_size,
                            gic_redist - apss_base, gic_redist_size)),
        ('redistributor-stride', struct.pack('<Q', gic_stride)),
    ])

    userdata = board.get('userdata', {})
    ufs_props = [
        ('compatible', b'qcom,sm8475-ufshc\0qcom,sm8450-ufshc\0'),
        ('diting,ufs-hc-base', struct.pack('<Q', ufs_hc)),
        ('diting,ufs-hc-size', struct.pack('<Q', ufs_hc_size)),
        ('diting,gcc-ufs-page', struct.pack('<Q', gcc_ufs_page)),
        ('diting,smmu-stream-id', struct.pack('<I', ufs_stream_id)),
        ('diting,smmu-base', struct.pack('<Q', 0x15000000)),
        ('diting,smmu-size', struct.pack('<Q', 0x100000)),
        ('diting,smmu-context-banks', struct.pack('<I', 78)),
        ('diting,smmu-match-groups', struct.pack('<I', 120)),
        ('diting,ufs-spi', struct.pack('<I', ufs_spi)),
    ]
    if storage_map:
        first, last = struct.unpack_from('<QQ', storage_map, 24)
        userdata = {'first_lba': first, 'last_lba': last}
        ufs_props.append(('pong,storage-map', storage_map))
    if 'first_lba' in userdata and 'last_lba' in userdata:
        ufs_props += [
            ('unixnu,userdata-first-lba', struct.pack('<Q', userdata['first_lba'])),
            ('unixnu,userdata-last-lba', struct.pack('<Q', userdata['last_lba'])),
        ]
    ufs_node = adt_node('ufshc', ufs_props)

    buttons_node = adt_node('diting-buttons', [
        ('compatible', b'diting,pm8350-keys\0'),
        ('core-base', struct.pack('<Q', 0x0c400000)),
        ('cnfg-base', struct.pack('<Q', 0x0c42d000)),
        ('observer-base', struct.pack('<Q', 0x0c440000)),
        ('ee', struct.pack('<I', 0)),
        ('pon-ppid', struct.pack('<I', 0x013)),
        ('volume-up-ppid', struct.pack('<I', 0x18d)),
    ])

    wlan_node = adt_node('wlan', [
        ('compatible', b'qcom,qca6490-wlan\0'),
        ('device_type', b'wlan\0'),
    ])

    isp_node = adt_node('isp', [
        ('camera-rear', struct.pack('<I', 1)),
        ('camera-front', struct.pack('<I', 1)),
    ])

    arm_io_children = [gic_node, buttons_node, wlan_node, isp_node] + ([ufs_node] if ufs_probe else [])

    model = root_str.get('model', 'iPhone18,2')
    target_type = root_str.get('target-type', 'V54')
    compat = root_str.get('compatible', 'V54AP')
    compat_bytes = f'{compat}\0{model}\0qcom,sm8475\0'.encode()

    defaults_props = [('sleep-disabled', struct.pack('<I', 1))]
    for k, v in defaults_u32.items():
        defaults_props.append((k, struct.pack('<I', int(v))))

    buttons_props = [
        ('button-names', b'volup\0voldown\0hold\0'),
        ('opposed-power-vol-buttons', struct.pack('<I', 1)),
    ]
    for k, v in buttons_u32.items():
        buttons_props.append((k, struct.pack('<I', int(v))))

    product_props = []
    for k, v in product_str.items():
        product_props.append((k, (v + '\0').encode()))
    for k, v in product_u32.items():
        product_props.append((k, struct.pack('<I', int(v))))
    if astc:
        # MobileGestalt's DeviceSupportsASTC: compressed icons and artwork go to the GPU as they are, instead of being decoded on the CPU.
        product_props.append(('graphics-featureset-fallbacks', b'APPLE2:MTL2,2\0'))
    if bluetooth:
        product_props.append(('bluetooth-le', struct.pack('<I', 1)))   # MobileGestalt's, which bluetoothd asks

    if cellular:
        product_props.append(('baseband-chipset', b'mav25\0'))  # of the identity's BuildManifest (BbChipID 0x1F30E1)

    if os.environ.get('PONG_PRODUCT_ID'):
        # 20 bytes in hex. CoreMotion finds its platform by it (no compass without). Not the iPhone18,2's own: that turns on CoreAnimation's secure
        # indicators and SpringBoard aborts (OneiOS); xlzdsad's Xiaomi 14 uses the iPhone16,1's.
        product_props.append(('product-id', bytes.fromhex(os.environ['PONG_PRODUCT_ID'])))
    acoustic = int(os.environ.get('PONG_ACOUSTIC_ID', '8022'))
    boot_nonce_hash = hashlib.sha384(os.urandom(32)).digest()
    tree = adt_node('device-tree', [
        ('model', (model + '\0').encode()),
        ('compatible', compat_bytes),
        ('target-type', (target_type + '\0').encode()),
        ('target-sub-type', (compat + '\0').encode()),
        ('diting,physical-model', b'Nothing Phone (2)\0'),
        ('#address-cells', struct.pack('<I', 2)),
        ('#size-cells', struct.pack('<I', 2)),
    ], [
        adt_node('chosen', chosen, [
            adt_node('memory-map', memory_map_entries),
            adt_node('manifest-properties', [('BNCH', boot_nonce_hash)]),
        ]),
        adt_node('cpus', [('#address-cells', struct.pack('<I', 1))], cpu_nodes),
        psci_node,
        adt_node('arm-io', [
            ('device_type', b'arm-io\0'),
            ('#address-cells', struct.pack('<I', 2)),
            ('#size-cells', struct.pack('<I', 2)),
            ('ranges', struct.pack('<QQQ', 0, apss_base, apss_size)),
        ], arm_io_children),
        adt_node('defaults', defaults_props),
        adt_node('options'),
        adt_node('buttons', buttons_props),
        # From the iPhone's own tree (DeviceTree.v54ap): without "closed-loop" iOS looks for no vibration motor.
        adt_node('product', product_props + ([(name, struct.pack('<I', 1)) for name in ('gps-capable', 'location-reminders')] if cellular else []), [  # GPS is the modem's
            adt_node('haptics', [('closed-loop', struct.pack('<I', 1)), ('supports-3rd-party-haptics', struct.pack('<I', 1))]),
            adt_node('camera', [('flash', struct.pack('<I', 1))]),      # the torch only: Control Center's button asks for it
            # The V54's number. Without it VirtualAudio loads its "unknown product" routes: no phone call among them, so no Speaker, Mute
            # or call volume. It also picks /Library/Audio/Tunings/AID8022. PONG_ACOUSTIC_ID=0 leaves it out.
            *([adt_node('audio', [('acoustic-id', struct.pack('<I', acoustic))])] if acoustic else []),
        ]),
        # No IMEI here: iOS asks the modem for its own.
        *([adt_node('baseband', [('device_type', b'baseband\0'), ('compatible', b'baseband,mav25\0'), ('baseband-chipset', b'mav25\0'),
                                 ('class', struct.pack('<I', 3)), ('transport', b'pcie\0')])] if cellular else []),
    ])
    return tree


def check_bootable_kernel(data):
    """arm_init converts chained fixups only for an MH_FILESET. A bare MH_EXECUTE that has them faults before any log."""
    filetype, commands = struct.unpack_from('<2I', data, 12)
    offset = 32
    for _ in range(commands):
        command, size = struct.unpack_from('<2I', data, offset)
        if filetype == 2 and command == 0x80000034:  # MH_EXECUTE, LC_DYLD_CHAINED_FIXUPS
            raise SystemExit('kernel is linked for prelink (chained fixups); build it with --stage kernel --standalone')
        offset += size


def trust_module(im4p):
    """An IPSW .trustcache (IM4P) as one version 2 module (no launch constraints)."""
    def element(at):                                        # DER: tag, content start, content end
        size, start = im4p[at + 1], at + 2
        if size & 0x80:
            start += size & 0x7f
            size = int.from_bytes(im4p[at + 2:start], 'big')
        return im4p[at], start, start + size
    _, at, _ = element(0)
    fields = []
    for _ in range(4):                                      # "IM4P", type (trst, rtsc, trcs), version, module
        tag, start, at = element(at)
        fields.append((tag, im4p[start:at]))
    if fields[0] != (0x16, b'IM4P') or fields[3][0] != 4:
        raise ValueError('trust cache: not an IM4P')
    im4p, at = fields[3][1], 0
    version, count = struct.unpack_from('<I', im4p, at)[0], struct.unpack_from('<I', im4p, at + 20)[0]
    width = {1: 22, 2: 24}[version]
    if len(im4p) != 24 + count * width:
        raise ValueError('trust cache: length differs from its entry count')
    entries = [im4p[at + 24 + i * width:at + 24 + (i + 1) * width].ljust(24, b'\0') for i in range(count)]
    return struct.pack('<I', 2) + im4p[at + 4:at + 20] + struct.pack('<I', count) + b''.join(entries)


def cdhash(macho):
    """The SHA-256 code directory hash (20 bytes) of a signed thin arm64 Mach-O, and that directory's hash type."""
    magic, cpu = struct.unpack_from('<2I', macho)
    if magic != 0xfeedfacf or cpu != 0x0100000c:
        raise ValueError('trust: not a thin arm64 Mach-O')
    at = 32
    for _ in range(struct.unpack_from('<I', macho, 16)[0]):
        command, size, start, length = struct.unpack_from('<4I', macho, at)
        if command == 0x1d:                                 # LC_CODE_SIGNATURE
            break
        at += size
    else:
        raise ValueError('trust: the file is not signed')
    blob = macho[start:start + length]
    if struct.unpack_from('>I', blob)[0] != 0xfade0cc0:
        raise ValueError('trust: no embedded signature')
    for i in range(struct.unpack_from('>I', blob, 8)[0]):
        slot, offset = struct.unpack_from('>2I', blob, 12 + 8 * i)
        kind, size = struct.unpack_from('>2I', blob, offset)
        if (slot == 0 or 0x1000 <= slot < 0x1005) and kind == 0xfade0c02 and blob[offset + 37] == 2:
            return hashlib.sha256(blob[offset:offset + size]).digest()[:20]
    raise ValueError('trust: no SHA-256 code directory')


def own_trust_module(files):
    """Our own signed files as one version 2 module: only these exact files become trusted."""
    entries = sorted(cdhash(f.read_bytes()) + bytes([2, 0, 0, 0]) for f in files)
    return struct.pack('<I', 2) + hashlib.sha256(b''.join(entries)).digest()[:16] + struct.pack('<I', len(entries)) + b''.join(entries)


def trust_caches(files, own=()):
    """What DarwinBoot takes: the number of modules, their offsets, the modules."""
    modules = [trust_module(f.read_bytes()) for f in files] + ([own_trust_module(own)] if own else [])
    at, offsets = 4 + 4 * len(modules), []
    for module in modules:
        offsets.append(at)
        at += len(module)
    return struct.pack(f'<{1 + len(modules)}I', len(modules), *offsets) + b''.join(modules)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel', type=Path, required=True)
    parser.add_argument('--loader', type=Path, default=pong_paths.firmware_out() / 'DarwinBoot.efi')
    parser.add_argument('--pongstage', type=Path, default=pong_paths.firmware_out() / 'PongStage.efi')
    parser.add_argument('--hardware-dtb', type=Path, default=pong_paths.hardware_dtb())
    parser.add_argument('--fwpack', type=Path, default=ROOT / 'build/pong/fwpack.bin')
    parser.add_argument('--data-seed', type=Path, default=None, help='DBRDISK1 packed Data seed (full boot)')
    parser.add_argument('--storage-map', type=Path, default=None,
                        help="tools/storage/pongmap.py's map: iOS from its own files in Android's userdata, writing only its Data")
    parser.add_argument('--window-test', action='store_true',
                        help='UEFI + PongStage window-test + DarwinBoot + kernel only (no root, seed, fwpack)')
    parser.add_argument('--restore-root', type=Path,
                        help="PONGSPR1 pack of Apple's restore ramdisk (tools/ram-image/pack_restore.py): root on it, no Data seed")
    parser.add_argument('--restore-trust-cache', type=Path, help='its .dmg.trustcache from the IPSW')
    parser.add_argument('--live-dtb', type=Path, default=None)
    parser.add_argument('--template', type=Path, default=pong_paths.boot_template())
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--memory-map', type=Path, default=DEFAULT_MEMORY_MAP)
    parser.add_argument('--dram-size', type=lambda v: int(v, 0), default=None)
    # Default: board.toml [payload.adt] owned_memory_size (pong RAM-only design: 7 GiB).
    parser.add_argument('--window-size', type=lambda v: int(v, 0), default=None)
    parser.add_argument('--cpus', type=int, default=8)
    parser.add_argument('--emulator', action='store_true', help='for tools/fw-qemu.sh only: does not boot on the phone')
    parser.add_argument('--rtc-offset', type=int, default=0,
                        help="seconds between the PMIC's clock and Unix time, for the right time without a network (docs/network.md)")
    parser.add_argument('--fat-mib', type=int, default=None)  # default: just fits; PONGFAT1 limit 256 MiB, ABL's staging area
    parser.add_argument('--boot-timeout', type=int, default=1)
    parser.add_argument('--unique-chip-id', type=lambda v: int(v, 16), default=None)
    parser.add_argument('--platform-uuid', default=None)
    parser.add_argument('--trust-cache', type=Path, action='append', default=[], help='.trustcache of a disk in the root (OS, SystemOS)')
    parser.add_argument('--resident', type=Path, default=None, help='--emulator: the root image fw-qemu.sh puts into memory (RESIDENT)')
    parser.add_argument('--gpu-addon', type=Path, default=None)
    parser.add_argument('--trust-binary', type=Path, action='append', default=[], help='a signed Mach-O of ours that iOS may load (needs --trust-cache)')
    parser.add_argument('--root-match-volume-uuid', default=None)
    parser.add_argument('--kernel-arg', action='append', default=[])
    # RAM-only: no ufshc ADT node unless explicitly asked for a read-only probe.
    parser.add_argument('--ufs-readonly-probe', action='store_true')
    # Hook for the RAM-backed OS image (tools/ram-image, work/ram-boot-design.md): copied into the
    # payload FAT as EFI/UniXNU/<name> so DarwinBoot loads it into RAM with the kernel.
    parser.add_argument('--ram-image', type=Path, action='append', default=[])
    parser.add_argument('--skip-image-verification', action='store_true')
    args = parser.parse_args()
    for need, path in (('--kernel', args.kernel), ('--loader', args.loader), ('--pongstage', args.pongstage),
                       ('--hardware-dtb', args.hardware_dtb)):
        if not path.is_file():
            parser.error(f'{need} {path} does not exist (platform-firmware/build-fw.sh builds the EFI files)')
    if args.restore_root and (args.window_test or args.data_seed or args.trust_cache or args.ufs_readonly_probe or not args.restore_trust_cache):
        # The restore system erases storage when it is told to: it never gets a storage controller.
        parser.error('--restore-root needs --restore-trust-cache and excludes --window-test, --data-seed, --trust-cache, --ufs-readonly-probe')
    if args.resident and not args.emulator:
        parser.error('--resident is for --emulator only; the phone gets the image over USB (tools/pongstage/send.py)')
    if args.storage_map and (args.window_test or args.restore_root or args.data_seed or args.resident or args.emulator or args.ufs_readonly_probe):
        parser.error('--storage-map is a mode of its own')
    storage_map = args.storage_map.read_bytes() if args.storage_map else None
    if storage_map is not None and storage_map[:8] != b'PONGMAP1':
        parser.error('--storage-map is not a pongmap.py file')
    if storage_map and args.unique_chip_id is None:
        # The keystore's key comes from it; without one every keychain write fails. The map's random id lasts as long as the Data volume.
        args.unique_chip_id = int.from_bytes(storage_map[8:15], 'little')
    if args.trust_binary and not args.trust_cache:
        parser.error('--trust-binary needs --trust-cache')
    if args.window_test or args.restore_root:
        args.fwpack = args.data_seed = None
    else:
        if args.data_seed is None and not args.resident and not storage_map or args.data_seed and not args.data_seed.is_file():
            parser.error('full boot needs --data-seed (DBRDISK1 Data seed); use --window-test without one')
        if args.data_seed and args.data_seed.read_bytes()[:8] != b'DBRDISK1':
            parser.error('--data-seed is not a DBRDISK1 packed disk; DarwinBoot refuses PackedRAMDisk otherwise')
        if not args.fwpack.is_file():
            parser.error(f'--fwpack {args.fwpack} missing: tools/fwpack/fwpack.py build')
        if args.fwpack.read_bytes()[:4] != b'PFW1':
            parser.error('--fwpack is not a PFW1 pack')
        if args.fwpack.stat().st_size > 128 << 20:
            parser.error('--fwpack is over the 128 MiB that DarwinBoot reads (patches/ramroot/0001)')

    profile = tomllib.loads((ROOT / 'os-profiles/ios-27.2.1-24B156/profile.toml').read_text())
    board = tomllib.loads((ROOT / 'board.toml').read_text())
    if args.window_size is None:
        args.window_size = int(board['payload']['adt']['owned_memory_size'], 0)

    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    boot = out / ('pong-ios27-emulator.img' if args.emulator else 'pong-ios27-window-test.img' if args.window_test else 'pong-ios27-restore.img' if args.restore_root else 'pong-ios27-storage.img' if storage_map else 'pong-ios27-boot.img')
    payload = out / 'stage/EFI/UniXNU'
    shutil.rmtree(out / 'stage', ignore_errors=True)
    payload.mkdir(parents=True, exist_ok=True)

    check_bootable_kernel(args.kernel.read_bytes())
    shutil.copyfile(args.kernel, payload / 'kernel.macho')
    shutil.copyfile(args.loader, payload / 'DarwinBoot.efi')
    shutil.copyfile(args.pongstage, payload / 'PongStage.efi')
    fwpack_bytes = 0
    if args.fwpack:
        shutil.copyfile(args.fwpack, payload / 'kernel.macho.fwpack')
        fwpack_bytes = args.fwpack.stat().st_size
    if args.data_seed:
        shutil.copyfile(args.data_seed, payload / 'data.seed')
    trust_bytes = 0
    if args.restore_root:
        if args.restore_root.read_bytes()[:8] != b'PONGSPR1':
            parser.error('--restore-root is not a pack_restore.py file')
        shutil.copyfile(args.restore_root, payload / 'root.img')
        (payload / 'kernel.macho.trustcache').write_bytes(trust_caches([args.restore_trust_cache]))
        trust_bytes = (payload / 'kernel.macho.trustcache').stat().st_size
    if args.trust_cache:
        (payload / 'kernel.macho.trustcache').write_bytes(trust_caches(args.trust_cache, args.trust_binary))
        trust_bytes = (payload / 'kernel.macho.trustcache').stat().st_size
    gpu_addon_bytes = 0
    if args.gpu_addon:
        shutil.copyfile(args.gpu_addon, payload / 'kernel.macho.gpuaddon')
        gpu_addon_bytes = args.gpu_addon.stat().st_size

    override = board.get('os_overrides', {}).get('ios-27.2.1-24B156', {})
    base_args = list(override.get('payload', {}).get('kernel_args') or board['payload']['kernel_args'])
    extra = [item for value in args.kernel_arg for item in value.split()]
    extra_keys = {item.split('=', 1)[0] for item in extra}
    final_args = [a for a in base_args if a.split('=', 1)[0] not in extra_keys] + extra
    boot_args = ' '.join(final_args)
    if args.restore_root:
        # launchd takes rd=md0 for the restore environment, which this is; pong_ram_root would hide it.
        final_args = [a for a in final_args if a.split('=')[0] != 'pong_ram_root']
    if storage_map:
        final_args = [a for a in final_args if a not in ('rd=md0', 'pong_ram_root=1')] + ['native-source-storage=1', 'diting_ufs_readwrite=1']
    # These flip static_if sites at boot, so the source-built corecrypto fails its integrity POST (189 changed words).
    final_args = [a for a in final_args if a.split('=')[0] not in ('validation_disables', 'lcks')]
    boot_args = ' '.join(final_args)
    if len(boot_args.encode('ascii')) > 1000:
        raise ValueError(f'Kernel args exceed 1000 bytes: {len(boot_args)}')

    live_dtb = args.live_dtb or os.environ.get('PONG_LIVE_DTB') or os.environ.get('DITING_LIVE_DTB')
    if live_dtb is None:
        default_live = ROOT.parent / 'work/phone-facts/fdt.dtb'
        if default_live.is_file():
            live_dtb = default_live
    if 'diting_ufs_readwrite=1' in final_args and not storage_map:
        raise ValueError('diting_ufs_readwrite=1 needs --storage-map')

    local_cfg = {}
    local_toml = ROOT / 'local.toml'
    if local_toml.is_file():
        local_cfg = tomllib.loads(local_toml.read_text()).get('diting_build', {})
    platform_uuid = args.platform_uuid or local_cfg.get('platform_uuid')

    adt = build_ios27_adt(
        args.hardware_dtb, profile, board, args.memory_map, args.dram_size,
        args.window_size, args.cpus, args.unique_chip_id,
        args.root_match_volume_uuid or profile['payload']['adt'].get('root_match_volume_uuid'),
        development_debug=True, ufs_probe=args.ufs_readonly_probe or bool(storage_map), storage_map=storage_map, trust_cache_bytes=trust_bytes,
        gpu_addon_bytes=gpu_addon_bytes, live_dtb=live_dtb, platform_uuid=platform_uuid,
        ram_root=bool(args.data_seed), restore_root=bool(args.restore_root or args.resident and not args.data_seed), fwpack_bytes=fwpack_bytes, emulator=args.emulator, rtc_offset=args.rtc_offset,
        bluetooth=hands_over_bluetooth(final_args), cellular=shows_cellular(final_args), astc='pong_astc=0' not in final_args,
    )
    (payload / 'kernel.macho.adt').write_bytes(adt)
    for image in args.ram_image:
        shutil.copyfile(image, payload / image.name)

    # PongStage must hold the window before DarwinBoot loads (tools/pongstage/README.md).
    stage_args = f'window={args.window_size:#x}' + (' window-test' if args.window_test or storage_map else ' image=root.img' if args.restore_root else f' resident={args.resident.stat().st_size:#x}' if args.resident else '')
    (payload / 'unixnu.toml').write_text(
        'version = 1\n[boot]\n'
        f'timeout = {args.boot_timeout}\n'
        'default = "pong-ios27"\n[kits]\nautoload = false\n'
        f'[[driver]]\npath = "PongStage.efi"\nargs = "{stage_args}"\nconnect = false\n'
        '[[driver]]\npath = "DarwinBoot.efi"\nconnect = false\n'
        '[[entry]]\nid = "pong-ios27"\ntitle = "Pong iOS 27.2.1 (RAM)"\n'
        'type = "xnu"\npath = "kernel.macho"\n'
        f'args = "{boot_args}"\n'
        + ('initrd = "data.seed"\n' if args.data_seed else '') +
        '[[entry]]\nid = "tools"\ntitle = "Tools"\ntype = "action"\naction = "tools"\n'
    )

    if args.fat_mib is None:
        # Every MiB goes over USB on each boot, so leave only slack for the FAT tables and cluster rounding.
        args.fat_mib = min(236, (sum(f.stat().st_size for f in (out / 'stage/EFI').rglob('*') if f.is_file()) >> 20) + 4)
    fat = out / 'payload-fat.img'
    fat.unlink(missing_ok=True)
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1', TZ='UTC')
    subprocess.run(['mformat', '-C', '-T', str(args.fat_mib * 2048), '-v', 'PONGIOS27', '-i', str(fat), '::'],
                   check=True, env=env)
    subprocess.run(['mcopy', '-i', str(fat), '-s', str(out / 'stage/EFI'), '::/'], check=True, env=env)
    raw = fat.read_bytes()
    header = bytearray(4096)
    struct.pack_into('<8sIIQII', header, 0, b'PONGFAT1', 1, 4096, len(raw), zlib.crc32(raw) & 0xffffffff, 0)
    ramdisk = bytes(header) + raw
    (out / 'payload.ramdisk').write_bytes(ramdisk)

    template = args.template.read_bytes()
    if template[:8] != b'ANDROID!' or struct.unpack_from('<I', template, 40)[0] != 4:
        raise ValueError('Expected Android boot v4 template')
    kernel_size, old_size = struct.unpack_from('<2I', template, 8)
    header_size = struct.unpack_from('<I', template, 20)[0]
    page = lambda s: (s + 4095) & ~4095
    ramdisk_at = 4096 + page(kernel_size)
    signature_at = ramdisk_at + page(old_size)
    image = bytearray(template[:ramdisk_at])
    struct.pack_into('<I', image, 12, len(ramdisk))
    image += ramdisk + bytes(page(len(ramdisk)) - len(ramdisk)) + template[signature_at:]
    boot.write_bytes(image)
    meta = {
        'boot_image': str(boot),
        'image_bytes': len(image),
        'kernel': str(args.kernel),
        'kernel_bytes': args.kernel.stat().st_size,
        'adt_bytes': len(adt),
        'fat_mib': args.fat_mib,
        'boot_args': boot_args,
        'image_verification': 'skipped by request' if args.skip_image_verification else 'checked',
        'delivery': 'fastboot boot only (RAM); never flash',
        'ufs_in_adt': bool(args.ufs_readonly_probe or storage_map),
        'ram_images': [str(i) for i in args.ram_image],
        'emulator': args.emulator,
        'mode': 'window-test' if args.window_test else 'restore-root' if args.restore_root else 'storage' if storage_map else 'ram-root',
        'pongstage_args': stage_args,
        'fwpack_bytes': fwpack_bytes,
        'data_seed': str(args.data_seed) if args.data_seed else None,
    }
    (out / 'boot.json').write_text(json.dumps(meta, indent=2) + '\n')
    print(json.dumps(meta, indent=2))


if __name__ == '__main__':
    main()
