// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_hal.h - the only interface the hardware core has to the outside world.
 *
 * The core (mt79_*) is platform-free C++: it never touches IOKit, never
 * allocates through the kernel allocator directly and never uses the STL.
 * Everything it needs - MMIO, DMA memory, time, logging - arrives through this
 * struct. That is what makes the same code testable on the host: tests plug in
 * a fake device model, the kext plugs in IOPCIDevice + IOBufferMemoryDescriptor.
 */
#ifndef MT79_HAL_H
#define MT79_HAL_H

#include <stdint.h>

#include "mt79_util.h"

namespace mt79 {

struct DmaBlock {
  void *va = nullptr;   /* CPU-visible address (kernel VA or host pointer) */
  uint64_t pa = 0;      /* device-visible physical/IOVA address, must be < 4 GiB */
  uint32_t len = 0;
};

/* Bar offsets are always translated by the core before they reach read32/write32,
 * so a backend only has to cope with 0 .. BAR0 size. */
struct Hal {
  void *ctx = nullptr;

  uint32_t (*read32)(void *ctx, uint32_t bar_off) = nullptr;
  void (*write32)(void *ctx, uint32_t bar_off, uint32_t val) = nullptr;

  /* Monotonic clock in microseconds. */
  uint64_t (*monotonic_us)(void *ctx) = nullptr;
  void (*delay_us)(void *ctx, uint32_t us) = nullptr;

  /* Full barrier between descriptor writes and the doorbell. */
  void (*barrier)(void *ctx) = nullptr;

  /* Allocate DMA memory reachable by the device. Must return 32-bit addressable
   * memory: the MT7922 WFDMA only carries 32-bit buffer pointers. */
  bool (*dma_alloc)(void *ctx, uint32_t bytes, uint32_t align, DmaBlock *out) = nullptr;

  /* Plain (non-DMA) bookkeeping memory: ring tables, reassembly buffer. */
  void *(*alloc)(void *ctx, uint32_t bytes) = nullptr;
  void (*dealloc)(void *ctx, void *ptr, uint32_t bytes) = nullptr;

  void (*log)(void *ctx, const char *msg) = nullptr;

  /* Convenience wrappers ---------------------------------------------------- */
  inline uint32_t rd(uint32_t off) const { return read32(ctx, off); }
  inline void wr(uint32_t off, uint32_t val) const { write32(ctx, off, val); }
  inline uint64_t now_us() const { return monotonic_us(ctx); }
  inline void sleep_us(uint32_t us) const { delay_us(ctx, us); }
  inline void sleep_ms(uint32_t ms) const { delay_us(ctx, ms * 1000u); }
  inline void sync() const { barrier(ctx); }
  inline bool dma(uint32_t bytes, uint32_t align, DmaBlock *out) const {
    return dma_alloc(ctx, bytes, align, out);
  }
  inline void print(const char *msg) const {
    if (log) log(ctx, msg);
  }
};

/* Tagged log line: "MT79: <tag> <message>". */
inline void log_line(const Hal &hal, const char *tag, Str &s) {
  Str out;
  out.add("MT79: ");
  out.add(tag);
  out.add(" ");
  out.add(s.c_str());
  hal.print(out.c_str());
}

} // namespace mt79

#endif /* MT79_HAL_H */