// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_mcu.h"

namespace mt79 {

uint32_t mcu_encode(const McuCmd &cmd, const void *payload, uint32_t len, uint8_t *buf,
                    uint32_t cap) {
  if (buf == nullptr || len > 4096) return 0;

  const uint32_t hdr_len = cmd.uni ? sizeof(Mt79McuUniTxd) : sizeof(Mt79McuTxd);
  const uint32_t total = hdr_len + len;
  if (total > cap) return 0;

  memset(buf, 0, hdr_len);
  if (payload != nullptr && len > 0) {
    memcpy(buf + hdr_len, payload, len);
  }

  const uint32_t txd0 = field_prep(MT_TXD0_TX_BYTES, total) |
                        field_prep(MT_TXD0_PKT_FMT, MT_TX_TYPE_CMD) |
                        field_prep(MT_TXD0_Q_IDX, MT_TX_MCU_PORT_RX_Q0);
  const uint32_t txd1 = MT_TXD1_LONG_FORMAT | field_prep(MT_TXD1_HDR_FORMAT, MT_HDR_FORMAT_CMD);

  if (cmd.uni) {
    auto *txd = reinterpret_cast<Mt79McuUniTxd *>(buf);
    txd->txd[0] = txd0;
    txd->txd[1] = txd1;
    txd->len = static_cast<uint16_t>(total - sizeof(txd->txd));
    txd->cid = cmd.uni_cid;
    txd->pkt_type = MCU_PKT_ID;
    txd->seq = cmd.seq;
    txd->s2d_index = MCU_S2D_H2N;
    txd->option = MCU_CMD_UNI_EXT_ACK;
  } else {
    auto *txd = reinterpret_cast<Mt79McuTxd *>(buf);
    txd->txd[0] = txd0;
    txd->txd[1] = txd1;
    txd->len = static_cast<uint16_t>(total - sizeof(txd->txd));
    txd->pq_id = mcu_pq_id(MT_TX_PORT_IDX_MCU, MT_TX_MCU_PORT_RX_Q0);
    txd->pkt_type = MCU_PKT_ID;
    txd->seq = cmd.seq;
    txd->cid = cmd.cid;
    txd->ext_cid = cmd.ext_cid;
    txd->set_query = cmd.set_query;
    txd->ext_cid_ack = cmd.ext_cid ? 1 : 0;
    txd->s2d_index = MCU_S2D_H2N;
  }
  return total;
}

uint8_t mcu_rsp_seq(const uint8_t *rsp, uint32_t len) {
  if (rsp == nullptr || len < sizeof(Mt79McuRxd)) return 0;
  return reinterpret_cast<const Mt79McuRxd *>(rsp)->seq;
}

bool mcu_uni_status(const uint8_t *rsp, uint32_t len, uint16_t cid, uint32_t *status) {
  if (status) *status = 0;
  if (rsp == nullptr || len < sizeof(Mt79McuRxd) + 8) return true;

  const auto *rxd = reinterpret_cast<const Mt79McuRxd *>(rsp);
  if (rxd->eid != 1u) return true; /* not a UNI result record */
  if (rsp[sizeof(Mt79McuRxd)] != static_cast<uint8_t>(cid)) return true;

  const uint32_t st = read_le32(rsp + sizeof(Mt79McuRxd) + 4);
  if (status) *status = st;
  return st == 0u;
}

uint32_t mcu_chan_domain(uint8_t *buf, uint32_t cap, const char alpha2[2], uint8_t bw_2g,
                         uint8_t bw_5g, const uint8_t *chans_2g, uint32_t n_2g,
                         const uint8_t *chans_5g, uint32_t n_5g) {
  struct Hdr {
    uint8_t alpha2[4];
    uint8_t bw_2g;
    uint8_t bw_5g;
    uint8_t bw_6g;
    uint8_t pad;
    uint8_t n_2ch;
    uint8_t n_5ch;
    uint8_t n_6ch;
    uint8_t pad2;
  } __attribute__((packed));
  struct Entry {
    uint16_t hw_value;
    uint16_t pad;
    uint32_t flags;
  } __attribute__((packed));

  const uint32_t n = n_2g + n_5g;
  const uint32_t need = sizeof(Hdr) + n * sizeof(Entry);
  if (buf == nullptr || need > cap || n > 254) return 0;

  memset(buf, 0, need);
  auto *hdr = reinterpret_cast<Hdr *>(buf);
  if (alpha2 != nullptr) {
    hdr->alpha2[0] = static_cast<uint8_t>(alpha2[0]);
    hdr->alpha2[1] = static_cast<uint8_t>(alpha2[1]);
  }
  hdr->bw_2g = bw_2g;
  hdr->bw_5g = bw_5g;
  hdr->bw_6g = 0;
  hdr->n_2ch = static_cast<uint8_t>(n_2g);
  hdr->n_5ch = static_cast<uint8_t>(n_5g);

  auto *e = reinterpret_cast<Entry *>(buf + sizeof(Hdr));
  uint32_t idx = 0;
  for (uint32_t i = 0; i < n_2g; i++) {
    e[idx].hw_value = chans_2g[i];
    idx++;
  }
  for (uint32_t i = 0; i < n_5g; i++) {
    e[idx].hw_value = chans_5g[i];
    idx++;
  }
  return need;
}

} // namespace mt79
