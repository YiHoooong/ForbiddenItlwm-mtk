/*
 * mt79ctl - talk to MT79.kext's debug user client.
 *
 *   mt79ctl stats
 *   mt79ctl rd 820e5000          # read a register (physical address, core maps it)
 *   mt79ctl wr 820e5000 0        # write, prints the read-back
 *   mt79ctl ch 157 20            # retune
 *   mt79ctl scan [dwell_ms]      # start a channel sweep
 *   mt79ctl filters 0|1          # clear / restore the RX filters
 *
 * Register addresses use the driver's own map (the same numbers that appear in
 * mt79_regs.h), so no manual L1 remapping is needed.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mt79_ioctl.h"

static io_connect_t connect_driver(void) {
  io_service_t svc =
      IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("com_mt79_driver"));
  if (svc == IO_OBJECT_NULL) {
    fprintf(stderr, "com_mt79_driver not found (is MT79.kext loaded?)\n");
    exit(2);
  }
  io_connect_t conn = IO_OBJECT_NULL;
  const kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
  IOObjectRelease(svc);
  if (kr != KERN_SUCCESS) {
    fprintf(stderr, "IOServiceOpen failed: 0x%08x\n", kr);
    exit(2);
  }
  return conn;
}

/* Addresses are written the way they appear in mt79_regs.h (820e5000), i.e.
 * hex without a prefix; everything else is decimal. */
static uint32_t parse_addr(const char *s) {
  if (s == NULL) return 0;
  return (uint32_t)strtoul(s, NULL, 16);
}

static uint32_t parse_u32(const char *s) {
  if (s == NULL) return 0;
  return (uint32_t)strtoul(s, NULL, 10);
}

static void cmd_stats(io_connect_t conn) {
  mt79_stats st;
  size_t sz = sizeof(st);
  const kern_return_t kr = IOConnectCallStructMethod(conn, MT79_UC_STATS, NULL, 0, &st, &sz);
  if (kr != KERN_SUCCESS) {
    fprintf(stderr, "stats failed: 0x%08x\n", kr);
    return;
  }
  printf("chip 0x%04x rev %u  ch %u/%u MHz  dma=%u fw=%u rxpath=%u filters_cleared=%u\n",
         st.chip_id, st.hw_rev, st.channel, st.width, st.dma_running, st.fw_loaded,
         st.rx_path_set, st.filter_cleared);
  printf("rx  ok=%u bad=%u beacons=%u mgmt=%u data=%u ctrl=%u mcu_events=%u\n", st.rx_ok, st.rx_bad,
         st.rx_beacons, st.rx_mgmt, st.rx_data, st.rx_ctrl, st.rx_mcu_events);
  printf("tx  ok=%u full=%u drop=%u   mcu sent=%u failed=%u\n", st.tx_ok, st.tx_full, st.tx_drop,
         st.mcu_sent, st.mcu_failed);
  printf("last fc=0x%04x len=%u rssi=%d ch=%u\n", st.last_fc, st.last_len, (int8_t)st.last_dbm,
         st.last_ch);
  printf("scan active=%u done=%u channels=%u\n", st.scan_active, st.scan_done, st.scan_count);
  if (st.rxd_hex[0]) printf("rxd: %s\n", st.rxd_hex);
  if (st.frm_hex[0]) printf("frm: %s\n", st.frm_hex);
}

static void cmd_read(io_connect_t conn, const char *addr) {
  mt79_read_in in = {parse_addr(addr)};
  mt79_u32_out out = {0};
  size_t sz = sizeof(out);
  const kern_return_t kr = IOConnectCallStructMethod(conn, MT79_UC_READ, &in, sizeof(in), &out, &sz);
  if (kr != KERN_SUCCESS) {
    fprintf(stderr, "read failed: 0x%08x\n", kr);
    return;
  }
  printf("0x%08x = 0x%08x (%u)\n", in.addr, out.value, out.value);
}

static void cmd_write(io_connect_t conn, const char *addr, const char *val) {
  mt79_write_in in = {parse_addr(addr), parse_addr(val)};
  mt79_u32_out out = {0};
  size_t sz = sizeof(out);
  const kern_return_t kr =
      IOConnectCallStructMethod(conn, MT79_UC_WRITE, &in, sizeof(in), &out, &sz);
  if (kr != KERN_SUCCESS) {
    fprintf(stderr, "write failed: 0x%08x\n", kr);
    return;
  }
  printf("0x%08x <- 0x%08x, read back 0x%08x\n", in.addr, in.value, out.value);
}

static void cmd_channel(io_connect_t conn, const char *ch, const char *width) {
  mt79_channel_in in = {parse_u32(ch), parse_u32(width)};
  mt79_u32_out out = {0};
  size_t sz = sizeof(out);
  const kern_return_t kr =
      IOConnectCallStructMethod(conn, MT79_UC_CHANNEL, &in, sizeof(in), &out, &sz);
  printf("retune to ch %u/%u: %s\n", in.channel, in.width,
         (kr == KERN_SUCCESS && out.value) ? "ok" : "FAILED");
}

static void cmd_scan(io_connect_t conn, const char *dwell, uint32_t full) {
  mt79_scan_in in = {dwell ? parse_u32(dwell) : 400, full};
  const kern_return_t kr = IOConnectCallStructMethod(conn, MT79_UC_SCAN, &in, sizeof(in), NULL, NULL);
  printf("%s scan started (dwell %u ms): %s\n", full ? "full" : "parking", in.dwell_ms,
         kr == KERN_SUCCESS ? "ok" : "failed");
}

static void cmd_connect(io_connect_t conn, const char *ssid, uint32_t force) {
  mt79_connect_in in;
  memset(&in, 0, sizeof(in));
  in.flags = (uint8_t)(force ? 1 : 0);
  const size_t n = strlen(ssid);
  in.ssid_len = (uint8_t)(n > 32 ? 32 : n);
  memcpy(in.ssid, ssid, in.ssid_len);
  mt79_u32_out out = {0};
  size_t sz = sizeof(out);
  const kern_return_t kr =
      IOConnectCallStructMethod(conn, MT79_UC_CONNECT, &in, sizeof(in), &out, &sz);
  printf("connect \"%s\"%s: %s\n", ssid, force ? " (forced)" : "",
         (kr == KERN_SUCCESS && out.value) ? "started" : "FAILED");
}

static void cmd_sta(io_connect_t conn) {
  static const char *kState[] = {"idle", "auth", "assoc", "linked", "failed"};
  mt79_sta_info info;
  size_t sz = sizeof(info);
  const kern_return_t kr =
      IOConnectCallStructMethod(conn, MT79_UC_STA, NULL, 0, &info, &sz);
  if (kr != KERN_SUCCESS) {
    fprintf(stderr, "sta query failed: 0x%08x\n", kr);
    return;
  }
  const char *state = (info.state <= 4) ? kState[info.state] : "?";
  printf("state %s  ssid \"%.*s\"  bssid %02x:%02x:%02x:%02x:%02x:%02x  ch %u  rssi %d\n",
         state, info.ssid_len, info.ssid, info.bssid[0], info.bssid[1], info.bssid[2],
         info.bssid[3], info.bssid[4], info.bssid[5], info.channel, info.rssi);
  printf("aid %u  status %u  auth %u/%u  assoc %u/%u  data tx %u rx %u\n", info.aid,
         info.last_status, info.auth_rsp, info.auth_sent, info.assoc_rsp, info.assoc_sent,
         info.tx_data, info.rx_data);
  if (info.last_err[0] != '\0') printf("error: %s\n", info.last_err);
}

static void cmd_filters(io_connect_t conn, const char *mode) {
  mt79_filter_in in = {parse_u32(mode)};
  const kern_return_t kr =
      IOConnectCallStructMethod(conn, MT79_UC_FILTERS, &in, sizeof(in), NULL, NULL);
  printf("filters mode %u: %s\n", in.mode, kr == KERN_SUCCESS ? "ok" : "failed");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr,
            "usage: %s stats|aps|rd <addr>|wr <addr> <val>|ch <ch> <width>|scan [ms]|probe|sniffer 0|1|filters 0|1\n",
            argv[0]);
    return 1;
  }

  io_connect_t conn = connect_driver();
  const char *cmd = argv[1];

  if (strcmp(cmd, "stats") == 0) {
    cmd_stats(conn);
  } else if (strcmp(cmd, "rd") == 0 && argc >= 3) {
    cmd_read(conn, argv[2]);
  } else if (strcmp(cmd, "wr") == 0 && argc >= 4) {
    cmd_write(conn, argv[2], argv[3]);
  } else if (strcmp(cmd, "ch") == 0 && argc >= 4) {
    cmd_channel(conn, argv[2], argv[3]);
  } else if (strcmp(cmd, "scan") == 0) {
    cmd_scan(conn, argc >= 3 ? argv[2] : NULL, 0);
  } else if (strcmp(cmd, "scanfull") == 0) {
    cmd_scan(conn, argc >= 3 ? argv[2] : NULL, 1);
  } else if (strcmp(cmd, "probe") == 0) {
    mt79_u32_out out = {0};
    size_t sz = sizeof(out);
    const kern_return_t kr =
        IOConnectCallStructMethod(conn, MT79_UC_PROBE, NULL, 0, &out, &sz);
    printf("probe request: %s\n", (kr == KERN_SUCCESS && out.value) ? "sent" : "FAILED");
  } else if (strcmp(cmd, "sniffer") == 0 && argc >= 3) {
    mt79_sniffer_in in = {parse_u32(argv[2])};
    mt79_u32_out out = {0};
    size_t sz = sizeof(out);
    const kern_return_t kr =
        IOConnectCallStructMethod(conn, MT79_UC_SNIFFER, &in, sizeof(in), &out, &sz);
    printf("sniffer %u: %s\n", in.enable, (kr == KERN_SUCCESS && out.value) ? "ok" : "failed");
  } else if (strcmp(cmd, "connect") == 0 && argc >= 3) {
    cmd_connect(conn, argv[2], 0);
  } else if (strcmp(cmd, "connect!") == 0 && argc >= 3) {
    cmd_connect(conn, argv[2], 1);
  } else if (strcmp(cmd, "disconnect") == 0) {
    const kern_return_t kr = IOConnectCallStructMethod(conn, MT79_UC_DISCONNECT, NULL, 0, NULL, NULL);
    printf("disconnect: %s\n", kr == KERN_SUCCESS ? "ok" : "failed");
  } else if (strcmp(cmd, "sta") == 0) {
    cmd_sta(conn);
  } else if (strcmp(cmd, "aps") == 0) {
    static mt79_bss_list list;
    size_t sz = sizeof(list);
    const kern_return_t kr =
        IOConnectCallStructMethod(conn, MT79_UC_BSS, NULL, 0, &list, &sz);
    if (kr != KERN_SUCCESS) {
      fprintf(stderr, "bss query failed: 0x%08x\n", kr);
    } else {
      printf("%-18s %-24s %3s %5s %5s %6s\n", "BSSID", "SSID", "ch", "rssi", "sec", "frames");
      for (uint32_t i = 0; i < list.count; i++) {
        const mt79_bss_entry *e = &list.entries[i];
        printf("%02x:%02x:%02x:%02x:%02x:%02x  %-24.24s %3u %4d  %4s %6u\n", e->bssid[0],
               e->bssid[1], e->bssid[2], e->bssid[3], e->bssid[4], e->bssid[5],
               e->ssid_len ? e->ssid : "<hidden>", e->channel, e->rssi,
               e->privacy ? "yes" : "open", e->beacons);
      }
      printf("%u BSS\n", list.count);
    }
  } else if (strcmp(cmd, "filters") == 0 && argc >= 3) {
    cmd_filters(conn, argv[2]);
  } else {
    fprintf(stderr, "unknown command\n");
    IOServiceClose(conn);
    return 1;
  }

  IOServiceClose(conn);
  return 0;
}
