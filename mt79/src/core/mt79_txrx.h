// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_txrx.h - raw 802.11 TX descriptor construction and RX record parsing.
 *
 * TX: the hardware wants a 32-byte TXD plus a 32-byte HW TXP in front of the
 * frame. The TXP carries the physical address of the frame payload, so the
 * caller supplies it after the payload page has been chosen.
 *
 * RX: the hardware prefixes each record with a 24-byte RXD followed by an
 * optional chain of "group" records selected by bits in RXD1. The frame starts
 * after all of them, minus any header padding the hardware stripped.
 */
#ifndef MT79_TXRX_H
#define MT79_TXRX_H

#include "mt79_regs.h"
#include "mt79_util.h"

namespace mt79 {

struct TxParams {
  bool is_ht = false;
  bool is_vht = false;
  bool sgi = false;
  bool no_ack = false;
  uint8_t rate_mbps = 6; /* legacy OFDM when neither HT nor VHT */
  uint8_t mcs = 0;
  uint8_t nss = 1;
  uint8_t bw = 0; /* 0 = 20 MHz, 1 = 40 MHz, 2 = 80 MHz */
};

struct RxFrame {
  const uint8_t *data = nullptr; /* points into the caller's scratch buffer */
  uint32_t len = 0;
  int8_t dbm = -127;
  uint8_t channel = 0;
  uint8_t mode = 0;    /* MT_PHY_TYPE_* */
  uint8_t bw_code = 0; /* 0..3 = 20/40/80/160 */
  uint8_t mcs = 0;
  bool amsdu = false;
  bool mcu_event = false; /* RXD says this is an MCU record, not an 802.11 frame */
};

/* Build the 32-byte TXD (no TXP). `token` is the MSDU id the firmware will echo
 * back in the TX_FREE notification; pass 0 to disarm status reporting. */
void tx_build_txd(uint8_t *txd, const uint8_t *frame, uint32_t len, const TxParams &params,
                  uint32_t wlan_idx);

/* Build the 32-byte TXP that points at the frame payload page. */
void tx_build_txp(uint8_t *txp, uint32_t payload_pa, uint32_t payload_len, uint16_t token);

/* Parse one RX record. Returns false for anything that is not a normal 802.11
 * frame (TX status, TX_FREE, MCU events, FCS errors, hardware-rejected). */
bool rx_parse(const uint8_t *buf, uint32_t len, RxFrame *out, uint8_t fallback_channel);

} // namespace mt79

#endif /* MT79_TXRX_H */
