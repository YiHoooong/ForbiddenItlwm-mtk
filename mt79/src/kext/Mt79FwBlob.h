// SPDX-License-Identifier: GPL-2.0-only
/*
 * Mt79FwBlob.h - firmware images linked into the kext binary.
 *
 * The arrays are generated at build time by scripts/embed_firmware.py from the
 * linux-firmware MT7922 blobs. They are declared here so the driver can boot the
 * card without any filesystem access from kernel space.
 */
#ifndef MT79_FW_BLOB_H
#define MT79_FW_BLOB_H

#include <stdint.h>

namespace mt79 {

extern const uint8_t kMt7922PatchBlob[];
extern const uint32_t kMt7922PatchBlobLen;
extern const uint8_t kMt7922RamBlob[];
extern const uint32_t kMt7922RamBlobLen;

} // namespace mt79

#endif /* MT79_FW_BLOB_H */
