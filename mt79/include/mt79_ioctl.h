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
