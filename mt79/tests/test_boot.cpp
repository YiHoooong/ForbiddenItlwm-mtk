// SPDX-License-Identifier: GPL-2.0-only
/*
 * Flow tests: run the real bring-up sequence against the register-level model,
 * then push frames through the data path.
 */
#include "test_util.h"

#include "fake_device.h"
#include "mt79_dev.h"
#include "mt79_regs.h"

#include <stdlib.h>
#include <string.h>

using namespace mt79;
using namespace mt79::test;

namespace {

uint32_t g_rx_frames = 0;
uint8_t g_rx_copy[2048];
uint32_t g_rx_len = 0;

void sink(void *, const RxFrame &f) {
  g_rx_frames++;
  g_rx_len = f.len;
  const uint32_t n = f.len < sizeof(g_rx_copy) ? f.len : sizeof(g_rx_copy);
  memcpy(g_rx_copy, f.data, n);
}

uint32_t build_patch_image(uint8_t *out, uint32_t cap, uint32_t payload_len = 64) {
  const uint32_t hdr = sizeof(Mt79PatchHdr);
  const uint32_t table = sizeof(Mt79PatchSec);
  const uint32_t total = hdr + table + payload_len;
  if (cap < total) return 0;
  memset(out, 0, total);
  auto *h = reinterpret_cast<Mt79PatchHdr *>(out);
  memcpy(h->build_date, "2026010100000000", 16);
  memcpy(h->platform, "MT79", 4);
  h->desc.n_region = bswap32(1);
  auto *sec = reinterpret_cast<Mt79PatchSec *>(out + hdr);
  sec->type = bswap32(PATCH_SEC_TYPE_INFO);
  sec->addr = bswap32(0x200000);
  sec->len = bswap32(payload_len);
  sec->offs = bswap32(hdr + table);
  sec->sec_key_idx = bswap32(PATCH_SEC_NOT_SUPPORT);
  for (uint32_t i = 0; i < payload_len; i++) out[hdr + table + i] = static_cast<uint8_t>(i);
  return total;
}

uint32_t build_ram_image(uint8_t *out, uint32_t cap, uint32_t payload_len = 128) {
  const uint32_t table = sizeof(Mt79FwRegion);
  const uint32_t trailer = sizeof(Mt79FwTrailer);
  const uint32_t total = payload_len + table + trailer;
  if (cap < total) return 0;
  memset(out, 0, total);
  for (uint32_t i = 0; i < payload_len; i++) out[i] = static_cast<uint8_t>(0xa0 + (i & 0xf));
  auto *reg = reinterpret_cast<Mt79FwRegion *>(out + payload_len);
  reg->addr = 0x00800000;
  reg->len = payload_len;
  auto *t = reinterpret_cast<Mt79FwTrailer *>(out + payload_len + table);
  t->chip_id = 0x79;
  t->n_region = 1;
  memcpy(t->fw_ver, "2026010100", 10);
  return total;
}

uint8_t g_eth[2048];
uint32_t g_eth_len = 0;
uint32_t g_eth_frames = 0;

void sink8023(void *, const uint8_t *frame, uint32_t len) {
  g_eth_frames++;
  g_eth_len = len;
  const uint32_t n = len < sizeof(g_eth) ? len : sizeof(g_eth);
  memcpy(g_eth, frame, n);
}

/* Authentication response: algorithm 0, sequence 2, status. */
uint32_t build_auth_rsp(uint8_t *f, uint32_t cap, const uint8_t our[6], uint16_t status) {
  const uint8_t bssid[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint32_t len = 24 + 6;
  if (cap < len) return 0;
  memset(f, 0, len);
  f[0] = 0xb0;
  memcpy(f + 4, our, 6);
  memcpy(f + 10, bssid, 6);
  memcpy(f + 16, bssid, 6);
  f[24] = 0;
  f[25] = 0;
  f[26] = 2; /* transaction 2 */
  f[28] = static_cast<uint8_t>(status & 0xff);
  f[29] = static_cast<uint8_t>(status >> 8);
  return len;
}

/* Association response: capability, status, aid (no listen interval). */
uint32_t build_assoc_rsp(uint8_t *f, uint32_t cap, const uint8_t our[6], uint16_t status,
                         uint16_t aid) {
  const uint8_t bssid[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint32_t len = 24 + 6;
  if (cap < len) return 0;
  memset(f, 0, len);
  f[0] = 0x10;
  memcpy(f + 4, our, 6);
  memcpy(f + 10, bssid, 6);
  memcpy(f + 16, bssid, 6);
  f[24] = 0x11; /* capability */
  f[25] = 0x15;
  f[26] = static_cast<uint8_t>(status & 0xff);
  f[27] = static_cast<uint8_t>(status >> 8);
  f[28] = static_cast<uint8_t>(aid & 0xff);
  f[29] = static_cast<uint8_t>(0xc0 | (aid >> 8));
  return len;
}

/* A FromDS data frame carrying an Ethernet payload for us. */
uint32_t build_data_from_ds(uint8_t *f, uint32_t cap, const uint8_t our[6]) {
  const uint32_t len = 24 + 8 + 46;
  if (cap < len) return 0;
  memset(f, 0, len);
  f[0] = 0x08;
  f[1] = 0x02; /* FromDS */
  memcpy(f + 4, our, 6); /* addr1: us */
  const uint8_t bssid[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  memcpy(f + 10, bssid, 6);
  const uint8_t src[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  memcpy(f + 16, src, 6);
  const uint8_t llc[8] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00};
  memcpy(f + 24, llc, 8);
  for (uint32_t i = 0; i < 46; i++) f[32 + i] = static_cast<uint8_t>(i);
  return len;
}

uint32_t build_beacon(uint8_t *f, uint32_t cap) {
  const uint32_t len = 24 + 12 + 6;
  if (cap < len) return 0;
  memset(f, 0, len);
  f[0] = 0x80;
  memset(f + 4, 0xff, 6);
  const uint8_t bssid[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  memcpy(f + 10, bssid, 6);
  memcpy(f + 16, bssid, 6);
  f[22] = 0x10;
  f[36] = 0;
  f[37] = 4;
  memcpy(f + 38, "test", 4);
  return len;
}

void flow_boot() {
  section("bring-up against the device model");

  FakeDevice fake;
  fake_init(&fake);
  Hal hal = fake_hal(&fake);

  Str err;
  Device *dev = device_create(hal, &err);
  CHECK(dev != nullptr);
  if (dev == nullptr) {
    printf("  device_create failed: %s\n", err.c_str());
    return;
  }

  uint8_t patch[512];
  uint8_t ram[512];
  const uint32_t pn = build_patch_image(patch, sizeof(patch));
  const uint32_t rn = build_ram_image(ram, sizeof(ram));

  OpenParams p{};
  p.patch.data = patch;
  p.patch.len = pn;
  p.ram.data = ram;
  p.ram.len = rn;
  p.channel = 149;
  p.width_mhz = 80;
  p.verbose = true;

  const bool ok = dev->boot(p, &err);
  if (!ok) printf("  boot failed: %s\n", err.c_str());
  CHECK(ok);

  CHECK_EQ(dev->chip_id, 0x7922);
  CHECK(dev->fw_loaded);
  CHECK(dev->mac_set);
  CHECK(dev->dma_running);
  CHECK_EQ(dev->channel, 149);
  CHECK_EQ(dev->width_mhz, 80);

  CHECK(fake.patch_loaded);
  CHECK(fake.ram_started);
  CHECK(fake.fw_running);
  CHECK_EQ(fake.fwdl_chunks, 2);            /* one patch section + one RAM region */
  CHECK_EQ(fake.fwdl_bytes, 64 + 128);      /* sum of section payloads */
  CHECK(fake.mcu_commands >= 12);
  CHECK(fake.sem_gets == 1);
  CHECK(fake.sem_releases == 1);

  /* Derived MAC must be unicast and locally administered. */
  CHECK_EQ(dev->mac[0] & 0x01, 0);
  CHECK_EQ(dev->mac[0] & 0x02, 2);

  CHECK(fake.log_len > 0);
  CHECK(strstr(fake.logs, "MT79: boot bring-up complete") != nullptr);

  device_destroy(dev);
}

void flow_tx_rx() {
  section("TX and RX data path");

  FakeDevice fake;
  fake_init(&fake);
  Hal hal = fake_hal(&fake);

  Str err;
  Device *dev = device_create(hal, &err);
  CHECK(dev != nullptr);
  if (dev == nullptr) return;

  uint8_t patch[512];
  uint8_t ram[512];
  OpenParams p{};
  p.patch.data = patch;
  p.patch.len = build_patch_image(patch, sizeof(patch));
  p.ram.data = ram;
  p.ram.len = build_ram_image(ram, sizeof(ram));
  p.channel = 149;
  p.width_mhz = 80;

  CHECK(dev->boot(p, &err));

  uint8_t frame[128];
  const uint32_t flen = build_beacon(frame, sizeof(frame));

  TxParams tp{};
  tp.rate_mbps = 24;
  CHECK(dev->transmit(frame, flen, tp));
  CHECK_EQ(fake.tx_frames, 1);
  CHECK_EQ(fake.last_tx_len, flen);
  CHECK(memcmp(fake.last_tx, frame, flen) == 0);
  CHECK_EQ(dev->stats.tx_ok, 1);

  /* Short frames are rejected before they reach the ring. */
  CHECK(!dev->transmit(frame, 8, tp));
  CHECK_EQ(dev->stats.tx_drop, 1);

  /* Deliver one beacon from the radio. */
  g_rx_frames = 0;
  g_rx_len = 0;
  uint8_t rec[256];
  const uint32_t rn2 = fake_build_rx_record(rec, sizeof(rec), frame, flen, -50, 149);
  CHECK(rn2 > 0);
  CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, rec, rn2));

  const uint32_t got = dev->poll(sink, nullptr);
  CHECK_EQ(got, 1);
  CHECK_EQ(g_rx_frames, 1);
  CHECK_EQ(g_rx_len, flen);
  CHECK(memcmp(g_rx_copy, frame, flen) == 0);
  CHECK_EQ(dev->stats.rx_ok, 1);
  CHECK_EQ(dev->stats.rx_beacons, 1);

  /* Probe request: exercises the real TX descriptor path end to end. */
  {
    const uint32_t before = fake.tx_frames;
    CHECK(dev->send_probe_request());
    CHECK_EQ(fake.tx_frames, before + 1);
    CHECK_EQ(fake.last_tx[0], 0x40); /* probe request */
    CHECK_EQ(fake.last_tx[4], 0xff); /* broadcast DA */
    CHECK_EQ(fake.last_tx_len, 41); /* header + SSID + rates + ext rates + DS */
  }

  /* A received beacon must land in the BSS table with its SSID. */
  CHECK_EQ(dev->bss.count, 1);
  CHECK(strcmp(dev->bss.entries[0].ssid, "test") == 0);
  CHECK_EQ(dev->bss.entries[0].channel, 149);
  CHECK_EQ(dev->bss.entries[0].beacons, 1);

  /* MCU records on the same ring must be counted, not delivered as frames. */
  {
    uint8_t mrec[64];
    memset(mrec, 0, sizeof(mrec));
    auto *mw = reinterpret_cast<uint32_t *>(mrec);
    const uint32_t mtotal = 40;
    mw[0] = field_prep(MT_RXD0_LENGTH, mtotal) | field_prep(MT_RXD0_PKT_TYPE, PKT_TYPE_NORMAL_MCU);
    CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, mrec, mtotal));
    g_rx_frames = 0;
    dev->poll(sink, nullptr);
    CHECK_EQ(g_rx_frames, 0);
    CHECK_EQ(dev->stats.rx_mcu_events, 1);
  }

  /* Channel switch reaches the firmware as a CHANNEL_SWITCH command. */
  CHECK(dev->set_channel(44, 80, &err));
  CHECK_EQ(dev->channel, 44);
  CHECK_EQ(fake.last_ext_cid, MCU_EXT_CMD_CHANNEL_SWITCH);

  /* 2.4 GHz forces 20 MHz. */
  CHECK(dev->set_channel(6, 80, &err));
  CHECK_EQ(dev->width_mhz, 20);

  device_destroy(dev);
}

void flow_ring_full() {
  section("TX ring backpressure");

  FakeDevice fake;
  fake_init(&fake);
  Hal hal = fake_hal(&fake);

  Str err;
  Device *dev = device_create(hal, &err);
  CHECK(dev != nullptr);
  if (dev == nullptr) return;

  uint8_t patch[512];
  uint8_t ram[512];
  OpenParams p{};
  p.patch.data = patch;
  p.patch.len = build_patch_image(patch, sizeof(patch));
  p.ram.data = ram;
  p.ram.len = build_ram_image(ram, sizeof(ram));
  CHECK(dev->boot(p, &err));

  uint8_t frame[128];
  const uint32_t flen = build_beacon(frame, sizeof(frame));
  TxParams tp{};

  fake.stall_tx = true;
  uint32_t accepted = 0;
  uint32_t rejected = 0;
  for (int i = 0; i < MT79_TX_DATA_COUNT + 16; i++) {
    if (dev->transmit(frame, flen, tp)) accepted++;
    else rejected++;
  }
  CHECK(rejected > 0);
  CHECK(accepted <= MT79_TX_DATA_COUNT - 1);
  CHECK(dev->stats.tx_full >= 1);

  /* Once the hardware catches up, the ring drains and TX works again. */
  fake.stall_tx = false;
  fake_retire_tx(&fake, MT_TX_RING_BASE + MT7921_TXQ_BAND0 * MT_RING_STRIDE);
  dev->poll(nullptr, nullptr);
  CHECK(dev->transmit(frame, flen, tp));

  device_destroy(dev);
}

/* Open-network association, run end to end against the fake device. */
void flow_connect() {
  section("open network association");

  FakeDevice fake;
  fake_init(&fake);
  Hal hal = fake_hal(&fake);

  Str err;
  Device *dev = device_create(hal, &err);
  CHECK(dev != nullptr);
  if (dev == nullptr) return;

  uint8_t patch[512];
  uint8_t ram[512];
  OpenParams p{};
  p.patch.data = patch;
  p.patch.len = build_patch_image(patch, sizeof(patch));
  p.ram.data = ram;
  p.ram.len = build_ram_image(ram, sizeof(ram));
  p.channel = 149;
  p.width_mhz = 80;
  CHECK(dev->boot(p, &err));

  dev->set_data_sink(sink8023, nullptr);

  /* The AP has to be in the scan table before connecting. */
  uint8_t beacon[256];
  const uint32_t blen = build_beacon(beacon, sizeof(beacon));
  uint8_t rec[512];
  uint32_t rn = fake_build_rx_record(rec, sizeof(rec), beacon, blen, -45, 149);
  CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, rec, rn));
  dev->poll(sink, nullptr);
  CHECK_EQ(dev->bss.count, 1);

  /* Connect: the first thing on the air must be an authentication request. */
  Str cerr;
  CHECK(dev->sta_connect(reinterpret_cast<const uint8_t *>("test"), 4, &cerr));
  CHECK_EQ(dev->sta.state, StaState::auth_sent);
  CHECK_EQ(fake.last_tx[0], 0xb0);
  CHECK_EQ(fake.last_tx_len, 30);
  CHECK(memcmp(fake.last_tx + 4, dev->bss.entries[0].bssid, 6) == 0);

  /* Authentication accepted -> association request with the SSID in it. */
  uint8_t rsp[128];
  uint32_t rlen = build_auth_rsp(rsp, sizeof(rsp), dev->mac, 0);
  rn = fake_build_rx_record(rec, sizeof(rec), rsp, rlen, -45, 149);
  CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, rec, rn));
  dev->poll(sink, nullptr);
  CHECK_EQ(dev->sta.state, StaState::assoc_sent);
  CHECK_EQ(dev->sta.auth_rsp, 1);
  CHECK_EQ(fake.last_tx[0], 0x00); /* association request */
  CHECK_EQ(fake.last_tx[24 + 4 + 1], 4); /* SSID element length at 29 */

  /* Association accepted -> linked, with the peer record pushed to the MCU. */
  const uint32_t mcu_before = fake.mcu_commands;
  rlen = build_assoc_rsp(rsp, sizeof(rsp), dev->mac, 0, 0x0123);
  rn = fake_build_rx_record(rec, sizeof(rec), rsp, rlen, -45, 149);
  CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, rec, rn));
  dev->poll(sink, nullptr);
  CHECK_EQ(dev->sta.state, StaState::linked);
  CHECK_EQ(dev->sta.aid, 0x0123);
  CHECK(fake.mcu_commands > mcu_before); /* BSS + peer STA records */
  CHECK_EQ(dev->sta_cfg.channel, 149);

  /* Ethernet frame in, 802.11 data frame out (ToDS, LLC/SNAP, wcid 1). */
  uint8_t eth[64];
  memset(eth, 0, sizeof(eth));
  const uint8_t dst[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
  memcpy(eth, dst, 6);
  memcpy(eth + 6, dev->mac, 6);
  eth[12] = 0x08; /* IPv4 */
  eth[13] = 0x00;
  for (uint32_t i = 14; i < sizeof(eth); i++) eth[i] = static_cast<uint8_t>(i);
  CHECK(dev->sta_send_data(eth, sizeof(eth)));
  CHECK_EQ(fake.last_tx[0], 0x08);
  CHECK_EQ(fake.last_tx[1], 0x01); /* ToDS */
  CHECK_EQ(fake.last_tx_len, 24 + 8 + (sizeof(eth) - 14));
  CHECK(memcmp(fake.last_tx + 24, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8) == 0);
  CHECK_EQ(dev->sta.tx_data, 1);

  /* Frame from the AP comes back up as 802.3. */
  CHECK_EQ(dev->sta.state, StaState::linked);
  g_eth_frames = 0;
  uint8_t df[256];
  const uint32_t dlen = build_data_from_ds(df, sizeof(df), dev->mac);
  rn = fake_build_rx_record(rec, sizeof(rec), df, dlen, -45, 149);
  CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, rec, rn));
  dev->poll(sink, nullptr);
  CHECK_EQ(g_eth_frames, 1);
  CHECK_EQ(g_eth_len, 14 + 46);
  CHECK(memcmp(g_eth, dev->mac, 6) == 0);           /* DA */
  CHECK_EQ(g_eth[12], 0x08);                         /* ethertype restored */
  CHECK_EQ(g_eth[14], 0);                           /* payload untouched */
  CHECK_EQ(dev->sta.rx_data, 1);

  /* A frame addressed elsewhere must not reach the stack. */
  g_eth_frames = 0;
  df[4] = 0x0a; /* not us: our MAC starts with the locally-administered 0x02 */
  rn = fake_build_rx_record(rec, sizeof(rec), df, dlen, -45, 149);
  CHECK(fake_inject(&fake, MT_RX_DATA_RING_BASE, rec, rn));
  dev->poll(sink, nullptr);
  CHECK_EQ(dev->sta.rx_data, 1); /* rejected frame must not be counted */
  CHECK_EQ(g_eth_frames, 0);

  device_destroy(dev);
}

} // namespace

void run_flow_tests();

void run_flow_tests() {
  flow_boot();
  flow_tx_rx();
  flow_ring_full();
  flow_connect();
}
