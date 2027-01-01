/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Linux ath11k PCI/MHI + UniXNU's shared dispatcher/station ABI. */
#include "lx_pci.h"
#include "lx_plat.h"
#include "nw_board.h"
#include "nw_wifi.h"
#include "nw_mac80211.h"
#include "nw_sta.h"
#include "nw_qrtr.h"
#include <net/mac80211.h>
#include "core.h"
#include "debug.h"
#include <linux/mhi.h>
#include "DitingWifiMac.h"
#include "PongWifiCrash.h"

int diting_ath11k_pci_init(void);
void diting_ath11k_pci_exit(void);
int mhi_init_hook(void);
int nw_qrtr_mhi_register(void);
void nw_qrtr_mhi_unregister(void);
void lx_irq_raise_all(void);
unsigned nw_rx_backlog(void);

struct nw_wifi_stats nw_wifi_stats;
static int running;
static struct ieee80211_hw *registered_hw;
void nw_wifi_join_state(char *out, int n);
static int firmware_error;
static struct wifi_commands commands, events;
static struct mhi_controller *crashed;
static struct { int looked, reason; u32 ee, error[4], dump; u64 ms; char text[200]; } crash;
/* Registration is called inside QMI's core bring-up work. Starting the MAC
 * there reenters a half-registered driver through the cooperative waits.
 * Consume this notification only after core bring-up has unwound. */
static void registered(struct ieee80211_hw *hw) { registered_hw = hw; }
static int station_identity(struct ieee80211_hw *hw)
{
    const u8 *data; size_t bytes;
    if (lx_plat->fw_get("wlan_mac_owner.bin", &data, &bytes)) {
        if (pong_wifi_mac_real(hw->wiphy->perm_addr)) return 0;
        if (lx_plat->fw_get("wlan_mac.bin", &data, &bytes)) return -ENODEV;
    }
    size_t start=0;
    for (size_t i=0;i<bytes;i++) if(data[i]=='=') start=i+1;
    u8 address[6]={0};unsigned count=0;
    for(size_t i=start;i<bytes && count<12;i++) {
        u8 c=data[i];int value=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
        if(value<0) {if(count)break;continue;}
        address[count/2]=(address[count/2]<<4)|value;count++;
    }
    if(count!=12 || !is_valid_ether_addr(address)) return -EINVAL;
    struct ath11k *ar=hw->priv;
    memcpy(hw->wiphy->perm_addr,address,6);memcpy(ar->mac_addr,address,6);
    lx_log(6,"Diting: installed board station identity before WMI vdev creation");
    return 0;
}
/* Every message to the firmware passes here (htc.c), without its HTC header. Only parameter numbers and the station interface's index
 * are kept of its contents: other fields can hold addresses or keys. */
void diting_ath11k_htc_sent(unsigned service, const void *data, u32 bytes)
{
    const u32 *w = data;
    if (firmware_error || bytes < 4) return;
    if (service >> 8 == ATH11K_HTC_SVC_GRP_HTT) wifi_command_add(&commands, 'h', w[0] & 0xff, bytes, NULL, 0, lx_now_ms());
    if (service >> 8 != ATH11K_HTC_SVC_GRP_WMI) return;
    const u32 id = FIELD_GET(WMI_CMD_HDR_CMD_ID, w[0]);
    const bool param = id == WMI_VDEV_SET_PARAM_CMDID || id == WMI_PDEV_SET_PARAM_CMDID || id == WMI_STA_POWERSAVE_PARAM_CMDID;
    const bool vdev = id >> 12 == WMI_GRP_VDEV || id == WMI_STA_POWERSAVE_MODE_CMDID;
    wifi_command_add(&commands, 'w', id, bytes, w + 2, param && bytes >= 20 ? 3 : vdev && bytes >= 12 ? 1 : 0, lx_now_ms());
}
void diting_ath11k_wmi_event(u32 id, u32 bytes)
{ if (!firmware_error && id != WMI_MGMT_RX_EVENTID) wifi_command_add(&events, 'e', id, bytes, NULL, 0, lx_now_ms()); }
int nw_wifi_firmware_error(void) { return firmware_error; }
/* Terminal for this boot: Linux's own restart did not get the chip out of its dump state ("failed to clear MHI Reset"), and the
 * station code has no way back to its start. The board stops its worker at the next poll. */
void diting_ath11k_mhi_failed(struct mhi_controller *controller, int reason)
{
    if (firmware_error) return;
    firmware_error = -EIO;
    struct ath11k_base *ab = dev_get_drvdata(controller->cntrl_dev);
    set_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);
    nw_wifi_stats.last_err = firmware_error;
    crashed = controller; crash.reason = reason; crash.ms = lx_now_ms();
}
void nw_wifi_crash_state(char *out, int n)
{
    if (n <= 0) return;
    if (!crash.reason) { snprintf(out, n, "none"); return; }
    snprintf(out, n, "mhi=%d ee=%u error=%x/%x/%x/%x dump=%u text=%s", crash.reason, crash.ee, crash.error[0], crash.error[1],
             crash.error[2], crash.error[3], crash.dump, crash.text[0] ? crash.text : "none");
}
void nw_wifi_command_state(char *out, int n) { wifi_commands_text(&commands, crash.reason ? crash.ms : lx_now_ms(), out, n); }
void nw_wifi_event_state(char *out, int n) { wifi_commands_text(&events, crash.reason ? crash.ms : lx_now_ms(), out, n); }
/* The board calls this after a failure, before it resets the chip, until it returns 0. The chip copies its memory to us by itself; this
 * only reads registers and that copy. Offsets: drivers/bus/mhi/common.h BHI_EXECENV, BHI_ERRCODE..ERRDBG3, BHIE_RXVECSTATUS. */
int nw_wifi_crash_look(int last)
{
    if (!crashed || crash.looked) return 0;
    crash.dump = crashed->bhie && crashed->rddm_image ? readl(crashed->bhie + 0x78) >> 30 : 0;
    if (!crash.dump && !last) return 1;
    crash.looked = 1;
    if (crashed->bhi) {
        crash.ee = readl(crashed->bhi + 0x28);
        for (int i = 0; i < 4; i++) crash.error[i] = readl(crashed->bhi + 0x30 + 4 * i);
    }
    for (u32 i = 0, found = 0; crash.dump == 2 && i < crashed->rddm_image->entries; i++)
        found = wifi_crash_text(crashed->rddm_image->mhi_buf[i].buf, crashed->rddm_image->mhi_buf[i].len, crash.text, sizeof crash.text, found);
    static char line[640];
    nw_wifi_crash_state(line, sizeof line); lx_log(3, "wifi: firmware crashed: %s", line);
    nw_wifi_join_state(line, sizeof line); lx_log(3, "wifi: join at the crash: %s", line);
    nw_wifi_command_state(line, sizeof line);
    for (size_t at = 0, n = strlen(line); at < n; at += 200) lx_log(3, "wifi: last commands: %.200s", line + at);
    return 0;
}
static void receive(struct ieee80211_hw *hw, struct sk_buff *skb) { (void)hw; nw_sta_rx(skb); }
static void scanned(struct ieee80211_hw *hw, bool aborted) { (void)hw; nw_sta_scan_done(aborted); }
static const struct nw_wifi_hooks hooks = {
    .registered = registered, .rx = receive, .scan_done = scanned,
    .beacon_loss = nw_sta_link_lost, .eapol_status = nw_sta_eapol_status,
};

int nw_wifi_start(const struct lx_platform *p, const struct nw_board *b)
{
    if (running || !p || !b || b->device_id != 0x1103 || !b->bar || b->bar_len < 0x200000 ||
        !p->now_ms || !p->sleep_ms || !p->poll || !p->log || !p->halt || !p->alloc || !p->free ||
        !p->dma_alloc || !p->dma_free || !p->dma_map || !p->dma_sync || !p->fw_get ||
        !b->cfg_read || !b->cfg_write || !b->msi_target || !b->map_phys) return -EINVAL;
    lx_plat = p; nw_board = b;
    /* The shared station queues Ethernet MSDUs with HW_80211_ENCAP.
     * Configure WMI/HTT for that same mode before firmware resource setup;
     * Linux's default NATIVE_WIFI clears vif offload while our TX still
     * supplies Ethernet, so the host/firmware contracts would disagree. */
    ath11k_frame_mode = ATH11K_HW_TXRX_ETHERNET;
    lx_root_init(); nw_qrtr_init(); nw_wifi_set_hooks(&hooks);
    int r = mhi_init_hook();
    if (r) return r;
    r = nw_qrtr_mhi_register();
    if (r) return r;
    nw_wifi_stats.stage = 1;
    r = diting_ath11k_pci_init();
    if (r) {
        nw_wifi_stats.last_err = r;
        nw_qrtr_mhi_unregister();
        lx_log(3, "Diting ath11k PCI/MHI initialization failed: %d", r);
        return r;
    }
    running = 1; nw_wifi_stats.stage = 2;
    return 0;
}
int nw_wifi_step(void)
{
    if (!running) return 0;
    const unsigned frames = nw_wifi_stats.frames;
    struct ieee80211_hw *hw0 = nw_wifi_hw();
    u32 tx_head0 = 0;
    if (hw0 && hw0->priv) {
        struct ath11k *ar0 = hw0->priv;
        if (ar0->ab) tx_head0 = ar0->ab->dp.tx_ring[0].tx_status_head;
    }
    if (firmware_error) return firmware_error;
    lx_irq_raise_all(); lx_pump();
    if (firmware_error) return firmware_error;
    if (registered_hw && registered_hw == nw_wifi_hw()) {
        struct ath11k *ar = registered_hw->priv;
        if (test_bit(ATH11K_FLAG_REGISTERED, &ar->ab->dev_flags)) {
            struct ieee80211_hw *hw = registered_hw;
            registered_hw = NULL;
            int result=station_identity(hw);
            if(result) {nw_wifi_stats.last_err=result;firmware_error=result;return result;}
            nw_sta_ready(hw);
        }
    }
    if (firmware_error) return firmware_error;
    nw_sta_run();
    u32 tx_head1 = tx_head0;
    if (hw0 && hw0->priv) {
        struct ath11k *ar0 = hw0->priv;
        if (ar0->ab) tx_head1 = ar0->ab->dp.tx_ring[0].tx_status_head;
    }
    return frames != nw_wifi_stats.frames || tx_head1 != tx_head0 ||
           nw_sta_tx_pending() || nw_rx_backlog();
}
void nw_wifi_stop(void)
{
    if (!running) return;
    running = 0; diting_ath11k_pci_exit(); nw_qrtr_mhi_unregister();
}

/* Optional extended diagnostic counters are not part of the station path.
 * Their absence is recorded rather than reporting firmware statistics that
 * were never requested or received. */
void nw_wifi_htt_stats(int type) { lx_log(7, "ath11k: optional HTT counter type %d not requested", type); }
void nw_wifi_rx_state(char *out, int n) { if (n > 0) snprintf(out, n, "RX frames=%u", nw_wifi_stats.frames); }
void nw_wifi_ring_state(char *out, int n) { if (n > 0) snprintf(out, n, "ath11k ring snapshot unavailable"); }
void nw_wifi_tx_reasons(char *out, int n) { if (n > 0) snprintf(out, n, "ath11k tx reason snapshot unavailable"); }

static void says(int level, const char *format, va_list args)
{
    char line[256]; vsnprintf(line, sizeof line, format, args);
    lx_log(level, "ath11k: %s", line);
}
void ath11k_info(struct ath11k_base *ab, const char *format, ...)
{ (void)ab; va_list a; va_start(a, format); says(6, format, a); va_end(a); }
void ath11k_warn(struct ath11k_base *ab, const char *format, ...)
{ (void)ab; va_list a; va_start(a, format); says(4, format, a); va_end(a); }
void ath11k_err(struct ath11k_base *ab, const char *format, ...)
{ (void)ab; va_list a; va_start(a, format); says(3, format, a); va_end(a); }

/* The framework's supported channels come from firmware/regulatory state. */
unsigned nw_wifi_channel_list(unsigned *out, unsigned capacity)
{
 struct ieee80211_hw *hw=nw_wifi_hw();unsigned n=0;
 if (!hw || !out) return 0;
 for (unsigned b=0;b<NUM_NL80211_BANDS;b++) {
  // Match the shared station scan policy and the Apple80211 channel codec,
  // which currently publishes only 2.4/5 GHz channels on this board.
  if(b==NL80211_BAND_6GHZ)continue;
  struct ieee80211_supported_band *band=hw->wiphy->bands[b];if(!band)continue;
  for (unsigned i=0;i<band->n_channels && n<capacity;i++) {
   const struct ieee80211_channel *c=&band->channels[i];
   if (!(c->flags & IEEE80211_CHAN_DISABLED)) out[n++]=c->center_freq;
  }
 }
 return n;
}
