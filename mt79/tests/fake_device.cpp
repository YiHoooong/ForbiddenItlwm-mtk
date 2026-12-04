// SPDX-License-Identifier: GPL-2.0-only
#include "fake_device.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

namespace mt79 {
namespace test {

namespace {

const uint32_t kTxBases[] = {
    MT_TX_RING_BASE + MT7921_TXQ_BAND0 * MT_RING_STRIDE,
    MT_TX_RING_BASE + MT7921_TXQ_FWDL * MT_RING_STRIDE,
    MT_TX_RING_BASE + MT7921_TXQ_MCU_WM * MT_RING_STRIDE,
};

const uint32_t kRxBases[] = {
    MT_RX_EVENT_RING_BASE,
    MT_RX_MCU_WA_RING_BASE,
    MT_RX_DATA_RING_BASE,
};

bool is_tx_base(uint32_t off, uint32_t *index) {
  for (uint32_t i = 0; i < 3; i++) {
    if (off == kTxBases[i]) {
      if (index) *index = i;
      return true;
    }
  }
  return false;
}

bool is_rx_base(uint32_t off) {
  for (uint32_t i = 0; i < 3; i++) {
    if (off == kRxBases[i]) return true;
  }
  return false;
}

inline uint32_t bar_rd32(FakeDevice *f, uint32_t off) {
  return static_cast<uint32_t>(f->bar[off]) | (static_cast<uint32_t>(f->bar[off + 1]) << 8) |
         (static_cast<uint32_t>(f->bar[off + 2]) << 16) |
         (static_cast<uint32_t>(f->bar[off + 3]) << 24);
}

inline void bar_wr32(FakeDevice *f, uint32_t off, uint32_t val) {
  f->bar[off] = static_cast<uint8_t>(val & 0xff);
  f->bar[off + 1] = static_cast<uint8_t>((val >> 8) & 0xff);
  f->bar[off + 2] = static_cast<uint8_t>((val >> 16) & 0xff);
  f->bar[off + 3] = static_cast<uint8_t>((val >> 24) & 0xff);
}

void *dma_va(FakeDevice *f, uint64_t pa) {
  for (uint32_t i = 0; i < f->dma_count; i++) {
    const FakeDevice::Dma &d = f->dma[i];
    if (pa >= d.pa && pa < d.pa + d.len) return static_cast<uint8_t *>(d.va) + (pa - d.pa);
  }
  return nullptr;
}

uint32_t phys_slot(FakeDevice *f, uint32_t addr, bool create) {
  for (uint32_t i = 0; i < f->phys_count; i++) {
    if (f->phys[i].addr == addr) return i;
  }
  if (!create || f->phys_count >= FakeDevice::kPhysRegs) return 0xffffffffu;
  const uint32_t i = f->phys_count++;
  f->phys[i].addr = addr;
  f->phys[i].val = 0;
  return i;
}

void phys_set(FakeDevice *f, uint32_t addr, uint32_t val) {
  const uint32_t i = phys_slot(f, addr, true);
  if (i != 0xffffffffu) f->phys[i].val = val;
}

/* Physical address -> BAR offset through the fixed map (CONN_INFRA, PCIe MAC,
 * WFDMA, MDP...), i.e. the registers the driver reaches without L1 remap. */
uint32_t fixed_bar_offset(uint32_t addr) {
  for (const auto &e : kFixedRegMap) {
    if (addr >= e.phys && (addr - e.phys) < e.size) return e.maps + (addr - e.phys);
  }
  return 0xffffffffu;
}

/* What the silicon would do on a write, wherever the register lives. */
void dev_write(FakeDevice *f, uint32_t addr, uint32_t val) {
  if (addr == MT_WFSYS_SW_RST_B) {
    /* Asserting reset reports INIT_DONE once the ROM is up. */
    const uint32_t v = (val & WFSYS_SW_RST_B) ? (val | WFSYS_SW_INIT_DONE) : val;
    const uint32_t off = fixed_bar_offset(addr);
    if (off != 0xffffffffu) bar_wr32(f, off, v); else phys_set(f, addr, v);
    return;
  }
  if (addr == MT_CONN_ON_LPCTL) {
    /* The ROM clears OWN_SYNC as soon as it hands ownership to the driver. */
    const uint32_t v = val & ~PCIE_LPCR_HOST_OWN_SYNC;
    const uint32_t off = fixed_bar_offset(addr);
    if (off != 0xffffffffu) bar_wr32(f, off, v); else phys_set(f, addr, v);
    return;
  }
  const uint32_t off = fixed_bar_offset(addr);
  if (off != 0xffffffffu) bar_wr32(f, off, val); else phys_set(f, addr, val);
}


void fake_log(FakeDevice *f, const char *msg) {
  const size_t n = strlen(msg);
  if (f->log_len + n + 2 >= sizeof(f->logs)) return;
  memcpy(f->logs + f->log_len, msg, n);
  f->log_len += static_cast<uint32_t>(n);
  f->logs[f->log_len++] = '\n';
  f->logs[f->log_len] = '\0';
}

FakeDevice::RingState *ring_state(FakeDevice *f, uint32_t base, bool create) {
  for (uint32_t i = 0; i < f->ring_count; i++) {
    if (f->rings[i].base == base) return &f->rings[i];
  }
  if (!create || f->ring_count >= FakeDevice::kRings) return nullptr;
  FakeDevice::RingState *r = &f->rings[f->ring_count++];
  r->base = base;
  r->produced = 0;
  return r;
}

/* ---- MCU side ----------------------------------------------------------- */

void mcu_inject(FakeDevice *f, const uint8_t *rec, uint32_t len) {
  const uint32_t ring = f->fw_running ? MT_RX_MCU_WA_RING_BASE : MT_RX_EVENT_RING_BASE;
  fake_inject(f, ring, rec, len);
}

void mcu_respond_legacy(FakeDevice *f, uint8_t seq, uint8_t status) {
  uint8_t rec[sizeof(Mt79McuRxd)] = {0};
  auto *rxd = reinterpret_cast<Mt79McuRxd *>(rec);
  rxd->len = 1;
  rxd->eid = 0;
  rxd->seq = seq;
  rec[32] = status; /* patch semaphore result lands at sizeof(RXD) - 4 */
  mcu_inject(f, rec, sizeof(rec));
}

void mcu_respond_uni(FakeDevice *f, uint8_t seq, uint16_t cid, uint32_t status) {
  uint8_t rec[sizeof(Mt79McuRxd) + 8] = {0};
  auto *rxd = reinterpret_cast<Mt79McuRxd *>(rec);
  rxd->len = 8;
  rxd->eid = 1;
  rxd->seq = seq;
  rec[sizeof(Mt79McuRxd)] = static_cast<uint8_t>(cid);
  rec[sizeof(Mt79McuRxd) + 4] = static_cast<uint8_t>(status & 0xff);
  rec[sizeof(Mt79McuRxd) + 5] = static_cast<uint8_t>((status >> 8) & 0xff);
  rec[sizeof(Mt79McuRxd) + 6] = static_cast<uint8_t>((status >> 16) & 0xff);
  rec[sizeof(Mt79McuRxd) + 7] = static_cast<uint8_t>((status >> 24) & 0xff);
  mcu_inject(f, rec, sizeof(rec));
}

void mcu_process(FakeDevice *f, const uint8_t *msg, uint32_t len) {
  if (msg == nullptr || len < sizeof(Mt79McuTxd)) return;
  if (msg[37] != MCU_PKT_ID) return;

  f->mcu_commands++;
  const uint8_t seq = msg[39];
  /* The UNI TXD sets option = ACK|UNI|SET at offset 43; the legacy TXD puts
   * ext_cid_ack (0/1) in the same byte. */
  const bool uni = (msg[43] == MCU_CMD_UNI_EXT_ACK);

  if (uni) {
    const uint16_t cid = read_le16(msg + 34);
    f->last_uni_cid = cid;
    mcu_respond_uni(f, seq, cid, 0);
    return;
  }

  const uint8_t cid = msg[36];
  const uint8_t ext = msg[41];
  f->last_cid = cid;
  f->last_ext_cid = ext;

  const uint8_t *payload = msg + sizeof(Mt79McuTxd);
  uint8_t status = 0;

  switch (cid) {
    case MCU_CMD_PATCH_SEM_CONTROL: {
      const uint32_t op = read_le32(payload);
      if (op == static_cast<uint32_t>(PATCH_SEM_GET)) {
        f->sem_gets++;
        if (f->patch_loaded) {
          status = PATCH_IS_DL;
        } else {
          f->sem_held = true;
          status = PATCH_NOT_DL_SEM_SUCCESS;
        }
      } else {
        f->sem_releases++;
        f->sem_held = false;
        status = PATCH_REL_SEM_SUCCESS;
      }
      break;
    }
    case MCU_CMD_TARGET_ADDRESS_LEN_REQ:
    case MCU_CMD_PATCH_START_REQ:
    case MCU_CMD_PATCH_FINISH_REQ: {
      if (cid == MCU_CMD_PATCH_FINISH_REQ) f->patch_loaded = true;
      status = 0;
      break;
    }
    case MCU_CMD_FW_START_REQ: {
      f->ram_started = true;
      f->fw_running = true;
      dev_write(f, MT_CONN_ON_MISC, MT_TOP_MISC2_FW_PWR_ON | MT_TOP_MISC2_FW_N9_ON);
      status = 0;
      break;
    }
    default:
      status = 0;
      break;
  }

  mcu_respond_legacy(f, seq, status);
}

/* ---- Doorbell ----------------------------------------------------------- */

void record_tx(FakeDevice *f, const uint8_t *txd, uint32_t len) {
  if (len < MT_TXD_SIZE + 8) return;
  const uint8_t *txp = txd + MT_TXD_SIZE;
  const uint32_t payload_pa = read_le32(txp + 8);
  const uint32_t payload_len = read_le16(txp + 12) & MT_TXD_LEN_MASK;
  const void *src = dma_va(f, payload_pa);
  if (src == nullptr || payload_len == 0) return;
  const uint32_t copy = payload_len < sizeof(f->last_tx) ? payload_len : sizeof(f->last_tx);
  memcpy(f->last_tx, src, copy);
  f->last_tx_len = copy;
  f->tx_frames++;
}

void on_doorbell(FakeDevice *f, uint32_t base, uint32_t cpu_idx) {
  uint32_t ring_index = 0;
  if (!is_tx_base(base, &ring_index)) return; /* RX doorbells are host -> hw only */
  if (f->stall_tx) return;

  const uint32_t desc_pa = bar_rd32(f, base + MT_RING_DESC_BASE);
  const uint32_t count = bar_rd32(f, base + MT_RING_SIZE);
  if (count == 0) return;

  uint32_t didx = bar_rd32(f, base + MT_RING_DMA_IDX);
  uint32_t guard = 0;

  while (didx != (cpu_idx % count) && guard++ < count) {
    auto *d = static_cast<Mt79Desc *>(dma_va(f, desc_pa + static_cast<uint64_t>(didx) * 16));
    if (d == nullptr) break;

    const uint32_t len = field_get(MT_DMA_CTL_SD_LEN0, d->ctrl);
    const uint8_t *data = static_cast<const uint8_t *>(dma_va(f, d->buf0));

    if (base == kTxBases[2]) {
      mcu_process(f, data, len);
    } else if (base == kTxBases[1]) {
      f->fwdl_bytes += len;
      f->fwdl_chunks++;
    } else {
      record_tx(f, data, len);
    }

    /* Hardware writeback: DDONE plus a real "consumed" tail. */
    d->ctrl |= MT_DMA_CTL_DMA_DONE;
    didx = (didx + 1) % count;
  }

  bar_wr32(f, base + MT_RING_DMA_IDX, didx);
}

} // namespace

uint32_t fake_phys_read(FakeDevice *f, uint32_t addr) {
  if (addr == MT_HW_CHIPID) return 0x7922u;
  if (addr == MT_HW_REV) return 0x07u;
  const uint32_t i = phys_slot(f, addr, false);
  if (i == 0xffffffffu) return 0;
  return f->phys[i].val;
}

uint32_t fake_read32(FakeDevice *f, uint32_t off) {
  if (off >= FakeDevice::kBarBytes) return 0xffffffffu;

  if (off == MT_HIF_REMAP_L1) return bar_rd32(f, off);

  if (off >= MT_HIF_REMAP_BASE_L1 && off < MT_HIF_REMAP_BASE_L1 + 0x10000) {
    const uint32_t phys = (f->l1_base << 16) | (off - MT_HIF_REMAP_BASE_L1);
    return fake_phys_read(f, phys);
  }

  return bar_rd32(f, off);
}

void fake_write32(FakeDevice *f, uint32_t off, uint32_t val) {
  if (off >= FakeDevice::kBarBytes) return;

  if (off == MT_HIF_REMAP_L1) {
    bar_wr32(f, off, val);
    /* The driver writes the 64 KiB block number into the low 16 bits
     * (FIELD_PREP(MT_HIF_REMAP_L1_MASK, base)), matching mt76. */
    f->l1_base = val & MT_HIF_REMAP_L1_MASK;
    return;
  }

  if (off >= MT_HIF_REMAP_BASE_L1 && off < MT_HIF_REMAP_BASE_L1 + 0x10000) {
    const uint32_t phys = (f->l1_base << 16) | (off - MT_HIF_REMAP_BASE_L1);
    dev_write(f, phys, val);
    return;
  }

  bar_wr32(f, off, val);

  /* Ring programming: reset the model's producer cursor. */
  for (uint32_t i = 0; i < 6; i++) {
    const uint32_t base = (i < 3) ? kTxBases[i] : kRxBases[i - 3];
    if (off == base + MT_RING_DESC_BASE) {
      FakeDevice::RingState *r = ring_state(f, base, true);
      if (r != nullptr) r->produced = 0;
    }
  }

  for (uint32_t i = 0; i < 3; i++) {
    if (off == kTxBases[i] + MT_RING_CPU_IDX) {
      on_doorbell(f, kTxBases[i], val);
      return;
    }
  }
}

void fake_retire_tx(FakeDevice *f, uint32_t ring_base) {
  on_doorbell(f, ring_base, bar_rd32(f, ring_base + MT_RING_CPU_IDX));
}

bool fake_inject(FakeDevice *f, uint32_t ring_base, const uint8_t *data, uint32_t len) {
  if (data == nullptr || len == 0 || len > MT79_DMA_PAGE) return false;

  auto *r = ring_state(f, ring_base, true);
  if (r == nullptr) return false;

  const uint32_t desc_pa = bar_rd32(f, ring_base + MT_RING_DESC_BASE);
  const uint32_t count = bar_rd32(f, ring_base + MT_RING_SIZE);
  if (desc_pa == 0 || count == 0) return false;

  auto *d = static_cast<Mt79Desc *>(dma_va(f, desc_pa + static_cast<uint64_t>(r->produced) * 16));
  if (d == nullptr) return false;

  void *buf = dma_va(f, d->buf0);
  if (buf == nullptr) return false;

  memcpy(buf, data, len);
  d->ctrl = field_prep(MT_DMA_CTL_SD_LEN0, len) | MT_DMA_CTL_LAST_SEC0 | MT_DMA_CTL_DMA_DONE;

  r->produced = (r->produced + 1) % count;
  f->rx_injected++;
  return true;
}

uint32_t fake_build_rx_record(uint8_t *out, uint32_t cap, const uint8_t *frame, uint32_t frame_len,
                              int8_t dbm, uint8_t channel) {
  const uint32_t hdr = 24 + 16 + 8; /* base RXD + group 1 + group 3 */
  const uint32_t total = hdr + frame_len;
  if (out == nullptr || cap < total) return 0;

  memset(out, 0, hdr);
  auto *w = reinterpret_cast<uint32_t *>(out);
  w[0] = field_prep(MT_RXD0_LENGTH, total) | field_prep(MT_RXD0_PKT_TYPE, PKT_TYPE_NORMAL);
  w[1] = MT_RXD1_NORMAL_GROUP_1 | MT_RXD1_NORMAL_GROUP_3;
  w[2] = 0;
  w[3] = field_prep(MT_RXD3_NORMAL_CH_FREQ, channel);
  w[4] = 0;
  w[5] = 0;

  /* group 1 occupies 24..39, group 3 (PHY/RXV) starts at 40. */
  const int rcpi0 = dbm * 2 + 220;
  w[10] = field_prep(MT_PRXV_TX_MODE, MT_PHY_TYPE_HE_SU) |
          field_prep(MT_PRXV_FRAME_MODE, 2 /* 80 MHz */) | field_prep(MT_PRXV_TX_RATE, 7);
  w[11] = field_prep(MT_PRXV_RCPI0, static_cast<uint32_t>(rcpi0));

  memcpy(out + hdr, frame, frame_len);
  return total;
}

void fake_init(FakeDevice *f) {
  memset(f, 0, sizeof(*f));
  f->l1_base = 0;
  f->clock_us = 1000;
  f->next_pa = 0x10000000ull;
  f->logs[0] = '\0';
}

Hal fake_hal(FakeDevice *f) {
  Hal hal;
  hal.ctx = f;
  hal.read32 = [](void *ctx, uint32_t off) { return fake_read32(static_cast<FakeDevice *>(ctx), off); };
  hal.write32 = [](void *ctx, uint32_t off, uint32_t val) {
    fake_write32(static_cast<FakeDevice *>(ctx), off, val);
  };
  hal.monotonic_us = [](void *ctx) {
    auto *d = static_cast<FakeDevice *>(ctx);
    d->clock_us += 1000; /* 1 ms per observation keeps timeouts short */
    return d->clock_us;
  };
  hal.delay_us = [](void *ctx, uint32_t us) {
    auto *d = static_cast<FakeDevice *>(ctx);
    d->clock_us += (us == 0) ? 1 : us;
  };
  hal.barrier = [](void *) {};
  hal.dma_alloc = [](void *ctx, uint32_t bytes, uint32_t align, DmaBlock *out) -> bool {
    auto *d = static_cast<FakeDevice *>(ctx);
    if (d->dma_count >= FakeDevice::kMaxDma) return false;
    const uint32_t a = (align < 16) ? 16 : align;
    void *va = nullptr;
    if (posix_memalign(&va, a, bytes) != 0) return false;
    memset(va, 0, bytes);
    FakeDevice::Dma &slot = d->dma[d->dma_count++];
    const uint64_t pa = (d->next_pa + a - 1) & ~static_cast<uint64_t>(a - 1);
    slot.pa = pa;
    slot.va = va;
    slot.len = bytes;
    d->next_pa = pa + bytes + 0x1000;
    d->alloc_bytes += bytes;
    out->va = va;
    out->pa = pa;
    out->len = bytes;
    return true;
  };
  hal.alloc = [](void *ctx, uint32_t bytes) -> void * {
    auto *d = static_cast<FakeDevice *>(ctx);
    d->alloc_bytes += bytes;
    void *p = calloc(1, bytes);
    return p;
  };
  hal.dealloc = [](void *ctx, void *ptr, uint32_t bytes) {
    auto *d = static_cast<FakeDevice *>(ctx);
    if (d->alloc_bytes >= bytes) d->alloc_bytes -= bytes;
    free(ptr);
  };
  hal.log = [](void *ctx, const char *msg) { fake_log(static_cast<FakeDevice *>(ctx), msg); };
  return hal;
}

} // namespace test
} // namespace mt79
