// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_txrx.h"

namespace mt79 {

void tx_build_txd(uint8_t *txd, const uint8_t *frame, uint32_t len, const TxParams &params,
                  uint32_t wlan_idx) {
  uint32_t *w = reinterpret_cast<uint32_t *>(txd);
  memset(w, 0, MT_TXD_SIZE);

  const uint16_t fc = static_cast<uint16_t>(frame[0] | (frame[1] << 8));
  const uint16_t sc = static_cast<uint16_t>(frame[22] | (frame[23] << 8));
  const uint8_t fc_type = static_cast<uint8_t>((fc >> 2) & 0x3u);
  const uint8_t fc_stype = static_cast<uint8_t>((fc >> 4) & 0xfu);
  const bool multicast = (frame[4] & 1u) != 0;
  const bool no_ack = multicast || params.no_ack;
  const uint32_t hdr_len = ieee80211_hdrlen(fc);
  const bool is_qos_data = (frame[0] & 0xfcu) == 0x88u;
  const uint8_t tid = (is_qos_data && len >= 26) ? static_cast<uint8_t>(frame[24] & 0x07u) : 0u;

  /* Control frames go to the "alternate" TX queue, data and management to AC0. */
  const uint32_t q_idx = (fc_type == 0) ? MT_LMAC_ALTX0 : MT_LMAC_AC00;

  w[0] = field_prep(MT_TXD0_TX_BYTES, len + MT_TXD_SIZE) | field_prep(MT_TXD0_PKT_FMT, MT_TX_TYPE_CT) |
         field_prep(MT_TXD0_Q_IDX, q_idx);
  w[1] = MT_TXD1_LONG_FORMAT | field_prep(MT_TXD1_WLAN_IDX, wlan_idx) |
         field_prep(MT_TXD1_OWN_MAC, 0) | field_prep(MT_TXD1_TID, tid) |
         field_prep(MT_TXD1_HDR_FORMAT, MT_HDR_FORMAT_802_11) |
         field_prep(MT_TXD1_HDR_INFO, hdr_len / 2);
  w[2] = field_prep(MT_TXD2_FRAME_TYPE, fc_type) | field_prep(MT_TXD2_SUB_TYPE, fc_stype) |
         field_prep(MT_TXD2_MULTICAST, multicast ? 1u : 0u) | MT_TXD2_FIX_RATE | MT_TXD2_HTC_VLD;
  w[3] = field_prep(MT_TXD3_REM_TX_COUNT, no_ack ? 1u : 7u) | MT_TXD3_BA_DISABLE |
         MT_TXD3_SN_VALID | field_prep(MT_TXD3_SEQ, (sc >> 4) & 0xfffu) |
         (no_ack ? MT_TXD3_NO_ACK : 0u);

  if (params.is_vht) {
    w[6] = MT_TXD6_FIXED_BW | MT_TXD6_LDPC | field_prep(MT_TXD6_BW, params.bw) |
           field_prep(MT_TXD6_SGI, params.sgi ? 1u : 0u) |
           field_prep(MT_TXD6_TX_RATE, vht_rate_val(params.mcs, params.nss));
  } else if (params.is_ht) {
    w[6] = MT_TXD6_FIXED_BW | MT_TXD6_LDPC | field_prep(MT_TXD6_BW, params.bw) |
           field_prep(MT_TXD6_SGI, params.sgi ? 1u : 0u) |
           field_prep(MT_TXD6_TX_RATE, ht_rate_val(params.mcs));
  } else {
    w[6] = MT_TXD6_FIXED_BW | field_prep(MT_TXD6_TX_RATE, ofdm_rate_val(params.rate_mbps));
  }

  /* SPE_IDX 24 = 2-chain antenna mask, matching the reference fixed-rate path. */
  w[7] = field_prep(MT_TXD7_TYPE, fc_type) | field_prep(MT_TXD7_SUB_TYPE, fc_stype) |
         field_prep(MT_TXD7_SPE_IDX, 24u);

  (void)wlan_idx;
}

void tx_build_txp(uint8_t *txp, uint32_t payload_pa, uint32_t payload_len, uint16_t token) {
  auto *t = reinterpret_cast<Mt79HwTxp *>(txp);
  memset(t, 0, MT_HW_TXP_SIZE);
  t->msdu_id[0] = static_cast<uint16_t>(token | MT_MSDU_ID_VALID);
  t->ptr[0].buf0 = payload_pa;
  t->ptr[0].len0 = static_cast<uint16_t>((payload_len & MT_TXD_LEN_MASK) | MT_TXD_LEN_LAST);
}

bool rx_parse(const uint8_t *buf, uint32_t len, RxFrame *out, uint8_t fallback_channel) {
  if (buf == nullptr || out == nullptr || len < 32) return false;

  const auto *rxd = reinterpret_cast<const uint32_t *>(buf);
  const uint32_t rxd0 = rxd[0];
  const uint32_t rxd1 = rxd[1];
  const uint32_t rxd2 = rxd[2];
  const uint32_t rxd3 = rxd[3];

  uint32_t pkt_type = field_get(MT_RXD0_PKT_TYPE, rxd0);
  const uint32_t pkt_flag = field_get(MT_RXD0_PKT_FLAG, rxd0);
  if (pkt_type == PKT_TYPE_RX_EVENT && pkt_flag == 0x1) pkt_type = PKT_TYPE_NORMAL_MCU;
  if (pkt_type != PKT_TYPE_NORMAL && pkt_type != PKT_TYPE_NORMAL_MCU) return false;
  if ((rxd1 & MT_RXD1_NORMAL_FCS_ERR) != 0) return false;
  if ((rxd2 & (MT_RXD2_NORMAL_AMSDU_ERR | MT_RXD2_NORMAL_MAX_LEN_ERROR |
               MT_RXD2_NORMAL_HDR_TRANS)) != 0) {
    return false;
  }
  /* Group 5 (per-TID info) only appears alongside group 3. */
  if ((rxd1 & MT_RXD1_NORMAL_GROUP_5) != 0 && (rxd1 & MT_RXD1_NORMAL_GROUP_3) == 0) return false;

  const uint32_t total_len = field_get(MT_RXD0_LENGTH, rxd0);
  if (total_len > len || total_len < 24) return false;

  uint32_t ofs = 6 * 4; /* base RXD */
  if (rxd1 & MT_RXD1_NORMAL_GROUP_4) ofs += 4 * 4;
  if (rxd1 & MT_RXD1_NORMAL_GROUP_1) ofs += 4 * 4;
  if (rxd1 & MT_RXD1_NORMAL_GROUP_2) ofs += 2 * 4;

  int8_t dbm = -127;
  uint8_t mode = 0;
  uint8_t bw = 0;
  uint8_t mcs = 0;

  if (rxd1 & MT_RXD1_NORMAL_GROUP_3) {
    if (ofs + 8 > total_len) return false;
    const auto *rxv = reinterpret_cast<const uint32_t *>(buf + ofs);
    const uint32_t phy = rxv[0];
    uint32_t v1 = rxv[1];
    ofs += 2 * 4;
    if (rxd1 & MT_RXD1_NORMAL_GROUP_5) {
      if (ofs + 18 * 4 > total_len) return false;
      v1 = read_le32(buf + ofs + 6 * 4);
      ofs += 18 * 4;
    }
    const int rcpi0 = static_cast<int>(field_get(MT_PRXV_RCPI0, v1));
    if (rcpi0 > 0) dbm = static_cast<int8_t>((rcpi0 - 220) / 2);

    mode = static_cast<uint8_t>(field_get(MT_PRXV_TX_MODE, phy));
    bw = static_cast<uint8_t>(field_get(MT_PRXV_FRAME_MODE, phy));
    mcs = static_cast<uint8_t>(field_get(MT_PRXV_TX_RATE, phy));
  }

  const uint32_t remove_pad = field_get(MT_RXD2_NORMAL_HDR_OFFSET, rxd2);
  ofs += 2 * remove_pad;
  if (ofs >= total_len) return false;

  const uint8_t *frame = buf + ofs;
  const uint32_t frame_len = total_len - ofs;
  if (frame_len < 16) return false;

  /* Connac2 split A-MSDU records need a reassembly state machine; this
   * milestone only takes whole records and reports the split ones so the
   * counter is visible in ioreg. */
  const uint8_t amsdu_part = static_cast<uint8_t>(field_get(MT_RXD4_NORMAL_PF_MODE, rxd[4]));
  if (amsdu_part != 0u) return false;

  uint8_t rx_ch = static_cast<uint8_t>(field_get(MT_RXD3_NORMAL_CH_FREQ, rxd3));
  if (rx_ch == 0) rx_ch = fallback_channel;

  const bool amsdu = (frame_len >= 26 && (frame[0] & 0xfcu) == 0x88u && (frame[24] & 0x80u) != 0);

  out->data = frame;
  out->len = frame_len;
  out->dbm = dbm;
  out->channel = rx_ch;
  out->mode = mode;
  out->bw_code = bw;
  out->mcs = mcs;
  out->amsdu = amsdu;
  out->mcu_event = (pkt_type == PKT_TYPE_NORMAL_MCU);
  return true;
}

} // namespace mt79
