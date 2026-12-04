// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_dev.h - the MT7922/MT7921 hardware state machine.
 *
 * Sequences follow the mtkradio user-mode driver one for one (which is itself a
 * port of Linux mt76): take driver ownership, reset WFSYS, program WFDMA rings,
 * download ROM patch + RAM firmware, run MAC init, register the BSS/OMAC/STA
 * records, then tune and move raw 802.11 frames.
 *
 * Everything here is kernel-safe: fixed buffers, no STL, no floating point, no
 * dynamic allocation beyond what the HAL hands out at init time.
 */
#ifndef MT79_DEV_H
#define MT79_DEV_H

#include "mt79_fw.h"
#include "mt79_hal.h"
#include "mt79_mcu.h"
#include "mt79_regs.h"
#include "mt79_ring.h"
#include "mt79_sta.h"
#include "mt79_txrx.h"
#include "mt79_util.h"

namespace mt79 {

struct Device;

/* Shared logging helpers (implemented in mt79_dev.cpp). */
void report(Device *dev, const char *tag, Str &s);
void set_err(Str *err, const char *msg);

/* One Ethernet frame handed up to the network stack. */
typedef void (*Rx8023Sink)(void *ctx, const uint8_t *frame, uint32_t len);

/* Largest Ethernet frame we accept from the stack (jumbo frames are not
 * negotiated with the AP, so standard MTU + header slack is enough). */
constexpr uint32_t MT79_MAX_TX_DATA = 2048;

struct OpenParams {
  FwImage patch{};
  FwImage ram{};
  const uint8_t *mac = nullptr; /* null -> derive a stable local address */
  uint8_t channel = 149;
  uint16_t width_mhz = 80;
  bool verbose = false;
  /* Sweep channels until beacons show up, then park there. */
  bool scan = false;
  uint32_t scan_dwell_ms = 400;
};

struct ScanEntry {
  uint8_t channel = 0;
  uint32_t frames = 0;
  uint32_t beacons = 0;
};

constexpr uint32_t MT79_MAX_SCAN_CHANNELS = 16;

/* One entry per BSSID seen in beacons / probe responses. This is the raw
 * material a Wi-Fi scan has to return, collected without any IO80211 help. */
struct BssEntry {
  uint8_t bssid[6] = {0};
  char ssid[33] = {0};
  uint8_t ssid_len = 0;
  uint8_t channel = 0;
  int8_t rssi = -127;
  uint16_t capability = 0;
  bool privacy = false; /* RSN or WPA element present */
  uint32_t beacons = 0;
};

constexpr uint32_t MT79_MAX_BSS = 24;

struct ScanState {
  bool active = false;
  bool done = false;
  bool full = false;    /* keep sweeping after the first beacon (BSS survey) */
  uint8_t home_ch = 0;  /* channel to return to when the sweep ends */
  uint16_t home_width = 20;
  uint32_t count = 0;
  uint32_t index = 0;
  uint32_t sweeps = 0;
  uint32_t dwell_ms = 400;
  uint64_t next_hop_us = 0;
  uint8_t found_channel = 0;
  ScanEntry entries[MT79_MAX_SCAN_CHANNELS];
};

struct BssTable {
  uint32_t count = 0;
  BssEntry entries[MT79_MAX_BSS];
};

struct Stats {
  uint32_t tx_ok = 0;
  uint32_t tx_full = 0;
  uint32_t tx_no_ack = 0;
  uint32_t tx_drop = 0;
  uint32_t rx_ok = 0;
  uint32_t rx_bad = 0;
  uint32_t rx_beacons = 0;
  uint32_t rx_mgmt = 0;
  uint32_t rx_data_frames = 0;
  uint32_t rx_ctrl = 0;
  uint32_t rx_mcu_events = 0;
  uint32_t rx_split_amsdu = 0;
  uint32_t rx_max_len = 0;
  uint32_t mcu_sent = 0;
  uint32_t mcu_failed = 0;
  uint32_t fw_rx_runs = 0;
};

using RxSink = void (*)(void *ctx, const RxFrame &frame);

/* Device is allocated through hal.alloc() and zeroed; no constructor runs. */
struct Device {
  Hal hal{};

  /* Chip identity */
  uint32_t chip_id = 0;
  uint32_t hw_rev = 0;
  uint32_t l1_base = 0xffffffffu;

  /* Radio state */
  uint8_t channel = 149;
  uint16_t width_mhz = 80;
  uint8_t mac[6] = {0};
  uint8_t mcu_seq = 0;
  uint16_t tx_token = 128;
  bool mac_set = false;
  bool dma_running = false;
  bool fw_loaded = false;
  bool rx_path_set = false;
  bool verbose = false;

  Ring tx_data{};
  Ring tx_mcu{};
  Ring tx_fwdl{};
  Ring rx_mcu{};
  Ring rx_mcu_wa{};
  Ring rx_data{};

  uint8_t *scratch_rx = nullptr;  /* MT79_MAX_RX_LEN */
  uint8_t *scratch_mcu = nullptr; /* MCU response assembly, 4 KiB */
  uint8_t *scratch_cmd = nullptr; /* outbound MCU message, 1 KiB */

  Stats stats{};
  ScanState scan{};
  BssTable bss{};

  /* Station mode. */
  StaConfig sta_cfg{};
  StaStatus sta{};
  uint16_t tx_seq = 0;
  /* Peer STA record index. The firmware refuses to add a second record at an
   * index that is already taken, so each association uses the next slot. */
  uint8_t peer_wcid = 1;
  /* Last association error, so a user-space tool can report why it failed. */
  char last_err[96] = {0};
  char sta_rsp_hex[100] = {0}; /* raw bytes of the last response we parsed */
  uint32_t sta_rsp_len = 0;
  uint32_t program_tries = 0; /* how many attempts the BSS/peer programming took */
  uint64_t sta_next_retry_us = 0;
  Rx8023Sink sink8023 = nullptr;
  void *sink8023_ctx = nullptr;
  uint8_t last_fc0 = 0;
  uint8_t last_fc1 = 0;
  uint16_t last_len = 0;
  int8_t last_dbm = -127;
  uint8_t last_ch = 0;

  /* Diagnostic A/B: after a scan finds no beacon, clear the RX filters and keep
   * counting, so "filtered" and "not received" can be told apart in one boot. */
  bool diag_unfiltered = false;
  uint32_t mgmt_at_scan_end = 0;
  uint32_t beacons_at_scan_end = 0;
  uint32_t mgmt_sub[16] = {0};
  uint32_t dumps_done = 0; /* raw RXD dumps for offset verification */
  uint32_t bcn_fc_off[40] = {0}; /* where "80 00" shows up inside each record */
  char rxd_hex[96] = {0};        /* first record: 28 bytes of RXD as hex */
  char frm_hex[96] = {0};        /* first record: 24 bytes from the parsed frame start */
  uint32_t dump_total = 0;

  /* -- lifecycle ---------------------------------------------------------- */
  bool probe(Str *err);
  bool boot(const OpenParams &params, Str *err);
  void shutdown();

  /* -- radio -------------------------------------------------------------- */
  bool set_address(const uint8_t mac[6], Str *err);
  bool set_channel(uint8_t ch, uint16_t width_mhz, Str *err);
  bool transmit(const uint8_t *frame, uint32_t len, const TxParams &params);
  bool transmit_ex(const uint8_t *frame, uint32_t len, const TxParams &params, uint32_t wlan_idx);
  bool set_sniffer(bool enable) { return mcu_set_sniffer(enable); }
  /* Broadcast probe request on the current channel: the cheapest end-to-end
   * transmit test (a working TX path is answered with a probe response). */
  bool send_probe_request();

  /* Station association (open networks). */
  bool sta_connect(const uint8_t *ssid, uint8_t ssid_len, Str *err, bool force = false);
  bool sta_send_data(const uint8_t *eth, uint32_t len);
  void set_data_sink(Rx8023Sink sink, void *ctx) {
    sink8023 = sink;
    sink8023_ctx = ctx;
  }
  uint32_t poll(RxSink sink, void *sink_ctx);

  /* Channel sweep: fills scan.entries, then parks on the strongest channel. */
  void begin_scan(uint32_t dwell_ms, bool full = false);
  void scan_tick();
  void sta_tick();
  void clear_rx_filters();
  void learn_bss(const RxFrame &frame);
  void sta_on_mgmt(const RxFrame &frame);
  bool sta_on_data(const RxFrame &frame, Rx8023Sink sink, void *ctx);
  void sta_disconnect();
  bool sta_send_auth();
  bool sta_send_assoc();
  bool sta_program_bss();
  void apply_rx_filters();

  /* -- diagnostics -------------------------------------------------------- */
  uint32_t read_reg(uint32_t addr) { return rr(addr); }
  void write_reg(uint32_t addr, uint32_t val) { wr(addr, val); }

  /* -- register access ---------------------------------------------------- */
  uint32_t rr(uint32_t addr);
  void wr(uint32_t addr, uint32_t val);
  void rmw(uint32_t addr, uint32_t mask, uint32_t val);
  void set_bits(uint32_t addr, uint32_t bits) { rmw(addr, 0, bits); }
  void clear_bits(uint32_t addr, uint32_t bits) { rmw(addr, bits, 0); }
  uint32_t l1_rr(uint32_t addr);
  void l1_wr(uint32_t addr, uint32_t val);
  bool poll_reg(uint32_t addr, uint32_t mask, uint32_t want, uint32_t timeout_ms);

  /* -- internals ---------------------------------------------------------- */
  uint32_t translate_addr(uint32_t addr);
  uint32_t remap_l1(uint32_t addr);

  bool driver_own(Str *err);
  bool wfsys_reset(Str *err);
  bool dma_disable(bool force, Str *err);
  bool dma_init(Str *err);
  bool dma_enable(Str *err);
  bool load_firmware(const OpenParams &params, Str *err);
  bool load_patch(const FwImage &fw, Str *err);
  bool load_ram(const FwImage &fw, Str *err);
  bool mac_init(Str *err);

  int patch_sem_ctrl(bool get);
  bool mcu_download_start(uint32_t addr, uint32_t len, uint32_t mode);
  bool mcu_patch_finish();
  bool mcu_fw_start(uint32_t option, uint32_t addr);
  bool mcu_scatter(const uint8_t *data, uint32_t len, Str *err);

  bool mcu_send(const McuCmd &cmd, const void *payload, uint32_t len, bool wait_rsp,
                uint8_t *rsp, uint32_t rsp_cap, uint32_t *rsp_len, uint32_t timeout_ms);
  bool mcu_wait_response(uint8_t seq, uint8_t *rsp, uint32_t cap, uint32_t *out_len,
                         uint32_t timeout_ms);
  bool mcu_send_uni(uint16_t cid, const void *payload, uint32_t len, Str *err);
  uint8_t next_seq();

  bool mcu_set_eeprom();
  bool mcu_set_mac_enable();
  bool mcu_set_chan_domain();
  bool mcu_rx_filter();
  bool mcu_set_sniffer(bool enable);
  bool mcu_config_sniffer(uint8_t ch, uint16_t width);
  bool mcu_rxfilter_bitop(uint8_t bit_op, uint32_t bit_map);
  bool sniffer_on = false;

  void drain_mcu_async();
  size_t drain_rx_ring(Ring &ring, RxSink sink, void *sink_ctx);
};

Device *device_create(const Hal &hal, Str *err);
void device_destroy(Device *dev);

} // namespace mt79

#endif /* MT79_DEV_H */
