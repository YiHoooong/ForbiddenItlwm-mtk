// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_link.cpp - station association on top of the verified hardware path.
 *
 * Open-system only: authentication, association, then plain data frames. WPA2
 * needs the four-way handshake and key installation in the firmware, which is a
 * separate step.
 */
#include "mt79_dev.h"
#include "mt79_sta.h"

#include <string.h>
#ifdef MT79_DEBUG_STA
#include <stdio.h>
#endif

namespace mt79 {

const char kTagSta[] = "sta";

namespace {

constexpr uint32_t kAuthRetryMs = 500;
constexpr uint32_t kAssocRetryMs = 1000;
constexpr uint32_t kMaxRetries = 5;
/* Slot 1 is refused by the firmware even when it is free (UNI status 0x00010003
 * on the very first association of a boot); 2 upwards work. */
constexpr uint8_t kPeerWcidFirst = 2;
constexpr uint8_t kPeerWcidLast = 7; /* WTBL slots a client may use */

bool is_from(const uint8_t *frame, const uint8_t addr[6]) {
  return memcmp(frame + 10, addr, 6) == 0;
}

/* Responses are broadcast-ish: every station in range sees other stations'
 * authentication and association responses, because addr2 is the BSSID either
 * way. Only frames addressed to us are ours. */
bool is_to(const uint8_t *frame, const uint8_t addr[6]) {
  return memcmp(frame + 4, addr, 6) == 0;
}

} // namespace

bool Device::sta_connect(const uint8_t *ssid, uint8_t ssid_len, Str *err, bool force) {
  /* Record the reason on every failure path so `mt79ctl sta` can show it. */
  auto fail = [this, err](const char *msg) {
    set_err(err, msg);
    uint32_t n = 0;
    while (msg[n] != '\0' && n + 1 < sizeof(last_err)) {
      last_err[n] = msg[n];
      n++;
    }
    last_err[n] = '\0';
    return false;
  };

  last_err[0] = '\0';

  if (!dma_running || !mac_set) return fail("device not ready");
  if (ssid == nullptr || ssid_len > MT79_STA_MAX_SSID) return fail("bad SSID");

  /* Mesh setups publish the same SSID from several BSSIDs with wildly
   * different signal levels; the first match can be the weakest one, and an AP
   * 60 dB down will not answer authentication. */
  const BssEntry *found = nullptr;
  for (uint32_t i = 0; i < bss.count; i++) {
    if (bss.entries[i].ssid_len == ssid_len &&
        memcmp(bss.entries[i].ssid, ssid, ssid_len) == 0) {
      if (found == nullptr || bss.entries[i].rssi > found->rssi) found = &bss.entries[i];
    }
  }
  if (found == nullptr) {
    /* Not in the table yet: run a survey and let the caller retry. */
    begin_scan(300, true);
    return fail("SSID not seen yet (scan started)");
  }
  if (found->privacy && !force) return fail("network is encrypted (WPA2 unimplemented)");

  const uint8_t ch = (found->channel != 0) ? found->channel : channel;

  sta = StaStatus{};
  memset(&sta_cfg, 0, sizeof(sta_cfg));
  sta_cfg.wcid = peer_wcid;
  peer_wcid = (peer_wcid >= kPeerWcidLast) ? kPeerWcidFirst : static_cast<uint8_t>(peer_wcid + 1);
  memcpy(sta_cfg.bssid, found->bssid, 6);
  memcpy(sta_cfg.ssid, ssid, ssid_len);
  sta_cfg.ssid_len = ssid_len;
  sta_cfg.channel = ch;
  sta_cfg.width_mhz = (ch <= 14) ? 20 : 20;
  sta.rssi = found->rssi;

  /* Retune first, then give the firmware a moment: a BSS/peer update issued
   * while the channel switch is still settling is refused (UNI 0x00010003), and
   * that is exactly what made the first association after boot fail while the
   * second one worked. */
  const bool retune = (ch != channel) || (sta_cfg.width_mhz != width_mhz);
  if (retune) {
    Str e2;
    if (!set_channel(ch, sta_cfg.width_mhz, &e2)) return fail("retune failed");
    hal.sleep_ms(200);
  }

  /* The firmware will not transmit a unicast management frame to a peer it has
   * no record for: BSS + peer STA records have to exist before the first
   * authentication frame, not after association. */
  {
    /* The firmware refuses the first peer add after a BSS change often enough to
     * be reproducible (it succeeds on the next try), so allow a couple of
     * attempts before declaring the association impossible. */
    bool programmed = false;
    for (int attempt = 1; attempt <= 4 && !programmed; attempt++) {
      programmed = sta_program_bss();
      program_tries = static_cast<uint32_t>(attempt);
      if (!programmed && attempt < 4) hal.sleep_ms(150);
    }
    if (!programmed) return fail("BSS/peer record programming failed");
  }

  Str s;
  s.add("associating to ");
  s.add(reinterpret_cast<const char *>(ssid), ssid_len);
  s.add(" bssid ");
  s.mac(sta_cfg.bssid);
  s.add(" ch ");
  s.dec(ch);
  s.add(" rssi -");
  s.dec(static_cast<uint32_t>(-found->rssi));
  report(this, kTagSta, s);

  return sta_send_auth();
}

bool Device::sta_send_auth() {
  uint8_t frame[96];
  const uint32_t n = sta_build_auth(frame, sizeof(frame), mac, sta_cfg.bssid, tx_seq++);
  if (n == 0) return false;

  TxParams p{};
  p.rate_mbps = 6;
  if (!transmit_ex(frame, n, p, sta_cfg.wcid)) return false;

  sta.auth_sent++;
  sta.state = StaState::auth_sent;
  sta_next_retry_us = hal.now_us() + static_cast<uint64_t>(kAuthRetryMs) * 1000ull;
  return true;
}

bool Device::sta_send_assoc() {
  uint8_t frame[160];
  const uint32_t n = sta_build_assoc(frame, sizeof(frame), mac, sta_cfg.bssid, tx_seq++,
                                    sta_cfg.ssid, sta_cfg.ssid_len, sta_cfg.channel);
  if (n == 0) return false;

  TxParams p{};
  p.rate_mbps = 6;
  if (!transmit_ex(frame, n, p, sta_cfg.wcid)) return false;

  sta.assoc_sent++;
  sta.state = StaState::assoc_sent;
  sta_next_retry_us = hal.now_us() + static_cast<uint64_t>(kAssocRetryMs) * 1000ull;
  return true;
}

/* Program the firmware with the real BSS once association succeeded: the BSS
 * record still carries the placeholder BSSID from bring-up. */
bool Device::sta_program_bss() {
  Str err;
  const McuBssBasicQbss basic = mcu_make_bss_basic(sta_cfg.channel, sta_cfg.bssid);
  if (!mcu_send_uni(MCU_UNI_CMD_BSS_INFO_UPDATE, &basic, sizeof(basic), &err)) {
    report(this, kTagSta, err);
    return false;
  }

  const McuBssRlm rlm = mcu_make_bss_rlm(sta_cfg.channel, sta_cfg.width_mhz);
  if (!mcu_send_uni(MCU_UNI_CMD_BSS_INFO_UPDATE, &rlm, sizeof(rlm), &err)) {
    report(this, kTagSta, err);
    return false;
  }

  /* Changing the BSS record invalidates the peer context the firmware built at
   * bring-up, so the broadcast entry is re-registered first; without it the
   * first peer add after a BSS change is refused (UNI 0x03). */
  const McuStaRecBasic bcast = mcu_make_sta_rec_broadcast();
  (void)mcu_send_uni(MCU_UNI_CMD_STA_REC_UPDATE, &bcast, sizeof(bcast), &err);

  const McuStaRecBasic peer = mcu_make_sta_rec_peer(sta_cfg.wcid, sta_cfg.bssid, sta.aid);
  if (!mcu_send_uni(MCU_UNI_CMD_STA_REC_UPDATE, &peer, sizeof(peer), &err)) {
    report(this, kTagSta, err);
    return false;
  }
  return true;
}

bool Device::sta_send_data(const uint8_t *eth, uint32_t len) {
  if (sta.state != StaState::linked) {
    stats.tx_drop++;
    return false;
  }
  if (len > MT79_MAX_TX_DATA) {
    stats.tx_drop++;
    return false;
  }

  uint8_t frame[MT79_MAX_TX_DATA];
  const uint32_t n =
      sta_wrap_8023(eth, len, mac, sta_cfg.bssid, tx_seq++, frame, sizeof(frame));
  if (n == 0) {
    stats.tx_drop++;
    return false;
  }

  TxParams p{};
  p.is_ht = false;
  p.rate_mbps = 54; /* a conservative basic rate; rate control comes later */
  p.bw = (sta_cfg.width_mhz >= 80) ? 2 : ((sta_cfg.width_mhz >= 40) ? 1 : 0);
  if (!transmit_ex(frame, n, p, sta_cfg.wcid)) {
    stats.tx_drop++;
    return false;
  }
  sta.tx_data++;
  return true;
}

/* Called from the RX drain for every management frame we receive. */
void Device::sta_on_mgmt(const RxFrame &f) {
  if (sta.state == StaState::idle || f.len < 24) return;
  if (!is_from(f.data, sta_cfg.bssid)) return;
  if (!is_to(f.data, mac)) return;

  const uint8_t subtype = static_cast<uint8_t>((f.data[0] >> 4) & 0xf);

  if (subtype == WLAN_FC_STYPE_AUTH && sta.state == StaState::auth_sent) {
    uint16_t status = 0;
    if (!sta_parse_auth(f.data, f.len, &status)) return;
    sta.auth_rsp++;
    sta.last_status = status;
    if (status != WLAN_STATUS_SUCCESS) {
      sta.state = StaState::failed;
      Str s;
      s.add("auth rejected, status ");
      s.dec(status);
      report(this, kTagSta, s);
      return;
    }
    (void)sta_send_assoc();
    return;
  }

  /* Keep the raw bytes of any management response we act on. */
  {
    uint32_t p = 0;
    static const char kHex[] = "0123456789abcdef";
    const uint32_t n = (f.len < 32) ? f.len : 32;
    for (uint32_t i = 0; i < n && p + 3 < sizeof(sta_rsp_hex); i++, p += 3) {
      sta_rsp_hex[p] = kHex[(f.data[i] >> 4) & 0xf];
      sta_rsp_hex[p + 1] = kHex[f.data[i] & 0xf];
      sta_rsp_hex[p + 2] = ' ';
    }
    sta_rsp_hex[p] = '\0';
    sta_rsp_len = f.len;
  }

  if (subtype == WLAN_FC_STYPE_ASSOC_RSP && sta.state == StaState::assoc_sent) {
    uint16_t status = 0;
    uint16_t aid = 0;
    if (!sta_parse_assoc(f.data, f.len, &status, &aid)) return;
    sta.assoc_rsp++;
    sta.last_status = status;
    if (status != WLAN_STATUS_SUCCESS) {
      sta.state = StaState::failed;
      Str s;
      s.add("assoc rejected, status ");
      s.dec(status);
      report(this, kTagSta, s);
      return;
    }

    sta.aid = aid;
    sta.state = StaState::linked;
    sta.rssi = f.dbm;
    /* Re-program with the AID the AP assigned and the port opened. */
    (void)sta_program_bss();

    Str s;
    s.add("associated: aid ");
    s.dec(aid);
    s.add(" rssi ");
    s.dec(static_cast<uint32_t>(-f.dbm));
    s.add(" dBm");
    report(this, kTagSta, s);
  }
}

/* Called from the RX drain for data frames: hands the payload to `sink8023`. */
bool Device::sta_on_data(const RxFrame &f, Rx8023Sink sink, void *ctx) {
  if (sink == nullptr) return false;

  /* A station that is not associated has no data path. Handing the stack frames
   * from an AP it never joined is wrong at the protocol level, and it also races
   * with interface registration: the first attempt panicked in an mbuf validity
   * check because frames were being delivered before enable() had been called. */
  if (sta.state != StaState::linked) return false;

  uint8_t out[MT79_MAX_TX_DATA];
  uint32_t out_len = 0;
  if (!sta_unwrap_to_8023(f.data, f.len, mac, out, sizeof(out), &out_len)) return false;

  sta.rx_data++;

  /* 802.1X (EAPOL) is visible before any key is installed; counting it is how we
   * know the AP accepted us and expects a four-way handshake. */
  if (out_len >= 14 && out[12] == 0x88 && out[13] == 0x8e) {
    sta.eapol_rx++;
    Str s2;
    s2.add("EAPOL key frame received (");
    s2.dec(sta.eapol_rx);
    s2.add(")");
    report(this, kTagSta, s2);
    return true; /* not delivered: the handshake belongs to us, not to the stack */
  }

  sink(ctx, out, out_len);
  return true;
}

void Device::sta_disconnect() {
  if (sta.state != StaState::idle) {
    Str s;
    s.add("disconnect (was state ");
    s.dec(static_cast<uint32_t>(sta.state));
    s.add(")");
    report(this, kTagSta, s);
  }
  sta.state = StaState::idle;
  sta.aid = 0;
  sta.last_status = 0;
  sta_next_retry_us = 0;
}

void Device::sta_tick() {
  if (sta.state != StaState::auth_sent && sta.state != StaState::assoc_sent) return;
  if (hal.now_us() < sta_next_retry_us) return;

  if (sta.auth_sent + sta.assoc_sent >= kMaxRetries * 2) {
    sta.state = StaState::failed;
    sta.timeouts++;
    Str s;
    s.add("association timed out");
    report(this, kTagSta, s);
    return;
  }

  if (sta.state == StaState::auth_sent) {
    (void)sta_send_auth();
  } else {
    (void)sta_send_assoc();
  }
}

} // namespace mt79
