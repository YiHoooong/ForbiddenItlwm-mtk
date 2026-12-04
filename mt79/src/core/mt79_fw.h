// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_fw.h - parsing of the two MediaTek firmware blobs the driver downloads:
 *
 *   1. ROM patch   (WIFI_MT7922_patch_mcu_1_1_hdr.bin), big-endian header,
 *                  followed by N sections that each carry their own download
 *                  address and encryption mode.
 *   2. RAM code    (WIFI_RAM_CODE_MT7922_1.bin), little-endian region trailer
 *                  at the end of the image, regions stored back to back.
 *
 * The files are not redistributed: the kext reads them from the usual
 * linux-firmware locations at load time.
 */
#ifndef MT79_FW_H
#define MT79_FW_H

#include "mt79_regs.h"
#include "mt79_util.h"

namespace mt79 {

struct FwImage {
  const uint8_t *data = nullptr;
  uint32_t len = 0;
};

struct FwRegion {
  uint32_t addr = 0;
  uint32_t len = 0;
  uint32_t offset = 0; /* byte offset of the payload inside the image */
  uint32_t mode = 0;   /* DL_MODE_* flags for MCU_CMD_TARGET_ADDRESS_LEN_REQ */
  bool download = true;
  bool override_addr = false;
};

uint32_t fw_patch_region_count(const FwImage &fw, Str *err);
bool fw_patch_region(const FwImage &fw, uint32_t index, FwRegion *out, Str *err);

uint32_t fw_ram_region_count(const FwImage &fw, Str *err);
bool fw_ram_region(const FwImage &fw, uint32_t index, FwRegion *out, Str *err);

/* Non-fatal description of the image, for the boot log. */
void fw_describe(const FwImage &fw, const char *what, Str *out);

} // namespace mt79

#endif /* MT79_FW_H */
