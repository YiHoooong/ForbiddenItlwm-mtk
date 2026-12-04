// SPDX-License-Identifier: GPL-2.0-only
/*
 * fake_device.h - a register-level MT7922 model for host tests.
 *
 * It is driven purely through the register interface the core uses: the test
 * never reaches into core state. Doorbells ring the model's "hardware", which
 * walks the descriptors it finds in the ring registers, answers MCU commands on
 * the MCU rings, retires TX descriptors and can inject RX records. That is
 * enough to run the real bring-up sequence end to end on a laptop.
 */
#ifndef MT79_FAKE_DEVICE_H
#define MT79_FAKE_DEVICE_H

#include "mt79_hal.h"
#include "mt79_regs.h"

namespace mt79 {
namespace test {

struct FakeDevice {
  static constexpr uint32_t kBarBytes = 0x100000;
  static constexpr uint32_t kMaxDma = 1400;
  static constexpr uint32_t kPhysRegs = 64;
  static constexpr uint32_t kRings = 8;

  struct Dma {
    uint64_t pa;
    void *va;
    uint32_t len;
  };

  struct PhysReg {
    uint32_t addr;
    uint32_t val;
  };

  struct RingState {
    uint32_t base;
    uint32_t produced; /* RX: next descriptor the model fills */
  };

  uint8_t bar[kBarBytes];
  uint32_t l1_base = 0;
  uint64_t clock_us = 1000;

  Dma dma[kMaxDma];
  uint32_t dma_count = 0;
  uint64_t next_pa = 0x10000000ull;
  uint32_t alloc_bytes = 0;

  PhysReg phys[kPhysRegs];
  uint32_t phys_count = 0;

  RingState rings[kRings];
  uint32_t ring_count = 0;

  /* Device state the test asserts on. */
  bool patch_loaded = false;
  bool ram_started = false;
  bool fw_running = false;
  bool sem_held = false;
  uint32_t sem_gets = 0;
  uint32_t sem_releases = 0;
  uint32_t mcu_commands = 0;
  uint32_t fwdl_bytes = 0;
  uint32_t fwdl_chunks = 0;
  uint32_t tx_frames = 0;
  uint8_t last_tx[2048];
  uint32_t last_tx_len = 0;
  uint8_t last_cid = 0;
  uint8_t last_ext_cid = 0;
  uint16_t last_uni_cid = 0;
  uint8_t last_mac[6] = {0};
  bool last_mac_seen = false;

  char logs[16384];
  uint32_t log_len = 0;

  /* When set, the model accepts TX doorbells but never retires the descriptors,
   * which lets tests exercise the ring-full path. */
  bool stall_tx = false;

  /* rx injection counter */
  uint32_t rx_injected = 0;
};

void fake_init(FakeDevice *f);
Hal fake_hal(FakeDevice *f);

uint32_t fake_read32(FakeDevice *f, uint32_t off);
void fake_write32(FakeDevice *f, uint32_t off, uint32_t val);

/* Retire every descriptor the host queued on a TX ring (the model normally
 * does this on the doorbell; tests that stall TX call it to catch up). */
void fake_retire_tx(FakeDevice *f, uint32_t ring_base);

/* Push `len` bytes as one RX descriptor record onto the ring at `ring_base`. */
bool fake_inject(FakeDevice *f, uint32_t ring_base, const uint8_t *data, uint32_t len);

/* Build a plausible RXD-prefixed record for an 802.11 frame. */
uint32_t fake_build_rx_record(uint8_t *out, uint32_t cap, const uint8_t *frame, uint32_t frame_len,
                              int8_t dbm, uint8_t channel);

uint32_t fake_phys_read(FakeDevice *f, uint32_t addr);

} // namespace test
} // namespace mt79

#endif /* MT79_FAKE_DEVICE_H */
