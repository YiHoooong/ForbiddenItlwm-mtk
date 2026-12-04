// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_util.h - tiny string builder and the 802.11 rate / channel math that the
 * TXD and channel-switch paths need.
 *
 * No STL: kernel C++ has no <string>, and every byte counts inside a kext.
 */
#ifndef MT79_UTIL_H
#define MT79_UTIL_H

#include <stdint.h>
#include <string.h>

#include "mt79_regs.h"

namespace mt79 {

/* Fixed-capacity ASCII builder used for log lines and error strings. It never
 * truncates in the middle of a number and always NUL-terminates. */
struct Str {
  static constexpr uint32_t kCap = 224;
  char buf[kCap];
  uint32_t len = 0;

  Str() { buf[0] = '\0'; }

  void reset() {
    len = 0;
    buf[0] = '\0';
  }

  void ch(char c) {
    if (len + 1 >= kCap) return;
    buf[len++] = c;
    buf[len] = '\0';
  }

  void add(const char *s) {
    if (s == nullptr) return;
    while (*s) ch(*s++);
  }

  /* Length-bounded: SSIDs are byte strings, not necessarily NUL terminated. */
  void add(const char *s, uint32_t n) {
    if (s == nullptr) return;
    for (uint32_t i = 0; i < n; i++) ch(s[i]);
  }

  void hex(uint32_t v, unsigned digits = 8) {
    static const char kDigits[] = "0123456789abcdef";
    add("0x");
    for (int i = static_cast<int>(digits) - 1; i >= 0; --i) {
      ch(kDigits[(v >> (i * 4)) & 0xfu]);
    }
  }

  void dec(uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0) {
      ch('0');
      return;
    }
    while (v > 0 && n < static_cast<int>(sizeof(tmp))) {
      tmp[n++] = static_cast<char>('0' + (v % 10));
      v /= 10;
    }
    while (n > 0) ch(tmp[--n]);
  }

  void mac(const uint8_t m[6]) {
    hex(m[0], 2);
    ch(':');
    hex(m[1], 2);
    ch(':');
    hex(m[2], 2);
    ch(':');
    hex(m[3], 2);
    ch(':');
    hex(m[4], 2);
    ch(':');
    hex(m[5], 2);
  }

  const char *c_str() const { return buf; }
};

/* ---- 802.11 helpers ------------------------------------------------------ */

/* Center channel of the channel block that contains `ch` at `width_mhz`. */
inline uint8_t center_channel_for(uint8_t ch, unsigned width_mhz) {
  if (width_mhz <= 20 || ch <= 14) return ch;
  if (width_mhz == 40) {
    if (ch == 36 || ch == 40) return 38;
    if (ch == 44 || ch == 48) return 46;
    if (ch == 132 || ch == 136) return 134;
    if (ch == 149 || ch == 153) return 151;
    if (ch == 157 || ch == 161) return 159;
    return ch;
  }
  if (ch >= 36 && ch <= 48) return 42;
  if (ch >= 52 && ch <= 64) return 58;
  if (ch >= 100 && ch <= 112) return 106;
  if (ch >= 116 && ch <= 128) return 122;
  if (ch >= 132 && ch <= 144) return 138;
  if (ch >= 149 && ch <= 161) return 155;
  return ch;
}

/* 802.11 secondary channel offset: 0 = SCN, 1 = SCA (above), 3 = SCB (below). */
inline uint8_t secondary_channel_offset(uint8_t ch, unsigned width_mhz) {
  if (width_mhz <= 20 || ch <= 14) return 0;
  const uint8_t center = center_channel_for(ch, width_mhz);
  if (center == ch) return 0;
  if (width_mhz == 40) return (center > ch) ? 1u : 3u;
  const uint8_t base = (center >= 6u) ? static_cast<uint8_t>(center - 6u) : ch;
  return (((ch - base) / 4u) % 2u == 0u) ? 1u : 3u;
}

inline uint8_t bw_code(unsigned width_mhz) {
  if (width_mhz >= 80) return CMD_CBW_80MHZ;
  if (width_mhz >= 40) return CMD_CBW_40MHZ;
  return CMD_CBW_20MHZ;
}

/* Legacy OFDM Mbps -> Connac2 OFDM rate index (mt76_connac_mac.c). */
inline uint16_t ofdm_rate_val(unsigned mbps) {
  uint8_t idx = 0x0b; /* 6 Mbps */
  switch (mbps) {
    case 6: idx = 0x0b; break;
    case 9: idx = 0x0f; break;
    case 12: idx = 0x0a; break;
    case 18: idx = 0x0e; break;
    case 24: idx = 0x09; break;
    case 36: idx = 0x0d; break;
    case 48: idx = 0x08; break;
    case 54: idx = 0x0c; break;
    default: idx = 0x0b; break;
  }
  return static_cast<uint16_t>(field_prep(MT_TX_RATE_MODE, MT_PHY_TYPE_OFDM) |
                               field_prep(MT_TX_RATE_IDX, idx));
}

inline uint16_t ht_rate_val(uint8_t mcs) {
  const uint8_t m = (mcs <= 15u) ? mcs : 7u;
  const uint8_t nss_minus_1 = static_cast<uint8_t>(m >> 3);
  return static_cast<uint16_t>(field_prep(MT_TX_RATE_MODE, MT_PHY_TYPE_HT) |
                               field_prep(MT_TX_RATE_NSS, nss_minus_1) |
                               field_prep(MT_TX_RATE_IDX, m));
}

inline uint16_t vht_rate_val(uint8_t mcs, uint8_t nss) {
  const uint8_t m = (mcs <= 9u) ? mcs : 7u;
  const uint8_t n = (nss >= 1u && nss <= 2u) ? static_cast<uint8_t>(nss - 1u) : 0u;
  return static_cast<uint16_t>(field_prep(MT_TX_RATE_MODE, MT_PHY_TYPE_VHT) |
                               field_prep(MT_TX_RATE_NSS, n) |
                               field_prep(MT_TX_RATE_IDX, m));
}

/* 802.11 MAC header length from the frame control field. */
inline uint32_t ieee80211_hdrlen(uint16_t fc) {
  const uint16_t ftype = fc & 0x000cu;
  const uint16_t stype = fc & 0x00f0u;
  if (ftype == 0x0008u) { /* Data */
    uint32_t len = 24;
    if ((fc & 0x0300u) == 0x0300u) len += 6;
    if (stype & 0x0080u) len += 2;
    if (fc & 0x8000u) len += 4;
    return len;
  }
  if (ftype == 0x0000u) { /* Management */
    uint32_t len = 24;
    if (fc & 0x8000u) len += 4;
    return len;
  }
  return 16; /* Control */
}

inline bool is_broadcast_or_multicast(const uint8_t *addr) { return (addr[0] & 1u) != 0; }

} // namespace mt79

#endif /* MT79_UTIL_H */
