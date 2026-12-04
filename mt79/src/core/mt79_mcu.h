// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_mcu.h - Connac2 MCU command encoding.
 *
 * Two flavours of message go out on the MCU ring:
 *   - legacy "cid / ext_cid / set_query" commands (patch + RAM download, MAC
 *     init, channel switch, efuse), 64-byte TXD then payload;
 *   - UNI commands (DEV_INFO / BSS_INFO / STA_REC), 48-byte TXD then TLVs.
 *
 * Payload structs mirror mt76 exactly, including field order: the firmware
 * parses these by offset, so a single misplaced field silently breaks the
 * download or the BSS registration.
 */
#ifndef MT79_MCU_H
#define MT79_MCU_H

#include "mt79_regs.h"
#include "mt79_util.h"

namespace mt79 {

struct McuCmd {
  uint8_t cid = 0;
  uint8_t ext_cid = 0;
  uint8_t set_query = MCU_Q_NA;
  uint8_t seq = 1;
  bool uni = false;
  uint16_t uni_cid = 0;
};

/* Serialise TXD + payload into `buf`. Returns the message length, 0 on error. */
uint32_t mcu_encode(const McuCmd &cmd, const void *payload, uint32_t len, uint8_t *buf,
                    uint32_t cap);

/* True when a UNI response carries status 0 for `cid`. `status` is filled in
 * either way so callers can log firmware failures. */
bool mcu_uni_status(const uint8_t *rsp, uint32_t len, uint16_t cid, uint32_t *status);

/* Response sequence number (0 when the record is too short to hold a header). */
uint8_t mcu_rsp_seq(const uint8_t *rsp, uint32_t len);

/* ---- Payload structs ----------------------------------------------------- */

struct McuInitDownload {
  uint32_t addr;
  uint32_t len;
  uint32_t mode;
} __attribute__((packed));

struct McuPatchSem {
  uint32_t op;
} __attribute__((packed));

struct McuPatchFinish {
  uint8_t check_crc;
  uint8_t rsv[3];
} __attribute__((packed));

struct McuFwStart {
  uint32_t option;
  uint32_t addr;
} __attribute__((packed));

struct McuNicPower {
  uint8_t power_mode;
  uint8_t rsv[3];
} __attribute__((packed));

struct McuEfuseBufferMode {
  uint8_t buffer_mode;
  uint8_t format;
  uint16_t len;
} __attribute__((packed));

struct McuMacEnable {
  uint8_t enable;
  uint8_t band;
  uint8_t rsv[2];
} __attribute__((packed));

/* 76-byte channel info, as used by SET_RX_PATH and CHANNEL_SWITCH. */
struct McuChanInfo {
  uint8_t control_ch;
  uint8_t center_ch;
  uint8_t bw;
  uint8_t tx_streams_num;
  uint8_t rx_streams;
  uint8_t switch_reason;
  uint8_t band_idx;
  uint8_t center_ch2;
  uint16_t cac_case;
  uint8_t channel_band;
  uint8_t rsv0;
  uint32_t outband_freq;
  uint8_t txpower_drop;
  uint8_t ap_bw;
  uint8_t ap_center_ch;
  uint8_t rsv1[57];
} __attribute__((packed));

struct McuRxFilter {
  uint8_t rsv[4];
  uint8_t mode;
  uint8_t rsv2[3];
  uint32_t fif;
  uint32_t bit_map;
  uint8_t bit_op;
  uint8_t pad[51];
} __attribute__((packed));

struct McuEdcaAc {
  uint16_t cw_min;
  uint16_t cw_max;
  uint16_t txop;
  uint16_t aifs;
  uint8_t guardtime;
  uint8_t acm;
} __attribute__((packed));

struct McuEdca {
  McuEdcaAc edca[4];
  uint8_t bss_idx;
  uint8_t qos;
  uint8_t wmm_idx;
  uint8_t pad;
} __attribute__((packed));

struct McuDevInfoActive {
  uint8_t omac_idx;
  uint8_t band_idx;
  uint16_t pad;
  uint16_t tag;
  uint16_t len;
  uint8_t active;
  uint8_t link_idx;
  uint8_t omac_addr[6];
} __attribute__((packed));

/* UNI_BSS_INFO_BASIC (32 B) + UNI_BSS_INFO_QBSS (8 B) in one message. */
struct McuBssBasicQbss {
  uint8_t bss_idx;
  uint8_t pad[3];
  uint16_t tag;
  uint16_t len;
  uint8_t active;
  uint8_t omac_idx;
  uint8_t hw_bss_idx;
  uint8_t band_idx;
  uint32_t conn_type;
  uint8_t conn_state;
  uint8_t wmm_idx;
  uint8_t bssid[6];
  uint16_t bmc_tx_wlan_idx;
  uint16_t bcn_interval;
  uint8_t dtim_period;
  uint8_t phymode;
  uint16_t sta_idx;
  uint16_t nonht_basic_phy;
  uint8_t phymode_ext;
  uint8_t link_idx;
  uint16_t qbss_tag;
  uint16_t qbss_len;
  uint8_t qos;
  uint8_t qbss_rsv[3];
} __attribute__((packed));

struct McuBssRlm {
  uint8_t bss_idx;
  uint8_t pad[3];
  uint16_t tag;
  uint16_t len;
  uint8_t control_channel;
  uint8_t center_chan;
  uint8_t center_chan2;
  uint8_t bw;
  uint8_t tx_streams;
  uint8_t rx_streams;
  uint8_t short_st;
  uint8_t ht_op_info;
  uint8_t sco;
  uint8_t band;
  uint8_t pad2[2];
} __attribute__((packed));

struct McuStaRecBasic {
  uint8_t bss_idx;
  uint8_t wlan_idx_lo;
  uint16_t tlv_num;
  uint8_t is_tlv_append;
  uint8_t muar_idx;
  uint8_t wlan_idx_hi;
  uint8_t rsv;
  uint16_t tag;
  uint16_t len;
  uint32_t conn_type;
  uint8_t conn_state;
  uint8_t qos;
  uint16_t aid;
  uint8_t peer_addr[6];
  uint16_t extra_info;
} __attribute__((packed));

/* MCU_UNI_CMD_SNIFFER, TLV tag 0: put the firmware into sniffer mode. Without
 * this the WM only forwards data/control frames and every management frame is
 * silently dropped, which is exactly what a passive AWDL listener cannot have. */
struct McuSnifferEnable {
  uint8_t band_idx;
  uint8_t pad[3];
  uint16_t tag; /* 0 */
  uint16_t len; /* 8 */
  uint8_t enable;
  uint8_t pad2[3];
} __attribute__((packed));

/* TLV tag 1: the channel the sniffer sits on. Note ch_band is 1 = 2.4 GHz and
 * 2 = 5 GHz here, unlike the 0/1 used by the channel-switch command. */
struct McuSnifferConfig {
  uint8_t band_idx;
  uint8_t pad[3];
  uint16_t tag; /* 1 */
  uint16_t len; /* 16 */
  uint16_t aid;
  uint8_t ch_band;
  uint8_t bw; /* 0 = 20/40, 1 = 80, 2 = 160 */
  uint8_t control_ch;
  uint8_t sco;
  uint8_t center_ch;
  uint8_t center_ch2;
  uint8_t drop_err;
  uint8_t pad2[3];
} __attribute__((packed));

/* ---- Builders ------------------------------------------------------------ */

inline McuInitDownload mcu_make_init_download(uint32_t addr, uint32_t len, uint32_t mode) {
  McuInitDownload r{addr, len, mode};
  return r;
}

inline uint8_t mcu_download_cid(uint32_t addr) {
  /* ROM patch sections land at 0x200000 / 0x900000 and use PATCH_START_REQ. */
  return (addr == 0x200000u || addr == 0x900000u) ? MCU_CMD_PATCH_START_REQ
                                                  : MCU_CMD_TARGET_ADDRESS_LEN_REQ;
}

inline McuFwStart mcu_make_fw_start(uint32_t option, uint32_t addr) {
  McuFwStart r{option, addr};
  return r;
}

inline McuChanInfo mcu_make_chan_info(uint8_t ch, unsigned width_mhz, bool is_rx_path) {
  McuChanInfo r{};
  r.control_ch = ch;
  r.center_ch = center_channel_for(ch, width_mhz);
  r.bw = bw_code(width_mhz);
  r.tx_streams_num = 2; /* MT7922 is 2x2 */
  /* SET_RX_PATH wants the antenna mask, CHANNEL_SWITCH the stream count. */
  r.rx_streams = is_rx_path ? 0x3 : 2;
  r.switch_reason = CH_SWITCH_NORMAL;
  r.band_idx = 0;
  r.channel_band = (ch <= 14) ? 0 : 1;
  return r;
}

inline McuSnifferEnable mcu_make_sniffer_enable(bool enable) {
  McuSnifferEnable r{};
  r.band_idx = 0;
  r.tag = 0;
  r.len = 8; /* sizeof(sniffer_enable_tlv): tag + len + enable + pad */
  r.enable = enable ? 1 : 0;
  return r;
}

inline McuSnifferConfig mcu_make_sniffer_config(uint8_t ch, unsigned width_mhz) {
  if (ch <= 14) width_mhz = 20;
  McuSnifferConfig r{};
  r.band_idx = 0;
  r.tag = 1;
  r.len = 16; /* sizeof(config_tlv), tag and len included */
  r.aid = 0;
  r.ch_band = (ch <= 14) ? 1 : 2; /* 1 = 2.4 GHz, 2 = 5 GHz */
  r.bw = (width_mhz >= 160) ? 2 : (width_mhz >= 80 ? 1 : 0);
  r.control_ch = ch;
  r.center_ch = center_channel_for(ch, width_mhz);
  if (r.control_ch < r.center_ch) r.sco = 1;
  else if (r.control_ch > r.center_ch) r.sco = 3;
  r.drop_err = 1; /* do not bother the host with FCS-failed frames */
  return r;
}

inline McuRxFilter mcu_make_rx_filter() {
  McuRxFilter r{};
  r.mode = 1;
  r.fif = MT7921_FILTER_ENABLE | MT7921_FILTER_OTHER_BSS;
  return r;
}

inline McuEdca mcu_make_edca() {
  McuEdca r{};
  for (int ac = 0; ac < 4; ac++) {
    r.edca[ac].cw_min = 3;
    r.edca[ac].cw_max = 7;
    r.edca[ac].txop = 94; /* ~3 ms at 32 us slots */
    r.edca[ac].aifs = 2;
  }
  r.bss_idx = 0;
  r.qos = 1;
  r.wmm_idx = 0;
  return r;
}

inline McuDevInfoActive mcu_make_dev_info(const uint8_t mac[6]) {
  McuDevInfoActive r{};
  r.omac_idx = 0;
  r.band_idx = 0;
  r.tag = DEV_INFO_ACTIVE;
  r.len = 12;
  r.active = 1;
  r.link_idx = 0;
  for (int i = 0; i < 6; i++) r.omac_addr[i] = mac[i];
  return r;
}

inline McuBssBasicQbss mcu_make_bss_basic(uint8_t ch, const uint8_t bssid[6]) {
  const bool is_5g = ch > 14;
  McuBssBasicQbss r{};
  r.bss_idx = 0;
  r.tag = UNI_BSS_INFO_BASIC;
  r.len = 32;
  r.active = 1;
  r.omac_idx = 0;
  r.hw_bss_idx = 0;
  r.band_idx = 0;
  r.conn_type = CONNECTION_INFRA_AP;
  r.conn_state = BSS_CONN_STATE_ACTIVE;
  r.wmm_idx = 0;
  for (int i = 0; i < 6; i++) r.bssid[i] = bssid[i];
  r.bcn_interval = 100;
  r.dtim_period = 1;
  /* 5 GHz: PHY_MODE_A|AN|AC|AX_5G; 2.4 GHz: B|G|GN|AX_24G. */
  r.phymode = is_5g ? 0xb1u : 0x4eu;
  /* 5 GHz: OFDM|HT|VHT|HE; 2.4 GHz: HR_DSSS|ERP|HT|HE. */
  r.nonht_basic_phy = is_5g ? 0x0078u : 0x0053u;
  r.qbss_tag = UNI_BSS_INFO_QBSS;
  r.qbss_len = 8;
  r.qos = 1;
  return r;
}

inline McuBssRlm mcu_make_bss_rlm(uint8_t ch, unsigned width_mhz) {
  const bool is_5g = ch > 14;
  if (ch <= 14) width_mhz = 20;
  McuBssRlm r{};
  r.bss_idx = 0;
  r.tag = UNI_BSS_INFO_RLM;
  r.len = 16;
  r.control_channel = ch;
  r.center_chan = center_channel_for(ch, width_mhz);
  r.bw = bw_code(width_mhz);
  r.tx_streams = 2;
  r.rx_streams = 0x3; /* 2-chain antenna mask */
  r.short_st = 1;
  r.ht_op_info = (width_mhz >= 40) ? 4u : 0u;
  r.sco = secondary_channel_offset(ch, width_mhz);
  r.band = is_5g ? 1u : 0u;
  return r;
}

inline McuStaRecBasic mcu_make_sta_rec_broadcast() {
  McuStaRecBasic r{};
  r.bss_idx = 0;
  r.wlan_idx_lo = 0;
  r.tlv_num = 1;
  r.is_tlv_append = 1;
  r.muar_idx = 0;
  r.tag = STA_REC_BASIC;
  r.len = 20;
  r.conn_type = CONNECTION_INFRA_BC;
  r.conn_state = CONN_STATE_PORT_SECURE;
  r.qos = 1;
  for (int i = 0; i < 6; i++) r.peer_addr[i] = 0xff;
  r.extra_info = EXTRA_INFO_VER | EXTRA_INFO_NEW;
  return r;
}

/* A peer STA record for the AP we associated with. `wcid` 1 is the first slot
 * available to a client; the broadcast record already occupies 0. */
inline McuStaRecBasic mcu_make_sta_rec_peer(uint8_t wcid, const uint8_t addr[6], uint16_t aid) {
  McuStaRecBasic r{};
  r.bss_idx = 0;
  r.wlan_idx_lo = wcid;
  r.tlv_num = 1;
  r.is_tlv_append = 1;
  r.muar_idx = 0;
  r.tag = STA_REC_BASIC;
  r.len = 20;
  /* Naming is inverted from what it looks like: upstream
   * mt76_connac_mcu_sta_basic_tlv() uses CONNECTION_INFRA_AP for
   * NL80211_IFTYPE_STATION -- i.e. when *we* are the client. INFRA_STA is for
   * the AP side. Getting this wrong makes the firmware reject the record with
   * UNI status 0x00010003. */
  r.conn_type = CONNECTION_INFRA_AP;
  r.conn_state = CONN_STATE_PORT_SECURE;
  r.qos = 1;
  r.aid = aid;
  memcpy(r.peer_addr, addr, 6);
  r.extra_info = EXTRA_INFO_VER | EXTRA_INFO_NEW;
  return r;
}

/* Channel domain: header + 4-byte-per-channel entries. Returns bytes written. */
uint32_t mcu_chan_domain(uint8_t *buf, uint32_t cap, const char alpha2[2], uint8_t bw_2g,
                         uint8_t bw_5g, const uint8_t *chans_2g, uint32_t n_2g,
                         const uint8_t *chans_5g, uint32_t n_5g);

} // namespace mt79

#endif /* MT79_MCU_H */
