#!/usr/bin/env python3
"""Compile Diting SM8475 UFS + shared resources for iOS 27 arm64e source storage."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tomllib
from types import SimpleNamespace

# The core copies scripts/ into its tree without configs/; the helpers read those next to the device's own copy.
if os.environ.get('UNIXNU_DEVICE'):
    sys.path.insert(0, os.environ['UNIXNU_DEVICE'] + '/scripts')
from pong_adsp_firmware import board_contract
from pong_wifi_inputs import wifi_inputs_header

ROOT = Path(__file__).resolve().parents[1]

SOURCE_STORAGE_RUNTIME = r'''/* Generated: deferred SM8475 source-storage metaclass registration for iOS 27 arm64e. */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
void __GLOBAL__sub_I_IOBlockStorageDevice_cpp(void) __asm__("__GLOBAL__sub_I_IOBlockStorageDevice.cpp");
void __GLOBAL__sub_I_NativeUfs_cpp(void) __asm__("__GLOBAL__sub_I_NativeUfs.cpp");
void __GLOBAL__sub_I_DitingUfsTransport_cpp(void) __asm__("__GLOBAL__sub_I_DitingUfsTransport.cpp");
}

static const OSMetaClass *gDitingStorageParent;
static bool gDitingStorageAttempted;

extern "C" const OSMetaClass *native_source_storage_parent(void)
{
    if (!gDitingStorageParent) {
        panic("DitingSourceStorage27: metaclass initialized before IOStorageFamily");
    }
    return gDitingStorageParent;
}

extern "C" void native_source_storage_start(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("native-source-storage", &enabled, sizeof(enabled)) || enabled != 1 || gDitingStorageAttempted) {
        return;
    }
    gDitingStorageAttempted = true;
    OSReturn status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOStorageFamily");
    if (status != kOSReturnSuccess) {
        panic("DitingSourceStorage27: IOStorageFamily load failed %x", status);
    }
    const OSSymbol *name = OSSymbol::withCString("IOBlockStorageDevice");
    gDitingStorageParent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    if (name) {
        name->release();
    }
    if (!gDitingStorageParent || gDitingStorageParent->getClassSize() != sizeof(IOBlockStorageDevice)) {
        panic("DitingSourceStorage27: IOBlockStorageDevice layout mismatch (%u vs %lu)",
              gDitingStorageParent ? gDitingStorageParent->getClassSize() : 0,
              sizeof(IOBlockStorageDevice));
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        panic("DitingSourceStorage27: preModLoad failed");
    }
    __GLOBAL__sub_I_IOBlockStorageDevice_cpp();
    __GLOBAL__sub_I_NativeUfs_cpp();
    __GLOBAL__sub_I_DitingUfsTransport_cpp();
    status = OSMetaClass::postModLoad(handle);
    if (status != kOSReturnSuccess) {
        panic("DitingSourceStorage27: postModLoad failed %x", status);
    }
    // Match the real SM8475 ufshc nub after its classes are available. Class
    // registration alone does not instantiate NativeUfs or publish its media.
    OSDictionary *personality = OSDictionary::withCapacity(4);
    OSArray *drivers = OSArray::withCapacity(1);
    if (!personality || !drivers) panic("DitingSourceStorage27: matching allocation failed");
    const char *keys[] = {"IOClass", "IOProviderClass", "IONameMatch"};
    const char *values[] = {"NativeUfs", "IOPlatformDevice", "ufshc"};
    for (unsigned i = 0; i < 3; ++i) {
        OSString *value = OSString::withCString(values[i]);
        if (!value || !personality->setObject(keys[i], value))
            panic("DitingSourceStorage27: matching property failed");
        value->release();
    }
    OSNumber *score = OSNumber::withNumber(1000u, 32);
    if (!score || !personality->setObject("IOProbeScore", score) || !drivers->setObject(personality))
        panic("DitingSourceStorage27: matching score failed");
    score->release();
    const bool matched = gIOCatalogue && gIOCatalogue->addDrivers(drivers, true);
    drivers->release();
    personality->release();
    if (!matched) panic("DitingSourceStorage27: UFS matching request rejected");
    IOLog("DitingSourceStorage27: deferred SM8475 UFS classes registered\n");
}
'''

USB_CONSOLE_WRAPPER = r'''/* Generated: SM8475 DWC3 CDC-ACM console wrapper for iOS 27 arm64e bring-up. */
#include <stdint.h>
#include <stdbool.h>
#include <mach/vm_param.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <libkern/c++/OSMetaClass.h>
#include "DitingPlatformResources.h"
#include "../DitingBootCapture/DitingBootCapture.h"
#include "DitingUsbDevice.h"
extern "C" {
extern kmod_info_t g_kernel_kmod_info;
void sheng_adsp_probe(void);
void sheng_battery_start(void);
void diting_memory_bandwidth_start(void);
void diting_cpu_policy_start(void);
void diting_wifi_start_optional(void);
void pong_nvram_start(void);
void pong_bt_start(void);
void pong_audio_start(void);
void pong_video_start(void);
void __GLOBAL__sub_I_DitingBattery_cpp(void) __asm__("__GLOBAL__sub_I_DitingBattery.cpp");
void __GLOBAL__sub_I_DitingWifiNet_cpp(void) __asm__("__GLOBAL__sub_I_DitingWifiNet.cpp");
void __GLOBAL__sub_I_DitingBacklight_cpp(void) __asm__("__GLOBAL__sub_I_DitingBacklight.cpp");
void DitingBatteryStaticInit(void) { __GLOBAL__sub_I_DitingBattery_cpp(); }
void DitingWifiNetStaticInit(void) { __GLOBAL__sub_I_DitingWifiNet_cpp(); }
void DitingBacklightStaticInit(void) { __GLOBAL__sub_I_DitingBacklight_cpp(); }
volatile int32_t native_battery_stats[16];
}
extern "C" unsigned diting_usb_read_kernel(uint64_t address, void *out, unsigned bytes)
{
    if (!out || !bytes || bytes > 512 || address < VM_MIN_KERNEL_ADDRESS ||
        address > UINT64_MAX - bytes) return 0;
    return (unsigned)ml_nofault_copy((vm_offset_t)address, (vm_offset_t)out, bytes);
}
extern "C" void diting_usb_start(void)
{
    pong_nvram_start();
    diting_rpmh_init();
    diting_memory_bandwidth_start();
    diting_cpu_policy_start();
    DitingBootCapture::start();
    DitingUsb::start();
    unsigned adspMode = 0;
    if (PE_parse_boot_argn("diting_adsp", &adspMode, sizeof(adspMode)) && adspMode == 2) {
        sheng_adsp_probe();
        void *h = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (h) {
            DitingBatteryStaticInit();
            if (!OSMetaClass::postModLoad(h)) sheng_battery_start();
            else { native_battery_stats[0] = -11; IOLog("DitingBattery: metaclass postModLoad failed\n"); }
        } else {
            native_battery_stats[0] = -10;
            IOLog("DitingBattery: metaclass preModLoad failed\n");
        }
    }
    diting_wifi_start_optional();
    pong_audio_start(); /* boot-arg pong_audio */
    pong_video_start(); /* boot-arg pong_video; only with the firmware in the pack */
    pong_bt_start(); /* boot-arg pong_bt; after the Wi-Fi, whose address it derives its own from */
}
'''


def load_helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def symbols(path, mode, env=None):
    output = subprocess.check_output(['xcrun', 'nm', mode, '-j', str(path)], text=True, env=env)
    return {name for name in output.splitlines() if name.startswith('_') and ' ' not in name}


def provider_exports(path, env=None):
    """Exclude static NULL aliases when finding actual provider implementations.

    The previous native kernel contains this archive's optional NULL aliases.
    Counting those as providers omits their definitions on the next build and
    leaves the same weak imports unresolved at the static kernel link.
    """
    output = subprocess.check_output(['xcrun', 'nm', '-gU', '-m', str(path)], text=True, env=env)
    exports = set()
    for line in output.splitlines():
        fields = line.split()
        if not fields or not fields[-1].startswith('_'):
            continue
        if ('(absolute)' in fields and int(fields[0], 16) == 0) or 'weak' in fields:
            continue
        exports.add(fields[-1])
    return exports


def optional_imports(path):
    output = subprocess.check_output(['xcrun', 'nm', '-u', '-m', str(path)], text=True)
    return {line.split()[-1] for line in output.splitlines()
            if '(undefined)' in line and 'weak' in line and line.split()[-1].startswith('_')}


def qualify_kernel_link(native, report_path, env=None):
    report = json.loads(report_path.read_text())
    if report.get('archive_built') is not True:
        raise RuntimeError('Diting driver archive did not complete')
    exported = provider_exports(native, env)
    missing = sorted(set(report['required_imports']) - exported)
    hooks = {'_native_source_storage_start', '_diting_usb_start',
             '_diting_ramoops_console_write', '_diting_ramoops_diagnostic_write'}
    missing += sorted(hooks - exported)
    report.update(kernel_link_qualified=not missing, pending_imports=missing,
                  linked_native_kernel=str(native), required_hooks=sorted(hooks))
    report_path.write_text(json.dumps(report, indent=2) + '\n')
    if missing:
        raise RuntimeError('Diting drivers are absent from the native link: ' + ', '.join(missing))
    return report


# The display patches below match this revision; the core's own GopFramebuffer pin (b0d812d) has 15 of 17 of them already reworded.
EXTERNAL_DRIVER_PINS = {'GopFramebuffer': '33e941a878dcf01b98dbd9160d798bd56e7551ea',
                        'AppleKeyStoreState': '6ff4f11d8fdf853351f8d98e1bbe1373fb8da2e6'}


def find_external_driver(tree, device, name):
    for candidate in (
        Path(os.environ.get('PONG_EXTERNAL_DRIVERS', '/nonexistent')) / name,
        tree / 'drivers' / name,
        device.parent / 'UniXNU/drivers' / name,
    ):
        if candidate.is_dir() and any(candidate.glob('*.cpp')):
            return candidate
    raise RuntimeError(f'External driver directory not found: {name}; clone https://github.com/UniXNU/{name} at '
                       f'{EXTERNAL_DRIVER_PINS[name]} into $PONG_EXTERNAL_DRIVERS/{name}')


def emit_legacy_display_header(abi_path, out_header):
    abi = json.loads(abi_path.read_text())
    base = abi.get('base_slots', 168)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    d, r = abi['display'], abi['request']
    prototypes = {
        'isMainDisplay': 'bool isMainDisplay()',
        'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
        'setNotifyTagMaskGated': 'IOReturn setNotifyTagMaskGated(uint32_t,void *,uint32_t)=0',
        'setFrameInfoNotificationState': 'IOReturn setFrameInfoNotificationState(void *,bool)=0',
        'usesDataQueueForFrameInfo': 'bool usesDataQueueForFrameInfo()',
        'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
        'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)',
        'startHardware': 'bool startHardware()',
        'kickSwapQueue': 'void kickSwapQueue()',
        'completeCurrentSwap': 'void completeCurrentSwap()',
        'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
        'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
        'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
        'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
        'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
        'isDisplayPowered': 'bool isDisplayPowered()',
        'create_default_fb_surface': 'void create_default_fb_surface()',
    }
    by_slot = {slot: name for name, slot in abi['methods'].items()}
    pure_target = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
    pure = {i for i, (t, _) in enumerate(slots) if t == pure_target}
    renames = ''.join(f'#define {k} {name}\n' for k, (name, _) in abi['names'].items())
    leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
    header = f'''#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={d['vsync_clients']};
static constexpr unsigned kRequestRect0={r['rect0']},kRequestRect1={r['rect1']},kRequestMasks={r['masks']},kRequestOptions={r['options']},kRequestDims={r['dims']},kRequestSurfaces={r['surfaces']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
static constexpr unsigned kLegacyDefaultSurface={d['default_surface']};
{renames}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{d['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{d['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{d['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{d['head']},sizeof(request));return request;
 }}
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{d['current']},8);memcpy(&head,self+{d['head']},8);memcpy(&tail,self+{d['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{r['next']},8);memcpy(&previous,bytes+{r['prev']},8);
  if(previous!=self+{d['head']})return false;
  if(next) {{
   const void *link=self+{d['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{r['prev']},&link,8);
  }} else if(tail!=bytes+{r['next']})return false;
  memcpy(self+{d['current']},&request,8);
  if(next) {{memcpy(self+{d['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{d['head']};memcpy(self+{d['head']},&empty,8);memcpy(self+{d['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
    for i in range(base, len(slots)):
        if i in by_slot:
            header += f' virtual {prototypes[by_slot[i]]};\n'
        elif i in pure:
            header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
        else:
            header += f' virtual __attribute__((deprecated("Unclassified ABI"))) void opaque{i}();\n'
    header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
    out_header.write_text(header)
    return abi


def build_legacy_display_bindings(abi, obj_path, out_dir, triple):
    raw = obj_path.read_bytes()
    magic, cpu, _, _, count = struct.unpack_from('<5I', raw)
    if magic != 0xfeedfacf or cpu != 0x100000c:
        raise RuntimeError('Expected arm64 Mach-O object for NativeLegacyDisplay')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', raw, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', raw, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', raw, at + 32)
                sections.append({'va': va, 'size': length, 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    st = next(p for c, p, _ in commands if c == 2)
    sy, scount, strings, _ = struct.unpack_from('<4I', raw, st + 8)
    syms = []
    for i in range(scount):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
        syms.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
    vtable = next(va for name, va, _ in syms if name == '__ZTV19NativeLegacyDisplay')
    entries = {}
    for segment in segments:
        for sec in segment['sections']:
            if sec['va'] <= vtable < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
                for i in range(rc):
                    off, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        word = struct.unpack_from('<Q', raw, sec['fileoff'] + off)[0]
                        entries[sec['va'] + off] = (syms[bits & 0xffffff][0], word)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    slide = int(abi['collection_slide'], 16)
    base = abi.get('base_slots', 168)
    pure_target = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
    pure = {i for i, (t, _) in enumerate(slots) if t == pure_target}
    compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
    if not all(compiled) or (vtable + 16 + len(slots) * 8) in entries:
        raise RuntimeError(f'NativeLegacyDisplay vtable size mismatch (expected {len(slots)})')
    bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
    for i, (name, word) in enumerate(compiled):
        if not (word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xffff) == slots[i][1]):
            raise RuntimeError(f'Slot {i} ({name}) diversity mismatch: got {((word >> 32) & 0xffff):#x}, want {slots[i][1]:#x}')
        if '25IOMobileFramebufferLegacy' in name:
            if i in pure:
                raise RuntimeError(f'Unresolved abstract slot {i}')
            bindings[name] = slots[i][0] + slide
    data_syms = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
    text, addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    bind_s = out_dir / 'legacy-original-bindings.S'
    addr_s = out_dir / 'legacy-original-addresses.S'
    bind_s.write_text(text)
    addr_s.write_text(addresses)
    bind_o = out_dir / 'legacy-original-bindings.o'
    addr_o = out_dir / 'legacy-original-addresses.o'
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(bind_s), '-o', str(bind_o)], check=True)
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(addr_s), '-o', str(addr_o)], check=True)
    return [bind_o, addr_o]


def pac_discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 modulo 0xffff + 1."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]
    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = (len(data) << 56) & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def build_hid_device_bindings(abi_path, obj_path, out_dir, triple):
    abi = json.loads(abi_path.read_text())
    raw = obj_path.read_bytes()
    magic, cpu, _, _, count = struct.unpack_from('<5I', raw)
    if magic != 0xfeedfacf or cpu != 0x100000c:
        raise RuntimeError('Expected arm64 Mach-O object for NativeHidInput')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', raw, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', raw, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', raw, at + 32)
                sections.append({'va': va, 'size': length, 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    st = next(p for c, p, _ in commands if c == 2)
    sy, scount, strings, _ = struct.unpack_from('<4I', raw, st + 8)
    syms = []
    for i in range(scount):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
        syms.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
    vtable = next(va for name, va, _ in syms if name == '__ZTV14NativeHidInput')
    entries = {}
    for segment in segments:
        for sec in segment['sections']:
            if sec['va'] <= vtable < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
                for i in range(rc):
                    off, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        word = struct.unpack_from('<Q', raw, sec['fileoff'] + off)[0]
                        entries[sec['va'] + off] = (syms[bits & 0xffffff][0], word)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    slide = int(abi['collection_slide'], 16)
    compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
    if not all(compiled):
        raise RuntimeError(f'NativeHidInput vtable size mismatch (expected {len(slots)})')
    bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
    by_div = {}
    for i, (_, d) in enumerate(slots):
        by_div.setdefault(d, []).append(i)
    slot_of = {}
    for i, (name, word) in enumerate(compiled):
        if not (word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xffff) == slots[i][1]):
            raise RuntimeError(f'HID slot {i} ({name}) diversity mismatch: got {((word >> 32) & 0xffff):#x}, want {slots[i][1]:#x}')
        if '11IOHIDDevice' in name:
            slot_of[name] = i
    for name in sorted({n for n, _, k in syms if k == 1 and '11IOHIDDevice' in n} - set(bindings)):
        if name in slot_of:
            slot = slot_of[name]
        else:
            matches = by_div.get(pac_discriminator(name[1:]), [])
            if len(matches) != 1:
                raise RuntimeError(f'HID symbol {name}: expected 1 slot for discriminator, got {matches}')
            slot = matches[0]
        bindings[name] = slots[slot][0] + slide
    data_syms = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
    text, addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    bind_s = out_dir / 'hid-original-bindings.S'
    addr_s = out_dir / 'hid-original-addresses.S'
    bind_s.write_text(text)
    addr_s.write_text(addresses)
    bind_o = out_dir / 'hid-original-bindings.o'
    addr_o = out_dir / 'hid-original-addresses.o'
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(bind_s), '-o', str(bind_o)], check=True)
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(addr_s), '-o', str(addr_o)], check=True)
    return [bind_o, addr_o]


def build_hid_event_service_bindings(abi_path, obj_path, out_dir, triple):
    abi = json.loads(abi_path.read_text())
    if int(abi['instance_size'], 16) != 0xc8:
        raise RuntimeError(f'Unexpected IOHIDEventService instance_size: {abi["instance_size"]}')
    raw = obj_path.read_bytes()
    magic, cpu, _, _, count = struct.unpack_from('<5I', raw)
    if magic != 0xfeedfacf or cpu != 0x100000c:
        raise RuntimeError('Expected arm64 Mach-O object for PongSensorService27')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', raw, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', raw, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', raw, at + 32)
                sections.append({'va': va, 'size': length, 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    st = next(p for c, p, _ in commands if c == 2)
    sy, scount, strings, _ = struct.unpack_from('<4I', raw, st + 8)
    syms = []
    for i in range(scount):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
        syms.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    slide = int(abi['collection_slide'], 16)
    base = abi.get('base_slots', 168)
    pure = set(abi.get('pure_slots', []))
    fam_lo, fam_hi = (int(x, 16) for x in abi['family_text'])
    bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
    vt_names = [
        ('__ZTV16PongAccelService', '16PongAccelService'),
        ('__ZTV15PongGyroService', '15PongGyroService'),
        ('__ZTV18PongCompassService', '18PongCompassService'),
        ('__ZTV14PongAlsService', '14PongAlsService'),
        ('__ZTV20PongProximityService', '20PongProximityService'),
        ('__ZTV22PongTemperatureService', '22PongTemperatureService'),
    ]
    for vt_sym, own_tag in vt_names:
        vtable = next(va for name, va, kind in syms if name == vt_sym and kind != 1)
        entries = {}
        for segment in segments:
            for sec in segment['sections']:
                if sec['va'] <= vtable < sec['va'] + sec['size']:
                    ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
                    for i in range(rc):
                        off, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                        if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                            word = struct.unpack_from('<Q', raw, sec['fileoff'] + off)[0]
                            entries[sec['va'] + off] = (syms[bits & 0xffffff][0], word)
        compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
        if not all(compiled) or (vtable + 16 + len(slots) * 8) in entries:
            raise RuntimeError(f'{vt_sym} vtable size mismatch (expected {len(slots)})')
        for i, (name, word) in enumerate(compiled):
            if not (word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xffff) == slots[i][1]):
                raise RuntimeError(f'{vt_sym} slot {i} ({name}) diversity mismatch: got {(word >> 32) & 0xffff:#x}, want {slots[i][1]:#x}')
            if own_tag in name:
                continue
            if '17IOHIDEventService' in name:
                if i in pure:
                    raise RuntimeError(f'{vt_sym} slot {i} ({name}): abstract slot must be implemented')
                expected = slots[i][0] + slide
                if bindings.setdefault(name, expected) != expected:
                    raise RuntimeError(f'{vt_sym} slot {i} ({name}) binding mismatch')
            elif i >= base or (fam_lo <= slots[i][0] < fam_hi):
                raise RuntimeError(f'{vt_sym} slot {i} ({name}) unexpected non-family method (slot target {slots[i][0]:#x})')
    for name, entry in abi['introduced_imports'].items():
        slot = entry['slot']
        if slots[slot][1] != int(entry['diversity'], 16) or not (fam_lo <= slots[slot][0] < fam_hi):
            raise RuntimeError(f'{name}: slot {slot} is not an original IOHIDEventService override')
        bindings[name] = slots[slot][0] + slide
    used = {n for n, _, k in syms if k == 1 and ('17IOHIDEventService' in n or '10IOHIDEvent' in n)}
    missing = sorted(used - set(bindings))
    if missing:
        raise RuntimeError(f'Unbound PongSensorService27 imports: {missing}')
    # Audit zero FP/SIMD registers or floating-point ops in PongSensorService27.o (inspect mnemonic+operands after hex bytes).
    objdump = shutil.which('llvm-objdump') or str(Path(os.environ.get('UNIXNU_TOOLCHAIN', '')) / 'llvm/bin/llvm-objdump')
    dis = subprocess.check_output([objdump, '-d', str(obj_path)], text=True)
    fp_hits = []
    for ln in dis.splitlines():
        if '\t' not in ln:
            continue
        insn = ln.split('\t', 1)[1]
        if re.search(r'\b([dqsv]([0-9]|[12][0-9]|3[01])|fadd|fsub|fmul|fdiv|fcvt|scvtf|ucvtf|fmov|fcmp)\b', insn):
            fp_hits.append(ln.strip())
    if fp_hits:
        raise RuntimeError(f'PongSensorService27.o contains FP/SIMD instructions:\n' + '\n'.join(fp_hits[:10]))
    data_syms = {'__ZN17IOHIDEventService10gMetaClassE', '__ZTV17IOHIDEventService'}
    text, addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    bind_s = out_dir / 'hid-event-bindings.S'
    addr_s = out_dir / 'hid-event-addresses.S'
    bind_s.write_text(text)
    addr_s.write_text(addresses)
    bind_o = out_dir / 'hid-event-bindings.o'
    addr_o = out_dir / 'hid-event-addresses.o'
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(bind_s), '-o', str(bind_o)], check=True)
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(addr_s), '-o', str(addr_o)], check=True)
    return [bind_o, addr_o]


def build_software_aes_bindings(abi_path, obj_path, out_dir, triple):
    abi = json.loads(abi_path.read_text())
    if int(abi['instance_size'], 16) != 0x120:
        raise RuntimeError(f'Unexpected IOAESAccelerator instance_size: {abi["instance_size"]}')
    raw = obj_path.read_bytes()
    magic, cpu, _, _, count = struct.unpack_from('<5I', raw)
    if magic != 0xfeedfacf or cpu != 0x100000c:
        raise RuntimeError('Expected arm64 Mach-O object for NativeAES27')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', raw, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', raw, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', raw, at + 32)
                sections.append({'va': va, 'size': length, 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    st = next(p for c, p, _ in commands if c == 2)
    sy, scount, strings, _ = struct.unpack_from('<4I', raw, st + 8)
    syms = []
    for i in range(scount):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
        syms.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
    vtable = next(va for name, va, _ in syms if name == '__ZTV9NativeAES')
    entries = {}
    for segment in segments:
        for sec in segment['sections']:
            if sec['va'] <= vtable < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
                for i in range(rc):
                    off, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        word = struct.unpack_from('<Q', raw, sec['fileoff'] + off)[0]
                        entries[sec['va'] + off] = (syms[bits & 0xffffff][0], word)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    slide = int(abi['collection_slide'], 16)
    base = abi.get('base_slots', 168)
    compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
    if not all(compiled) or (vtable + 16 + len(slots) * 8) in entries:
        raise RuntimeError(f'NativeAES vtable size mismatch (expected {len(slots)})')
    bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
    family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
    own = ('__ZN9NativeAES', '__ZNK9NativeAES')
    for i, (name, word) in enumerate(compiled):
        if not (word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xffff) == slots[i][1]):
            raise RuntimeError(f'AES slot {i} ({name}) diversity mismatch: got {((word >> 32) & 0xffff):#x}, want {slots[i][1]:#x}')
        if name.startswith(own):
            continue
        if any(c in name for c in family):
            expected = slots[i][0] + slide
            if bindings.setdefault(name, expected) != expected:
                raise RuntimeError(f'AES slot {i} ({name}) binding mismatch')
        elif i >= base:
            raise RuntimeError(f'AES slot {i} ({name}) unexpected non-family method above IOService base {base}')
    used = {n for n, _, k in syms if k == 1 and any(c in n for c in family)}
    missing = sorted(used - set(bindings))
    if missing:
        raise RuntimeError(f'Unbound SoftwareAES imports: {missing}')
    used |= {e[0] for e in compiled if not e[0].startswith(own) and any(c in e[0] for c in family)}
    text, addresses = '.text\n.p2align 2\n', ''
    for name in sorted(used):
        va = bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    bind_s = out_dir / 'aes-original-bindings.S'
    addr_s = out_dir / 'aes-original-addresses.S'
    bind_s.write_text(text)
    addr_s.write_text(addresses)
    bind_o = out_dir / 'aes-original-bindings.o'
    addr_o = out_dir / 'aes-original-addresses.o'
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(bind_s), '-o', str(bind_o)], check=True)
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(addr_s), '-o', str(addr_o)], check=True)
    return [bind_o, addr_o]


def build_iogpu_accelerator_bindings(abi_path, out_dir, triple):
    abi = json.loads(abi_path.read_text())
    slide = int(abi['collection_slide'], 16)
    bindings = {
        '__ZN15IOAcceleratorESC2EPK11OSMetaClass': int(abi['constructor'], 16) + slide,
        '__ZN15IOAcceleratorESD2Ev': int(abi['destructor'], 16) + slide,
        '__ZN15IOAcceleratorES10gMetaClassE': int(abi['metaclass'], 16) + slide,
    }
    text, addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name.endswith('gMetaClassE'):
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    bind_s = out_dir / 'iogpu-original-bindings.S'
    addr_s = out_dir / 'iogpu-original-addresses.S'
    bind_s.write_text(text)
    addr_s.write_text(addresses)
    bind_o = out_dir / 'iogpu-original-bindings.o'
    addr_o = out_dir / 'iogpu-original-addresses.o'
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(bind_s), '-o', str(bind_o)], check=True)
    subprocess.run(['xcrun', 'clang', '-target', triple, '-c', str(addr_s), '-o', str(addr_o)], check=True)
    return [bind_o, addr_o]


def find_adreno_firmware_dir(device):
    candidates = []
    for name in ('PONG_ADRENO_FIRMWARE', 'DITING_ADRENO_FIRMWARE'):
        if os.environ.get(name):
            candidates.append(Path(os.environ[name]))
    candidates += [
        # pong blobs pulled read-only from /vendor/firmware (work/phone-facts/firmware)
        device.parent / 'work/phone-facts/firmware/vendor/firmware',
        device / 'out/ipados18/firmware/adreno730',
        device / 'out/firmware/adreno730',
    ]
    needed = ('gmu_gen70000.bin', 'a730_sqe.fw', 'a730_zap.mdt', 'a730_zap.b01', 'a730_zap.b02')
    for candidate in candidates:
        if candidate.is_dir() and all((candidate / name).is_file() for name in needed):
            return candidate
    raise RuntimeError('SM8475 Adreno 730 firmware directory not found (set PONG_ADRENO_FIRMWARE)')


def emit_adreno_firmware_source(firmware_dir, out_c):
    files = [
        ('DitingAdrenoGmuFirmware', 'gmu_gen70000.bin'),
        ('DitingAdrenoSqeFirmware', 'a730_sqe.fw'),
        ('DitingAdrenoZapMdt', 'a730_zap.mdt'),
        ('DitingAdrenoZapCode', 'a730_zap.b01'),
        ('DitingAdrenoZapSignature', 'a730_zap.b02'),
    ]
    chunks = ['#include <stddef.h>\n#include <stdint.h>\n']
    for sym, fname in files:
        data = (firmware_dir / fname).read_bytes()
        chunks.append(f'const uint8_t {sym}[] = {{\n')
        for i in range(0, len(data), 32):
            chunks.append(','.join(str(b) for b in data[i:i + 32]) + ',\n')
        chunks.append(f'}};\nconst size_t {sym}Bytes = sizeof({sym});\n')
    content = ''.join(chunks)
    if not out_c.is_file() or out_c.read_text() != content:
        out_c.write_text(content)
    return out_c


def emit_adreno_registers_header(adreno_dir, out_header):
    regs = (adreno_dir / 'DitingAdrenoCpProfile.h').read_text()
    needed = sorted(set(re.findall(r'\bGEN7_[A-Z0-9_]+\b', (adreno_dir / 'DitingAdrenoGmu.c').read_text())))
    lines = ['/* Register facts from NothingOSS SM8475 gen7_reg.h. Dword offsets. */']
    for name in needed:
        match = re.search(r'^#define\s+' + name + r'\s+(0x[0-9a-fA-F]+)[uU]?\s*$', regs, re.M)
        if not match:
            raise RuntimeError('Missing SM8475 register ' + name)
        lines.append(f'#define {name} {hex(int(match[1], 16))}u')
    content = '\n'.join(lines) + '\n'
    if not out_header.is_file() or out_header.read_text() != content:
        out_header.write_text(content)
    return out_header


def find_objcopy():
    for candidate in (Path(os.environ.get('UNIXNU_TOOLCHAIN', '')) / 'llvm/bin/llvm-objcopy',
                      Path('/usr/bin/llvm-objcopy')):
        if candidate.is_file():
            return str(candidate)
    found = shutil.which('llvm-objcopy')
    if not found:
        raise RuntimeError('llvm-objcopy not found')
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, required=True, help='prepared private iOS 27 XNU tree')
    parser.add_argument('--device', type=Path, default=Path(os.environ.get('UNIXNU_DEVICE', ROOT)))
    parser.add_argument('--platform-helpers', type=Path, help='pinned UniXNU-sheng helper checkout')
    parser.add_argument('--out', type=Path, help='private output; defaults to the selected build tree')
    args = parser.parse_args()
    tree, device = args.tree.resolve(), args.device.resolve()
    out = args.out.resolve() if args.out else tree / 'build/diting-ios27-drivers'
    if out == device or device in out.parents:
        parser.error('Generated driver objects must stay outside the device repository')
    profile = tomllib.loads((device / 'os-profiles/ios-27.2.1-24B156/profile.toml').read_text())
    helper_pin = next(item for item in profile['source'] if item['name'] == 'DitingPlatformHelpers')
    helpers = (args.platform_helpers or tree / 'refer/DitingPlatformHelpers').resolve()
    helper_revision = subprocess.check_output(['git', '-C', str(helpers), 'rev-parse', 'HEAD'], text=True).strip()
    helper_changes = subprocess.check_output(['git', '-C', str(helpers), 'status', '--porcelain',
                                              '--untracked-files=no'], text=True)
    if helper_revision != helper_pin['commit'] or helper_changes:
        parser.error('Diting platform helpers must match the clean selected source revision')
    if sys.platform == 'linux':
        sys.path.insert(0, str(tree / 'scripts'))
        from unixnu.kernel import linux_env
        os.environ.update(linux_env(SimpleNamespace(tree=tree, board=profile)))
    os.environ['UNIXNU_XNU_ARCH'] = profile['os']['arch']
    os.environ['UNIXNU_IOS_VERSION'] = profile['os']['ios_version']
    target = load_helper('diting_ios27_driver_target', tree / 'scripts/kernel_target.py')
    headers = load_helper('diting_ios27_storage_headers', tree / 'scripts/prepare-storage-headers.py')
    compiler = load_helper('diting_ios27_source_compiler', tree / 'scripts/build-sheng-source-drivers.py')
    pin = next(item for item in profile['source'] if item['name'] == 'IOStorageFamily')
    header_report = headers.prepare(tree / 'refer/IOStorageFamily', pin['commit'], out / 'storage-headers')
    hid_root = tree / 'refer/IOHIDFamily'
    hid_inc = out / 'storage-headers/include'
    for src_dir, rel in ((hid_root / 'IOHIDFamily', 'IOKit/hid'),
                         (hid_root / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
        dst_dir = hid_inc / rel
        dst_dir.mkdir(parents=True, exist_ok=True)
        for hfile in sorted(src_dir.glob('*.h')):
            shutil.copyfile(hfile, dst_dir / hfile.name)
    gfx_dir = hid_inc / 'IOKit/graphics'
    gfx_dir.mkdir(parents=True, exist_ok=True)
    (gfx_dir / 'IOGraphicsTypes.h').write_text(
        '#pragma once\n#include <IOKit/IOTypes.h>\n'
        'typedef struct IOGPoint { SInt16 x; SInt16 y; } IOGPoint;\n'
        'typedef struct IOGSize { SInt16 width; SInt16 height; } IOGSize;\n'
        'typedef struct IOGBounds { SInt16 minx; SInt16 maxx; SInt16 miny; SInt16 maxy; } IOGBounds;\n'
    )
    hiddk_dir = hid_inc / 'HIDDriverKit'
    hiddk_dir.mkdir(parents=True, exist_ok=True)
    (hiddk_dir / 'IOHIDDevice.h').write_text(
        '#pragma once\n'
        '#define IOHIDDevice_Methods\n'
        '#define IOHIDDevice_KernelMethods\n'
        '#define IOHIDDevice_VirtualMethods\n'
    )
    (hiddk_dir / 'IOHIDEventService.h').write_text(
        '#ifndef _HIDDRIVERKIT_IOHIDEVENTSERVICE_H\n'
        '#define _HIDDRIVERKIT_IOHIDEVENTSERVICE_H\n'
        'class OSAction;\n'
        'class IOBufferMemoryDescriptor;\n'
        'class IOHIDEvent;\n'
        '#define IOHIDEventService_Methods \\\n'
        'public: \\\n'
        '    virtual kern_return_t Dispatch(const IORPC rpc) APPLE_KEXT_OVERRIDE;\n'
        '#define IOHIDEventService_KernelMethods\n'
        '#endif\n'
    )
    (hiddk_dir / 'IOHIDInterface.h').write_text(
        '#ifndef _HIDDRIVERKIT_IOHIDINTERFACE_H\n'
        '#define _HIDDRIVERKIT_IOHIDINTERFACE_H\n'
        '#define IOHIDInterface_Methods\n'
        '#define IOHIDInterface_KernelMethods\n'
        '#define IOHIDInterface_VirtualMethods\n'
        '#endif\n'
    )
    if not (hid_inc / 'IOKit/hid/IOHIDEventTypes.h').is_file():
        (hid_inc / 'IOKit/hid/IOHIDEventTypes.h').write_text(
            '#ifndef _IOKIT_HID_IOHIDEVENTTYPES_H\n'
            '#define _IOKIT_HID_IOHIDEVENTTYPES_H\n'
            '#include <stdint.h>\n'
            'typedef uint32_t IOHIDEventType;\n'
            'typedef uint32_t IOHIDEventField;\n'
            'typedef uint32_t IOHIDEventPhaseBits;\n'
            'typedef uint32_t IOHIDEventTimestampType;\n'
            'typedef uint32_t IOHIDDigitizerTransducerType;\n'
            'typedef double   IOHIDDouble;\n'
            'typedef uint32_t IOHIDMotionType;\n'
            'typedef uint32_t IOHIDMotionPath;\n'
            'typedef uint32_t IOHIDProximityDetectionMask;\n'
            'typedef uint32_t IOHIDPowerType;\n'
            'typedef uint32_t IOHIDPowerSubType;\n'
            'typedef uint32_t IOHIDBiometricEventType;\n'
            'typedef uint32_t IOHIDUnicodeEncodingType;\n'
            'typedef uint32_t IOHIDGenericGestureType;\n'
            'enum {\n'
            '    kIOHIDEventTypeNULL = 0,\n'
            '    kIOHIDEventTypeKeyboard = 3,\n'
            '    kIOHIDEventTypeDigitizer = 11,\n'
            '    kIOHIDEventTypeAmbientLightSensor = 12,\n'
            '    kIOHIDEventTypeAccelerometer = 13,\n'
            '    kIOHIDEventTypeProximity = 14,\n'
            '    kIOHIDEventTypeGyro = 20,\n'
            '    kIOHIDEventTypeCompass = 21,\n'
            '};\n'
            '#endif\n'
        )
    objroot = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    recipe = objroot / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    record = json.loads(recipe.read_text().strip().rstrip(','))
    c_record = json.loads((objroot / 'osfmk/DEVELOPMENT/startup.o.json').read_text().strip().rstrip(','))
    # Skywalk's and kern_control's private headers want a bsd source's defines.
    bsd_record = json.loads((objroot / 'bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))
    target.check_object((Path(record['directory']) / 'IOPlatformExpert.cpo').read_bytes(), 'Kernel recipe')
    native = objroot / 'mach.development.bcm2837.unstripped.noctf'
    native_exports = provider_exports(native) if native.is_file() else set()
    out.mkdir(parents=True, exist_ok=True)
    # Compile Apple's public IOBlockStorageDevice as deferred UniXNUBlockStorageDevice
    # whose parent resolves to the kext's IOBlockStorageDevice metaclass at runtime.
    base_cpp = out / 'IOBlockStorageDevice.cpp'
    original_base = (tree / 'refer/IOStorageFamily/IOBlockStorageDevice.cpp').read_text()
    macro = 'OSDefineMetaClassAndAbstractStructors(IOBlockStorageDevice,IOService)'
    if original_base.count(macro) != 1:
        raise RuntimeError('Pinned IOBlockStorageDevice registration macro changed')
    base_cpp.write_text(original_base.replace(macro, '''
extern "C" const OSMetaClass *native_source_storage_parent(void);
OSDefineMetaClassWithInit(IOBlockStorageDevice, IOService, )
IOBlockStorageDevice::MetaClass::MetaClass()
    : OSMetaClass("UniXNUBlockStorageDevice", native_source_storage_parent(), sizeof(IOBlockStorageDevice)) {}
OSDefineAbstractStructors(IOBlockStorageDevice, IOService)
OSDefineOperatorMethods(IOBlockStorageDevice)
'''))
    runtime_cpp = out / 'DitingSourceStorage27.cpp'
    runtime_cpp.write_text(SOURCE_STORAGE_RUNTIME)
    usb_cpp = out / 'DitingUsb27.cpp'
    usb_cpp.write_text(USB_CONSOLE_WRAPPER)
    gop_dir = find_external_driver(tree, device, 'GopFramebuffer')
    aks_dir = find_external_driver(tree, device, 'AppleKeyStoreState')
    legacy_abi = emit_legacy_display_header(device / 'configs/legacy-display-24B156.json',
                                            out / 'OriginalLegacyFramebufferABI.h')
    legacy_cpp = out / 'NativeLegacyDisplay.cpp'
    legacy_src = (gop_dir / 'NativeLegacyDisplay.cpp').read_text()
    legacy_replacements = [
        # The CPU copies every frame here: write-combined instead of uncached.
        ('mapDeviceMemoryWithIndex(0,kIOMapInhibitCache)', 'mapDeviceMemoryWithIndex(0,kIOMapWriteCombineCache)'),
        ('(this)+5592', '(this)+kLegacyVsyncClients'),
        ('(request)+2624', '(request)+kRequestSurfaces'),
        ('bytes+2624', 'bytes+kRequestSurfaces'),
        ('word(792),word(796),word(800)', 'word(kRequestMasks),word(kRequestMasks+4),word(kRequestMasks+8)'),
        ('const unsigned rectOffsets[]={17,81};', 'const unsigned rectOffsets[]={kRequestRect0,kRequestRect1};'),
        ('offset=804;offset<=812;offset+=4', 'offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4'),
        ('word(816)==width && word(820)==height', 'word(kRequestDims)==width && word(kRequestDims+4)==height'),
        # DitingDisplayTiming.cpp: the vsync argument, or the rate the panel was measured at once pong_hz has switched it.
        ('unsigned hz=0;PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));', 'const unsigned hz=pong_display_hz();'),
        ('extern "C" uint64_t mach_continuous_time(void);', '#include <kern/thread_call.h>\nextern "C" uint64_t mach_continuous_time(void);\nextern "C" void diting_display_presented(void);\nextern "C" unsigned pong_display_hz(void);\nextern "C" uint64_t pong_display_period_ns(void);\nextern "C" int64_t pong_display_vsync_phase_adjust_ns(void);\nextern "C" bool pong_display_logical_video(uint32_t *w,uint32_t *h,uint32_t *rowBytes);\nextern "C" bool pong_display_scale_apply(void);\nstatic inline int pong_current_console(PE_Video *v) {\n    int rc=PE_current_console(v);\n    if(!rc && v) {\n        uint32_t w=uint32_t(v->v_width),h=uint32_t(v->v_height),r=uint32_t(v->v_rowBytes);\n        if(pong_display_logical_video(&w,&h,&r)) {v->v_width=w;v->v_height=h;v->v_rowBytes=r;}\n    }\n    return rc;\n}'),
        ('kBootStride=0x2fa0;', 'kBootStride=0x10e0;'),
        # iOS's own display timer runs free and drifts against the panel. As in Thxsry/unixnu-elden (vsync-fi, BSD-2-Clause-Patent): each finished
        # swap tells iOS when the panel took it (frame info "Presentation_time", type 3), and iOS lines its timer up with that.
        ('volatile uint32_t native_legacy_direct[9];}', '''volatile uint32_t native_legacy_direct[21];}
extern "C" bool pong_gpu_frame_pending(uint32_t *fence) __attribute__((weak_import));  // DitingAdrenoCp.cpp
#include <IOKit/IOUserClient.h>
extern "C" int pong_latch_lag(void);
extern "C" uint32_t pong_display_phase_ns(void);
// Protected in IOUserClient.h.
IOReturn nativeSendAsyncResult(io_user_reference_t *reference,IOReturn result,io_user_reference_t *args,UInt32 count,IOOptionBits options)
    __asm("__ZN12IOUserClient28sendAsyncResult64WithOptionsEPyiS0_jj");'''),
        # iOS swaps when a frame's drawing is queued, not when it is done. The copies were queued behind it on the same GPU; the direct path
        # showed the buffer at once, half drawn whenever the GPU was late: flicker (calls-93, calls-95). As NamiOS: after the render server's fence.
        ('    int shownSlot=-1,pendingSlot=-1;\n','''    int shownSlot=-1,pendingSlot=-1;
    uint32_t drawnFence=0,drawnStride=0;bool flipped=true;
    void flipWhenDrawn() {
        uint64_t us=0;absolutetime_to_nanoseconds(mach_absolute_time()-latchStart,&us);us/=1000;
        const bool first=!drawnFence;
        if(&pong_gpu_frame_pending && us<50000 && pong_gpu_frame_pending(&drawnFence)) {
            if(first)native_legacy_direct[19]=native_legacy_direct[19]+1;
            latchTimer->setTimeoutUS(250);return;
        }
        if(us>native_legacy_direct[20])native_legacy_direct[20]=uint32_t(us);
        flip(directSlots[pendingSlot].iova,drawnStride);directBoot=false;flipped=true;
        native_legacy_direct[0]=native_legacy_direct[0]+1;
        latchStart=mach_absolute_time();latchTimer->setTimeoutUS(500);
    }
'''),
        ('        if(!latchRequest)return;\n        uint64_t ns=0;','        if(!latchRequest)return;\n        if(!flipped){flipWhenDrawn();return;}\n        uint64_t ns=0;'),
        ('''                flip(directSlots[slot].iova,uint32_t(sourceStride));directBoot=false;
                native_legacy_direct[0]=native_legacy_direct[0]+1;
                shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;
                latchStart=mach_absolute_time();latchTimer->setTimeoutUS(500);
''','''                shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;
                drawnStride=uint32_t(sourceStride);drawnFence=0;flipped=false;
                latchStart=mach_absolute_time();flipWhenDrawn();
'''),
        ('''        shownSlot=pendingSlot;pendingSlot=-1;
''', '''        shownSlot=pendingSlot;pendingSlot=-1;
        const uint32_t phase=pong_display_phase_ns(),part=phase/1100000u;   // where in the refresh the panel took it: eight parts of 1.1 ms
        if(phase!=~0u)native_legacy_direct[9+(part<8?part:7)]=native_legacy_direct[9+(part<8?part:7)]+1;
'''),
        ('''    IOReturn supportedFrameInfo(uint32_t,uint32_t *count,char *key,uint32_t *mask) override {
        if(!count || !key || !mask)return kIOReturnBadArgument;
        *count=0;*mask=0;bzero(key,64);return kIOReturnUnsupported;
    }''', '''    IOReturn supportedFrameInfo(uint32_t index,uint32_t *count,char *key,uint32_t *mask) override {
        if(!count || !key || !mask)return kIOReturnBadArgument;
        *count=1;*mask=0;bzero(key,64);
        if(index)return kIOReturnBadArgument;
        strlcpy(key,"Presentation_time",64);return kIOReturnSuccess;
    }
    // No initializers: IOKit clears the object, and the constructor stays as the binding check expects it.
    static constexpr unsigned kSwapInfoClients=0x1a98,kNotifyAsyncRef=0x18,kFrameInfoClients=8;
    void *fiClients[kFrameInfoClients];uint32_t fiMasks[kFrameInfoClients];
    bool usesDataQueueForFrameInfo() override {return false;}
    IOReturn setFrameInfoNotificationState(void *request,bool enabled) override {
        if(!enabled)for(unsigned i=0;i<kFrameInfoClients;++i)if(fiClients[i]==request){fiClients[i]=nullptr;fiMasks[i]=0;}
        IOLog("PONG_FB: frame info %s\\n",enabled?"on":"off");
        return kIOReturnSuccess;
    }
    IOReturn setNotifyTagMaskGated(uint32_t type,void *request,uint32_t mask) override {
        if(type!=3 || !request)return kIOReturnBadArgument;
        unsigned slot=kFrameInfoClients;
        for(unsigned i=0;i<kFrameInfoClients;++i) {
            if(fiClients[i]==request){slot=i;break;}
            if(slot==kFrameInfoClients && !fiClients[i])slot=i;
        }
        if(slot==kFrameInfoClients)return kIOReturnNoResources;
        fiClients[slot]=request;fiMasks[slot]=mask;
        return kIOReturnSuccess;
    }'''),
        ('''    IOReturn collectCompletionReports(uint32_t,void *,uint32_t *count,uint32_t) override {
        // The original completion helper passes null optional outputs and
        // ignores this IOReturn. GOP exposes no hardware completion telemetry.
        if(count)*count=0;
        return kIOReturnUnsupported;
    }''', '''    // The family calls this on the work loop for each swap it completes. Only a frame the panel took directly has a time to report.
    bool directDone;
    IOReturn collectCompletionReports(uint32_t swapID,void *,uint32_t *count,uint32_t) override {
        if(count)*count=0;
        const int lag=pong_latch_lag();const uint32_t phase=pong_display_phase_ns();const uint64_t period=pong_display_period_ns();
        if(!directDone || lag<0 || phase==~0u || !period)return kIOReturnUnsupported;
        // The last moment that lies lag x 100 us after the panel's edge: never in the future, and the same place in every refresh.
        uint64_t ago=0;nanoseconds_to_absolutetime((phase+period-uint64_t(lag)*100000u%period)%period,&ago);
        const uint64_t taken=mach_continuous_time()-ago;
        void *request=nullptr;memcpy(&request,reinterpret_cast<const unsigned char *>(this)+kSwapInfoClients,sizeof(request));
        while(request) {
            uint32_t mask=0;
            for(unsigned i=0;i<kFrameInfoClients;++i)if(fiClients[i]==request)mask=fiMasks[i];
            if(mask&1u) {
                io_user_reference_t args[3]={1u,swapID,taken};
                const IOReturn sent=nativeSendAsyncResult(reinterpret_cast<io_user_reference_t *>(static_cast<unsigned char *>(request)+kNotifyAsyncRef),
                    kIOReturnSuccess,args,3,kIOUserNotifyOptionCanDrop);
                native_legacy_direct[sent==kIOReturnSuccess?17:18]=native_legacy_direct[sent==kIOReturnSuccess?17:18]+1;
            }
            memcpy(&request,request,sizeof(request));
        }
        return kIOReturnSuccess;
    }'''),
        ('        const OriginalLegacySwapRequest *request=latchRequest;latchRequest=nullptr;\n        finishTransfer(request,true);',
         '        const OriginalLegacySwapRequest *request=latchRequest;latchRequest=nullptr;\n        diting_display_presented();\n        directDone=true;finishTransfer(request,true);directDone=false;'),
        ('    void armVsync() {\n        if(!vsyncTimer || vsyncArmed || !vsyncWanted())return;\n        vsyncArmed=true;vsyncNext=mach_absolute_time()+vsyncInterval;\n        vsyncTimer->wakeAtTime(vsyncNext);native_legacy_vsync_observed(0,vsyncHz);\n    }',
         '    thread_call_t vsyncCall=nullptr;\n    static void vsyncCallFn(thread_call_param_t p0,thread_call_param_t) {\n        auto *self=static_cast<NativeLegacyDisplay *>(p0);\n        if(IOWorkLoop *loop=self->getWorkLoop())loop->runAction([](OSObject *o,void *,void *,void *,void *)->IOReturn {\n            static_cast<NativeLegacyDisplay *>(o)->vsyncTick();return kIOReturnSuccess;\n        },self);\n    }\n    void armVsync() {\n        if(!vsyncTimer || vsyncArmed || !vsyncWanted())return;\n        vsyncArmed=true;vsyncNext=mach_absolute_time()+vsyncInterval;\n        if(vsyncCall)thread_call_enter_delayed_with_leeway(vsyncCall,nullptr,vsyncNext,0,THREAD_CALL_DELAY_SYS_CRITICAL);\n        else vsyncTimer->wakeAtTime(vsyncNext);\n        native_legacy_vsync_observed(0,vsyncHz);\n    }'),
        ('        vsyncArmed=true;vsyncTimer->wakeAtTime(vsyncNext);',
         '        vsyncArmed=true;\n        if(vsyncCall)thread_call_enter_delayed_with_leeway(vsyncCall,nullptr,vsyncNext,0,THREAD_CALL_DELAY_SYS_CRITICAL);\n        else vsyncTimer->wakeAtTime(vsyncNext);'),
        ('        vsyncHz=hz;vsyncTimer=timer;native_legacy_vsync_observed(4,hz);',
         '        vsyncHz=hz;vsyncTimer=timer;vsyncCall=thread_call_allocate_with_options(vsyncCallFn,this,THREAD_CALL_PRIORITY_HIGH,0);native_legacy_vsync_observed(4,hz);'),
        ('        if(!vsyncTimer)return;\n        vsyncTimer->cancelTimeout();',
         '        if(!vsyncTimer)return;\n        if(vsyncCall){thread_call_cancel(vsyncCall);thread_call_free(vsyncCall);vsyncCall=nullptr;}\n        vsyncTimer->cancelTimeout();'),
        ('PE_current_console(&blank)', 'pong_current_console(&blank)'),
        ('PE_current_console(&video)', 'pong_current_console(&video)'),
        ('mapping->getLength()==video.v_rowBytes*video.v_height;', 'mapping->getLength()>=video.v_rowBytes*video.v_height;'),
        ('if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}',
         'if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n        (void)pong_display_scale_apply();'),
        ("    // Called by the GPU client's completion (any thread)", '''    // The panel's rate was measured after this display was published: tell iOS and run the tick at it.
    void refreshChanged() {
        native_legacy_set_refresh_properties(this);
        IOWorkLoop *loop=getWorkLoop();
        if(vsyncTimer && loop)loop->runAction([](OSObject *owner,void *,void *,void *,void *)->IOReturn {
            auto *display=static_cast<NativeLegacyDisplay *>(owner);
            if(const unsigned hz=pong_display_hz()) {const uint64_t period_ns=pong_display_period_ns();nanoseconds_to_absolutetime(period_ns?period_ns:1000000000ull/hz,&display->vsyncInterval);display->vsyncHz=hz;}
            return kIOReturnSuccess;
        },this);
    }
    // Called by the GPU client's completion (any thread)'''),
        ('IOService *native_legacy_display_allocate(void) {', '''extern "C" void native_legacy_refresh_changed(IOService *service) {
    if(NativeLegacyDisplay *display=OSDynamicCast(NativeLegacyDisplay,service))display->refreshChanged();
}
IOService *native_legacy_display_allocate(void) {'''),
        ('        vsyncNext+=vsyncInterval;\n        if(vsyncNext<=now){vsyncNext=now+vsyncInterval;native_legacy_vsync_observed(3,vsyncHz);}',
         '        vsyncNext+=vsyncInterval;\n        if(const int64_t nudge_ns=pong_display_vsync_phase_adjust_ns()) {\n            uint64_t dt=0;nanoseconds_to_absolutetime(nudge_ns>0?uint64_t(nudge_ns):uint64_t(-nudge_ns),&dt);\n            vsyncNext=nudge_ns>0?(vsyncNext+dt):(vsyncNext>dt?vsyncNext-dt:vsyncNext);\n        }\n        if(vsyncNext<=now){vsyncNext=now+vsyncInterval;native_legacy_vsync_observed(3,vsyncHz);}'),
        ('PE_parse_boot_argn("sheng-vsync-fixed",&locked,sizeof(locked));',
         'if(!PE_parse_boot_argn("vsync-fixed",&locked,sizeof(locked)))PE_parse_boot_argn("sheng-vsync-fixed",&locked,sizeof(locked));'),
        ('''    void announcePoweredByFirmware() {
        struct StateRequest {uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];} request={1,0,0,1,1,{}};
        typedef int (*Setter)(void *,StateRequest *,bool);
        Setter setter=reinterpret_cast<Setter *>(*reinterpret_cast<void **>(this))[354];
        setter(this,&request,false);
    }''',
         '''    void announcePoweredByFirmware() {
        // IOMobileFramebufferLegacy::start() clears +140; platform subclasses
        // (e.g. AppleMobileDispH18P-DCP) set +140=1 so request_power_change
        // (sel 79) dispatches through slot 241 -> slot 365 -> applyStateRequest
        // instead of returning kIOReturnUnsupported.
        reinterpret_cast<unsigned char *>(this)[140]=1;
        OriginalLegacyStateRequest request={0,1,0,1,1,{}};
        int rc=applyStateRequest(&request,false);
        IOLog("DITING_FB: announcePowered rc=%d\\n", rc);
    }'''),
        ('''    LEAF(211)
    LEAF(245)
    LEAF(246)
    LEAF(306)
    LEAF(307)
    LEAF(338)
    LEAF(345)''',
         '''    NATIVE_LEGACY_LEAVES(LEAF)
    int lastPoweredState=-1;
    int applyStateRequest(OriginalLegacyStateRequest *request,bool flag) override {
        int rc=IOMobileFramebufferLegacy::applyStateRequest(request,flag);
        if(request && !request->skipPowered) {
            const int powered=request->powered?1:0;
            if(powered!=lastPoweredState) {
                lastPoweredState=powered;
                IOLog("DITING_FB: power state -> %d (rc=%d)\\n",powered,rc);
                diting_backlight_display_power(powered!=0);
            }
        }
        return rc;
    }
    void create_default_fb_surface() override {
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);if(w && h)installDefaultSurface(w,h);
    }
    bool isDisplayPowered() override { return lastPoweredState != 0; }
    bool cancelSwapsAfterTimeout() override { return false; }'''),
        ('extern "C" bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height);',
         f'#include "{device / "drivers/PongCompose.h"}"\n' '#include "NativeHalfCodes.h"\nextern "C" void diting_backlight_display_power(bool on);\nextern "C" bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);'),
        ('''static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=1);
}''',
         '''static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=1);
}
static inline bool nativeRgba16f(uint32_t format,uint32_t planes) {
    return format==0x52476841 && !planes;
}
static inline bool nativeSurfaceFormatOk(uint32_t format,uint32_t planes) {
    return nativeBgra(format,planes) || nativeRgba16f(format,planes);
}
static inline bool nativeSurfaceBoundsForFormat(uint32_t width,uint32_t height,uint32_t format,uint64_t stride,uint64_t allocation,uint64_t length) {
    const uint64_t bpp=format==0x52476841?8ULL:4ULL;
    const uint64_t row=(uint64_t)width*bpp;
    return width && height && stride>=row && allocation<=length &&
           (uint64_t)height<=allocation/stride &&
           stride*((uint64_t)height-1)+row<=allocation;
}
static inline bool nativeHalfEncoded(void) {
    unsigned mode=1;
    if(!PE_parse_boot_argn("fb-half",&mode,sizeof(mode)))PE_parse_boot_argn("sheng-fb-half",&mode,sizeof(mode));
    return mode==2;
}
static bool nativeCopyHalfToBgra(volatile void *dstBase,uint64_t dstBytes,uint64_t dstStride,
                                 const void *srcBase,uint64_t srcBytes,uint64_t srcStride,
                                 uint32_t width,uint32_t height,bool encoded,uint64_t *litOut) {
    static uint8_t *lut[2]={nullptr,nullptr};
    const unsigned idx=encoded?1u:0u;
    if(!lut[idx]) {
        uint8_t *t=static_cast<uint8_t *>(IOMallocData(65536));
        if(!t)return false;
        for(uint32_t bits=0;bits<65536;++bits)t[bits]=native_half::code((uint16_t)bits,encoded);
        lut[idx]=t;
    }
    const uint64_t srcRow=(uint64_t)width*8, dstRow=(uint64_t)width*4;
    if(!dstBase || !srcBase || srcStride<srcRow || dstStride<dstRow ||
       srcStride*((uint64_t)height-1)+srcRow>srcBytes || dstStride*((uint64_t)height-1)+dstRow>dstBytes)return false;
    const uint8_t *table=lut[idx];
    const uint8_t *s=static_cast<const uint8_t *>(srcBase);
    volatile uint8_t *d=static_cast<volatile uint8_t *>(dstBase);
    uint64_t lit=0;
    for(uint32_t y=0;y<height;++y) {
        const uint16_t *sp=reinterpret_cast<const uint16_t *>(s+y*srcStride);
        volatile uint32_t *dp=reinterpret_cast<volatile uint32_t *>(d+y*dstStride);
        for(uint32_t x=0;x<width;++x) {
            const uint32_t r=table[sp[x*4+0]];
            const uint32_t g=table[sp[x*4+1]];
            const uint32_t b=table[sp[x*4+2]];
            const uint32_t px=0xff000000U|(r<<16)|(g<<8)|b;
            if((px&0xffffffU)!=0)++lit;
            dp[x]=px;
        }
    }
    if(litOut)*litOut=lit;
    return true;
}'''),
        ('''        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||
           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||
           !nativeBgra(native_legacy_surface_format(surface),native_legacy_surface_planes(surface)) ||''',
         '''        const uint32_t surfFmt=native_legacy_surface_format(surface);
        const uint32_t surfPlanes=native_legacy_surface_planes(surface);
        const bool isHalf=nativeRgba16f(surfFmt,surfPlanes);
        const uint32_t ngpFmt=isHalf?(nativeHalfEncoded()?3u:2u):1u;
        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !nativeSurfaceBoundsForFormat(width,height,surfFmt,sourceStride,allocation,memory->getLength()) ||
           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||
           !nativeSurfaceFormatOk(surfFmt,surfPlanes) ||'''),
        ('if(!gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height)) {',
         'if(!gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,ngpFmt)) {'),
        ('''        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
            bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
            source->getLength(),sourceStride,width,height)) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }''',
         '''        if(isHalf) {
            if(!native_legacy_prepare_scanout()) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
            }
            uint64_t lit=0;
            if(!nativeCopyHalfToBgra(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                source->getLength(),sourceStride,width,height,ngpFmt==3u,&lit)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            shadowValid=false;
            if(scanBudget){--scanBudget;native_legacy_frame_observed(2,lit,0,0,width-1,height-1);}
            OSSafeReleaseNULL(source);transferred=true;
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request);
            return;
        }
        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
            bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
            source->getLength(),sourceStride,width,height)) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }'''),
        ('''                    if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&
                       nativeBgra(native_legacy_surface_format(surface),native_legacy_surface_planes(surface)) &&
                       memory && memory->metaCast("IOMemoryDescriptor") &&
                       native_legacy_surface_bounds(width,height,native_legacy_surface_stride(surface),
                           native_legacy_surface_allocation(surface),memory->getLength())) {''',
         '''                    const uint32_t vfmt=native_legacy_surface_format(surface);
                    if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&
                       nativeSurfaceFormatOk(vfmt,native_legacy_surface_planes(surface)) &&
                       memory && memory->metaCast("IOMemoryDescriptor") &&
                       nativeSurfaceBoundsForFormat(width,height,vfmt,native_legacy_surface_stride(surface),
                           native_legacy_surface_allocation(surface),memory->getLength())) {'''),
        # Apple's logo and progress screens (restored, early boot) use several smaller layers: draw those on the CPU.
        ('    void kickOnce() {\n', '''    uint32_t *canvas=nullptr;uint32_t composeLogs=0;
    // The IOSurface of a layer in a BGRA format, or null. A disabled layer has no surface; the disable mask itself is
    // only right while the swap is validated: when it is drawn, every updated bit is set there (seen on the phone).
    static OSObject *composeLayer(const OriginalLegacySwapRequest *request,unsigned layer) {
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        OSObject *surface=nullptr;memcpy(&surface,bytes+kRequestSurfaces+layer*8,8);
        return surface && surface->metaCast("IOSurface") && native_legacy_surface_descriptor(surface) &&
            nativeBgra(native_legacy_surface_format(surface),native_legacy_surface_planes(surface))?surface:nullptr;
    }
    bool composable(const OriginalLegacySwapRequest *request) {
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        if(composeLogs<12) {
            ++composeLogs;
            uint32_t m[3],o[3],d[2];memcpy(m,bytes+kRequestMasks,12);memcpy(o,bytes+kRequestOptions,12);memcpy(d,bytes+kRequestDims,8);
            IOLog("PONG_FB: swap updated=%x disabled=%x background=%x options=%x,%x,%x size=%ux%u\\n",m[0],m[1],m[2],o[0],o[1],o[2],d[0],d[1]);
            for(unsigned i=0;i<4;++i) {
                OSObject *s=nullptr;uint32_t a[4],b[4];memcpy(&s,bytes+kRequestSurfaces+i*8,8);
                memcpy(a,bytes+kRequestRect0+i*16,16);memcpy(b,bytes+kRequestRect1+i*16,16);
                if(s && s->metaCast("IOSurface"))IOLog("PONG_FB:  layer %u %llux%llu format=%x planes=%u from %u,%u %ux%u to %u,%u %ux%u\\n",i,
                    (unsigned long long)native_legacy_surface_width(s),(unsigned long long)native_legacy_surface_height(s),native_legacy_surface_format(s),
                    native_legacy_surface_planes(s),a[0],a[1],a[2],a[3],b[0],b[1],b[2],b[3]);
            }
        }
        for(unsigned i=0;i<4;++i)if(composeLayer(request,i))return true;
        return false;
    }
    bool plainFrame(const OriginalLegacySwapRequest *request) {
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        uint32_t m[3],a[4],b[4],w=0,h=0;OSObject *s[4];getDisplayDimensions(&w,&h);
        memcpy(m,bytes+kRequestMasks,12);memcpy(a,bytes+kRequestRect0,16);memcpy(b,bytes+kRequestRect1,16);memcpy(s,bytes+kRequestSurfaces,32);
        const bool whole=!a[0] && !a[1] && a[2]==w && a[3]==h && !b[0] && !b[1] && b[2]==w && b[3]==h;
        return s[0]?(!s[1] && !s[2] && !s[3] && whole && pong_plain_background(m[0],m[2]))
                   :!s[1] && !s[2] && !s[3];
    }
    void composeFrame(const OriginalLegacySwapRequest *request) {
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        PE_Video video={};uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
        const uint64_t length=(uint64_t)width*height*4;
        if(PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() || video.v_width!=width || video.v_height!=height ||
           video.v_depth!=32 || video.v_rotate || (!canvas && !(canvas=static_cast<uint32_t *>(IOMallocData(length)))) ||
           !native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
        uint32_t masks[3];memcpy(masks,bytes+kRequestMasks,sizeof(masks));
        if(composeLogs<12) {
            ++composeLogs;
            OSObject *s[4];memcpy(s,bytes+kRequestSurfaces,sizeof(s));
            IOLog("PONG_FB: draw updated=%x disabled=%x background=%x surfaces=%d%d%d%d\\n",masks[0],masks[1],masks[2],!!s[0],!!s[1],!!s[2],!!s[3]);
        }
        const uint32_t background=(masks[0]>>31)?masks[2]|0xff000000U:0xff000000U;
        for(uint64_t i=0;i<length/4;++i)canvas[i]=background;
        for(unsigned i=0;i<4;++i) {
            OSObject *surface=composeLayer(request,i);if(!surface)continue;
            IOMemoryMap *map=native_legacy_surface_descriptor(surface)->map(kIOMapAnywhere|kIOMapReadOnly);
            PongRect from,to;memcpy(&from,bytes+kRequestRect0+i*16,16);memcpy(&to,bytes+kRequestRect1+i*16,16);
            const bool drawn=map && pong_blend_layer(canvas,width,height,reinterpret_cast<const uint8_t *>(map->getVirtualAddress()),map->getLength(),
                native_legacy_surface_stride(surface),uint32_t(native_legacy_surface_width(surface)),uint32_t(native_legacy_surface_height(surface)),from,to);
            if(map && composeLogs<12) {
                uint32_t lit=0,clear=0,solid=0,first=0,at=0;
                const uint64_t step=native_legacy_surface_stride(surface);
                for(uint32_t y=0;y<native_legacy_surface_height(surface) && (y+1)*step<=map->getLength();++y) {
                    auto row=reinterpret_cast<const uint32_t *>(map->getVirtualAddress()+y*step);
                    for(uint32_t x=0;x<native_legacy_surface_width(surface);++x) {
                        const uint32_t p=row[x],alpha=p>>24;
                        if(p&0xffffffU){if(!lit++){first=p;at=y<<16|x;}}
                        clear+=!alpha;solid+=alpha==255;
                    }
                }
                IOLog("PONG_FB:  layer %u colored=%u first=%08x at %u,%u clear=%u solid=%u\\n",i,lit,first,at&0xffff,at>>16,clear,solid);
            }
            if(!drawn && composeLogs<12)IOLog("PONG_FB: layer %u not drawn\\n",i);
            OSSafeReleaseNULL(map);
        }
        directToBoot();
        const bool shown=native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),
            video.v_rowBytes,canvas,length,(uint64_t)width*4,width,height);
        __asm__ volatile("dsb sy" ::: "memory");
        shadowValid=false;
        native_legacy_transfer_observed(shown?kIOReturnSuccess:kIOReturnBadArgument,request,shown?length:0);
        if(!shown)return;
        transferred=true;finishTransfer(request);
    }
    void kickOnce() {
'''),
        ('''        OSObject *surface=nullptr;
        memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+kRequestSurfaces,sizeof(surface));
''', '''        if(!plainFrame(request)) {composeFrame(request);return;}
        OSObject *surface=nullptr;
        memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+kRequestSurfaces,sizeof(surface));
'''),
        ('''        if(accepted)addValidated(request);else removeValidated(request);
''', '''        if(!accepted && reason>=2 && !plainFrame(request) && composable(request)) {reason=6;accepted=true;}
        if(accepted)addValidated(request);else removeValidated(request);
'''),
    ]
    for old, new in legacy_replacements:
        if old not in legacy_src:
            raise RuntimeError(f'NativeLegacyDisplay.cpp expected snippet not found: {old}')
        legacy_src = legacy_src.replace(old, new)
    # It asks for the same start options for every frame, and each question walks the whole command line: remember the answers.
    last_include = '#include "NativeHalfCodes.h"\n'
    if legacy_src.count(last_include) != 1:
        raise RuntimeError('NativeLegacyDisplay.cpp: its last include moved')
    legacy_src = legacy_src.replace(last_include, last_include + '''#define PE_parse_boot_argn(name,value,size) ({static int known=-1;static uint64_t kept;int k=__atomic_load_n(&known,__ATOMIC_ACQUIRE); \\
    if(k<0){uint64_t v=0;k=PE_parse_boot_argn(name,&v,size)?1:0;kept=v;__atomic_store_n(&known,k,__ATOMIC_RELEASE);} \\
    if(k)memcpy(value,&kept,size);k!=0;})
''')
    legacy_cpp.write_text(legacy_src)
    presenter_cpp = out / 'NativeGOPPresenter.cpp'
    presenter_src = (gop_dir / 'NativeGOPPresenter.cpp').read_text()
    presenter_replacements = [
        ('bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height);',
         'bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);'),
        ('struct {bool offered,delivered;uint64_t sequence;void *display;IOMemoryDescriptor *memory;IOMemoryMap *map;\n            uint64_t stride;uint32_t width,height;} swap={};',
         'struct {bool offered,delivered;uint64_t sequence;void *display;IOMemoryDescriptor *memory;IOMemoryMap *map;\n            uint64_t stride;uint32_t width,height,format;} swap={};'),
        ('bool offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height);',
         'bool offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);'),
        ('''bool NativeGOPPresenter::offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height) {
    if(!gpuMode || !memory || !display || !gate)return false;
    IOLockLock(gate);
    bool accepted=online && gpuClient && !swap.offered;
    if(accepted) {
        memory->retain();
        swap={true,false,++swapSequence,display,memory,nullptr,stride,width,height};
        native_gop_gpu_offers=native_gop_gpu_offers+1;
        IOLockWakeup(gate,&swap,false);
    }
    IOLockUnlock(gate);return accepted;
}''',
         '''bool NativeGOPPresenter::offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    if(!gpuMode || !memory || !display || !gate)return false;
    IOLockLock(gate);
    bool accepted=online && gpuClient && !swap.offered;
    uint64_t seq=0;
    if(accepted) {
        memory->retain();
        swap={true,false,++swapSequence,display,memory,nullptr,stride,width,height,format};
        seq=swap.sequence;
        native_gop_gpu_offers=native_gop_gpu_offers+1;
        IOLockWakeup(gate,&swap,false);
    }
    IOLockUnlock(gate);
    if(accepted && seq<=6)IOLog("DITING_FB: gpu scanout offer #%llu fmt=%u %ux%u stride=%llu\\n",(unsigned long long)seq,format,width,height,(unsigned long long)stride);
    return accepted;
}'''),
        ('const uint64_t sequence=swap.sequence,stride=swap.stride;const uint32_t width=swap.width,height=swap.height;',
         'const uint64_t sequence=swap.sequence,stride=swap.stride;const uint32_t width=swap.width,height=swap.height,format=swap.format;'),
        # pong_flip=1: the client is told which of the two scanout buffers to draw in, and the display shows it afterwards.
        ('void native_legacy_gpu_complete(void *display,int status);\n',
         'void native_legacy_gpu_complete(void *display,int status);\nuint64_t pong_flip_bytes(uint64_t framebuffer,uint64_t stride,uint64_t frame);\n'
         'uint32_t pong_flip_target(void);\nvoid pong_flip_show(uint32_t drawn,uint64_t scanout);\n'
         'bool pong_display_logical_video(uint32_t *w,uint32_t *h,uint32_t *rowBytes);\nbool pong_display_scale_apply(void);\n'),
        ('if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height ||',
         'if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height ||'),
        ('mapping->getLength()!=video.v_rowBytes*video.v_height)return false;',
         'mapping->getLength()<video.v_rowBytes*video.v_height)return false;\n    {uint32_t lw=uint32_t(video.v_width),lh=uint32_t(video.v_height),lr=uint32_t(video.v_rowBytes);\n     if(pong_display_logical_video(&lw,&lh,&lr)){video.v_width=lw;video.v_height=lh;video.v_rowBytes=lr;}}'),
        ('    gate=IOLockAlloc();if(!gate)return false;\n', '''    if(const uint64_t bytes=pong_flip_bytes(video.v_baseAddr,video.v_rowBytes,uint64_t(video.v_rowBytes)*video.v_height)) {
        IODeviceMemory *memory=IODeviceMemory::withRange(video.v_baseAddr,bytes);
        IOMemoryMap *both=memory?memory->map(kIOMapAnywhere|kIOMapWriteCombineCache):nullptr;
        OSSafeReleaseNULL(memory);if(!both)return false;
        mapping->release();mapping=both;
    }
    gate=IOLockAlloc();if(!gate)return false;
'''),
        ('IOReturn completeSwap(uint64_t sequence,int status);', 'IOReturn completeSwap(uint64_t sequence,int status,uint32_t drawn);'),
        ('IOReturn NativeGOPPresenter::completeSwap(uint64_t sequence,int status) {', 'IOReturn NativeGOPPresenter::completeSwap(uint64_t sequence,int status,uint32_t drawn) {'),
        ('completeSwap(q.sequence,(int)q.status)', 'completeSwap(q.sequence,(int)q.status,q.reserved)'),
        ('    native_legacy_gpu_complete(done.display,status);return kIOReturnSuccess;',
         '    if(!status){(void)pong_display_scale_apply();pong_flip_show(drawn,mapping->getVirtualAddress());}\n    native_legacy_gpu_complete(done.display,status);return kIOReturnSuccess;'),
        ('out->width=width;out->height=height;out->format=NGP_BGRX8888;out->reserved=0;',
         'out->width=width;out->height=height;out->format=format?format:NGP_BGRX8888;out->reserved=pong_flip_target();'),
        ('else native_gop_gpu_completions=native_gop_gpu_completions+1;',
         'else {native_gop_gpu_completions=native_gop_gpu_completions+1;if(native_gop_gpu_completions<=6)IOLog("DITING_FB: gpu scanout complete #%llu status=0x%x\\n",(unsigned long long)native_gop_gpu_completions,status);}'),
        ('''extern "C" bool native_gop_gpu_offer(IOService *presenter,void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height) {
    NativeGOPPresenter *p=OSDynamicCast(NativeGOPPresenter,presenter);
    return p && p->offer(display,memory,stride,width,height);
}''',
         '''extern "C" bool native_gop_gpu_offer(IOService *presenter,void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    NativeGOPPresenter *p=OSDynamicCast(NativeGOPPresenter,presenter);
    return p && p->offer(display,memory,stride,width,height,format);
}'''),
    ]
    for old, new in presenter_replacements:
        if old not in presenter_src:
            raise RuntimeError(f'NativeGOPPresenter.cpp expected snippet not found: {old}')
        presenter_src = presenter_src.replace(old, new)
    presenter_cpp.write_text(presenter_src)
    adreno_dir = device / 'drivers/DitingAdreno'
    # Touch, HID bridge and buttons live in drivers/PongTouch (Goodix Berlin-D), written separately.
    touch_dir = device / 'drivers/PongTouch'
    bt_dir = device / 'drivers/PongBluetooth'
    hid_dir = device / 'drivers/NativeHid27'
    # RAM-only root/Data: NativeRamBlock with patches/wifi/series applied to a private copy.
    ram_root = out / 'patched-drivers'
    shutil.rmtree(ram_root, ignore_errors=True)
    shutil.copytree(device / 'drivers/NativeRamBlock', ram_root / 'drivers/NativeRamBlock')
    series = device / 'patches/wifi/series'
    ram_patches = [series.parent / l.strip() for l in series.read_text().splitlines()
                   if l.strip() and not l.startswith('#')]
    ram_patches.append(device / 'patches/ramroot/0003-nativeramblock-packed-seed-beside-md0.patch')
    for patch in ram_patches:
        subprocess.run(['patch', '-p1', '--forward', '--batch', '-d', str(ram_root), '-i', str(patch)], check=True)
    ram_block_dir = ram_root / 'drivers/NativeRamBlock'
    power_dir = device / 'drivers/DitingPower'
    crypto_dir = device / 'drivers/DitingCrypto'
    wifi_dir = device / 'drivers/DitingWifi'
    # Prebuilt arm64e ath11k object (DitingAth11k-linked.o); see patches/wifi (separate owner).
    wifi_stage = Path(os.environ.get('PONG_WIFI_STAGE', device.parent / 'work/wifi-ath11k-27'))
    ath_shared_inc = device / 'refer/ipados18/Ath12kWifi/include'
    if not ath_shared_inc.is_dir():
        ath_shared_inc = Path(os.environ.get('PONG_ATH_SHARED_INC', device.parent / 'refs/Ath12kWifi/include'))
    board_contract(out)  # DitingAdspBoard.h, included by DitingAdsp.cpp
    emit_adreno_registers_header(adreno_dir, out / 'DitingAdrenoRegisters.h')
    (out / 'DitingWifiInputs.h').write_text(wifi_inputs_header())
    adreno_fw_c = emit_adreno_firmware_source(find_adreno_firmware_dir(device), out / 'DitingAdrenoFirmware.generated.c')
    hid_cpp = out / 'NativeHidInput.cpp'
    shutil.copyfile(hid_dir / 'NativeHidInput27.cpp', hid_cpp)
    sdk_kernel = Path(header_report['sdk']) / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
    includes = ['-I', str(out), '-I', str(out / 'storage-headers/include'),
                '-I', str(device / 'drivers/DitingMetal'),
                '-I', str(gop_dir), '-I', str(aks_dir),
                '-I', str(power_dir),
                '-I', str(device / 'drivers/ArmCpu'),
                '-I', str(crypto_dir),
                '-I', str(wifi_dir),
                '-I', str(wifi_stage),
                '-I', str(ath_shared_inc),
                '-I', str(touch_dir),
                '-I', str(bt_dir),
                '-I', str(hid_dir),
                '-I', str(device / 'drivers/PongHaptic'),
                '-I', str(device / 'drivers/PongSensors'),
                '-I', str(ram_block_dir),
                '-I', str(device / 'drivers/DitingUsb'),
                '-I', str(adreno_dir),
                '-I', str(adreno_dir / 'ArmSmmu4K'),
                '-I', str(adreno_dir / 'submit'),
                '-I', str(helpers / 'package'),
                '-idirafter', str(sdk_kernel)]
    # NativeUfs and DitingPlatformResources are C++17 components. Keep their language contract
    # while using the selected kernel's architecture, deployment and public interfaces.
    extra = ['-I', str(tree / '.cache/xnu-work/osfmk'), '-fno-sanitize=all', '-DXNU_DITING_UFS_DATA=1',
             '-DXNU_DITING_IOS27_RO_SYSTEM=1', '-DDITING_GUEST_24B156=1',
             '-DDITING_ADSP_BUILTIN=0',
             '-DXNU_DITING_RAMOOPS_CONSOLE=1', '-DXNU_DITING_RAMOOPS_BASE=0x85400000',
             # RAM-only: NativeRamBlock never attaches the UFS PersistOverlay store.
             '-DDITING_RAM_BLOCK_VOLATILE_ONLY=1']
    if os.environ.get('PONG_STORAGE') == '1':   # iOS from phone storage: writes, and only inside the boot image's storage map
        extra.append('-DPONG_ALLOW_UFS_WRITES')
    report_path = out / 'report.json'
    report = {'profile': 'ios-27.2.1-24B156', 'target': target.TRIPLE,
              'storage_source_revision': header_report['source_revision'],
              'platform_helpers_revision': helper_revision,
              'storage_binary_abi_qualified': False, 'kernel_link_qualified': False,
              'runtime_qualified': False, 'device_written': False, 'objects': []}
    deferred_names = {'IOBlockStorageDevice.cpp', 'NativeUfs.cpp', 'DitingUfsTransport.cpp',
                      'NativeLegacyDisplay.cpp', 'NativeGOPPresenter.cpp', 'NativeKeyStoreEvents.cpp',
                      'NativeAdrenoAccelerator.cpp', 'NativeHidInput.cpp', 'NativeAES27.cpp',
                      'DitingBattery.cpp', 'DitingWifiNet.cpp', 'DitingBacklight.cpp', 'PongAudio27.cpp', 'coachz_baseband.cpp', 'VtParavirt.cpp',
                      'PongSensorService27.cpp'}
    video_dir = device / 'drivers/PongVideo'   # UniXNU/QcomIris; its folders come first, and its own ArmSmmu4K under its own names
    video_flags = ['-include', str(video_dir / 'PongVideoSmmu.h'), '-DQCOM_IRIS_HEAP_TABLES=1'] + [
        flag for d in ('smmu4k', '.', 'iris/include', 'iris/src', 'iris/kernel', 'iris/shim', 'linux') for flag in ('-I', str(video_dir / d))]
    adreno_c_sources = [
        adreno_dir / (name + '.c') for name in (
            'AdrenoFirmware', 'DitingAdrenoHfi', 'DitingAdrenoGmu', 'DitingAdrenoSmmu',
            'DitingAdrenoPower', 'DitingAdrenoClocks', 'DitingAdrenoZap', 'submit/AdrenoPM4',
            'ArmSmmu4K/ArmSmmu4K', 'ArmSmmu4K/ArmSmmu4KContext', 'ArmSmmu4K/ArmSmmu4KProgram',
            'ArmSmmu4K/ArmSmmu4KStreams', 'ArmSmmu4K/ArmSmmu4KAudit', 'ArmSmmu4K/ArmSmmu4KLive',
            'ArmSmmu4K/ArmSmmu4KTableMemory', 'ArmSmmu4K/ArmSmmu4KMmio',
        )
    ] + [adreno_fw_c]
    adreno_cpp_sources = [
        adreno_dir / (name + '.cpp') for name in (
            'DitingAdrenoPlatform', 'DitingAdrenoCp', 'DitingAdrenoNativeGlue', 'DitingAdrenoAccelerator',
            'submit/NativeAdrenoBoard', 'submit/NativeAdrenoClient', 'submit/NativeAdrenoPublish',
            'submit/NativeAdrenoRing', 'submit/NativeAdrenoCpInit', 'submit/NativeAdrenoTimer',
            'submit/NativeAdrenoIrq', 'submit/NativeAdrenoPwrup', 'submit/NativeAdrenoGpuContext',
            'submit/NativeAdrenoCpu', 'submit/NativeAdrenoMemory', 'submit/NativeAdrenoSmmuMemory',
            'submit/NativeAdrenoSmmuContext', 'submit/NativeAdrenoVm', 'submit/NativeAdrenoSubmit',
            'submit/NativeAdrenoUserClient', 'submit/NativeAdrenoAccelerator',
        )
    ]
    power_battery_sources = [
        power_dir / (name + '.c') for name in (
            'QcomSmem', 'QcomSmp2p', 'QcomGlink', 'QcomMdt', 'QcomQmp',
            'DitingBattmgr', 'DitingUcsi', 'DitingFirmware',
        )
    ] + [
        power_dir / 'DitingAdsp.cpp',
        power_dir / 'DitingPmicGlink.cpp',
        power_dir / 'DitingBattery.cpp',
        power_dir / 'DitingCpuPolicy27.cpp',
    ]
    wifi_sources = [
        wifi_dir / 'DitingWifiPlatform.cpp',
        wifi_dir / 'DitingWifiNet.cpp',
    ]
    sources = [
        base_cpp,
        device / 'drivers/NativeUfs/NativeUfs.cpp',
        device / 'drivers/NativeUfs/DitingUfsTransport.cpp',
        device / 'drivers/DitingProbe.cpp',
        device / 'drivers/DitingBootCapture/PongNvram.cpp',
        power_dir / 'DitingPlatformResources.cpp',
        power_dir / 'DitingDisplayTiming.cpp',
        power_dir / 'DitingBacklight.cpp',
        power_dir / 'DitingMemoryBandwidth.cpp',
        runtime_cpp,
        usb_cpp,
        helpers / 'package/QcomRpmh.c',
        power_dir / 'GeniI2c.c',
        legacy_cpp,
        presenter_cpp,
        aks_dir / 'NativeKeyStoreEvents.cpp',
        helpers / 'package/KeyStoreProbe.cpp',
        crypto_dir / 'NativeAES27.cpp',
        crypto_dir / 'DitingSoftwareAes27.cpp',
        hid_cpp,
        helpers / 'package/HidInputProbe.cpp',
        touch_dir / 'PongTouch27.cpp',
        bt_dir / 'PongBluetooth27.cpp',
        bt_dir / 'PongBtHost.c',
        device / 'drivers/PongAudio/PongAudio27.cpp',
        power_dir / 'DitingAudio.cpp',
        power_dir / 'DitingAudioReach.c',
        power_dir / 'DitingGpr.c',
        ram_block_dir / 'NativeRamBlock.cpp',
        hid_dir / 'DitingButtons27.cpp',
        device / 'drivers/PongHaptic/PongHaptic27.cpp',
        device / 'drivers/PongSensors/PongSlpi.cpp',
        device / 'drivers/PongSensors/PongSensorService27.cpp',
        device / 'drivers/PongSensors/PongSensors27.cpp',
        device / 'drivers/PongCamera/PongCamera27.cpp',
        device / 'drivers/PongModem/PongModem27.cpp',
        device / 'drivers/PongModem/PongCellNet.cpp',
        device / 'drivers/PongModem/sdx70/commcenter/coachz_baseband.cpp',
        device / 'drivers/DitingLegacyDisplayProbe27.cpp',
        *sorted(video_dir.glob('*.c')), video_dir / 'PongVideo27.cpp', video_dir / 'linux/iris_vpu_buffer.c',
        *sorted((video_dir / 'iris/src').glob('*.c')), *sorted((video_dir / 'iris/kernel').glob('*.cpp')),
        *power_battery_sources,
        *wifi_sources,
        *adreno_c_sources,
        *adreno_cpp_sources,
    ]
    objcopy = find_objcopy()
    objects = []
    try:
        for source in sources:
            obj = out / (source.stem + '.o')
            cpp = source.suffix != '.c'
            selected_record = record if cpp else bsd_record if source.name == 'PongBtHost.c' else c_record
            command = compiler.compile_command(selected_record, source, obj, includes,
                                               extra + (['-std=gnu++17'] if cpp else []))
            if source.name in ('DitingFirmware.c', 'DitingWifiNet.cpp', 'PongCellNet.cpp'):
                filtered = []
                skip_next = False
                for i, tok in enumerate(command):
                    if skip_next:
                        skip_next = False
                        continue
                    if tok == '-D' and i + 1 < len(command) and command[i + 1] in ('MACH_KERNEL_PRIVATE', 'MACH_KERNEL'):
                        skip_next = True
                        continue
                    if tok == '-include' and i + 1 < len(command) and command[i + 1] == 'meta_features.h':
                        skip_next = True
                        continue
                    if tok == '-I' and i + 1 < len(command) and (command[i + 1] == '.' or 'xnu-work/osfmk' in command[i + 1]):
                        skip_next = True
                        continue
                    if tok in ('-DMACH_KERNEL_PRIVATE', '-DMACH_KERNEL') or 'xnu-work/osfmk' in tok:
                        continue
                    filtered.append(tok)
                filtered.append('-ULOCK_STATS')
                command = filtered
            if (source == base_cpp or
                source.name in ('NativeLegacyDisplay.cpp', 'NativeGOPPresenter.cpp', 'NativeKeyStoreEvents.cpp', 'NativeHidInput.cpp', 'HidInputProbe.cpp', 'NativeAES27.cpp', 'PongBtHost.c', 'PongAudio27.cpp') or
                adreno_dir in source.parents or power_dir in source.parents or wifi_dir in source.parents):
                command.append('-Wno-error')
            if video_dir in source.parents:
                command = command[:1] + video_flags + [t for t in command[1:] if t != '-std=gnu++17'] + ['-Wno-error']
            if source.name == 'coachz_baseband.cpp':  # the chip of the identity's baseband firmware (Mav25)
                command += ['-DCBS_CHIP_ID=0x001F30E1u', '-Wno-unused-function']
            if source.name == 'PongSensorService27.cpp':
                command += ['-mgeneral-regs-only', '-Wno-error']
            (out / (source.stem + '.command.json')).write_text(json.dumps(command, indent=2) + '\n')
            result = subprocess.run(command, cwd=selected_record['directory'], stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True)
            (out / (source.stem + '.log')).write_text(result.stdout)
            if result.returncode:
                raise RuntimeError(source.name + ': compile failed\n' + result.stdout[-4000:])
            target.check_object(obj.read_bytes(), source.name)
            if source.name == 'NativeLegacyDisplay.cpp':
                for bobj in build_legacy_display_bindings(legacy_abi, obj, out, target.TRIPLE):
                    target.check_object(bobj.read_bytes(), bobj.name)
                    objects.append(bobj)
            elif source.name == 'NativeHidInput.cpp':
                for bobj in build_hid_device_bindings(device / 'configs/hid-device-24B156.json', obj, out, target.TRIPLE):
                    target.check_object(bobj.read_bytes(), bobj.name)
                    objects.append(bobj)
            elif source.name == 'PongSensorService27.cpp':
                for bobj in build_hid_event_service_bindings(device / 'configs/hid-event-service-24B156.json', obj, out, target.TRIPLE):
                    target.check_object(bobj.read_bytes(), bobj.name)
                    objects.append(bobj)
            elif source.name == 'NativeAdrenoAccelerator.cpp':
                for bobj in build_iogpu_accelerator_bindings(device / 'configs/pong-iogpu-24B156.json', out, target.TRIPLE):
                    target.check_object(bobj.read_bytes(), bobj.name)
                    objects.append(bobj)
            elif source.name == 'NativeAES27.cpp':
                for bobj in build_software_aes_bindings(device / 'configs/software-aes-24B156.json', obj, out, target.TRIPLE):
                    target.check_object(bobj.read_bytes(), bobj.name)
                    objects.append(bobj)
            deferred = source.name in deferred_names
            if deferred:
                late = obj.with_suffix('.late.o')
                subprocess.run([objcopy, '--remove-section=__DATA,__mod_init_func',
                                f'--globalize-symbol=__GLOBAL__sub_I_{source.name}',
                                str(obj), str(late)], check=True)
                obj = late
            report['objects'].append({'source': str(source), 'object': str(obj),
                                      'deferred_metaclass': deferred, 'target_check': 'PASS'})
            objects.append(obj)
        ath11k_obj = wifi_stage / 'DitingAth11k-linked.o'
        if not ath11k_obj.is_file():
            raise RuntimeError(f'Missing arm64e ath11k object: {ath11k_obj}')
        target.check_object(ath11k_obj.read_bytes(), ath11k_obj.name)
        objects.append(ath11k_obj)
        report['objects'].append({'source': str(ath11k_obj), 'object': str(ath11k_obj),
                                  'deferred_metaclass': False, 'target_check': 'PASS'})
        # A static kernel has no dynamic linker to resolve absent weak imports.
        # Weak absolute zero symbols preserve NULL-provider semantics and carry
        # no code or hardware resources. Actual provider definitions must not
        # also receive an absolute NULL definition in this static link.
        optional = set().union(*(optional_imports(obj) for obj in objects))
        provided = set().union(*(symbols(obj, '-gU') for obj in objects))
        absent = sorted(optional - provided - native_exports)
        if absent:
            asm = out / 'OptionalProviders.S'
            data_stubs = {'_native_adsp_stats', '_native_adsp_text', '_native_battery_stats'}
            lines = ['/* Absent optional providers: weak non-null kernel-range stubs for arm64e chained fixups. */\n']
            for name in absent:
                if name in data_stubs:
                    lines.append(f'.data\n.align 3\n.globl {name}\n.weak_definition {name}\n{name}:\n.space 128\n')
                elif name in ('_diting_battery_usb_online', '_diting_battery_usb_data_online', '_diting_ucsi_usb_data_online'):
                    lines.append(f'.text\n.align 2\n.globl {name}\n.weak_definition {name}\n{name}:\nmovn w0, #1\nret\n')
                else:
                    lines.append(f'.text\n.align 2\n.globl {name}\n.weak_definition {name}\n{name}:\nmov x0, #0\nret\n')
            asm.write_text(''.join(lines))
            obj = out / 'OptionalProviders.o'
            subprocess.run(['xcrun', 'clang', '-target', target.TRIPLE, '-c', str(asm), '-o', str(obj)], check=True)
            target.check_object(obj.read_bytes(), asm.name)
            objects.append(obj)
            report['objects'].append({'source': str(asm), 'object': str(obj),
                                      'null_optional_providers': absent, 'target_check': 'PASS'})
        report['absent_optional_providers'] = absent
        archive = out / 'libDitingUfs27.a'
        subprocess.run(['xcrun', 'libtool', '-static', '-o', str(archive), *map(str, objects)], check=True)
        imports = symbols(archive, '-u')
        optional = optional_imports(archive)
        exports = symbols(archive, '-gU')
        pending = sorted(imports - exports - native_exports - optional)
        report.update(archive_built=True, archive=str(archive),
                      pending_imports=pending,
                      required_imports=sorted(imports - exports - optional),
                      optional_imports=sorted(optional - exports - native_exports),
                      native_imports=sorted((imports - exports) & native_exports),
                      exports_count=len(exports))
    except Exception as error:
        report.update(archive_built=False, error=str(error))
        raise
    finally:
        report_path.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({key: value for key, value in report.items() if key != 'native_imports'}, indent=2))


if __name__ == '__main__':
    main()
