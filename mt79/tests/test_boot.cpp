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

} // namespace

void run_flow_tests();

void run_flow_tests() {
  flow_boot();
  flow_tx_rx();
  flow_ring_full();
}
