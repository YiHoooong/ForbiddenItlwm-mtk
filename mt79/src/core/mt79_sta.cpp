// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_sta.h"

#include <string.h>

namespace mt79 {

namespace {

constexpr uint8_t kFcAuth = 0xb0;        /* management, subtype 11 */
constexpr uint8_t kFcAssocReq = 0x00;    /* management, subtype 0 */
constexpr uint8_t kFcAssocRsp = 0x10;    /* management, subtype 1 */
constexpr uint8_t kFcDataToDs = 0x08;    /* data, ToDS, no QoS */

constexpr uint32_t kMgmtHdrLen = 24;

/* Fixed parameters each management body starts with. */
constexpr uint32_t kAuthFixedLen = 6;      /* algorithm(2) seq(2) status(2) */
constexpr uint32_t kAssocReqFixedLen = 4;  /* capability(2) interval(2) */
/* Association *response* body: capability(2) + status(2) + AID(2). The listen
 * interval belongs to the request only -- reading it here shifts status onto the
 * AID field and makes a successful association look like a failure. */
constexpr uint32_t kAssocRspFixedLen = 6;

constexpr uint16_t kListenInterval = 10; /* beacon intervals, 100 ms each */

} // namespace

uint32_t sta_build_auth(uint8_t *buf, uint32_t cap, const uint8_t sa[6], const uint8_t bssid[6],
                        uint16_t seq) {
  const uint32_t len = kMgmtHdrLen + kAuthFixedLen;
  if (buf == nullptr || cap < len) return 0;

  memset(buf, 0, len);
  buf[0] = kFcAuth;
  buf[1] = 0x00;
  memcpy(buf + 4, bssid, 6); /* addr1: the AP */
  memcpy(buf + 10, sa, 6);   /* addr2: us */
  memcpy(buf + 16, bssid, 6);
  buf[22] = static_cast<uint8_t>(sta_seq_field(seq) & 0xff);
  buf[23] = static_cast<uint8_t>(sta_seq_field(seq) >> 8);
  /* algorithm 0 (open system) */
  buf[kMgmtHdrLen + 0] = 0;
  buf[kMgmtHdrLen + 1] = 0;
  /* transaction sequence 1: an auth request with sequence 0 is invalid and a
   * real AP answers it with a failure status instead of proceeding. */
  buf[kMgmtHdrLen + 2] = 1;
  buf[kMgmtHdrLen + 3] = 0;
  /* status 0 (already zeroed) */
  return len;
}

uint32_t sta_build_assoc(uint8_t *buf, uint32_t cap, const uint8_t sa[6], const uint8_t bssid[6],
                         uint16_t seq, const uint8_t *ssid, uint8_t ssid_len, uint8_t channel) {
  if (ssid_len > MT79_STA_MAX_SSID) return 0;

  const uint32_t len = kMgmtHdrLen + kAssocReqFixedLen + 2 + ssid_len + 2 + 4 + 2 + 4 + 2 + 1;
  if (buf == nullptr || cap < len) return 0;

  memset(buf, 0, len);
  buf[0] = kFcAssocReq;
  buf[1] = 0x00;
  memcpy(buf + 4, bssid, 6);
  memcpy(buf + 10, sa, 6);
  memcpy(buf + 16, bssid, 6);
  buf[22] = static_cast<uint8_t>(sta_seq_field(seq) & 0xff);
  buf[23] = static_cast<uint8_t>(sta_seq_field(seq) >> 8);

  uint32_t p = kMgmtHdrLen;
  /* capability: ESS + privacy not asserted (open network) + short preamble. */
  buf[p++] = 0x21;
  buf[p++] = 0x04;
  buf[p++] = static_cast<uint8_t>(kListenInterval & 0xff);
  buf[p++] = static_cast<uint8_t>(kListenInterval >> 8);
  /* SSID */
  buf[p++] = 0;
  buf[p++] = ssid_len;
  if (ssid_len > 0) memcpy(buf + p, ssid, ssid_len);
  p += ssid_len;
  /* Supported rates: 1, 2, 5.5, 11 (basic), 6, 12, 24 (basic) */
  buf[p++] = 1;
  buf[p++] = 7;
  buf[p++] = 0x82;
  buf[p++] = 0x84;
  buf[p++] = 0x8b;
  buf[p++] = 0x96;
  buf[p++] = 0x0c;
  buf[p++] = 0x18;
  buf[p++] = 0xb0;
  /* Extended supported rates: 48 */
  buf[p++] = 50;
  buf[p++] = 1;
  buf[p++] = 0x60;
  /* DS parameter set: the channel we associate on */
  buf[p++] = 3;
  buf[p++] = 1;
  buf[p++] = channel;
  return p;
}

bool sta_parse_auth(const uint8_t *frame, uint32_t len, uint16_t *status) {
  if (frame == nullptr || len < kMgmtHdrLen + kAuthFixedLen) return false;
  if (frame[0] != kFcAuth) return false;
  const uint8_t *body = frame + kMgmtHdrLen;
  /* algorithm(0-1) transaction(2-3) status(4-5) */
  if (status != nullptr) *status = read_le16(body + 4);
  return true;
}

bool sta_parse_assoc(const uint8_t *frame, uint32_t len, uint16_t *status, uint16_t *aid) {
  if (frame == nullptr || len < kMgmtHdrLen + kAssocRspFixedLen) return false;
  if (frame[0] != kFcAssocRsp) return false;
  const uint8_t *body = frame + kMgmtHdrLen;
  /* capability(0-1) status(2-3) aid(4-5) */
  if (status != nullptr) *status = read_le16(body + 2);
  if (aid != nullptr) *aid = static_cast<uint16_t>(read_le16(body + 4) & 0x3fffu);
  return true;
}

uint32_t sta_wrap_8023(const uint8_t *eth, uint32_t len, const uint8_t sa[6],
                       const uint8_t bssid[6], uint16_t seq, uint8_t *out, uint32_t cap) {
  /* Ethernet header is 14 bytes: DA, SA, ethertype. */
  if (eth == nullptr || len < 14 || out == nullptr) return 0;
  const uint32_t total = kMgmtHdrLen + sizeof(kLlcSnapRfc1042) + (len - 14);
  if (cap < total) return 0;

  memset(out, 0, kMgmtHdrLen);
  out[0] = kFcDataToDs; /* data, ToDS: addr1 = BSSID, addr3 = DA */
  out[1] = 0x01;        /* ToDS */
  memcpy(out + 4, bssid, 6);  /* addr1: the AP relays it */
  memcpy(out + 10, sa, 6);    /* addr2: us */
  memcpy(out + 16, eth, 6);   /* addr3: final destination */
  out[22] = static_cast<uint8_t>(sta_seq_field(seq) & 0xff);
  out[23] = static_cast<uint8_t>(sta_seq_field(seq) >> 8);

  memcpy(out + kMgmtHdrLen, kLlcSnapRfc1042, sizeof(kLlcSnapRfc1042));
  /* Keep the original ethertype right behind the SNAP header. */
  out[kMgmtHdrLen + 6] = eth[12];
  out[kMgmtHdrLen + 7] = eth[13];
  memcpy(out + kMgmtHdrLen + sizeof(kLlcSnapRfc1042), eth + 14, len - 14);
  return total;
}

bool sta_unwrap_to_8023(const uint8_t *frame, uint32_t len, const uint8_t own_mac[6],
                        uint8_t *out, uint32_t cap, uint32_t *out_len) {
  if (frame == nullptr || len < kMgmtHdrLen + 8 || out == nullptr) return false;
  if ((frame[0] & 0x0cu) != 0x08u) return false; /* must be a data frame */
  if ((frame[1] & 0x02u) == 0) return false;     /* must come FromDS */

  /* A QoS data frame carries two extra bytes before the payload. */
  const bool qos = (frame[0] & 0x80u) != 0;
  const uint32_t hdr = qos ? kMgmtHdrLen + 2 : kMgmtHdrLen;
  if (len < hdr + 8) return false;

  const uint8_t *da = frame + 4;   /* FromDS: addr1 = destination */
  const uint8_t *sa = frame + 10;  /* addr2 = BSSID */
  const uint8_t *llc = frame + hdr;

  /* Only unicast frames for us (or broadcast) belong to this interface. */
  if (own_mac != nullptr) {
    const bool to_us = memcmp(da, own_mac, 6) == 0;
    const bool bcast = (da[0] & 0x01u) != 0;
    if (!to_us && !bcast) return false;
  }

  /* Payload after address translation: DA + SA + ethertype + data. */
  const uint32_t payload_len = len - hdr - 8;
  if (cap < 14 + payload_len) return false;

  memcpy(out, da, 6);
  memcpy(out + 6, sa, 6);
  out[12] = llc[6];
  out[13] = llc[7];
  memcpy(out + 14, llc + 8, payload_len);
  if (out_len != nullptr) *out_len = 14 + payload_len;
  return true;
}

} // namespace mt79
