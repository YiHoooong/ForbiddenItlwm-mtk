// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_sta.h - station-mode frame layer.
 *
 * Everything a client needs before any encryption is involved: the open-system
 * authentication exchange, the association request, and the translation between
 * the 802.3 frames the networking stack hands us and the 802.11 data frames the
 * firmware transmits.
 *
 * Kept free of hardware access so the frame layouts can be checked on the host.
 */
#ifndef MT79_STA_H
#define MT79_STA_H

#include "mt79_regs.h"
#include "mt79_util.h"

namespace mt79 {

enum class StaState : uint8_t {
  idle = 0,
  auth_sent = 1,
  assoc_sent = 2,
  linked = 3,
  failed = 4,
};

constexpr uint32_t MT79_STA_MAX_SSID = 32;

struct StaConfig {
  uint8_t bssid[6] = {0};
  uint8_t ssid[MT79_STA_MAX_SSID] = {0};
  uint8_t ssid_len = 0;
  uint8_t channel = 0;
  uint16_t width_mhz = 20;
  uint8_t wcid = 1; /* peer STA record index used for this association */
};

struct StaStatus {
  StaState state = StaState::idle;
  uint16_t aid = 0;
  uint16_t last_status = 0; /* 802.11 status code from the last response */
  uint32_t auth_sent = 0;
  uint32_t auth_rsp = 0;
  uint32_t assoc_sent = 0;
  uint32_t assoc_rsp = 0;
  uint32_t timeouts = 0;
  uint32_t tx_data = 0;
  uint32_t rx_data = 0;
  uint32_t eapol_rx = 0; /* 802.1X frames seen: the WPA2 handshake starting */
  int8_t rssi = -127;
};

/* 802.11 status codes we react to. */
constexpr uint16_t WLAN_STATUS_SUCCESS = 0;
constexpr uint16_t WLAN_STATUS_UNSPECIFIED_FAILURE = 1;

/* Management frame subtypes. */
constexpr uint8_t WLAN_FC_STYPE_ASSOC_REQ = 0;
constexpr uint8_t WLAN_FC_STYPE_ASSOC_RSP = 1;
constexpr uint8_t WLAN_FC_STYPE_PROBE_RSP = 5;
constexpr uint8_t WLAN_FC_STYPE_BEACON = 8;
constexpr uint8_t WLAN_FC_STYPE_AUTH = 11;

/* RFC 1042 LLC/SNAP header that bridges Ethernet into 802.11 payloads. */
constexpr uint8_t kLlcSnapRfc1042[8] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00};

/* Open-system authentication request (algorithm 0, sequence 1). */
uint32_t sta_build_auth(uint8_t *buf, uint32_t cap, const uint8_t sa[6], const uint8_t bssid[6],
                        uint16_t seq);

/* Association request carrying the SSID, supported rates and the DS channel. */
uint32_t sta_build_assoc(uint8_t *buf, uint32_t cap, const uint8_t sa[6], const uint8_t bssid[6],
                         uint16_t seq, const uint8_t *ssid, uint8_t ssid_len, uint8_t channel);

/* Both return false when the frame is not the expected management subtype. */
bool sta_parse_auth(const uint8_t *frame, uint32_t len, uint16_t *status);
bool sta_parse_assoc(const uint8_t *frame, uint32_t len, uint16_t *status, uint16_t *aid);

/* Wrap an Ethernet frame (DA + SA + ethertype + payload) in an 802.11 data
 * frame addressed ToDS through the AP. Returns the 802.11 length or 0. */
uint32_t sta_wrap_8023(const uint8_t *eth, uint32_t len, const uint8_t sa[6],
                       const uint8_t bssid[6], uint16_t seq, uint8_t *out, uint32_t cap);

/* Strip an 802.11 data frame down to the Ethernet frame the stack expects.
 * Accepts FromDS frames addressed to `own_mac`, with or without a QoS header. */
bool sta_unwrap_to_8023(const uint8_t *frame, uint32_t len, const uint8_t own_mac[6],
                        uint8_t *out, uint32_t cap, uint32_t *out_len);

/* Sequence control: 12-bit counter in the low bits of the 16-bit field. */
inline uint16_t sta_seq_field(uint16_t seq) { return static_cast<uint16_t>((seq & 0x0fffu) << 4); }

} // namespace mt79

#endif /* MT79_STA_H */
