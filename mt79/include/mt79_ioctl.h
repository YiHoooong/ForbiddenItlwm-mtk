// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_ioctl.h - ABI shared by MT79.kext's user client and tools/mt79ctl.
 *
 * Bring-up work needs live register access: "is RFCR really what I wrote, or did
 * the firmware re-arm a drop bit behind my back" cannot be answered by rebuilding
 * and rebooting the machine. This is the debug channel for that.
 *
 * Kept to plain C types so both sides agree without any Apple header.
 */
#ifndef MT79_IOCTL_H
#define MT79_IOCTL_H

#include <stdint.h>

#define MT79_UC_READ 0
#define MT79_UC_WRITE 1
#define MT79_UC_CHANNEL 2
#define MT79_UC_SCAN 3
#define MT79_UC_FILTERS 4
#define MT79_UC_STATS 5
#define MT79_UC_FWDUMP 6
#define MT79_UC_PROBE 7
#define MT79_UC_SEND 8
#define MT79_UC_SNIFFER 9
#define MT79_UC_BSS 10
#define MT79_UC_CONNECT 11
#define MT79_UC_STA 12
#define MT79_UC_DISCONNECT 13

typedef struct {
  uint32_t addr;
} mt79_read_in;

typedef struct {
  uint32_t value;
} mt79_u32_out;

typedef struct {
  uint32_t addr;
  uint32_t value;
} mt79_write_in;

typedef struct {
  uint32_t channel;
  uint32_t width;
} mt79_channel_in;

typedef struct {
  uint32_t dwell_ms;
  uint32_t full; /* 1 = survey every channel and come back, 0 = park on first beacon */
} mt79_scan_in;

typedef struct {
  uint32_t mode; /* 0 = clear every RX filter, 1 = re-apply the normal set */
} mt79_filter_in;

typedef struct {
  uint32_t len;
  uint32_t rate_mbps;
  uint32_t wcid;
  uint32_t flags; /* bit0 = no-ack */
  uint8_t data[256];
} mt79_send_in;

typedef struct {
  uint32_t enable;
} mt79_sniffer_in;

/* prefixed to avoid clashing with mt79::MT79_MAX_BSS in the core */
#define MT79_IOCTL_MAX_BSS 24

typedef struct {
  uint8_t bssid[6];
  uint8_t ssid_len;
  char ssid[33];
  uint8_t channel;
  int8_t rssi;
  uint16_t capability;
  uint8_t privacy;
  uint8_t pad;
  uint32_t beacons;
} mt79_bss_entry;

typedef struct {
  uint32_t count;
  uint32_t capacity;
  mt79_bss_entry entries[MT79_IOCTL_MAX_BSS];
} mt79_bss_list;

typedef struct {
  uint8_t ssid_len;
  uint8_t flags; /* bit0 = force: try even if the AP advertises RSN/WPA */
  uint8_t pad[2];
  char ssid[33];
} mt79_connect_in;

typedef struct {
  uint32_t state; /* 0 idle, 1 auth sent, 2 assoc sent, 3 linked, 4 failed */
  uint32_t aid;
  uint32_t last_status;
  uint32_t auth_sent;
  uint32_t auth_rsp;
  uint32_t assoc_sent;
  uint32_t assoc_rsp;
  uint32_t tx_data;
  uint32_t rx_data;
  int32_t rssi;
  uint8_t bssid[6];
  uint8_t channel;
  uint8_t ssid_len;
  char ssid[33];
  char last_err[96];
} mt79_sta_info;

typedef struct {
  uint32_t chip_id;
  uint32_t hw_rev;
  uint32_t channel;
  uint32_t width;
  uint32_t dma_running;
  uint32_t fw_loaded;
  uint32_t rx_path_set;
  uint32_t filter_cleared;

  uint32_t tx_ok;
  uint32_t tx_full;
  uint32_t tx_drop;
  uint32_t rx_ok;
  uint32_t rx_bad;
  uint32_t rx_beacons;
  uint32_t rx_mgmt;
  uint32_t rx_data;
  uint32_t rx_ctrl;
  uint32_t rx_mcu_events;
  uint32_t mcu_sent;
  uint32_t mcu_failed;

  uint32_t last_fc;
  uint32_t last_len;
  uint32_t last_dbm;
  uint32_t last_ch;

  uint32_t scan_active;
  uint32_t scan_done;
  uint32_t scan_count;

  char rxd_hex[96];
  char frm_hex[96];
} mt79_stats;

#endif /* MT79_IOCTL_H */
