// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_ring.h - WFDMA ring primitives for MT7921/MT7922.
 *
 * A ring is `count` 16-byte descriptors in device memory plus one 4 KiB page per
 * entry. Both directions are host-driven doorbells: the core advances head
 * (CPU index) and the hardware publishes tail (DMA index). Because the core is
 * polled rather than interrupt-driven in this milestone, everything here is
 * safe to call from a kernel work loop.
 */
#ifndef MT79_RING_H
#define MT79_RING_H

#include "mt79_hal.h"
#include "mt79_regs.h"
#include "mt79_util.h"

namespace mt79 {

enum RingDir { kRingTx = 0, kRingRx = 1 };

struct Ring {
  uint32_t reg_base = 0;
  uint32_t count = 0;
  uint32_t head = 0; /* next entry to submit (TX) / last armed entry (RX) */
  uint32_t tail = 0; /* next entry to reclaim (TX) / next entry to consume (RX) */
  RingDir dir = kRingTx;

  DmaBlock desc_mem{};
  Mt79Desc *descs = nullptr;

  DmaBlock *bufs = nullptr;  /* count entries, one 4 KiB payload page each */
  DmaBlock *txwi = nullptr;  /* TX data ring only: TXD + HW TXP per entry */

  /* Multi-descriptor RX reassembly (>4 KiB A-MSDU). */
  uint8_t *reasm = nullptr;
  uint32_t reasm_cap = 0;
  uint32_t reasm_len = 0;
  bool reasm_discard = false;
};

/* Allocate descriptors + payload pages and program the ring registers.
 * `bufs` storage is allocated here through hal.alloc. */
bool ring_init(const Hal &hal, Ring &ring, RingDir dir, uint32_t reg_base, uint32_t count,
               bool with_txwi, Str *err);

/* Allocate the reassembly buffer for an RX ring (12 KiB). */
bool ring_attach_reasm(const Hal &hal, Ring &ring, Str *err);

void ring_program(const Hal &hal, const Ring &ring);
void ring_kick(const Hal &hal, const Ring &ring);

/* Publish a batch of queued TX entries. */
void ring_tx_reclaim(const Hal &hal, Ring &ring);

/* Copy `len` bytes into the next free entry and ring the doorbell.
 * `wait_done` spins until the hardware has consumed that single entry, which is
 * what the MCU and firmware-download rings want. */
bool ring_tx_push(const Hal &hal, Ring &ring, const void *data, uint32_t len, bool wait_done);

/* Build a TX entry that points at an already-populated (TXD + payload) buffer
 * pair instead of copying: used by the data path so the frame and its TXD stay
 * in one DMA-safe allocation. */
bool ring_tx_push_chain(const Hal &hal, Ring &ring, const DmaBlock &head, uint32_t head_len);

/* Dequeue one completed RX record, copying it into `dst`. Returns false when
 * nothing is ready. Re-arms consumed descriptors immediately. */
bool ring_rx_pop(const Hal &hal, Ring &ring, uint8_t *dst, uint32_t dst_cap, uint32_t *out_len);

} // namespace mt79

#endif /* MT79_RING_H */
