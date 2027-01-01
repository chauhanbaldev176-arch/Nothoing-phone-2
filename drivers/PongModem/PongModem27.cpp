// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong's modem (MPSS). Boot-arg pong_modem (absent or 0: off), each value with all before it:
//   1 look: shared memory, rails, TrustZone, firmware pack   2 start it, list its services   3 its service locator and firmware files
//   4 the IPA, its way to our memory   5 its EFS, from a RAM copy   6 the radio online, SIM and network state   7 a data session as en1
// 2 to 5 stop it after a minute, 6 after three, 7 when it crashes or on the console's "modem stop". Above 7: refused.
// THE EFS HOLDS THE IMEI AND THE RADIO CALIBRATION. From 5 on it is read once (pong_efs_read, read only); what the modem writes changes
// the RAM copy alone and is lost at the end. No code here can write to storage, and the copy is never shown or logged.
// It compiles DitingPower/DitingAdsp.cpp again with the modem's numbers: region, SMP2P items and IPCC client from the live FDT
// (remoteproc-mss@04080000, smp2p-modem); PAS id 4 and crash item 421 from Linux's sm8450_mpss_resource.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <libkern/libkern.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include "../DitingPower/PongFwPack.h"
#include "PongCellNet.h"
#include "PongGnss.h"
#include "PongIpa.h"
#include "PongModemClients.h"
#include "PongModemFiles.h"
#include "PongModemServices.h"
#include "PongRmtfs.h"
#include "../PongSensors/PongSmmu.h"
static uint8_t *image;
static size_t imageBytes;
extern "C" {
static int modemFwOpen(const char *name, void **handle, uint64_t *size)
{
    const int rc = pong_fwpack_load(name, &image, &imageBytes);
    if (rc) return rc;
    *handle = &image; *size = imageBytes;
    return 0;
}
static int modemFwRead(void *, uint64_t offset, void *to, size_t length)
{
    if (!image || offset > imageBytes || length > imageBytes - offset) return EINVAL;
    memcpy(to, image + offset, length);
    return 0;
}
static void modemFwClose(void *)
{
    if (image) IOFreeData(image, imageBytes);
    image = nullptr;
}
void proc_selfname(char *, int);
int csproc_get_platform_binary(struct proc *);
extern volatile int32_t native_adsp_stats[16];  // the audio DSP's; the modem's are pong_mpss_stats
void pong_modem27_start(void);
const char *pong_efs_read(uint8_t *copy[4], uint32_t bytes[4]);  // NativeUfs/PongEfsRead.h
unsigned pong_modem_usb_command(const char *line, char *out, unsigned room);
}
static int audioDspStage() {return native_adsp_stats[0];}
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-const-variable"
#pragma clang diagnostic ignored "-Wunused-variable"
#define PONG_MODEM_BUILD 1
#define sheng_fw_open modemFwOpen
#define sheng_fw_read modemFwRead
#define sheng_fw_close modemFwClose
#define sheng_adsp_channel pong_mpss_channel
#define sheng_adsp_send pong_mpss_send
#define sheng_adsp_probe pong_mpss_unused_probe
#define ShengAdspChannel PongMpssChannel
#define native_adsp_stats pong_mpss_stats
#define native_adsp_text pong_mpss_text
#include "../DitingPower/DitingAdsp.cpp"

namespace {
constexpr uint64_t kMeta = 0x9ee00000, kMetaSize = 0x10000;  // PAS wants the modem's metadata below 4 GiB: the idle cvp_region
constexpr uint64_t kShared = kMeta + kMetaSize, kAssign = kShared + PongRmtfsShared;  // the EFS buffer; the page that hands it over
constexpr uint32_t kLevel = 0x180, kStop = 1u << 0, kStopAck = 1u << 3, kPackets = 64;
enum : uint32_t {StageServices = 3, StageIpa, StageEfs, StageRadio, StageData};
enum : uint32_t {PongPortLocator = 1, PongPortRmtfs = 2, PongPortIpa = 0x4002, PongPortIpaClient, PongPortCell = 0x4200, PongPortTftp = 0x4300};  // ours
unsigned modemMode;
const char *result = "off (boot-arg pong_modem)";
uint32_t cxIndex, mssIndex;
PongModemServices services;
PongMpssChannel *router;

void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
void say(const char *text) {result = text; IOLog("PongModem: %s (stage %d error %d) %s\n", text, pong_mpss_stats[0], pong_mpss_stats[1], pong_mpss_text);}
bool insideXnu(uint64_t base, uint64_t size) {return gPhysBase < base + size && base < gPhysBase + gPhysSize;}

// ---- messages to the modem: queued and sent by its thread alone, because pong_mpss_send takes 512 bytes and files need 8 KiB ----
struct Queued {uint32_t bytes; uint8_t *data;} queue[kPackets];
uint32_t queueHead, packetCount;
void pump() {
    while (packetCount && router && router->glink && router->glink->up) {
        Queued &q = queue[queueHead];
        if (qcom_glink_send(&gGlink, router->glink, q.data, q.bytes) != QcomGlinkOk) return;
        IOFreeData(q.data, q.bytes);
        queueHead = (queueHead + 1) % kPackets;
        --packetCount;
    }
}
int routerSend(void *, const uint8_t *data, uint32_t length) {
    uint8_t *copy = length && packetCount < kPackets ? static_cast<uint8_t *>(IOMallocData(length)) : nullptr;
    if (!copy) return -1;
    memcpy(copy, data, length);
    queue[(queueHead + packetCount++) % kPackets] = {length, copy};
    return 0;
}
int qrtrData(uint32_t from, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length) {
    const uint32_t room = 32 + ((length + 3) & ~3u);
    uint8_t *packet = length <= 0x4000 ? static_cast<uint8_t *>(IOMallocData(room)) : nullptr;
    if (!packet) return -1;
    const int rc = routerSend(nullptr, packet, pong_qrtr_build(packet, room, PongQrtrData, from, node, port, data, length));
    IOFreeData(packet, room);
    if (rc) services.unsent++;
    return rc;
}
void routerReceive(void *, const uint8_t *data, uint32_t length) {pong_modem_input(&services, data, length);}
uint32_t milliseconds() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return uint32_t(ns / 1000000);
}

// PAS: the metadata goes through a write-combined window, so no cache line of it exists to clean.
int authenticatePas(Image &file, uint32_t pas, uint64_t meta, uint64_t room, uint64_t base) {
    const uint64_t bytes = qcom_mdt_metadata_size(&file.mdt);
    if (!bytes || bytes > room) return -7;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(bytes));
    Window window = {};
    int rc = copy && mapWindow(window, meta, room, kIOMapWriteCombineCache) ? 0 : -12;
    if (!rc && qcom_mdt_metadata(&file.mdt, fileRead, file.file, copy, bytes)) rc = -5;
    if (!rc) {
        memcpy(const_cast<uint8_t *>(window.va), copy, bytes);
        barrier();
        if (!scmOk(scm(QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), pas, meta, 0))) rc = -1;
    }
    if (!rc && file.mdt.relocatable &&
        !scmOk(scm(QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), pas, base, qcom_mdt_span(&file.mdt)))) rc = -2;
    unmap(window);
    if (copy) IOFreeData(copy, bytes);
    return rc;
}
#include "PongIpa27.h"

// ---- the services we give it ----
PongRmtfs files;
PongTftp tftp;
uint8_t *firmware;  // modem_pr.tar
size_t firmwareBytes;
PongCell cell;
char pendingApn[sizeof cell.apn];  // from the console, under gClientLock
bool apnPending;
// GPS. Only the modem's thread touches `gnss`; what iOS asks and reads crosses under gClientLock.
PongGnss gnss;
PongGnssFix gnssFix;
PongGnssHint gnssHints[3];  // by kind
PongGnssXtraInfo gnssXtraInfo;
uint8_t *gnssXtraPending;
uint32_t gnssXtraPendingBytes;
uint8_t *gnssXtraActive;
uint32_t gnssXtraActiveBytes;
bool gnssPeerUp;
bool gnssWanted;
uint32_t gnssAsked;         // when its reader last came: a reader that died must not leave the receiver on
extern "C" int diting_power_display_on(void) __attribute__((weak));
volatile bool stopAsked;
uint32_t runBegin;

int tftpSend(void *, uint32_t session, uint32_t peer, const uint8_t *data, uint32_t n) {
    return qrtrData(PongPortTftp + session, services.modem_node, peer, data, n);
}
int cellSend(void *, uint32_t service, PongCellPeer peer, const uint8_t *data, uint32_t n) {return qrtrData(PongPortCell + service, peer.node, peer.port, data, n);}
PongCellPeer cellFind(void *, uint32_t service) {
    for (uint32_t i = 0; i < services.count; ++i)
        if (services.at[i].service == service && services.at[i].instance == 1 && services.at[i].node == services.modem_node)
            return {services.at[i].node, services.at[i].port};
    return {};
}
void cellSession(void *, const PongCellSettings *now) {
    if (!now) pong_cell_net_down();
    else if (!pong_cell_net_up(now->address, now->dns1, now->dns2, now->mtu)) IOLog("PongModem: no en1\n");
}
}  // namespace
#include "PongCommCenter27.h"
extern "C" void pong_thread_slow(void);  // DitingCpuPolicy27.cpp: this worker stays off the cores that draw
namespace {
void routerData(void *, uint32_t to, uint32_t from, const uint8_t *data, uint32_t n) {
    uint8_t answer[256];
    uint32_t bytes = 0;
    if (commcenter::input(to, from, data, n)) return;
    if (to == PongPortLocator) bytes = pong_locator_answer(data, n, answer, sizeof answer);
    else if (to == PongPortRmtfs && files.shared) {
        barrier();
        bytes = pong_rmtfs_answer(&files, data, n, answer, sizeof answer);
        barrier();
    } else if (to >= PongPortTftp && to <= PongPortTftp + PongTftpSessions) pong_tftp_input(&tftp, to - PongPortTftp, from, data, n, milliseconds());
    else if (to == PongPortIpa) ipaRequest(from, data, n);
    else if (to == PongPortIpaClient) ipaAnswer(from, data, n);
    else if (to == PongPortCell + PongLoc) {
        const bool fixChanged = pong_gnss_input(&gnss, {services.modem_node, from}, data, n);
        IOLockLock(gClientLock);
        if (fixChanged) gnssFix = gnss.fix;
        gnssXtraInfo = gnss.xtra;
        IOLockUnlock(gClientLock);
    } else if (to > PongPortCell && to < PongPortCell + 256 && modemMode >= StageRadio)
        pong_cell_input(&cell, to - PongPortCell, services.modem_node, from, data, n, milliseconds());
    if (bytes) qrtrData(to, services.modem_node, from, answer, bytes);
}
PongCellPeer gnssFind() {  // the highest instance is not promised to be 1, as the others' is
    for (uint32_t i = 0; i < services.count; ++i)
        if (services.at[i].service == PongLoc && services.at[i].node == services.modem_node) return {services.at[i].node, services.at[i].port};
    return {};
}
void gnssXtraFree(uint8_t *&buf, uint32_t &bytes) {
    if (buf) IOFreeData(buf, bytes);
    buf = nullptr;
    bytes = 0;
}
void gnssPoll(uint32_t now) {
    PongGnssHint hints[3];
    uint8_t *incoming = nullptr;
    uint32_t incomingBytes = 0;
    const PongCellPeer peer = gnssFind();
    IOLockLock(gClientLock);
    if (pong_gnss_stale(now, gnssAsked)) gnssWanted = false;
    const bool want = gnssWanted;
    memcpy(hints, gnssHints, sizeof hints);
    bzero(gnssHints, sizeof gnssHints);
    if (!want) bzero(&gnssFix, sizeof gnssFix);
    gnssPeerUp = peer.port != 0;
    if (gnssXtraPending && !gnssXtraActive) {
        incoming = gnssXtraPending; incomingBytes = gnssXtraPendingBytes;
        gnssXtraPending = nullptr; gnssXtraPendingBytes = 0;
    }
    IOLockUnlock(gClientLock);
    const bool screenOn = !diting_power_display_on || diting_power_display_on() != 0;
    pong_gnss_poll_ex(&gnss, peer, want, now, screenOn ? 180000u : 60000u);
    for (const auto &hint : hints) if (hint.version) pong_gnss_hint(&gnss, &hint);
    if (incoming) {
        if (pong_gnss_xtra_start(&gnss, incoming, incomingBytes, now)) {
            gnssXtraActive = incoming; gnssXtraActiveBytes = incomingBytes;
        } else {
            gnssXtraFree(incoming, incomingBytes);
        }
    }
    if (gnssXtraActive && pong_gnss_xtra_poll(&gnss, now)) gnssXtraFree(gnssXtraActive, gnssXtraActiveBytes);
    IOLockLock(gClientLock);
    gnssXtraInfo = gnss.xtra;
    IOLockUnlock(gClientLock);
}
// kern.pong_gnss: the last fix out, 1 or 0 in to start or stop.
// kern.pong_gnss_hint: write 48 B = PongGnssHint; write 12+B = XTRA (version=1, kind=3, bytes); read = PongGnssXtraInfo.
// For Apple's gpsd (read/write + hints), plus signed locsim (read-only fix consumer; does not refresh gpsd's stale timer).
int gnssSysctl(struct sysctl_oid *, void *hint, int, struct sysctl_req *request) {
    char name[32] = {};
    proc_selfname(name, sizeof name);
    const bool isGpsd = !strcmp(name, "gpsd");
    const bool isLocsim = !strcmp(name, "locsim");
    if ((!isGpsd && !isLocsim) || !csproc_get_platform_binary(current_proc())) return EPERM;
    if (hint) {
        if (!isGpsd) return EPERM;
        if (!request->newptr) {
            IOLockLock(gClientLock);
            const bool up = gnssPeerUp;
            PongGnssXtraInfo out = gnssXtraInfo;
            IOLockUnlock(gClientLock);
            if (!up) return ENODEV;
            out.version = 1;
            return SYSCTL_OUT(request, &out, sizeof out);
        }
        if (request->newlen == sizeof(PongGnssHint)) {
            PongGnssHint in = {};
            if (const int rc = SYSCTL_IN(request, &in, sizeof in)) return rc;
            if (in.version != 1 || in.kind < 1 || in.kind > 2) return EINVAL;
            IOLockLock(gClientLock);
            gnssHints[in.kind] = in;
            IOLockUnlock(gClientLock);
            return 0;
        }
        if (request->newlen <= sizeof(PongGnssXtraHeader)) return EINVAL;
        PongGnssXtraHeader hdr = {};
        if (const int rc = SYSCTL_IN(request, &hdr, sizeof hdr)) return rc;
        if (hdr.version != 1 || hdr.kind != 3 || !hdr.bytes || hdr.bytes > PongGnssXtraMaxFile ||
            request->newlen != sizeof hdr + hdr.bytes) return EINVAL;
        uint8_t *buf = static_cast<uint8_t *>(IOMallocData(hdr.bytes));
        if (!buf) return ENOMEM;
        if (const int rc = SYSCTL_IN(request, buf, hdr.bytes)) {
            IOFreeData(buf, hdr.bytes);
            return rc;
        }
        int err = 0;
        IOLockLock(gClientLock);
        if (!gnssPeerUp) err = ENODEV;
        else if (gnssXtraPending || gnssXtraActive) err = EBUSY;
        else { gnssXtraPending = buf; gnssXtraPendingBytes = hdr.bytes; buf = nullptr; }
        IOLockUnlock(gClientLock);
        if (buf) IOFreeData(buf, hdr.bytes);
        return err;
    }
    if (isLocsim && request->newptr) return EPERM;
    int on = -1;
    if (request->newptr) {
        if (request->newlen != sizeof on) return EINVAL;
        if (const int rc = SYSCTL_IN(request, &on, sizeof on)) return rc;
    }
    IOLockLock(gClientLock);
    if (isGpsd) gnssAsked = milliseconds();
    if (on >= 0) gnssWanted = on != 0;
    PongGnssFix out = gnssFix;
    IOLockUnlock(gClientLock);
    out.version = 2;
    return SYSCTL_OUT(request, &out, sizeof out);
}
struct sysctl_oid gnssOids[2];
void gnssPublish() {
    for (unsigned i = 0; i < 2; ++i) {
        sysctl_oid &o = gnssOids[i];
        o.oid_parent = &sysctl__kern_children;
        o.oid_number = OID_AUTO;
        o.oid_kind = int(CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2);
        o.oid_arg1 = i ? &gnssHints : nullptr;
        o.oid_name = i ? "pong_gnss_hint" : "pong_gnss";
        o.oid_handler = gnssSysctl;
        o.oid_fmt = "S";
        o.oid_descr = "GPS from the modem, for gpsd";
        o.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&o);
    }
}
PongModemOffer offers[5] = {{0x40, 0x101, PongPortLocator}, {4096, 1, PongPortTftp}, {14, 1, PongPortRmtfs}};  // and the IPA, when it is up

// The EFS copy, and the memory it is exchanged through, which TrustZone must open to the modem. nullptr, or why not.
const char *efsStart() {
    static_assert(kAssign + 4096 <= 0x9ee00000 + 0x700000, "inside the idle cvp_region");
    Window window = {};
    if (!mapWindow(window, kShared, PongRmtfsShared + 4096, kIOMapWriteCombineCache)) return "refused: no mapping for the EFS buffer";
    uint8_t *va = const_cast<uint8_t *>(window.va);
    bzero(va, PongRmtfsShared + 4096);
    if (const char *why = pong_efs_read(files.copy, files.bytes)) {
        unmap(window);
        IOLog("PongModem: EFS: %s\n", why);
        return "refused: the EFS copy was not made";
    }
    // Hypervisor assign: from us (3) to us and the modem (15), both read and write (6). Shapes from Linux's qcom_scm_assign_mem.
    struct Assign {
        uint64_t address, bytes;
        uint32_t from, zero;
        struct {uint32_t vm, permission; uint64_t context; uint32_t size, zero;} to[2];
        uint64_t rest[4];
    };
    const Assign assign = {kShared, PongRmtfsShared, 3, 0, {{3, 6, 0, 0, 0}, {15, 6, 0, 0, 0}}, {4, kAssign + offsetof(Assign, to), sizeof assign.to, 0}};
    memcpy(va + PongRmtfsShared, &assign, sizeof assign);
    barrier();
    if (!scmOk(scmCall(qcom_scm_fn(0x0c, 0x16), 0x1117, kAssign, 16, kAssign + offsetof(Assign, from), kAssign + offsetof(Assign, rest))))
        return "refused: TrustZone does not share the EFS buffer";
    files.shared_physical = kShared;
    files.shared = va;
    return nullptr;
}
void efsEnd() {
    if (files.shared) {bzero(files.shared, PongRmtfsShared); barrier();}
    files.shared = nullptr;
    for (unsigned i = 0; i < PongRmtfsParts; ++i)
        if (files.copy[i]) {bzero(files.copy[i], files.bytes[i]); IOFreeData(files.copy[i], files.bytes[i]); files.copy[i] = nullptr;}
}

// Everything the start needs, read only. nullptr when it is all there.
const char *look() {
    if (!mapWindow(gSmemW, kSmem, kSmemSize) || !mapWindow(gMutex, kMutex, 0x1000) || !mapWindow(gIpcc, kIpcc, 0x1000) ||
        !mapWindow(gAoss, kAoss, 0x1000) || !mapWindow(gRsc, kRscDrv, 0x10000)) return "refused: no register mapping";
    gSmem = {gSmemW.va, (uint32_t)kSmemSize};
    stage(StMapped);
    survey();
    stage(StSurveyed);
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    const bool rails = db && readCmdDb(db) && !qcom_cmd_db_find(db, kCmdDbSize, "cx.lvl", &gLcx) &&
        !qcom_cmd_db_find(db, kCmdDbSize, "mss.lvl", &gLmx) && ((gLcx.address >> 16) & 7) == 3 && ((gLmx.address >> 16) & 7) == 3 &&
        !qcom_rpmh_level_index(&gLcx, kLevel, &cxIndex) && !qcom_rpmh_level_index(&gLmx, kLevel, &mssIndex);
    if (db) IOFreeData(db, kCmdDbSize);
    size_t size = 0;
    PongFwPackItem entry = {};
    const uint8_t *pack = pong_fwpack_memory(&size);
    const bool more = pack && (modemMode < StageServices || pong_fwpack_find(pack, size, "modem_pr.tar", &entry)) &&
        (modemMode < StageIpa || pong_fwpack_find(pack, size, "ipa_fws.mbn", &entry));
    const bool packed = pack && pong_fwpack_find(pack, size, "modem.mbn", &entry);
    const ScmResult pas = scm(QCOM_SCM_PAS_IS_SUPPORTED, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0);
    // Only noted, as in UniXNU_marble: pong's TrustZone says no here (run look-2). Its check of the signed firmware is the one that counts.
    const uint32_t cxNow = rails ? diting_rpmh_consumer_active(gLcx.address) : 0;
    IOLog("PongModem: smem items %x state %d, rails %d cx %u (held %u) mss %u, PAS %lld/%llu, firmware %u bytes\n", pong_mpss_stats[4],
          pong_mpss_stats[3], rails, cxIndex, cxNow, mssIndex, (long long)pas.x0, (unsigned long long)pas.x1, packed ? entry.bytes : 0);
    if (insideXnu(kAdspBase, kAdspSize) || insideXnu(kMeta, 0x700000) ||
        insideXnu(PONG_IPA_METADATA, PONG_IPA_METADATA_BYTES + PONG_IPA_FIRMWARE_BYTES)) return "refused: its memory overlaps XNU's";
    if (!(pong_mpss_stats[4] & 1 << 8)) return "refused: no shared-memory partition";
    if (pong_mpss_stats[3] > 0) return "refused: it is already running";
    if (!rails) return "refused: cx.lvl or mss.lvl not in the command database";
    // Dropping our vote later must not drop the last vote for CX, which the whole chip runs on.
    if (!cxNow) return "refused: nobody else holds CX yet";
    if (!packed) return "refused: no modem.mbn in the firmware pack (fwpack.py --modem)";
    if (!more) return "refused: the firmware pack is from before this stage, build it again (fwpack.py --modem)";
    return nullptr;
}

// TrustZone may still be decrypting the modem's memory and refuse the first tries (Linux: decrypt_shutdown, 50 tries).
bool powerOff() {
    bool down = false;
    for (unsigned n = 0; n < 51 && !down; ++n) {
        if (n) IOSleep(100);
        down = scmOk(scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0));
    }
    // A modem that is still running keeps its rails.
    if (down && !gHandedOver) vote(0, 0);
    return down;
}

// Linux's order: SMP2P item, rails, authenticate, load, start. No load_state message to the AOP: UniXNU_marble saw it reset the AOP.
int startModem() {
    int rc = openImage(gAdspImage, "modem.mbn");
    if (!rc && qcom_mdt_span(&gAdspImage.mdt) > kAdspSize) rc = -7;
    if (rc) {release(gAdspImage); fail(StFirmware, rc); return rc;}
    stage(StFirmware);
    if ((rc = allocItem(kItemOut, QCOM_SMP2P_ITEM_BYTES))) {release(gAdspImage); fail(StSmp2p, rc); return rc;}
    qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(item(kItemOut, nullptr)), 0, kRemotePid);
    gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
    if (modemMode >= StageIpa) qcom_smp2p_add_entry(&gP2p, "ipa");  // its bits stay clear: the clock is always on
    kickSmp2p();
    stage(StSmp2p);
    if ((rc = vote(cxIndex, mssIndex))) {release(gAdspImage); vote(0, 0); fail(StRails, rc); return rc;}
    stage(StRails);
    const bool authenticated = !(rc = authenticatePas(gAdspImage, kPasAdsp, kMeta, kMetaSize, kAdspBase));
    if (!rc) rc = loadSegments(gAdspImage, kAdspBase, kAdspSize);
    release(gAdspImage);
    if (rc) {
        if (authenticated) powerOff();
        vote(0, 0);  // it never ran
        fail(StLoaded, rc);
        return rc;
    }
    stage(StLoaded);
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0))) {powerOff(); vote(0, 0); fail(StStarted, -3); return -3;}
    stage(StStarted);
    const bool answered = waitUntil(10000, [] {return (gSlave & (kReady | kFatal)) != 0;});
    if (answered && !(gSlave & kFatal)) {stage(StReady); return 0;}
    readCrashReason();
    powerOff();
    fail(StReady, answered ? -5 : -60);
    return -1;
}

void run() {
    const uint32_t begin = runBegin = milliseconds(), limit = modemMode < StageRadio ? 60000 : modemMode < StageData ? 180000 : 0;
    uint32_t said = 0, step = PongCellSteps, lastPacket = begin;
    char apn[sizeof cell.apn] = {};
    if (PE_parse_boot_argn("pong_apn", apn, sizeof apn - 1)) pong_cell_apn(&cell, apn, begin);
    for (uint32_t now = begin; !(gSlave & kFatal) && !stopAsked && (!limit || now - begin < limit); now = milliseconds()) {
        const uint32_t quiet = now - lastPacket;  // the packet path is asked, not told: 1 ms only while data moves
        service(waitEvents(quiet < 50 ? 1 : quiet < 1000 ? 8 : 100) | kEvSend);
        for (; said < services.count; ++said) IOLog("PongModem: service %u instance %x\n", services.at[said].service, services.at[said].instance);
        pong_tftp_poll(&tftp, now);
        for (uint32_t i = 0; i < services.count && ipa.up && !ipa.modemPort; ++i)
            if (ci_is_modem_service(services.at[i].service, services.at[i].instance)) ipaModemService(services.at[i].port);
        ipaPublish();
        if (modemMode >= StageData && ipa.accepted && !cell.want_data) cell.want_data = !ipaOpen();
        // A broken packet path ends mobile data until a restart, never the modem: calls and messages go on (calls-21 lost both, unseen).
        if (ipaPackets()) lastPacket = now;
        pong_cell_net_poll(now);
        if (modemMode >= StageRadio) {
            IOLockLock(gClientLock);
            if (apnPending) pong_cell_apn(&cell, pendingApn, now);
            apnPending = false;
            IOLockUnlock(gClientLock);
            gnssPoll(now);
            commcenter::poll(now);
            if (!commcenter::hostOff) pong_cell_poll(&cell, now);  // airplane mode: do not switch the radio on again
            if (step != cell.step) {step = cell.step; IOLog("PongModem: %s\n", pong_cell_step[step].name);}
        }
        pump();
    }
}

void modemThread(void *, wait_result_t) {
    pong_thread_slow();
    thread_set_thread_name(current_thread(), "pong_modem");
    // As for the sensor DSP: the audio DSP carries charging, so its GLINK (stage 12) comes first and its failure ends this.
    unsigned adsp = 0;
    PE_parse_boot_argn("diting_adsp", &adsp, sizeof adsp);
    for (unsigned s = 0; s < 180 && adsp == 2 && audioDspStage() >= 0 && audioDspStage() < StGlink; ++s) IOSleep(1000);
    if (adsp == 2 && audioDspStage() < StGlink) {say("refused: the audio DSP is not up"); return;}
    if (const char *why = look()) {say(why); return;}
    if (modemMode == 1) {say("looked: everything the start needs is there"); return;}
    const ShengAdspClient client = {nullptr, routerReceive};
    services.send = routerSend;
    services.data = routerData;
    services.offers = offers;
    services.offer_count = modemMode >= StageEfs ? 3 : modemMode >= StageServices ? 2 : 0;
    router = pong_mpss_channel("IPCRTR", 0x4400, 8, 1, &client, nullptr);
    if (!router) {say("refused: no memory for its channel"); return;}
    if (modemMode >= StageServices) {
        if (pong_fwpack_load("modem_pr.tar", &firmware, &firmwareBytes)) {say("refused: its files do not unpack"); return;}
        if (!(tftp.frame = static_cast<uint8_t *>(IOMallocData(PongTftpBlock + 4)))) {say("refused: no memory"); return;}
        tftp.tar = firmware; tftp.tar_bytes = firmwareBytes; tftp.send = tftpSend;
    }
    if (const char *why = modemMode >= StageEfs ? efsStart() : nullptr) {efsEnd(); say(why); return;}
    // Only the data session needs the IPA: below it the modem starts without, and is not told of one.
    if (modemMode >= StageIpa && ipaStart() && modemMode >= StageData) {efsEnd(); say("refused: the IPA is not ready"); return;}
    if (ipa.up) offers[services.offer_count++] = {CI_IPA_SERVICE, CI_QRTR_INSTANCE(CI_HOST_INSTANCE), PongPortIpa};
    if (ipa.up && commcenter::imsWanted()) offers[services.offer_count++] = {0x302, 1, commcenter::kImsDcmPort};  // IMS DCM
    gnss.send = cellSend;
    if (modemMode >= StageRadio) gnssPublish();
    cell.send = cellSend; cell.find = cellFind; cell.session = cellSession;
    say("starting");
    if (startModem()) {efsEnd(); say("start failed"); return;}
    const bool linked = startGlink();
    if (linked) {
        say("running");
        if (modemMode >= StageRadio) commcenter::start();
        run();
        commcenter::end();
    }
    const bool crashed = (gSlave & kFatal) != 0;
    ipa.open = false;
    pong_cell_net_down();
    if (crashed) readCrashReason();
    else if (qcom_smp2p_update(&gP2p, gStopEntry, kStop, kStop)) {
        kickSmp2p();
        waitUntil(5000, [] {pump(); return (gSlave & (kStopAck | kFatal)) != 0;});  // it saves its files first, and waits for our answers
    }
    const bool acknowledged = (gSlave & kStopAck) != 0;
    const bool down = powerOff();
    if (gnssXtraActive) { pong_gnss_xtra_abort(&gnss); gnssXtraFree(gnssXtraActive, gnssXtraActiveBytes); }
    IOLockLock(gClientLock);
    gnssPeerUp = false;
    gnssXtraFree(gnssXtraPending, gnssXtraPendingBytes);
    IOLockUnlock(gClientLock);
    efsEnd();
    IOLog("PongModem: services %u dropped %u malformed %u unsent %u, stop acknowledged %d\n", services.count, services.dropped, services.malformed,
          services.unsent, acknowledged);
    say(!down ? "STILL RUNNING: TrustZone refused to stop it, restart the phone" : crashed ? "crashed, stopped" : linked ? "ran, stopped" : "no link, stopped");
}
}  // namespace

extern "C" void pong_modem27_start(void) {
    if (gClientLock || !PE_parse_boot_argn("pong_modem", &modemMode, sizeof modemMode) || !modemMode) return;
    PE_parse_boot_argn("pong_cell_ui", &cellUi, sizeof cellUi);
    PE_parse_boot_argn("pong_cell_sms", &cellSms, sizeof cellSms);
    PE_parse_boot_argn("pong_cell_voice", &cellVoice, sizeof cellVoice);
    if (modemMode > StageData) {say("refused: pong_modem ends at 7"); return;}
    gClientLock = IOLockAlloc();
    thread_t thread = nullptr;
    if (!gClientLock || kernel_thread_start(modemThread, nullptr, &thread) != KERN_SUCCESS) {say("refused: no lock or thread"); return;}
    thread_deallocate(thread);
}
// The USB console: "modem" prints the state and the services it announced (service/instance), "modem stop" ends the run, "modem apn NAME"
// sets the access point ("modem apn" alone: what the network gives). No address, number or name of the owner's is in the answer.
extern "C" volatile uint32_t native_xigua_transport[32];
extern "C" unsigned pong_modem_usb_command(const char *line, char *out, unsigned room) {
    if (!room) return 0;
    if (!strcmp(line, "modem stop")) stopAsked = true;
    if (gClientLock && !strncmp(line, "modem apn", 9) && (!line[9] || line[9] == ' ') && strlen(line) < 10 + sizeof pendingApn) {
        IOLockLock(gClientLock);
        strlcpy(pendingApn, line[9] ? line + 10 : "", sizeof pendingApn);
        apnPending = true;
        IOLockUnlock(gClientLock);
    }
    PongCellNetState net;
    pong_cell_net_state(&net);
    int n = snprintf(out, room, "modem %s stage=%d error=%d smp2p=%x services=%u %s\n"
        "files asked=%u served=%u missing=%u refused=%u expired=%u\nefs opens=%u reads=%u writes(RAM)=%u refused=%u buffer=%x\n"
        "ipa %s received=%u sent=%u bad=%u\ncell %s mode=%u card=%u app=%u registered=%u attached=%u roaming=%u radio=%u error=%x end=%u\n"
        "en1 in=%u out=%u dropped=%u flags=%x link=%u taken=%u configured=%u\n"
        "en1 dhcp=%u answered=%u arp=%u ioctls=%u configd=%u media=%u refused=%x\n"
        "en1 MB in=%llu.%llu out=%llu.%llu limit=%u metered=%u marks=%u\n", result, pong_mpss_stats[0], pong_mpss_stats[1], pong_mpss_stats[3], services.count, pong_mpss_text,
        tftp.requests, tftp.served, tftp.missing, tftp.refused, tftp.expired, files.opens, files.reads, files.writes, files.refused, files.wanted,
        ipa.state ? ipa.state : "off", ipa.received, ipa.sent, ipa.bad, pong_cell_step[cell.step].name, cell.mode, cell.card, cell.app, cell.registered,
        cell.attached, cell.roaming, cell.radio, cell.error, cell.end_reason, net.in, net.out, net.dropped, net.flags, net.link, net.taken, net.configured,
        net.dhcp, net.dhcp_answered, net.arp, net.ioctls, net.configd, net.media, net.refused,
        net.bytes_in / 1000000, net.bytes_in / 100000 % 10, net.bytes_out / 1000000, net.bytes_out / 100000 % 10, net.limit, net.metered, net.marks);
    auto add = [&](const char *format, auto... values) {if (n >= 0 && unsigned(n) < room) n += snprintf(out + n, room - n, format, values...);};
    for (uint32_t i = 0; i < tftp.nos; ++i) add("no file %s %s error=%u\n", tftp.no[i].write ? "write" : "read", tftp.no[i].name, tftp.no[i].error);
    if (cellUi) add("ui up=%u services=%u cards=%u ready=%u radio off=%u refused=%u sms=%u received=%u sent=%u kept back=%u cs=%u\n", commcenter::up, commcenter::announced, commcenter::ms.cards.count,
                    commcenter::ms.cards.readyMask, commcenter::hostOff, commcenter::refusals, cellSms, commcenter::smsIn, commcenter::smsSent, commcenter::smsRefusals, cell.cs);
    // Counts only: never where the phone is.
    add("gps service=%u wanted=%u running=%u reports=%u fixes=%u satellites heard=%u tracked=%u engine=%u technology=%x error=%x restarts=%u\n"
        "gps st mode=%d time=%d pos=%d lock=%d xtra val=%d hrs=%u max=%u/%u srv=%u req=%u taken=%u pstat=%d ref=%u rerr=%d\n",
        gnss.peer.port != 0, gnssWanted,
        gnss.running, gnss.reports, gnss.fixes, gnss.heard, gnss.tracked, gnss.engine, gnss.technology, gnss.error, gnss.restarts,
        gnss.mode_status, gnss.time_status, gnss.pos_status, gnss.lock_status,
        gnss.xtra.validity_status, gnss.xtra.valid_hours, gnss.xtra.max_file, gnss.xtra.max_part,
        gnss.xtra.servers, gnss.xtra.requests, gnss.xtra.parts_taken, gnss.xtra.part_status, gnss.xtra.refused, gnss.xtra.refused_error);
    // The channel iOS starts the modem over: calls by selector 0..15, then waiting frames, hello, start 0, start 1, failed, not sent, 22, 23.
    if (cellUi) {
        add("%s", "sahara");
        for (unsigned i = 0; i < 24; ++i) add(" %u", native_xigua_transport[i]);
        add("%s", "\n");
    }
    // Counts only. call: [2] dialled, [3] answered, [4] hung up, [5] taken, [9] sound granted, [14] refused. reset: [1] by iOS, [7] told down, [10] finished, [11] told alive, [13] timed out.
    if (cellUi) {
        add("%s", "call");
        for (unsigned i = 0; i < 16; ++i) add(" %u", native_xigua_call_ui[i]);
        add(" ended=%u reason=%u state=%u", native_xigua_end_last[0], native_xigua_end_last[1], native_xigua_end_last[2]);
        add("%s", "\nreset");
        for (unsigned i = 0; i < 24; ++i) add(" %u", native_xigua_abp[i]);
        add("%s", "\n");
    }
    if (native_xigua_ims[0]) add("ims asked=%d refused=%d bearer=%d error=%d registered=%d voice service=%d calls=%d granted=%u busy=%u\n", native_xigua_ims[1], native_xigua_dcm[3],
                                 native_xigua_ims[23], native_xigua_ims[4], native_xigua_voice[15], native_xigua_voice[18], native_xigua_voice[24], native_xigua_call_ui[9], pong_call_busy);
    if (cell.modes) {
        add("%s", "dms modes");
        for (uint32_t i = cell.modes > 8 ? cell.modes - 8 : 0; i < cell.modes; ++i) add(" %u@%us", cell.seen[i % 8].mode, (cell.seen[i % 8].at - runBegin) / 1000);
        add(" reason=%x restricted=%x requests=%u last=%u@%us error=%x\n", cell.reason, cell.restricted, cell.sets, cell.set_mode,
            cell.sets ? (cell.set_at - runBegin) / 1000 : 0, cell.set_error);
        add("uim error=%x", cell.card_error);
        for (const auto &slot : cell.uim) add(" card=%u/%u apps=%u type=%u state=%u perso=%u pin=%u", slot[0], slot[1], slot[2], slot[3], slot[4], slot[5], slot[6]);
        add("%s", "\n");
    }
    if (ipa.seen[0] && n >= 0 && unsigned(n) < room)
        n += snprintf(out + n, room - n, "gsi step=%x answer=%x context=%x status=%x channels=%x events=%x mask=%x global=%x error=%x fsr=%x\n", ipa.step, ipa.answer,
            ipa.seen[7], ipa.seen[1], ipa.seen[2], ipa.seen[3], ipa.seen[4], ipa.seen[5], ipa.seen[6], ipa.seen[8]);
    for (uint32_t i = 0; i < services.count && n >= 0 && unsigned(n) < room; ++i)
        n += snprintf(out + n, room - n, "%u/%x%s", services.at[i].service, services.at[i].instance, i + 1 == services.count ? "\n" : " ");
    return n < 0 ? 0 : unsigned(n) < room ? unsigned(n) : room - 1;
}
