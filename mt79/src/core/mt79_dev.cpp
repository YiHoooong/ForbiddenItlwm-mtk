// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_dev.h"

namespace mt79 {

namespace {

constexpr uint32_t kMcuTimeoutMs = 3000;
constexpr uint32_t kCmdBufBytes = 1024;

const char kTagProbe[] = "probe";
const char kTagBoot[] = "boot";
const char kTagDma[] = "dma";
const char kTagFw[] = "firmware";
const char kTagMac[] = "mac";

// 2.4 GHz and 5 GHz channels the firmware regulatory table should advertise.
const uint8_t kChan2g[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
const uint8_t kChan5g[] = {36,  40,  44,  48,  52,  56,  60,  64,  100, 104, 108, 112, 116,
                           120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};

} // namespace

/* Defined here and declared in the header so the station-mode translation unit
 * can use the same logging and error helpers. */
void report(Device *dev, const char *tag, Str &s) { log_line(dev->hal, tag, s); }

void set_err(Str *err, const char *msg) {
  if (err == nullptr) return;
  err->reset();
  err->add(msg);
}

/* ------------------------------------------------------------------------ */
/* Register access                                                          */
/* ------------------------------------------------------------------------ */

uint32_t Device::remap_l1(uint32_t addr) {
  const uint32_t offset = addr & MT_HIF_REMAP_L1_MASK;
  const uint32_t base = (addr >> 16) & 0xffffu;
  if (l1_base != base) {
    uint32_t cur = hal.rd(MT_HIF_REMAP_L1);
    cur = (cur & ~MT_HIF_REMAP_L1_MASK) | field_prep(MT_HIF_REMAP_L1_MASK, base);
    hal.wr(MT_HIF_REMAP_L1, cur);
    (void)hal.rd(MT_HIF_REMAP_L1); /* flush the posted write */
    l1_base = base;
  }
  return MT_HIF_REMAP_BASE_L1 + offset;
}

uint32_t Device::translate_addr(uint32_t addr) {
  if (addr < 0x100000u) return addr;
  for (const auto &e : kFixedRegMap) {
    if (addr >= e.phys && (addr - e.phys) < e.size) return e.maps + (addr - e.phys);
  }
  if ((addr >= 0x18000000u && addr < 0x18c00000u) || (addr >= 0x70000000u && addr < 0x78000000u) ||
      (addr >= 0x7c000000u && addr < 0x7c400000u)) {
    return remap_l1(addr);
  }
  if (verbose) {
    Str s;
    s.add("unmapped register ");
    s.hex(addr);
    report(this, kTagMac, s);
  }
  return 0;
}

uint32_t Device::rr(uint32_t addr) { return hal.rd(translate_addr(addr)); }

void Device::wr(uint32_t addr, uint32_t val) { hal.wr(translate_addr(addr), val); }

void Device::rmw(uint32_t addr, uint32_t mask, uint32_t val) {
  const uint32_t off = translate_addr(addr);
  uint32_t cur = hal.rd(off);
  cur = (cur & ~mask) | val;
  hal.wr(off, cur);
}

uint32_t Device::l1_rr(uint32_t addr) { return hal.rd(remap_l1(addr)); }

void Device::l1_wr(uint32_t addr, uint32_t val) { hal.wr(remap_l1(addr), val); }

bool Device::poll_reg(uint32_t addr, uint32_t mask, uint32_t want, uint32_t timeout_ms) {
  const uint64_t deadline = hal.now_us() + static_cast<uint64_t>(timeout_ms) * 1000ull;
  for (;;) {
    const uint32_t v = rr(addr);
    /* 0xdeadfeed is what the PCIe register proxy returns when the link is down;
     * 0xffffffff means the read itself failed. Neither can satisfy a poll. */
    if (v != 0xdeadfeedu && v != 0xffffffffu && (v & mask) == want) return true;
    if (hal.now_us() >= deadline) return false;
    hal.sleep_ms(1);
  }
}

/* ------------------------------------------------------------------------ */
/* Probe / ownership / reset                                                */
/* ------------------------------------------------------------------------ */

bool Device::driver_own(Str *err) {
  /* Already owned (and not in ROM-reset state)? Leave LPCTL alone: writing
   * CLR_OWN again while the ROM boots desyncs its LPCTL state machine. */
  {
    const uint32_t lpctl = rr(MT_CONN_ON_LPCTL);
    const uint32_t rst = rr(MT_WFSYS_SW_RST_B);
    if (lpctl != 0xdeadfeedu && (lpctl & PCIE_LPCR_HOST_OWN_SYNC) == 0 && rst != 0xdeadfeedu &&
        rst != 0xffffffffu) {
      return true;
    }
  }

  const uint64_t deadline = hal.now_us() + 500000ull;
  for (;;) {
    wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
    for (int i = 0; i < 50; i++) {
      const uint32_t lpctl = rr(MT_CONN_ON_LPCTL);
      const uint32_t rst = rr(MT_WFSYS_SW_RST_B);
      if (lpctl != 0xdeadfeedu && (lpctl & PCIE_LPCR_HOST_OWN_SYNC) == 0 && rst != 0xdeadfeedu &&
          rst != 0xffffffffu) {
        return true;
      }
      if (hal.now_us() >= deadline) {
        if (err) {
          err->reset();
          err->add("timeout waiting for driver own (LPCTL=");
          err->hex(lpctl);
          err->add(" RST=");
          err->hex(rst);
          err->add(")");
        }
        return false;
      }
      hal.sleep_ms(1);
    }
  }
}

bool Device::wfsys_reset(Str *err) {
  /* Matches mt792x_wfsys_reset_default(): toggle WFSYS_SW_RST_B, wait for
   * INIT_DONE, then give the ROM 50 ms to come up. Do not touch SET_OWN here and
   * do not poll MISC: it stays 0 until the RAM firmware runs. */
  clear_bits(MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B);
  hal.sleep_ms(50);
  set_bits(MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B);
  if (!poll_reg(MT_WFSYS_SW_RST_B, WFSYS_SW_INIT_DONE, WFSYS_SW_INIT_DONE, 500)) {
    if (err) {
      err->reset();
      err->add("timeout waiting for WFSYS_SW_INIT_DONE (RST=");
      err->hex(rr(MT_WFSYS_SW_RST_B));
      err->add(")");
    }
    return false;
  }
  hal.sleep_ms(50);
  return true;
}

bool Device::probe(Str *err) {
  if (!driver_own(err)) return false;

  chip_id = l1_rr(MT_HW_CHIPID) & 0xffffu;
  hw_rev = l1_rr(MT_HW_REV) & 0xffu;

  Str s;
  s.add("chip_id=");
  s.hex(chip_id, 4);
  s.add(" hw_rev=");
  s.dec(hw_rev);
  report(this, kTagProbe, s);

  if (chip_id != 0x7922u && chip_id != 0x7961u && chip_id != 0x7920u) {
    if (err) {
      err->reset();
      err->add("unexpected MediaTek chip_id ");
      err->hex(chip_id, 4);
    }
    return false;
  }
  return true;
}

/* ------------------------------------------------------------------------ */
/* WFDMA                                                                    */
/* ------------------------------------------------------------------------ */

bool Device::dma_disable(bool force, Str *err) {
  clear_bits(MT_WFDMA0_GLO_CFG, MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
                                    MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
                                    MT_WFDMA0_GLO_CFG_OMIT_TX_INFO | MT_WFDMA0_GLO_CFG_OMIT_RX_INFO |
                                    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);
  if (!poll_reg(MT_WFDMA0_GLO_CFG, MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 0,
                500)) {
    set_err(err, "WFDMA failed to go idle");
    return false;
  }

  /* Polled design: keep the PCIe MAC and WFDMA interrupt masks closed. */
  wr(MT_WFDMA0_HOST_INT_ENA, 0);
  wr(MT_PCIE_MAC_INT_ENABLE, 0);

  if (force) {
    clear_bits(MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST);
    set_bits(MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST);
  }
  dma_running = false;
  return true;
}

bool Device::dma_init(Str *err) {
  if (!dma_disable(true, err)) return false;

  /* TX ring 0: data. */
  if (!ring_init(hal, tx_data, kRingTx, MT_TX_RING_BASE + MT7921_TXQ_BAND0 * MT_RING_STRIDE,
                 MT79_TX_DATA_COUNT, true, err)) {
    return false;
  }
  wr(MT_WFDMA0_TX_RING0_EXT_CTRL, 0x4);

  /* TX ring 16: firmware download, TX ring 17: MCU commands. */
  if (!ring_init(hal, tx_fwdl, kRingTx, MT_TX_RING_BASE + MT7921_TXQ_FWDL * MT_RING_STRIDE,
                 MT79_TX_FWDL_COUNT, false, err)) {
    return false;
  }
  if (!ring_init(hal, tx_mcu, kRingTx, MT_TX_RING_BASE + MT7921_TXQ_MCU_WM * MT_RING_STRIDE,
                 MT79_TX_MCU_COUNT, false, err)) {
    return false;
  }

  /* RX ring 0: MCU events, RX ring 4: MCU/WA frames, RX ring 2: data. */
  if (!ring_init(hal, rx_mcu, kRingRx, MT_RX_EVENT_RING_BASE, MT79_RX_MCU_COUNT, false, err)) {
    return false;
  }
  if (!ring_init(hal, rx_mcu_wa, kRingRx, MT_RX_MCU_WA_RING_BASE, MT79_RX_WA_COUNT, false, err)) {
    return false;
  }
  if (!ring_init(hal, rx_data, kRingRx, MT_RX_DATA_RING_BASE, MT79_RX_DATA_COUNT, false, err)) {
    return false;
  }
  if (!ring_attach_reasm(hal, rx_data, err)) return false;

  return dma_enable(err);
}

bool Device::dma_enable(Str *err) {
  /* Prefetch configuration (mt792x_dma.c). The (base, depth) pairs are tied to
   * the ring layout above; wrong values starve the RX rings under load. */
  wr(MT_WFDMA0_RX_RING0_EXT_CTRL, prefetch_val(0x000, 0x4));
  wr(MT_WFDMA0_RX_RING2_EXT_CTRL, prefetch_val(0x040, 0x4));
  wr(MT_WFDMA0_RX_RING3_EXT_CTRL, prefetch_val(0x080, 0x4));
  wr(MT_WFDMA0_RX_RING4_EXT_CTRL, prefetch_val(0x0c0, 0x4));
  wr(MT_WFDMA0_RX_RING5_EXT_CTRL, prefetch_val(0x100, 0x4));

  wr(MT_WFDMA0_TX_RING0_EXT_CTRL, prefetch_val(0x140, 0x4));
  wr(MT_WFDMA0_TX_RING1_EXT_CTRL, prefetch_val(0x180, 0x4));
  wr(MT_WFDMA0_TX_RING2_EXT_CTRL, prefetch_val(0x1c0, 0x4));
  wr(MT_WFDMA0_TX_RING3_EXT_CTRL, prefetch_val(0x200, 0x4));
  wr(MT_WFDMA0_TX_RING4_EXT_CTRL, prefetch_val(0x240, 0x4));
  wr(MT_WFDMA0_TX_RING5_EXT_CTRL, prefetch_val(0x280, 0x4));
  wr(MT_WFDMA0_TX_RING6_EXT_CTRL, prefetch_val(0x2c0, 0x4));
  wr(MT_WFDMA0_TX_RING16_EXT_CTRL, prefetch_val(0x340, 0x4));
  wr(MT_WFDMA0_TX_RING17_EXT_CTRL, prefetch_val(0x380, 0x4));

  wr(MT_WFDMA0_RST_DTX_PTR, ~0u);
  wr(MT_WFDMA0_PRI_DLY_INT_CFG0, 0);

  set_bits(MT_WFDMA0_GLO_CFG,
           MT_WFDMA0_GLO_CFG_TX_WB_DDONE | MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN |
               MT_WFDMA0_GLO_CFG_CLK_GAT_DIS | MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
               field_prep(MT_WFDMA0_GLO_CFG_DMA_SIZE, 3) | MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK |
               MT_WFDMA0_GLO_CFG_RX_WB_DDONE | MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
               MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);

  set_bits(MT_WFDMA0_GLO_CFG, MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
  set_bits(MT_WFDMA_DUMMY_CR, MT_WFDMA_NEED_REINIT);

  /* Re-arm the RX rings after the pointer reset. */
  ring_kick(hal, rx_mcu);
  ring_kick(hal, rx_mcu_wa);
  ring_kick(hal, rx_data);

  /* Clear latched status, leave every interrupt source masked: this milestone
   * polls the descriptor DDONE bits from a work loop instead. */
  wr(MT_WFDMA0_HOST_INT_STA, ~0u);
  wr(MT_WFDMA0_HOST_INT_ENA, 0);
  wr(MT_PCIE_MAC_INT_ENABLE, 0);

  dma_running = true;

  Str s;
  s.add("rings armed: tx_data=");
  s.dec(tx_data.count);
  s.add(" tx_mcu=");
  s.dec(tx_mcu.count);
  s.add(" tx_fwdl=");
  s.dec(tx_fwdl.count);
  s.add(" rx_data=");
  s.dec(rx_data.count);
  report(this, kTagDma, s);
  (void)err;
  return true;
}

/* ------------------------------------------------------------------------ */
/* MCU transport                                                            */
/* ------------------------------------------------------------------------ */

uint8_t Device::next_seq() {
  mcu_seq = static_cast<uint8_t>((mcu_seq + 1) & 0x0fu);
  if (mcu_seq == 0) mcu_seq = 1;
  return mcu_seq;
}

bool Device::mcu_send(const McuCmd &cmd_in, const void *payload, uint32_t len, bool wait_rsp,
                      uint8_t *rsp, uint32_t rsp_cap, uint32_t *rsp_len, uint32_t timeout_ms) {
  McuCmd cmd = cmd_in;
  cmd.seq = next_seq();

  const uint32_t total = mcu_encode(cmd, payload, len, scratch_cmd, kCmdBufBytes);
  if (total == 0) {
    stats.mcu_failed++;
    return false;
  }
  if (!ring_tx_push(hal, tx_mcu, scratch_cmd, total, true)) {
    stats.mcu_failed++;
    return false;
  }
  stats.mcu_sent++;
  if (!wait_rsp) return true;

  if (!mcu_wait_response(cmd.seq, rsp, rsp_cap, rsp_len, timeout_ms)) {
    stats.mcu_failed++;
    return false;
  }
  return true;
}

bool Device::mcu_wait_response(uint8_t seq, uint8_t *rsp, uint32_t cap, uint32_t *out_len,
                              uint32_t timeout_ms) {
  const uint64_t deadline = hal.now_us() + static_cast<uint64_t>(timeout_ms) * 1000ull;
  for (;;) {
    /* Before the RAM firmware runs, responses come back on RX ring 0; after it,
     * on ring 4. Try both, in that order, like the reference driver. */
    uint32_t len = 0;
    if (ring_rx_pop(hal, rx_mcu, scratch_mcu, MT79_DMA_PAGE, &len) ||
        ring_rx_pop(hal, rx_mcu_wa, scratch_mcu, MT79_DMA_PAGE, &len)) {
      if (mcu_rsp_seq(scratch_mcu, len) == seq) {
        const uint32_t copy = (len < cap) ? len : cap;
        if (rsp != nullptr && copy > 0) memcpy(rsp, scratch_mcu, copy);
        if (out_len) *out_len = copy;
        return true;
      }
      continue; /* an async event, not our answer */
    }
    if (hal.now_us() >= deadline) return false;
    hal.sleep_ms(1);
  }
}

bool Device::mcu_send_uni(uint16_t cid, const void *payload, uint32_t len, Str *err) {
  McuCmd cmd{};
  cmd.uni = true;
  cmd.uni_cid = cid;
  cmd.set_query = MCU_Q_SET;

  uint8_t rsp[256];
  uint32_t rsp_len = 0;
  if (!mcu_send(cmd, payload, len, true, rsp, sizeof(rsp), &rsp_len, kMcuTimeoutMs)) {
    if (err) {
      err->reset();
      err->add("UNI cmd ");
      err->hex(cid, 2);
      err->add(" got no response");
    }
    return false;
  }

  uint32_t status = 0;
  if (!mcu_uni_status(rsp, rsp_len, cid, &status)) {
    if (err) {
      err->reset();
      err->add("UNI cmd ");
      err->hex(cid, 2);
      err->add(" status=");
      err->hex(status);
    }
    return false;
  }
  return true;
}

/* ------------------------------------------------------------------------ */
/* Firmware download                                                        */
/* ------------------------------------------------------------------------ */

int Device::patch_sem_ctrl(bool get) {
  McuPatchSem req{};
  req.op = get ? PATCH_SEM_GET : PATCH_SEM_RELEASE;

  McuCmd cmd{};
  cmd.cid = MCU_CMD_PATCH_SEM_CONTROL;
  cmd.set_query = MCU_Q_NA;

  uint8_t rsp[128];
  uint32_t rsp_len = 0;
  if (!mcu_send(cmd, &req, sizeof(req), true, rsp, sizeof(rsp), &rsp_len, kMcuTimeoutMs)) return -1;
  if (rsp_len < sizeof(Mt79McuRxd) - 4 + 1) return -1;
  return rsp[sizeof(Mt79McuRxd) - 4];
}

bool Device::mcu_download_start(uint32_t addr, uint32_t len, uint32_t mode) {
  const McuInitDownload req = mcu_make_init_download(addr, len, mode);

  McuCmd cmd{};
  cmd.cid = mcu_download_cid(addr);
  cmd.set_query = MCU_Q_NA;
  return mcu_send(cmd, &req, sizeof(req), true, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_patch_finish() {
  McuPatchFinish req{};
  req.check_crc = 0;

  McuCmd cmd{};
  cmd.cid = MCU_CMD_PATCH_FINISH_REQ;
  cmd.set_query = MCU_Q_NA;

  uint8_t rsp[128];
  uint32_t rsp_len = 0;
  return mcu_send(cmd, &req, sizeof(req), true, rsp, sizeof(rsp), &rsp_len, kMcuTimeoutMs);
}

bool Device::mcu_fw_start(uint32_t option, uint32_t addr) {
  const McuFwStart req = mcu_make_fw_start(option, addr);

  McuCmd cmd{};
  cmd.cid = MCU_CMD_FW_START_REQ;
  cmd.set_query = MCU_Q_NA;
  return mcu_send(cmd, &req, sizeof(req), true, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_scatter(const uint8_t *data, uint32_t len, Str *err) {
  constexpr uint32_t kChunk = MT79_DMA_PAGE;
  uint32_t off = 0;
  while (off < len) {
    const uint32_t n = ((len - off) < kChunk) ? (len - off) : kChunk;
    if (!ring_tx_push(hal, tx_fwdl, data + off, n, true)) {
      if (err) {
        err->reset();
        err->add("firmware scatter failed at offset ");
        err->dec(off);
        err->add("/");
        err->dec(len);
      }
      return false;
    }
    off += n;
  }
  return true;
}

bool Device::load_patch(const FwImage &fw, Str *err) {
  const int sem = patch_sem_ctrl(true);
  if (sem == PATCH_IS_DL) {
    Str s;
    s.add("ROM patch already resident, skipping download");
    report(this, kTagFw, s);
    return true;
  }
  if (sem != PATCH_NOT_DL_SEM_SUCCESS) {
    if (err) {
      err->reset();
      err->add("patch semaphore not granted (status ");
      err->dec(static_cast<uint64_t>(sem));
      err->add(")");
    }
    return false;
  }

  bool ok = true;
  const uint32_t n = fw_patch_region_count(fw, err);
  if (n == 0) {
    ok = false;
  } else {
    Str s;
    s.add("downloading ROM patch, ");
    s.dec(n);
    s.add(" regions");
    report(this, kTagFw, s);
  }

  for (uint32_t i = 0; ok && i < n; i++) {
    FwRegion r{};
    if (!fw_patch_region(fw, i, &r, err)) {
      ok = false;
      break;
    }
    if (!mcu_download_start(r.addr, r.len, r.mode)) {
      set_err(err, "patch download start failed");
      ok = false;
      break;
    }
    if (!mcu_scatter(fw.data + r.offset, r.len, err)) {
      ok = false;
      break;
    }
  }

  if (ok && !mcu_patch_finish()) {
    set_err(err, "patch finish failed");
    ok = false;
  }

  const int rel = patch_sem_ctrl(false);
  if (rel != PATCH_REL_SEM_SUCCESS && ok) {
    if (err) {
      err->reset();
      err->add("patch semaphore release failed (status ");
      err->dec(static_cast<uint64_t>(rel));
      err->add(")");
    }
    return false;
  }
  return ok;
}

bool Device::load_ram(const FwImage &fw, Str *err) {
  const uint32_t n = fw_ram_region_count(fw, err);
  if (n == 0) return false;

  Str s;
  s.add("downloading RAM firmware, ");
  s.dec(n);
  s.add(" regions, image ");
  s.dec(fw.len);
  s.add(" bytes");
  report(this, kTagFw, s);

  uint32_t override_addr = 0;
  uint32_t option = 0;

  for (uint32_t i = 0; i < n; i++) {
    FwRegion r{};
    if (!fw_ram_region(fw, i, &r, err)) return false;
    if (!r.download) continue;
    if (r.override_addr) override_addr = r.addr;

    if (!mcu_download_start(r.addr, r.len, r.mode)) {
      if (err) {
        err->reset();
        err->add("RAM download start failed for region ");
        err->dec(i);
      }
      return false;
    }
    if (!mcu_scatter(fw.data + r.offset, r.len, err)) return false;
  }

  if (override_addr != 0) option |= FW_START_OVERRIDE;
  if (!mcu_fw_start(option, override_addr)) {
    set_err(err, "RAM firmware start failed");
    return false;
  }
  return true;
}

bool Device::load_firmware(const OpenParams &params, Str *err) {
  /* mt7921e_mcu_init(): release the ROM's LPCTL latch, put the debug block in
   * normal mode and keep the link out of L0s while we own the radio. */
  wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
  hal.sleep_ms(20);
  wr(MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE);
  set_bits(MT_PCIE_MAC_PM, MT_PCIE_MAC_PM_L0S_DIS);

  const uint32_t misc = rr(MT_CONN_ON_MISC);
  if ((misc & MT_TOP_MISC2_FW_N9_ON) != 0) {
    /* A previous firmware is still running: restart the download engine. */
    McuNicPower power{};
    power.power_mode = 1;
    McuCmd cmd{};
    cmd.cid = MCU_CMD_NIC_POWER_CTRL;
    cmd.set_query = MCU_Q_NA;
    (void)mcu_send(cmd, &power, sizeof(power), false, nullptr, 0, nullptr, kMcuTimeoutMs);
    if (!poll_reg(MT_CONN_ON_MISC, MT_TOP_MISC_FW_STATE, MT_TOP_MISC2_FW_PWR_ON, 1000)) {
      Str s;
      s.add("still waiting for FW power-on, MISC=");
      s.hex(rr(MT_CONN_ON_MISC));
      report(this, kTagFw, s);
    }
  } else if (verbose) {
    Str s;
    s.add("ROM ready, MISC=");
    s.hex(misc);
    report(this, kTagFw, s);
  }

  if (params.patch.data == nullptr || params.ram.data == nullptr) {
    set_err(err, "firmware images were not supplied");
    return false;
  }

  if (!load_patch(params.patch, err)) return false;
  if (!load_ram(params.ram, err)) return false;

  if (!poll_reg(MT_CONN_ON_MISC, MT_TOP_MISC2_FW_N9_RDY, MT_TOP_MISC2_FW_N9_RDY, 1500)) {
    if (err) {
      err->reset();
      err->add("timeout waiting for FW N9 ready (MISC=");
      err->hex(rr(MT_CONN_ON_MISC));
      err->add(")");
    }
    return false;
  }

  /* If LPCTL latched OWN_SYNC while the firmware booted, ask it to drop the bit. */
  if ((rr(MT_CONN_ON_LPCTL) & PCIE_LPCR_HOST_OWN_SYNC) != 0) {
    wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
    (void)poll_reg(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_OWN_SYNC, 0, 200);
  }

  fw_loaded = true;
  Str s;
  s.add("firmware running, MISC=");
  s.hex(rr(MT_CONN_ON_MISC));
  report(this, kTagFw, s);
  return true;
}

/* ------------------------------------------------------------------------ */
/* MAC init                                                                 */
/* ------------------------------------------------------------------------ */

bool Device::mcu_set_eeprom() {
  McuEfuseBufferMode req{};
  req.buffer_mode = 0; /* EE_MODE_EFUSE */
  req.format = 0;      /* EE_FORMAT_WHOLE */

  McuCmd cmd{};
  cmd.cid = MCU_CMD_EXT_CID;
  cmd.ext_cid = MCU_EXT_CMD_EFUSE_BUFFER_MODE;
  cmd.set_query = MCU_Q_SET;
  return mcu_send(cmd, &req, sizeof(req), true, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_set_mac_enable() {
  McuMacEnable req{};
  req.enable = 1;
  req.band = 0;

  McuCmd cmd{};
  cmd.cid = MCU_CMD_EXT_CID;
  cmd.ext_cid = MCU_EXT_CMD_MAC_INIT_CTRL;
  cmd.set_query = MCU_Q_SET;
  return mcu_send(cmd, &req, sizeof(req), true, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_set_chan_domain() {
  const char alpha2[2] = {'U', 'S'};
  const uint32_t len = mcu_chan_domain(scratch_cmd, kCmdBufBytes, alpha2, 0 /* 20/40 */,
                                       3 /* 20/40/80/160 */, kChan2g,
                                       sizeof(kChan2g), kChan5g, sizeof(kChan5g));
  if (len == 0) return false;

  McuCmd cmd{};
  cmd.cid = MCU_CE_CMD_SET_CHAN_DOMAIN;
  cmd.set_query = MCU_Q_SET;
  return mcu_send(cmd, scratch_cmd, len, false, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_rx_filter() {
  const McuRxFilter req = mcu_make_rx_filter();
  McuCmd cmd{};
  cmd.cid = MCU_CE_CMD_SET_RX_FILTER;
  cmd.set_query = MCU_Q_SET;
  return mcu_send(cmd, &req, sizeof(req), false, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_set_sniffer(bool enable) {
  const McuSnifferEnable req = mcu_make_sniffer_enable(enable);
  McuCmd cmd{};
  cmd.uni = true;
  cmd.uni_cid = MCU_UNI_CMD_SNIFFER;
  cmd.set_query = MCU_Q_SET;
  if (!mcu_send(cmd, &req, sizeof(req), true, nullptr, 0, nullptr, kMcuTimeoutMs)) return false;
  sniffer_on = enable;
  return true;
}

bool Device::mcu_config_sniffer(uint8_t ch, uint16_t width) {
  const McuSnifferConfig req = mcu_make_sniffer_config(ch, width);
  McuCmd cmd{};
  cmd.uni = true;
  cmd.uni_cid = MCU_UNI_CMD_SNIFFER;
  cmd.set_query = MCU_Q_SET;
  return mcu_send(cmd, &req, sizeof(req), true, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mcu_rxfilter_bitop(uint8_t bit_op, uint32_t bit_map) {
  McuRxFilter req{};
  req.mode = 2; /* bitmap update, matching mt7921_mcu_set_rxfilter() */
  req.fif = 0;
  req.bit_map = bit_map;
  req.bit_op = bit_op;
  McuCmd cmd{};
  cmd.cid = MCU_CE_CMD_SET_RX_FILTER;
  cmd.set_query = MCU_Q_SET;
  return mcu_send(cmd, &req, sizeof(req), false, nullptr, 0, nullptr, kMcuTimeoutMs);
}

bool Device::mac_init(Str *err) {
  if (!mcu_set_eeprom()) {
    set_err(err, "MCU efuse buffer mode failed");
    return false;
  }
  if (!mcu_set_mac_enable()) {
    set_err(err, "MCU MAC init ctrl failed");
    return false;
  }
  (void)mcu_set_chan_domain();

  /* MAX_RX_LEN is in 8-byte units: 1536 * 8 = 12 KiB. The host still only hands
   * the WFDMA 4 KiB pages, so larger records arrive as descriptor chains. */
  rmw(MT_MDP_DCR1, MT_MDP_DCR1_MAX_RX_LEN, field_prep(MT_MDP_DCR1_MAX_RX_LEN, 1536));
  /* Keep raw 802.11: no hardware de-A-MSDU, no Ethernet header translation. */
  clear_bits(MT_MDP_DCR0, MT_MDP_DCR0_DAMSDU_EN | MT_MDP_DCR0_RX_HDR_TRANS_EN);

  rmw(MT_DMA_DCR0_BAND0, MT_DMA_DCR0_MAX_RX_LEN, field_prep(MT_DMA_DCR0_MAX_RX_LEN, 1536));
  clear_bits(MT_DMA_DCR0_BAND0, MT_DMA_DCR0_RXD_G5_EN);
  set_bits(0x820ed004u, bit(8) | bit(9)); /* MIB TX/RX airtime counters */

  clear_bits(MT_ARB_SCR_BAND0, MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);

  wr(MT_WF_RFCR_BAND0, MT_WF_RFCR_DROP_FCSFAIL | MT_WF_RFCR_DROP_VERSION | MT_WF_RFCR_DROP_CTS |
                           MT_WF_RFCR_DROP_RTS | MT_WF_RFCR_DROP_CTL_RSV |
                           MT_WF_RFCR_DROP_NDPA | MT_WF_RFCR_DROP_UNWANTED_CTL);
  wr(MT_WF_RFCR1_BAND0, MT_WF_RFCR1_DROP_ACK | MT_WF_RFCR1_DROP_BF_POLL | MT_WF_RFCR1_DROP_BA |
                            MT_WF_RFCR1_DROP_CFEND | MT_WF_RFCR1_DROP_CFACK);
  return true;
}

/* ------------------------------------------------------------------------ */
/* Address / channel / BSS registration                                     */
/* ------------------------------------------------------------------------ */

bool Device::set_address(const uint8_t new_mac[6], Str *err) {
  memcpy(mac, new_mac, 6);

  const McuDevInfoActive dev = mcu_make_dev_info(mac);
  if (!mcu_send_uni(MCU_UNI_CMD_DEV_INFO_UPDATE, &dev, sizeof(dev), err)) return false;

  /* BSS 0: AWDL's shared BSSID, full PHY bitmap, QoS enabled. */
  static const uint8_t kAwdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
  const uint8_t bss_ch = (channel == 0) ? 149 : channel;
  const McuBssBasicQbss bss_info = mcu_make_bss_basic(bss_ch, kAwdlBssid);
  if (!mcu_send_uni(MCU_UNI_CMD_BSS_INFO_UPDATE, &bss_info, sizeof(bss_info), err)) return false;

  const McuBssRlm rlm = mcu_make_bss_rlm(bss_ch, width_mhz);
  if (!mcu_send_uni(MCU_UNI_CMD_BSS_INFO_UPDATE, &rlm, sizeof(rlm), err)) return false;

  /* Broadcast STA record at index 0: without it the LMAC has no peer context
   * and silently drops everything we hand it. */
  const McuStaRecBasic bcast = mcu_make_sta_rec_broadcast();
  if (!mcu_send_uni(MCU_UNI_CMD_STA_REC_UPDATE, &bcast, sizeof(bcast), err)) {
    if (err) {
      err->reset();
      err->add("STA_REC_UPDATE (broadcast) failed");
    }
    return false;
  }

  const McuEdca edca = mcu_make_edca();
  McuCmd cmd{};
  cmd.cid = MCU_CE_CMD_SET_EDCA_PARMS;
  cmd.set_query = MCU_Q_SET;
  (void)mcu_send(cmd, &edca, sizeof(edca), false, nullptr, 0, nullptr, kMcuTimeoutMs);

  mac_set = true;

  Str s;
  s.add("address ");
  s.mac(mac);
  s.add(" BSSID 00:25:00:ff:94:73 channel ");
  s.dec(bss_ch);
  report(this, kTagMac, s);
  return true;
}

bool Device::set_channel(uint8_t ch, uint16_t width, Str *err) {
  if (ch <= 14) width = 20;
  const bool band_change = !rx_path_set || ((ch <= 14) != (channel <= 14));

  if (band_change) {
    const McuChanInfo rx = mcu_make_chan_info(ch, width, true);
    McuCmd cmd{};
    cmd.cid = MCU_CMD_EXT_CID;
    cmd.ext_cid = MCU_EXT_CMD_SET_RX_PATH;
    cmd.set_query = MCU_Q_SET;
    if (!mcu_send(cmd, &rx, sizeof(rx), true, nullptr, 0, nullptr, kMcuTimeoutMs)) {
      set_err(err, "SET_RX_PATH failed");
      return false;
    }
  }

  {
    const McuChanInfo sw = mcu_make_chan_info(ch, width, false);
    McuCmd cmd{};
    cmd.cid = MCU_CMD_EXT_CID;
    cmd.ext_cid = MCU_EXT_CMD_CHANNEL_SWITCH;
    cmd.set_query = MCU_Q_SET;
    if (!mcu_send(cmd, &sw, sizeof(sw), true, nullptr, 0, nullptr, kMcuTimeoutMs)) {
      set_err(err, "CHANNEL_SWITCH failed");
      return false;
    }
  }

  if (!rx_path_set) {
    (void)mcu_rx_filter();
    rx_path_set = true;
  }

  /* Keep beacon/probe reception from other BSSes open; the firmware filter above
   * and this register write both have to agree or scans come back empty. */
  wr(MT_WF_RFCR_BAND0, MT_WF_RFCR_DROP_FCSFAIL | MT_WF_RFCR_DROP_VERSION | MT_WF_RFCR_DROP_CTS |
                           MT_WF_RFCR_DROP_RTS | MT_WF_RFCR_DROP_CTL_RSV |
                           MT_WF_RFCR_DROP_NDPA | MT_WF_RFCR_DROP_UNWANTED_CTL);

  if (sniffer_on) (void)mcu_config_sniffer(ch, width);

  channel = ch;
  width_mhz = width;
  if (mac_set) {
    const McuBssRlm rlm = mcu_make_bss_rlm(ch, width);
    (void)mcu_send_uni(MCU_UNI_CMD_BSS_INFO_UPDATE, &rlm, sizeof(rlm), err);
  }

  if (verbose) {
    Str s;
    s.add("tuned to ch ");
    s.dec(ch);
    s.add(" (");
    s.dec(width);
    s.add(" MHz) RFCR=");
    s.hex(rr(MT_WF_RFCR_BAND0));
    s.add(" ARB=");
    s.hex(rr(MT_ARB_SCR_BAND0));
    report(this, kTagMac, s);
  }
  return true;
}

/* ------------------------------------------------------------------------ */
/* Data path                                                                */
/* ------------------------------------------------------------------------ */

bool Device::transmit(const uint8_t *frame, uint32_t len, const TxParams &params) {
  return transmit_ex(frame, len, params, 0);
}

bool Device::transmit_ex(const uint8_t *frame, uint32_t len, const TxParams &params,
                         uint32_t wlan_idx) {
  if (!dma_running || frame == nullptr || len < 16 || len > MT_TXD_LEN_MASK || len > MT79_DMA_PAGE) {
    stats.tx_drop++;
    return false;
  }

  ring_tx_reclaim(hal, tx_data);
  const uint32_t next = (tx_data.head + 1) % tx_data.count;
  if (next == tx_data.tail) {
    stats.tx_full++;
    return false;
  }

  const uint32_t idx = tx_data.head;
  memcpy(tx_data.bufs[idx].va, frame, len);

  uint8_t *wi = static_cast<uint8_t *>(tx_data.txwi[idx].va);
  memset(wi, 0, MT_TXD_SIZE + MT_HW_TXP_SIZE);
  tx_build_txd(wi, frame, len, params, wlan_idx);

  if (tx_token < 128u || tx_token >= 8191u) tx_token = 128u;
  else tx_token++;
  tx_build_txp(wi + MT_TXD_SIZE, static_cast<uint32_t>(tx_data.bufs[idx].pa), len, tx_token);

  if (!ring_tx_push_chain(hal, tx_data, tx_data.txwi[idx], MT_TXD_SIZE + MT_HW_TXP_SIZE)) {
    stats.tx_full++;
    return false;
  }
  stats.tx_ok++;
  return true;
}

bool Device::send_probe_request() {
  uint8_t frame[64];
  memset(frame, 0, sizeof(frame));

  frame[0] = 0x40; /* management, probe request */
  frame[1] = 0x00;
  memset(frame + 4, 0xff, 6);  /* DA broadcast */
  memcpy(frame + 10, mac, 6);  /* SA */
  memset(frame + 16, 0xff, 6); /* BSSID broadcast */
  uint32_t n = 24;
  frame[n++] = 0; /* SSID: wildcard */
  frame[n++] = 0;
  frame[n++] = 1; /* supported rates */
  frame[n++] = 4;
  frame[n++] = 0x82; /* 1 Mb */
  frame[n++] = 0x84; /* 2 Mb */
  frame[n++] = 0x8b; /* 5.5 Mb */
  frame[n++] = 0x96; /* 11 Mb */
  frame[n++] = 50; /* extended supported rates */
  frame[n++] = 4;
  frame[n++] = 0x0c; /* 6 Mb */
  frame[n++] = 0x12; /* 9 Mb */
  frame[n++] = 0x18; /* 12 Mb */
  frame[n++] = 0x24; /* 18 Mb */
  frame[n++] = 3; /* DS parameter set */
  frame[n++] = 1;
  frame[n++] = channel;

  TxParams p{};
  p.rate_mbps = 6;

  Str s;
  s.add("probe request on ch ");
  s.dec(channel);
  log_line(hal, kTagMac, s);
  return transmit(frame, n, p);
}

void Device::drain_mcu_async() {
  /* Async events (TX_FREE, TXS, MCU notifications) are drained so the ring never
   * fills up; this milestone does not act on them yet. */
  uint32_t len = 0;
  int drained = 0;
  while (ring_rx_pop(hal, rx_mcu, scratch_mcu, MT79_DMA_PAGE, &len)) {
    if (++drained >= 32) break;
  }
}

size_t Device::drain_rx_ring(Ring &ring, RxSink sink, void *sink_ctx) {
  size_t count_frames = 0;
  uint32_t len = 0;
  for (int budget = 0; budget < 128; budget++) {
    if (!ring_rx_pop(hal, ring, scratch_rx, MT79_MAX_RX_LEN, &len)) break;

    RxFrame f{};
    if (!rx_parse(scratch_rx, len, &f, channel)) {
      stats.rx_bad++;
      continue;
    }

    /* MCU status/notification records share the RX rings with data frames.
     * Counting them as frames made the first run look like it was receiving
     * traffic when it was only hearing the firmware talk to itself. */
    if (f.mcu_event) {
      stats.rx_mcu_events++;
      continue;
    }

    if (dumps_done == 0) {
      /* Keep the raw bytes where the host can read them: the kernel log rolls
       * over, and interpreting an RXD layout from a stale dmesg is guesswork. */
      dumps_done++;
      dump_total = len;
      uint32_t p = 0;
      for (uint32_t i = 0; i < 28 && i < len && p + 3 < sizeof(rxd_hex); i++, p += 3) {
        const char *hexd = "0123456789abcdef";
        rxd_hex[p] = hexd[(scratch_rx[i] >> 4) & 0xf];
        rxd_hex[p + 1] = hexd[scratch_rx[i] & 0xf];
        rxd_hex[p + 2] = ' ';
      }
      rxd_hex[p] = '\0';

      p = 0;
      for (uint32_t i = 0; i < 24 && i < f.len && p + 3 < sizeof(frm_hex); i++, p += 3) {
        const char *hexd = "0123456789abcdef";
        frm_hex[p] = hexd[(f.data[i] >> 4) & 0xf];
        frm_hex[p + 1] = hexd[f.data[i] & 0xf];
        frm_hex[p + 2] = ' ';
      }
      frm_hex[p] = '\0';
    }

    /* If the frame start is misaligned, the beacon FC (80 00) still sits
     * somewhere near the front of the record. Histogram its offset. */
    for (uint32_t i = 0; i + 1 < 40 && i + 1 < f.len; i++) {
      if (f.data[i] == 0x80u && f.data[i + 1] == 0x00u) {
        bcn_fc_off[i]++;
        break;
      }
    }

    stats.rx_ok++;
    last_fc0 = f.data[0];
    last_fc1 = f.data[1];
    last_len = static_cast<uint16_t>(f.len);
    last_dbm = f.dbm;
    last_ch = f.channel;

    const uint8_t ftype = static_cast<uint8_t>((f.data[0] & 0x0cu));
    if (ftype == 0x00u) {
      stats.rx_mgmt++;
      mgmt_sub[(f.data[0] >> 4) & 0xf]++;
    }
    else if (ftype == 0x08u) stats.rx_data_frames++;
    else stats.rx_ctrl++;

    /* Management frame, subtype 8 = beacon, 5 = probe response: both carry the
     * SSID/DS/RSN elements a scan result needs. */
    const bool is_beacon =
        f.len >= 24 && (f.data[0] & 0xfcu) == 0x80u && (f.data[0] >> 4) == 0x08u;
    const bool is_probe_resp =
        f.len >= 24 && (f.data[0] & 0xfcu) == 0x80u && (f.data[0] >> 4) == 0x05u;
    if (is_beacon || is_probe_resp) learn_bss(f);

    /* Association exchanges and data for our own interface. */
    if (ftype == 0x00u && !is_beacon && !is_probe_resp) sta_on_mgmt(f);
    if (f.mcu_event == false && ftype == 0x08u) (void)sta_on_data(f, sink8023, sink8023_ctx);

    if (is_beacon) {
      stats.rx_beacons++;
      if (scan.active) {
        if (scan.index < scan.count) scan.entries[scan.index].beacons++;
        /* A full survey keeps sweeping; a parking scan stops at the first one. */
        if (!scan.full && scan.found_channel == 0) scan.found_channel = f.channel;
      }
    }

    if (scan.active && scan.index < scan.count) scan.entries[scan.index].frames++;

    if (f.len > stats.rx_max_len) stats.rx_max_len = f.len;
    if (sink != nullptr) sink(sink_ctx, f);
    count_frames++;
  }
  return count_frames;
}

/* ---- BSS table ---------------------------------------------------------- */

void Device::learn_bss(const RxFrame &f) {
  if (f.len < 24 + 12 + 2) return;

  const uint8_t *bssid = f.data + 16;
  const uint32_t ie_ofs = 24 + 12; /* MAC header + fixed parameters */
  if (f.len < ie_ofs + 2) return;

  /* Find or allocate the entry first: only learned frames update an entry. */
  BssEntry *slot = nullptr;
  for (uint32_t i = 0; i < bss.count; i++) {
    if (memcmp(bss.entries[i].bssid, bssid, 6) == 0) {
      slot = &bss.entries[i];
      break;
    }
  }
  if (slot == nullptr) {
    if (bss.count >= MT79_MAX_BSS) return;
    slot = &bss.entries[bss.count++];
    memset(slot, 0, sizeof(*slot));
    memcpy(slot->bssid, bssid, 6);
    slot->rssi = -127;
  }

  slot->beacons++;
  slot->rssi = f.dbm;
  slot->capability = static_cast<uint16_t>(f.data[24] | (f.data[25] << 8));

  uint32_t p = ie_ofs;
  while (p + 2 <= f.len) {
    const uint8_t id = f.data[p];
    const uint8_t len = f.data[p + 1];
    if (p + 2 + len > f.len) break;
    const uint8_t *ie = f.data + p + 2;

    if (id == 0) { /* SSID */
      const uint32_t n = (len > 32) ? 32 : len;
      memcpy(slot->ssid, ie, n);
      slot->ssid[n] = '\0';
      slot->ssid_len = static_cast<uint8_t>(n);
    } else if (id == 3 && len >= 1) { /* DS parameter: primary channel */
      slot->channel = ie[0];
    } else if (id == 48 || id == 221) { /* RSN, or vendor WPA */
      if (id == 48) slot->privacy = true;
    }
    p += 2 + len;
  }

  if (slot->channel == 0) slot->channel = f.channel;
}

/* ---- channel sweep ------------------------------------------------------ */

void Device::begin_scan(uint32_t dwell_ms, bool full) {
  static const uint8_t kChannels[] = {36, 40, 44, 48, 149, 153, 157, 161, 6, 1, 11};
  static const uint32_t kCount = sizeof(kChannels);

  scan = ScanState{};
  scan.full = full;
  scan.home_ch = channel;
  scan.home_width = width_mhz;
  scan.count = (kCount < MT79_MAX_SCAN_CHANNELS) ? kCount : MT79_MAX_SCAN_CHANNELS;
  scan.dwell_ms = (dwell_ms == 0) ? 400u : dwell_ms;
  for (uint32_t i = 0; i < scan.count; i++) scan.entries[i].channel = kChannels[i];

  Str s;
  s.add(full ? "full scan on " : "scan start on ");
  s.dec(scan.count);
  s.add(" channels, ");
  s.dec(scan.dwell_ms);
  s.add(" ms each");
  log_line(hal, kTagMac, s);

  Str err;
  if (!set_channel(kChannels[0], 20, &err)) return;

  scan.active = true;
  scan.index = 0;
  scan.sweeps = 0;
  scan.next_hop_us = hal.now_us() + static_cast<uint64_t>(scan.dwell_ms) * 1000ull;
}

void Device::clear_rx_filters() {
  McuRxFilter req{};
  req.mode = 1;
  req.fif = 0; /* no filter bits at all */
  McuCmd cmd{};
  cmd.cid = MCU_CE_CMD_SET_RX_FILTER;
  cmd.set_query = MCU_Q_SET;
  (void)mcu_send(cmd, &req, sizeof(req), false, nullptr, 0, nullptr, kMcuTimeoutMs);

  /* Also open the LMAC receive filter completely, including FCS-fail frames. */
  wr(MT_WF_RFCR_BAND0, 0);
  wr(MT_WF_RFCR1_BAND0, 0);

  diag_unfiltered = true;
  Str s;
  s.add("diagnostic: RX filters cleared (MCU fif=0, RFCR=0), still parked");
  log_line(hal, kTagMac, s);
}

void Device::apply_rx_filters() {
  (void)mcu_rx_filter();
  const uint32_t rfcr = MT_WF_RFCR_DROP_FCSFAIL | MT_WF_RFCR_DROP_VERSION | MT_WF_RFCR_DROP_CTS |
                        MT_WF_RFCR_DROP_RTS | MT_WF_RFCR_DROP_CTL_RSV | MT_WF_RFCR_DROP_NDPA |
                        MT_WF_RFCR_DROP_UNWANTED_CTL;
  wr(MT_WF_RFCR_BAND0, rfcr);
  wr(MT_WF_RFCR1_BAND0, MT_WF_RFCR1_DROP_ACK | MT_WF_RFCR1_DROP_BF_POLL | MT_WF_RFCR1_DROP_BA |
                            MT_WF_RFCR1_DROP_CFEND | MT_WF_RFCR1_DROP_CFACK);
  diag_unfiltered = false;
}

void Device::scan_tick() {
  if (!scan.active) return;

  const uint64_t now = hal.now_us();
  Str err;

  if (!scan.full && scan.found_channel != 0) {
    /* Beacons seen: stop sweeping and sit on that channel at full width. */
    scan.active = false;
    scan.done = true;
    (void)set_channel(scan.found_channel, (scan.found_channel <= 14) ? 20 : 80, &err);
    Str s;
    s.add("scan done, parked on channel ");
    s.dec(scan.found_channel);
    log_line(hal, kTagMac, s);
    return;
  }

  if (now < scan.next_hop_us) return;

  scan.index++;
  if (scan.index >= scan.count) {
    scan.index = 0;
    scan.sweeps++;
  }

  const uint32_t kMaxSweeps = scan.full ? 1u : 3u;
  if (scan.sweeps >= kMaxSweeps) {
    if (scan.full) {
      /* Survey finished: go back to the channel we were serving on so RX and
       * any pending TX resume where they were. */
      scan.active = false;
      scan.done = true;
      (void)set_channel(scan.home_ch, scan.home_width, &err);
      Str done;
      done.add("full scan done, back on ch ");
      done.dec(scan.home_ch);
      done.add(", ");
      done.dec(bss.count);
      done.add(" BSS known");
      log_line(hal, kTagMac, done);
      return;
    }

    /* Three full sweeps with no beacon: park on the channel with the most
     * frames (could be probe responses) or fall back to the default. */
    uint32_t best_frames = 0;
    uint8_t best_ch = 0;
    Str summary;
    for (uint32_t i = 0; i < scan.count; i++) {
      summary.dec(scan.entries[i].channel);
      summary.add(":");
      summary.dec(scan.entries[i].frames);
      summary.add("/");
      summary.dec(scan.entries[i].beacons);
      summary.add(" ");
      if (scan.entries[i].frames > best_frames) {
        best_frames = scan.entries[i].frames;
        best_ch = scan.entries[i].channel;
      }
    }
    scan.active = false;
    scan.done = true;
    log_line(hal, kTagMac, summary);

    /* No beacon in three sweeps. Snapshot, then drop every RX filter and park:
     * if management frames show up now, the filters were the problem. */
    mgmt_at_scan_end = stats.rx_mgmt;
    beacons_at_scan_end = stats.rx_beacons;
    if (!diag_unfiltered) clear_rx_filters();
    if (best_ch != 0) {
      scan.found_channel = best_ch;
      (void)set_channel(best_ch, (best_ch <= 14) ? 20 : 80, &err);
    } else {
      (void)set_channel(channel, width_mhz, &err);
    }
    return;
  }

  (void)set_channel(scan.entries[scan.index].channel, 20, &err);
  scan.next_hop_us = now + static_cast<uint64_t>(scan.dwell_ms) * 1000ull;
}

uint32_t Device::poll(RxSink sink, void *sink_ctx) {
  if (!dma_running) return 0;

  scan_tick();
  sta_tick();
  drain_mcu_async();
  ring_tx_reclaim(hal, tx_data);

  uint32_t n = static_cast<uint32_t>(drain_rx_ring(rx_data, sink, sink_ctx));
  n += static_cast<uint32_t>(drain_rx_ring(rx_mcu_wa, sink, sink_ctx));
  if (n > 0) stats.fw_rx_runs++;
  return n;
}

/* ------------------------------------------------------------------------ */
/* Lifecycle                                                                */
/* ------------------------------------------------------------------------ */

bool Device::boot(const OpenParams &params, Str *err) {
  verbose = params.verbose;
  channel = params.channel;
  width_mhz = params.width_mhz;

  if (!probe(err)) return false;
  if (!wfsys_reset(err)) return false;
  if (!driver_own(err)) return false;
  if (!dma_init(err)) return false;
  if (!load_firmware(params, err)) return false;
  if (!mac_init(err)) return false;

  uint8_t local_mac[6];
  if (params.mac != nullptr) {
    memcpy(local_mac, params.mac, 6);
  } else {
    /* Stable locally administered address derived from the chip identity. */
    local_mac[0] = 0x02;
    local_mac[1] = 0x79;
    local_mac[2] = static_cast<uint8_t>(chip_id >> 8);
    local_mac[3] = static_cast<uint8_t>(chip_id & 0xff);
    local_mac[4] = static_cast<uint8_t>(hw_rev);
    local_mac[5] = 0x01;
  }

  /* Enter sniffer mode: without it the firmware never forwards management
   * frames, and beacons are management frames. */
  if (mcu_set_sniffer(true)) {
    /* MT7921_FIF_BIT_CLR | MT_WF_RFCR_DROP_OTHER_BEACON */
    (void)mcu_rxfilter_bitop(0x2, MT_WF_RFCR_DROP_OTHER_BEACON);
    Str s;
    s.add("sniffer mode on, DROP_OTHER_BEACON cleared");
    log_line(hal, kTagMac, s);
  } else if (err != nullptr) {
    Str s;
    s.add("WARNING: sniffer mode rejected by firmware");
    log_line(hal, kTagMac, s);
  }

  if (!set_address(local_mac, err)) return false;
  if (!set_channel(channel, width_mhz, err)) return false;

  if (params.scan) begin_scan(params.scan_dwell_ms);

  Str s;
  s.add("bring-up complete: chip=");
  s.hex(chip_id, 4);
  s.add(" channel=");
  s.dec(channel);
  s.add("/");
  s.dec(width_mhz);
  s.add("MHz");
  report(this, kTagBoot, s);
  return true;
}

void Device::shutdown() {
  if (dma_running) {
    (void)dma_disable(false, nullptr);
  }
  fw_loaded = false;
  mac_set = false;
  rx_path_set = false;
}

Device *device_create(const Hal &hal, Str *err) {
  if (hal.read32 == nullptr || hal.write32 == nullptr || hal.monotonic_us == nullptr ||
      hal.delay_us == nullptr || hal.barrier == nullptr || hal.dma_alloc == nullptr ||
      hal.alloc == nullptr) {
    set_err(err, "hal is missing required operations");
    return nullptr;
  }

  auto *dev = static_cast<Device *>(hal.alloc(hal.ctx, sizeof(Device)));
  if (dev == nullptr) {
    set_err(err, "device allocation failed");
    return nullptr;
  }
  memset(dev, 0, sizeof(Device));
  dev->hal = hal;
  dev->l1_base = 0xffffffffu;

  dev->scratch_rx = static_cast<uint8_t *>(hal.alloc(hal.ctx, MT79_MAX_RX_LEN));
  dev->scratch_mcu = static_cast<uint8_t *>(hal.alloc(hal.ctx, MT79_DMA_PAGE));
  dev->scratch_cmd = static_cast<uint8_t *>(hal.alloc(hal.ctx, kCmdBufBytes));
  if (dev->scratch_rx == nullptr || dev->scratch_mcu == nullptr || dev->scratch_cmd == nullptr) {
    set_err(err, "device scratch allocation failed");
    return nullptr;
  }
  return dev;
}

void device_destroy(Device *dev) {
  if (dev == nullptr) return;
  const Hal hal = dev->hal;
  hal.dealloc(hal.ctx, dev->scratch_rx, MT79_MAX_RX_LEN);
  hal.dealloc(hal.ctx, dev->scratch_mcu, MT79_DMA_PAGE);
  hal.dealloc(hal.ctx, dev->scratch_cmd, kCmdBufBytes);
  hal.dealloc(hal.ctx, dev, sizeof(Device));
}

} // namespace mt79
