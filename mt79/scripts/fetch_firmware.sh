#!/bin/bash
# Fetch the two MediaTek MT7922 firmware blobs from linux-firmware.
#
# They are deliberately not committed (same policy as mtkradio and upstream
# linux-firmware guidance): the kext embeds them at build time, but the
# repository only carries the code.
set -euo pipefail

cd "$(dirname "$0")/.."
mkdir -p firmware
BASE="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek"

for f in WIFI_MT7922_patch_mcu_1_1_hdr.bin WIFI_RAM_CODE_MT7922_1.bin; do
  if [ -s "firmware/$f" ]; then
    echo "have $f ($(stat -f%z "firmware/$f") bytes)"
    continue
  fi
  echo "fetching $f"
  curl -fsSL -o "firmware/$f" "$BASE/$f"
  echo "  $(stat -f%z "firmware/$f") bytes"
done

echo "firmware ready: $(ls firmware/*.bin | wc -l | tr -d ' ') files"
