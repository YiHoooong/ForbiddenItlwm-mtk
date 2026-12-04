// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_ring.h"

namespace mt79 {

namespace {

inline uint32_t ctrl_read(const Mt79Desc *d, uint32_t idx) {
  return *reinterpret_cast<const volatile uint32_t *>(&d[idx].ctrl);
}

inline void ctrl_write(Mt79Desc *d, uint32_t idx, uint32_t val) {
  *reinterpret_cast<volatile uint32_t *>(&d[idx].ctrl) = val;
}

bool alloc_buf_table(const Hal &hal, Ring &ring, bool with_txwi, Str *err) {
  ring.bufs = static_cast<DmaBlock *>(hal.alloc(hal.ctx, ring.count * sizeof(DmaBlock)));
  if (ring.bufs == nullptr) {
    if (err) err->reset(), err->add("ring: payload table allocation failed");
    return false;
  }
  memset(ring.bufs, 0, ring.count * sizeof(DmaBlock));
  if (with_txwi) {
    ring.txwi = static_cast<DmaBlock *>(hal.alloc(hal.ctx, ring.count * sizeof(DmaBlock)));
    if (ring.txwi == nullptr) {
      if (err) err->reset(), err->add("ring: txwi table allocation failed");
      return false;
    }
    memset(ring.txwi, 0, ring.count * sizeof(DmaBlock));
  }
  return true;
}

} // namespace

bool ring_init(const Hal &hal, Ring &ring, RingDir dir, uint32_t reg_base, uint32_t count,
               bool with_txwi, Str *err) {
  ring = Ring{};
  ring.reg_base = reg_base;
  ring.count = count;
  ring.dir = dir;

  const uint32_t desc_bytes = count * static_cast<uint32_t>(sizeof(Mt79Desc));
  if (!hal.dma(desc_bytes, 256, &ring.desc_mem)) {
    if (err) {
      err->reset();
      err->add("ring: descriptor DMA allocation failed (");
      err->dec(desc_bytes);
      err->add(" bytes)");
    }
    return false;
  }
  memset(ring.desc_mem.va, 0, desc_bytes);
  ring.descs = static_cast<Mt79Desc *>(ring.desc_mem.va);

  if (!alloc_buf_table(hal, ring, with_txwi, err)) return false;

  for (uint32_t i = 0; i < count; i++) {
    if (!hal.dma(MT79_DMA_PAGE, MT79_DMA_PAGE, &ring.bufs[i])) {
      if (err) {
        err->reset();
        err->add("ring: payload page allocation failed at entry ");
        err->dec(i);
      }
      return false;
    }
    if (ring.bufs[i].pa > 0xffffffffull) {
      if (err) {
        err->reset();
        err->add("ring: payload page above 4 GiB, WFDMA needs 32-bit addresses");
      }
      return false;
    }
    if (with_txwi) {
      const uint32_t wi = MT_TXD_SIZE + MT_HW_TXP_SIZE;
      if (!hal.dma(wi, 64, &ring.txwi[i])) {
        if (err) {
          err->reset();
          err->add("ring: txwi allocation failed at entry ");
          err->dec(i);
        }
        return false;
      }
      memset(ring.txwi[i].va, 0, wi);
    }

    if (dir == kRingTx) {
      /* A TX descriptor starts "done" so reclaim walks correctly before use. */
      ring.descs[i].buf0 = 0;
      ring.descs[i].buf1 = 0;
      ring.descs[i].info = 0;
      ctrl_write(ring.descs, i, MT_DMA_CTL_DMA_DONE);
    } else {
      ring.descs[i].buf0 = static_cast<uint32_t>(ring.bufs[i].pa);
      ring.descs[i].buf1 = 0;
      ring.descs[i].info = 0;
      ctrl_write(ring.descs, i, field_prep(MT_DMA_CTL_SD_LEN0, MT79_DMA_PAGE));
    }
  }

  if (dir == kRingRx) {
    /* Arm every entry but one so the hardware sees a free slot at head. */
    ring.head = count - 1;
    ring.tail = 0;
  }

  ring_program(hal, ring);
  ring_kick(hal, ring);
  return true;
}

bool ring_attach_reasm(const Hal &hal, Ring &ring, Str *err) {
  ring.reasm_cap = MT79_MAX_RX_LEN;
  ring.reasm = static_cast<uint8_t *>(hal.alloc(hal.ctx, ring.reasm_cap));
  if (ring.reasm == nullptr) {
    if (err) err->reset(), err->add("ring: reassembly buffer allocation failed");
    return false;
  }
  ring.reasm_len = 0;
  ring.reasm_discard = false;
  return true;
}

void ring_program(const Hal &hal, const Ring &ring) {
  hal.wr(ring.reg_base + MT_RING_DESC_BASE, static_cast<uint32_t>(ring.desc_mem.pa));
  hal.wr(ring.reg_base + MT_RING_SIZE, ring.count);
  hal.wr(ring.reg_base + MT_RING_CPU_IDX, 0);
  hal.wr(ring.reg_base + MT_RING_DMA_IDX, 0);
}

void ring_kick(const Hal &hal, const Ring &ring) {
  hal.wr(ring.reg_base + MT_RING_CPU_IDX, ring.head);
}

void ring_tx_reclaim(const Hal &hal, Ring &ring) {
  (void)hal;
  while (ring.tail != ring.head) {
    if ((ctrl_read(ring.descs, ring.tail) & MT_DMA_CTL_DMA_DONE) == 0) break;
    ring.tail = (ring.tail + 1) % ring.count;
  }
}

bool ring_tx_push(const Hal &hal, Ring &ring, const void *data, uint32_t len, bool wait_done) {
  if (data == nullptr || len == 0 || len > MT79_DMA_PAGE || ring.count == 0) return false;

  ring_tx_reclaim(hal, ring);
  const uint32_t next = (ring.head + 1) % ring.count;
  if (next == ring.tail) return false; /* full */

  const uint32_t idx = ring.head;
  memcpy(ring.bufs[idx].va, data, len);

  Mt79Desc *d = ring.descs;
  d[idx].buf0 = static_cast<uint32_t>(ring.bufs[idx].pa);
  d[idx].buf1 = 0;
  d[idx].info = 0;
  hal.sync();
  ctrl_write(d, idx, field_prep(MT_DMA_CTL_SD_LEN0, len) | MT_DMA_CTL_LAST_SEC0);
  hal.sync();

  ring.head = next;
  ring_kick(hal, ring);

  if (wait_done) {
    const uint64_t deadline = hal.now_us() + 1000000ull;
    while ((ctrl_read(d, idx) & MT_DMA_CTL_DMA_DONE) == 0) {
      if (hal.now_us() >= deadline) return false;
      hal.sleep_us(100);
    }
    ring_tx_reclaim(hal, ring);
  }
  return true;
}

bool ring_tx_push_chain(const Hal &hal, Ring &ring, const DmaBlock &head, uint32_t head_len) {
  if (head.va == nullptr || head_len == 0 || head_len > MT79_DMA_PAGE || ring.count == 0) {
    return false;
  }

  ring_tx_reclaim(hal, ring);
  const uint32_t next = (ring.head + 1) % ring.count;
  if (next == ring.tail) return false;

  const uint32_t idx = ring.head;
  Mt79Desc *d = ring.descs;
  d[idx].buf0 = static_cast<uint32_t>(head.pa);
  d[idx].buf1 = 0;
  d[idx].info = 0;
  hal.sync();
  ctrl_write(d, idx, field_prep(MT_DMA_CTL_SD_LEN0, head_len) | MT_DMA_CTL_LAST_SEC0);
  hal.sync();

  ring.head = next;
  ring_kick(hal, ring);
  return true;
}

bool ring_rx_pop(const Hal &hal, Ring &ring, uint8_t *dst, uint32_t dst_cap, uint32_t *out_len) {
  if (ring.count == 0 || ring.descs == nullptr) return false;
  bool consumed = false;

  for (;;) {
    const uint32_t idx = ring.tail;
    const uint32_t ctrl = ctrl_read(ring.descs, idx);
    if ((ctrl & MT_DMA_CTL_DMA_DONE) == 0) {
      if (consumed) ring_kick(hal, ring);
      return false;
    }
    hal.sync();

    const uint32_t len = field_get(MT_DMA_CTL_SD_LEN0, ctrl);
    const bool last = (ctrl & MT_DMA_CTL_LAST_SEC0) != 0;
    const bool valid = (len > 0 && len <= MT79_DMA_PAGE);

    bool ready = false;
    uint32_t ready_len = 0;

    if (last && !ring.reasm_discard && ring.reasm_len == 0) {
      /* Fast path: the whole record fits in this 4 KiB page. */
      if (valid && len <= dst_cap) {
        memcpy(dst, ring.bufs[idx].va, len);
        ready_len = len;
        ready = true;
      }
    } else if (ring.reasm != nullptr) {
      /* Continuation of a record that spans descriptors. */
      if (!ring.reasm_discard && valid && ring.reasm_len + len <= ring.reasm_cap) {
        memcpy(ring.reasm + ring.reasm_len, ring.bufs[idx].va, len);
        ring.reasm_len += len;
      } else {
        ring.reasm_discard = true;
        ring.reasm_len = 0;
      }
      if (last) {
        if (!ring.reasm_discard && ring.reasm_len > 0 && ring.reasm_len <= dst_cap) {
          memcpy(dst, ring.reasm, ring.reasm_len);
          ready_len = ring.reasm_len;
          ready = true;
        }
        ring.reasm_len = 0;
        ring.reasm_discard = false;
      }
    }

    /* Re-arm and advance. */
    ring.descs[idx].buf0 = static_cast<uint32_t>(ring.bufs[idx].pa);
    ring.descs[idx].buf1 = 0;
    ring.descs[idx].info = 0;
    hal.sync();
    ctrl_write(ring.descs, idx, field_prep(MT_DMA_CTL_SD_LEN0, MT79_DMA_PAGE));
    hal.sync();

    ring.head = idx;
    ring.tail = (ring.tail + 1) % ring.count;
    consumed = true;
    ring_kick(hal, ring);

    if (ready) {
      *out_len = ready_len;
      return true;
    }
  }
}

} // namespace mt79
