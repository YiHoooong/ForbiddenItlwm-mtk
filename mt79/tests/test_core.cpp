// SPDX-License-Identifier: GPL-2.0-only
/*
 * Unit tests for the platform-free core: descriptor formats, TLV encoders,
 * channel math, firmware image parsing and the TXD/RXD paths.
 */
#include "test_util.h"

#include "mt79_fw.h"
#include "mt79_mcu.h"
#include "mt79_regs.h"
#include "mt79_ring.h"
#include "mt79_sta.h"
#include "mt79_txrx.h"
#include "mt79_util.h"

#include <stdlib.h>
#include <string.h>

using namespace mt79;
using namespace mt79::test;

namespace {

/* ---- synthetic firmware images ----------------------------------------- */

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
  reg->feature_set = 0;
  reg->type = 0;

  auto *t = reinterpret_cast<Mt79FwTrailer *>(out + payload_len + table);
  t->chip_id = 0x79;
  t->n_region = 1;
  t->format_ver = 1;
  memcpy(t->fw_ver, "2026010100", 10);
  return total;
}

/* ---- fixed layouts ------------------------------------------------------ */

void test_layouts() {
  section("descriptor and command layouts");

  CHECK_EQ(sizeof(Mt79Desc), 16);
  CHECK_EQ(sizeof(Mt79McuTxd), 64);
  CHECK_EQ(sizeof(Mt79McuUniTxd), 48);
  CHECK_EQ(sizeof(Mt79McuRxd), 36);
  CHECK_EQ(sizeof(Mt79HwTxp), 32);
  CHECK_EQ(sizeof(Mt79PatchHdr), 96);
  CHECK_EQ(sizeof(Mt79PatchSec), 64);
  CHECK_EQ(sizeof(Mt79FwTrailer), 36);
  CHECK_EQ(sizeof(Mt79FwRegion), 40);

  CHECK_EQ(sizeof(McuInitDownload), 12);
  CHECK_EQ(sizeof(McuChanInfo), 76);
  CHECK_EQ(sizeof(McuEdca), 44);
  CHECK_EQ(sizeof(McuBssBasicQbss), 44);
  CHECK_EQ(sizeof(McuBssRlm), 20);
  CHECK_EQ(sizeof(McuStaRecBasic), 28);
  CHECK_EQ(sizeof(McuDevInfoActive), 16);
  CHECK_EQ(sizeof(McuSnifferEnable), 12);
  CHECK_EQ(sizeof(McuSnifferConfig), 20);
}

void test_bitfields() {
  section("bitfield helpers");

  CHECK_EQ(field_prep(genmask(31, 25), 3), 0x06000000u);
  CHECK_EQ(field_get(genmask(31, 25), 0x06000000u), 3);
  CHECK_EQ(field_get(MT_DMA_CTL_SD_LEN0, 0x12340000u), 0x1234u);
  CHECK_EQ(field_get(MT_DMA_CTL_DMA_DONE, 0x80000000u), 1);
  CHECK_EQ(bit(4), 16);
  CHECK_EQ(bswap32(0x11223344), 0x44332211u);
}

void test_channels() {
  section("channel and rate math");

  CHECK_EQ(center_channel_for(149, 80), 155);
  CHECK_EQ(center_channel_for(36, 80), 42);
  CHECK_EQ(center_channel_for(36, 40), 38);
  CHECK_EQ(center_channel_for(6, 20), 6);
  CHECK_EQ(center_channel_for(6, 80), 6); /* 2.4 GHz forced to 20 MHz */

  CHECK_EQ(secondary_channel_offset(149, 80), 1);
  CHECK_EQ(secondary_channel_offset(36, 40), 1);
  CHECK_EQ(secondary_channel_offset(40, 40), 3);
  CHECK_EQ(secondary_channel_offset(6, 20), 0);

  CHECK_EQ(bw_code(20), CMD_CBW_20MHZ);
  CHECK_EQ(bw_code(40), CMD_CBW_40MHZ);
  CHECK_EQ(bw_code(80), CMD_CBW_80MHZ);

  CHECK_EQ(ofdm_rate_val(6), (1u << 6) | 0x0bu);
  CHECK_EQ(ofdm_rate_val(54), (1u << 6) | 0x0cu);
  CHECK_EQ(ht_rate_val(7), (2u << 6) | 7u);
  CHECK_EQ(ht_rate_val(15), (2u << 6) | (1u << 10) | 15u);
  CHECK_EQ(vht_rate_val(9, 2), (4u << 6) | (1u << 10) | 9u);

  CHECK_EQ(ieee80211_hdrlen(0x0080), 24);              /* beacon */
  CHECK_EQ(ieee80211_hdrlen(0x0088), 26);              /* QoS data */
  CHECK_EQ(ieee80211_hdrlen(0x0308), 30);              /* 4-address data */
  CHECK_EQ(ieee80211_hdrlen(0x00d4), 16);              /* ack */
}

/* ---- MCU --------------------------------------------------------------- */

void test_mcu_encode() {
  section("MCU message encoding");

  uint8_t buf[512];
  McuInitDownload dl = mcu_make_init_download(0x200000, 0x1000, DL_MODE_NEED_RSP | DL_MODE_ENCRYPT);

  McuCmd cmd{};
  cmd.cid = mcu_download_cid(0x200000);
  cmd.set_query = MCU_Q_NA;
  const uint32_t n = mcu_encode(cmd, &dl, sizeof(dl), buf, sizeof(buf));
  CHECK_EQ(n, 64 + sizeof(dl));
  CHECK_EQ(cmd.cid, MCU_CMD_PATCH_START_REQ);

  /* TXD0: total bytes, PKT_FMT=CMD, Q_IDX = MCU RX Q0 */
  const uint32_t txd0 = read_le32(buf);
  CHECK_EQ(field_get(MT_TXD0_TX_BYTES, txd0), 64 + sizeof(dl));
  CHECK_EQ(field_get(MT_TXD0_PKT_FMT, txd0), MT_TX_TYPE_CMD);
  CHECK_EQ(field_get(MT_TXD0_Q_IDX, txd0), MT_TX_MCU_PORT_RX_Q0);

  CHECK_EQ(read_le16(buf + 32), 64 + sizeof(dl) - 32);
  CHECK_EQ(read_le32(buf + 36) & 0xff, MCU_CMD_PATCH_START_REQ);
  CHECK_EQ(buf[37], MCU_PKT_ID);
  CHECK_EQ(buf[38], MCU_Q_NA);
  CHECK_EQ(read_le32(buf + 64), 0x200000u);

  /* A RAM region address uses the generic download command instead. */
  CHECK_EQ(mcu_download_cid(0x00800000), MCU_CMD_TARGET_ADDRESS_LEN_REQ);

  /* UNI flavour */
  const McuBssRlm rlm = mcu_make_bss_rlm(149, 80);
  McuCmd uni{};
  uni.uni = true;
  uni.uni_cid = MCU_UNI_CMD_BSS_INFO_UPDATE;
  const uint32_t un = mcu_encode(uni, &rlm, sizeof(rlm), buf, sizeof(buf));
  CHECK_EQ(un, 48 + sizeof(rlm));
  CHECK_EQ(read_le16(buf + 34), MCU_UNI_CMD_BSS_INFO_UPDATE);
  CHECK_EQ(buf[37], MCU_PKT_ID);
  CHECK_EQ(buf[43], MCU_CMD_UNI_EXT_ACK);
  CHECK_EQ(read_le16(buf + 48 + 4), UNI_BSS_INFO_RLM);
  CHECK_EQ(buf[48 + 8], 149);  /* control channel */
  CHECK_EQ(buf[48 + 9], 155);  /* center channel for 149/80 */
}

void test_mcu_responses() {
  section("MCU response parsing");

  uint8_t rsp[64];
  memset(rsp, 0, sizeof(rsp));
  auto *rxd = reinterpret_cast<Mt79McuRxd *>(rsp);
  rxd->seq = 0x5;
  rxd->eid = 1;
  rsp[sizeof(Mt79McuRxd)] = static_cast<uint8_t>(MCU_UNI_CMD_DEV_INFO_UPDATE);

  uint32_t status = 0xdead;
  CHECK(mcu_uni_status(rsp, 48, MCU_UNI_CMD_DEV_INFO_UPDATE, &status));
  CHECK_EQ(status, 0);

  rsp[sizeof(Mt79McuRxd) + 4] = 0x0e;
  CHECK(!mcu_uni_status(rsp, 48, MCU_UNI_CMD_DEV_INFO_UPDATE, &status));
  CHECK_EQ(status, 0x0e);

  /* A different cid in the same record is not treated as a failure. */
  CHECK(mcu_uni_status(rsp, 48, MCU_UNI_CMD_STA_REC_UPDATE, &status));
  CHECK_EQ(status, 0);

  CHECK_EQ(mcu_rsp_seq(rsp, sizeof(rsp)), 0x5);
}

void test_sta_frames() {
  section("station frames");

  const uint8_t sa[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint8_t bssid[6] = {0x50, 0x4f, 0x3b, 0x18, 0xa2, 0x0d};
  uint8_t f[256];

  /* Authentication: open system, transaction sequence 1, status 0. A request
   * with sequence 0 is not valid and real APs answer it with a failure. */
  const uint32_t alen = sta_build_auth(f, sizeof(f), sa, bssid, 7);
  CHECK_EQ(alen, 30);
  CHECK_EQ(f[0], 0xb0);
  CHECK(memcmp(f + 4, bssid, 6) == 0);
  CHECK(memcmp(f + 10, sa, 6) == 0);
  CHECK_EQ(read_le16(f + 24), 0); /* algorithm: open */
  CHECK_EQ(read_le16(f + 26), 1); /* transaction sequence */
  CHECK_EQ(read_le16(f + 28), 0); /* status */

  /* Association request carries the SSID, the DS channel and the rates. */
  const uint8_t ssid[4] = {'t', 'e', 's', 't'};
  const uint32_t slen = sta_build_assoc(f, sizeof(f), sa, bssid, 8, ssid, 4, 149);
  CHECK_EQ(slen, 24 + 4 + 2 + 4 + 2 + 7 + 2 + 1 + 2 + 1);
  CHECK_EQ(f[0], 0x00);
  CHECK_EQ(f[24], 0x21); /* capability */
  CHECK_EQ(f[28], 0);    /* SSID element */
  CHECK_EQ(f[29], 4);
  CHECK(memcmp(f + 30, ssid, 4) == 0);

  /* Parsers reject the wrong subtype and read the status/AID out. */
  uint16_t status = 0xffff;
  uint16_t aid = 0xffff;
  uint8_t rsp[64];
  memset(rsp, 0, sizeof(rsp));
  rsp[0] = 0x10; /* association response: capability, status, AID */
  rsp[24 + 2] = 0; /* status 0 */
  rsp[24 + 3] = 0;
  rsp[24 + 4] = 0x23; /* AID 0x123 | the two top bits the AP sets */
  rsp[24 + 5] = 0xc1;
  CHECK(sta_parse_assoc(rsp, sizeof(rsp), &status, &aid));
  CHECK_EQ(status, 0);
  CHECK_EQ(aid, 0x123);
  CHECK(!sta_parse_assoc(f, sizeof(f), &status, &aid)); /* not an assoc response */

  /* 802.3 -> 802.11 -> 802.3 round trip. */
  uint8_t eth[64];
  memset(eth, 0, sizeof(eth));
  const uint8_t dst[6] = {0x08, 0x00, 0x11, 0x22, 0x33, 0x44};
  memcpy(eth, dst, 6);
  memcpy(eth + 6, sa, 6);
  eth[12] = 0x08;
  eth[13] = 0x00;
  for (uint32_t i = 14; i < sizeof(eth); i++) eth[i] = static_cast<uint8_t>(i);

  uint8_t air[256];
  const uint32_t airlen = sta_wrap_8023(eth, sizeof(eth), sa, bssid, 9, air, sizeof(air));
  CHECK_EQ(airlen, 24 + 8 + (sizeof(eth) - 14));
  CHECK_EQ(air[1], 0x01); /* ToDS */
  CHECK(memcmp(air + 4, bssid, 6) == 0);
  CHECK(memcmp(air + 10, sa, 6) == 0);
  CHECK(memcmp(air + 16, dst, 6) == 0);
  CHECK_EQ(air[24 + 6], 0x08); /* ethertype carried behind the SNAP header */

  /* Wrap the 802.11 frame as if it came FromDS, then unwrap it back. */
  uint8_t from_ds[256];
  memcpy(from_ds, air, airlen);
  from_ds[1] = 0x02;              /* FromDS */
  memcpy(from_ds + 4, sa, 6);     /* addr1: us (destination) */
  memcpy(from_ds + 10, bssid, 6); /* addr2: the AP relays it */
  memcpy(from_ds + 16, dst, 6);   /* addr3: original source */
  uint8_t out[256];
  uint32_t outlen = 0;
  CHECK(sta_unwrap_to_8023(from_ds, airlen, sa, out, sizeof(out), &outlen));
  CHECK_EQ(outlen, sizeof(eth));
  /* FromDS swaps the address roles: addr1 is the destination (us), addr2 is the
   * BSSID acting as the source. The payload must come through untouched. */
  CHECK(memcmp(out, sa, 6) == 0);
  CHECK(memcmp(out + 6, bssid, 6) == 0);
  CHECK_EQ(out[12], eth[12]);
  CHECK_EQ(out[13], eth[13]);
  CHECK(memcmp(out + 14, eth + 14, sizeof(eth) - 14) == 0);

  /* Frames addressed to somebody else must be dropped. */
  from_ds[4] = 0x0a;
  CHECK(!sta_unwrap_to_8023(from_ds, airlen, sa, out, sizeof(out), &outlen));
}

void test_sniffer_payloads() {
  section("sniffer MCU payloads");

  const McuSnifferEnable on = mcu_make_sniffer_enable(true);
  CHECK_EQ(on.tag, 0);
  CHECK_EQ(on.len, 8);          /* upstream: sizeof(sniffer_enable_tlv) */
  CHECK_EQ(on.enable, 1);
  CHECK_EQ(on.band_idx, 0);

  const McuSnifferConfig cfg = mcu_make_sniffer_config(149, 80);
  CHECK_EQ(cfg.tag, 1);
  CHECK_EQ(cfg.len, 16);        /* sizeof(config_tlv), tag and len included */
  CHECK_EQ(cfg.ch_band, 2);     /* 1 = 2.4 GHz, 2 = 5 GHz */
  CHECK_EQ(cfg.bw, 1);          /* 0 = 20/40, 1 = 80, 2 = 160 */
  CHECK_EQ(cfg.control_ch, 149);
  CHECK_EQ(cfg.center_ch, 155);
  CHECK_EQ(cfg.sco, 1);         /* SCA: control below centre */
  CHECK_EQ(cfg.drop_err, 1);

  const McuSnifferConfig cfg24 = mcu_make_sniffer_config(6, 80);
  CHECK_EQ(cfg24.ch_band, 1);
  CHECK_EQ(cfg24.bw, 0);        /* 2.4 GHz is forced to 20 MHz */
  CHECK_EQ(cfg24.center_ch, 6);
  CHECK_EQ(cfg24.sco, 0);
}

void test_chan_domain() {
  section("channel domain payload");

  const uint8_t c2[] = {1, 6, 11};
  const uint8_t c5[] = {36, 149, 155};
  uint8_t buf[256];
  const uint32_t n = mcu_chan_domain(buf, sizeof(buf), "US", 0, 3, c2, 3, c5, 3);
  CHECK_EQ(n, 12 + 6 * 8); /* 12-byte header + 8-byte entries */
  CHECK_EQ(buf[0], 'U');
  CHECK_EQ(buf[1], 'S');
  CHECK_EQ(buf[4], 0); /* 2.4 GHz: 20/40 */
  CHECK_EQ(buf[5], 3); /* 5 GHz: up to 160 */
  CHECK_EQ(buf[8], 3); /* n_2ch */
  CHECK_EQ(buf[9], 3); /* n_5ch */

  CHECK_EQ(read_le16(buf + 12), 1);
  CHECK_EQ(read_le16(buf + 12 + 3 * 8), 36);
  CHECK_EQ(read_le16(buf + 12 + 5 * 8), 155);

  CHECK_EQ(mcu_chan_domain(buf, 8, "US", 0, 3, c2, 3, c5, 3), 0); /* too small */
}

/* ---- firmware ---------------------------------------------------------- */

void test_firmware_parse() {
  section("firmware image parsing");

  uint8_t patch[1024];
  const uint32_t pn = build_patch_image(patch, sizeof(patch), 64);
  CHECK(pn == 224);

  Str err;
  FwImage pimg{patch, pn};
  CHECK_EQ(fw_patch_region_count(pimg, &err), 1);

  FwRegion pr{};
  CHECK(fw_patch_region(pimg, 0, &pr, &err));
  CHECK_EQ(pr.addr, 0x200000);
  CHECK_EQ(pr.len, 64);
  CHECK_EQ(pr.offset, 160);
  CHECK_EQ(pr.mode, DL_MODE_NEED_RSP); /* plain section */
  CHECK(pr.download);

  uint8_t ram[1024];
  const uint32_t rn = build_ram_image(ram, sizeof(ram), 128);
  CHECK(rn == 128 + 40 + 36);

  FwImage rimg{ram, rn};
  CHECK_EQ(fw_ram_region_count(rimg, &err), 1);

  FwRegion rr{};
  CHECK(fw_ram_region(rimg, 0, &rr, &err));
  CHECK_EQ(rr.addr, 0x00800000);
  CHECK_EQ(rr.len, 128);
  CHECK_EQ(rr.offset, 0);
  CHECK(rr.download);
  CHECK(!rr.override_addr);

  /* Truncated images must be rejected, not misparsed. */
  FwImage cut{patch, sizeof(Mt79PatchHdr) - 4};
  CHECK_EQ(fw_patch_region_count(cut, &err), 0);

  Str desc;
  fw_describe(rimg, "RAM firmware", &desc);
  CHECK(strstr(desc.c_str(), "1 regions") != nullptr);
}

/* ---- TX / RX ----------------------------------------------------------- */

uint32_t build_beacon(uint8_t *f, uint32_t cap) {
  if (cap < 24 + 12 + 8) return 0;
  memset(f, 0, 24 + 12 + 8);
  f[0] = 0x80; /* management, beacon */
  f[1] = 0x00;
  memset(f + 4, 0xff, 6);                       /* DA broadcast */
  const uint8_t bssid[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  memcpy(f + 10, bssid, 6);                     /* SA */
  memcpy(f + 16, bssid, 6);                     /* BSSID */
  f[22] = 0x10;                                 /* sequence */
  f[23] = 0x00;
  /* fixed parameters + one SSID element */
  f[36] = 0;                                    /* SSID element id */
  f[37] = 4;
  memcpy(f + 38, "test", 4);
  return 24 + 12 + 6;
}

void test_tx_frame() {
  section("TXD / TXP construction");

  uint8_t frame[64];
  const uint32_t flen = build_beacon(frame, sizeof(frame));
  CHECK(flen > 24);

  uint8_t txd[MT_TXD_SIZE];
  TxParams p{};
  p.rate_mbps = 24;
  tx_build_txd(txd, frame, flen, p, 0);

  const uint32_t w0 = read_le32(txd);
  CHECK_EQ(field_get(MT_TXD0_TX_BYTES, w0), flen + MT_TXD_SIZE);
  CHECK_EQ(field_get(MT_TXD0_PKT_FMT, w0), MT_TX_TYPE_CT);
  CHECK_EQ(field_get(MT_TXD0_Q_IDX, w0), MT_LMAC_ALTX0); /* management queue */

  const uint32_t w1 = read_le32(txd + 4);
  CHECK_EQ(field_get(MT_TXD1_HDR_FORMAT, w1), MT_HDR_FORMAT_802_11);
  CHECK_EQ(field_get(MT_TXD1_HDR_INFO, w1), 12); /* 24-byte header / 2 */
  CHECK(w1 & MT_TXD1_LONG_FORMAT);

  const uint32_t w2 = read_le32(txd + 8);
  CHECK(w2 & MT_TXD2_FIX_RATE);
  CHECK(w2 & MT_TXD2_HTC_VLD);
  CHECK_EQ(field_get(MT_TXD2_MULTICAST, w2), 1); /* beacon DA is broadcast */

  const uint32_t w3 = read_le32(txd + 12);
  CHECK(w3 & MT_TXD3_NO_ACK);
  CHECK(w3 & MT_TXD3_SN_VALID);
  CHECK_EQ(field_get(MT_TXD3_REM_TX_COUNT, w3), 1);
  CHECK_EQ(field_get(MT_TXD3_SEQ, w3), 1);

  const uint32_t w6 = read_le32(txd + 24);
  CHECK(w6 & MT_TXD6_FIXED_BW);
  CHECK_EQ(field_get(MT_TXD6_TX_RATE, w6), ofdm_rate_val(24));

  uint8_t txp[MT_HW_TXP_SIZE];
  tx_build_txp(txp, 0x12345000, flen, 200);
  CHECK_EQ(read_le32(txp), 200u | MT_MSDU_ID_VALID);
  CHECK_EQ(read_le32(txp + 8), 0x12345000u);
  CHECK_EQ(read_le16(txp + 12), (flen & MT_TXD_LEN_MASK) | MT_TXD_LEN_LAST);
}

void test_rx_parse() {
  section("RXD parsing");

  uint8_t frame[64];
  const uint32_t flen = build_beacon(frame, sizeof(frame));

  uint8_t rec[256];
  /* Build the record inline (same layout the fake device produces). */
  const uint32_t hdr = 24 + 16 + 8;
  const uint32_t total = hdr + flen;
  memset(rec, 0, hdr);
  uint32_t *w = reinterpret_cast<uint32_t *>(rec);
  w[0] = field_prep(MT_RXD0_LENGTH, total) | field_prep(MT_RXD0_PKT_TYPE, PKT_TYPE_NORMAL);
  w[1] = MT_RXD1_NORMAL_GROUP_1 | MT_RXD1_NORMAL_GROUP_3;
  w[3] = field_prep(MT_RXD3_NORMAL_CH_FREQ, 149);
  w[10] = field_prep(MT_PRXV_TX_MODE, MT_PHY_TYPE_HE_SU) | field_prep(MT_PRXV_FRAME_MODE, 2) |
          field_prep(MT_PRXV_TX_RATE, 7);
  w[11] = field_prep(MT_PRXV_RCPI0, 220 - 2 * 50); /* -50 dBm */
  memcpy(rec + hdr, frame, flen);

  RxFrame f{};
  CHECK(rx_parse(rec, total, &f, 6));
  CHECK_EQ(f.len, flen);
  CHECK_EQ(f.channel, 149);
  CHECK_EQ(static_cast<int>(f.dbm), -50);
  CHECK_EQ(f.mode, MT_PHY_TYPE_HE_SU);
  CHECK_EQ(f.bw_code, 2);
  CHECK_EQ(f.mcs, 7);
  CHECK(f.amsdu == false);

  /* FCS error records are dropped. */
  w[1] |= MT_RXD1_NORMAL_FCS_ERR;
  CHECK(!rx_parse(rec, total, &f, 6));
  w[1] &= ~MT_RXD1_NORMAL_FCS_ERR;

  /* Non-data packet types (TX status) are not frames. */
  w[0] = field_prep(MT_RXD0_LENGTH, total) | field_prep(MT_RXD0_PKT_TYPE, PKT_TYPE_TXS);
  CHECK(!rx_parse(rec, total, &f, 6));

  /* A declared length beyond the record is a parse failure. */
  w[0] = field_prep(MT_RXD0_LENGTH, total + 100) | field_prep(MT_RXD0_PKT_TYPE, PKT_TYPE_NORMAL);
  CHECK(!rx_parse(rec, total, &f, 6));
}

/* ---- real firmware, when the blobs are present ------------------------- */

void test_real_firmware(const char *dir) {
  section("real MT7922 firmware (if installed)");

  char path[512];
  snprintf(path, sizeof(path), "%s/WIFI_MT7922_patch_mcu_1_1_hdr.bin", dir);
  FILE *fp = fopen(path, "rb");
  if (fp == nullptr) {
    printf("  skipped: no firmware in %s\n", dir);
    return;
  }
  fseek(fp, 0, SEEK_END);
  const long sz = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  uint8_t *data = static_cast<uint8_t *>(malloc(static_cast<size_t>(sz)));
  const size_t rd = fread(data, 1, static_cast<size_t>(sz), fp);
  fclose(fp);
  CHECK(rd == static_cast<size_t>(sz));

  Str err;
  FwImage img{data, static_cast<uint32_t>(sz)};
  const uint32_t n = fw_patch_region_count(img, &err);
  CHECK(n > 0);
  printf("  patch: %u regions, %ld bytes\n", n, sz);

  uint64_t payload = 0;
  for (uint32_t i = 0; i < n; i++) {
    FwRegion r{};
    CHECK(fw_patch_region(img, i, &r, &err));
    CHECK(r.len > 0);
    CHECK(static_cast<uint64_t>(r.offset) + r.len <= img.len);
    payload += r.len;
  }
  printf("  patch payload: %llu bytes in %u sections\n", (unsigned long long)payload, n);
  free(data);

  snprintf(path, sizeof(path), "%s/WIFI_RAM_CODE_MT7922_1.bin", dir);
  fp = fopen(path, "rb");
  if (fp == nullptr) {
    printf("  skipped RAM image\n");
    return;
  }
  fseek(fp, 0, SEEK_END);
  const long sz2 = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  data = static_cast<uint8_t *>(malloc(static_cast<size_t>(sz2)));
  const size_t rd2 = fread(data, 1, static_cast<size_t>(sz2), fp);
  fclose(fp);
  CHECK(rd2 == static_cast<size_t>(sz2));

  FwImage rimg{data, static_cast<uint32_t>(sz2)};
  const uint32_t rn = fw_ram_region_count(rimg, &err);
  CHECK(rn > 0);
  printf("  ram: %u regions, %ld bytes\n", rn, sz2);

  uint64_t total = 0;
  for (uint32_t i = 0; i < rn; i++) {
    FwRegion r{};
    CHECK(fw_ram_region(rimg, i, &r, &err));
    CHECK(static_cast<uint64_t>(r.offset) + r.len <= rimg.len);
    total += r.len;
    printf("  region %u: addr=0x%08x len=%u download=%d\n", i, r.addr, r.len, r.download ? 1 : 0);
  }
  printf("  ram payload: %llu bytes\n", (unsigned long long)total);
  free(data);
}

} // namespace

void run_core_tests(const char *firmware_dir);

void run_core_tests(const char *firmware_dir) {
  test_layouts();
  test_bitfields();
  test_channels();
  test_mcu_encode();
  test_mcu_responses();
  test_sta_frames();
  test_sniffer_payloads();
  test_chan_domain();
  test_firmware_parse();
  test_tx_frame();
  test_rx_parse();
  test_real_firmware(firmware_dir);
}
