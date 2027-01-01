// The reset transaction of the CommCenter bridge with this phone's switches (no data sessions of our own): iOS must hear "down" once per
// reset and the transaction must end after a fresh answer of the modem, or iOS restarts the modem every 20 s (run calls-9).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "XiguaBasebandPorts.h"
#include "XiguaBasebandControlContext.h"
#include "coachz_bb_channels.h"
#include "coachz_bb_qmux.h"
#include "coachz_bb_sahara.h"
#include "coachz_bb_control.h"
#include "coachz_bb_data.h"
#include "MarbleSaharaImages.h"
struct IOService {} service;
static IOService *bb_pci_control = &service, *bb_baseband_service = &service;
static cbq_bridge bb_qmux;
static cbs_device bb_sahara;
static cbc_state bb_control;
static XiguaBasebandControlContext bb_native_control = {1, 0, 1};
static struct {bool active, start_pending, stop_pending; uint32_t handle;} bb_pdp_clients[CBQ_MAX_CLIENTS];
static struct {uint32_t count;} bb_ch[32];
constexpr uint32_t BB_QUEUE = 64;
static bool bb_boot_image_sent;
static uint32_t clockMs = 100000, queued;
static uint16_t asked;
static uint32_t bb_now_ms() {return clockMs;}
static void bb_xigua_publish_bootstage(unsigned) {}
static void bb_flush(uint32_t) {}
static void bb_trace_frame(const char *, uint32_t, const uint8_t *, uint32_t) {}
static void bb_enqueue_owned(uint32_t, uint8_t *copy, uint32_t) {free(copy); ++queued;}
static bool bb_queue_tx(uint32_t, uint32_t, uint32_t, const uint8_t *d, uint32_t) {asked = uint16_t(d[1] | d[2] << 8); return true;}
static void *IOMallocData(size_t n) {return malloc(n);}
extern "C" {volatile uint32_t native_xigua_abp[24] = {1};}
#include "MarbleAbpOwner.inc"
static void bb_carrier_reset() {}
namespace {bool bb_embedded_selected() {return false;}}

static void finish() {
    bb_sahara.state = CBS_FINISHED;
    assert(!maPoll() && bb_abp_reset.dms_slot >= 0 && asked);  // asks the modem for its mode
    const uint8_t online[] = {2, uint8_t(asked), uint8_t(asked >> 8), 0x2d, 0, 11, 0, 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 0};
    const cbq_result from = {CBQ_TO_HOST, sizeof online, 0, 0, CBQ_PORT_BASE + unsigned(bb_abp_reset.dms_slot), CBQ_INTERNAL, 2, 0};
    clockMs += 5;
    assert(maReply(from, online, sizeof online));
    assert(!maPoll() && !bb_abp_reset.pending && maOwner.awaitAlive);
    assert(maBootEvent(kAbpAliveDetected) == kAbpAliveDetected && !maOwner.awaitAlive);
}
int main() {
    cbq_init(&bb_qmux);
    cbq_server_new(&bb_qmux, 2, 1, 0, 42);
    bb_control.powered = 1;
    for (unsigned round = 1; round <= 3; ++round) {
        const int client = cbq_client_alloc(&bb_qmux, 0, 9);
        assert(client >= 0);
        maReset();
        assert(bb_abp_reset.pending && !bb_qmux.client[client].used);
        assert(maPoll() == kAbpResetDetected && !maPoll());  // said once
        clockMs += 100;
        finish();
        assert(native_xigua_abp[7] == round && native_xigua_abp[10] == round && native_xigua_abp[11] == round && !native_xigua_abp[13]);
    }
    // iOS resets with a message instead: answered here, never passed to the real modem.
    const uint8_t mode[] = {0, 9, 0, 0x2e, 0, 4, 0, 1, 1, 0, 4};
    const cbq_result host = {CBQ_TO_MODEM, sizeof mode, 0, 42, CBQ_PORT_BASE, 0, 2, 1};
    assert(maHostReset(host, mode) && queued == 1 && maPoll() == kAbpResetDetected);
    finish();
    // A handshake that never ends must not hold the modem for ever.
    maReset();
    assert(maPoll() == kAbpResetDetected);
    clockMs += kAbpResetTimeout;
    assert(!maPoll() && !bb_abp_reset.pending);
    puts("ok");
}
