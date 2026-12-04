#!/bin/bash
# Add (or refresh) the MT79 kext entry in the OpenCore config of a mounted EFI.
# Usage: oc_inject_mt79.sh /Volumes/EFI /path/to/MT79.kext
set -e

EFI="${1:-/Volumes/EFI}"
KEXT="${2:-./MT79.kext}"
CFG="$EFI/EFI/OC/config.plist"
DST="$EFI/EFI/OC/Kexts/MT79.kext"

[ -f "$CFG" ] || { echo "no config at $CFG"; exit 1; }
[ -d "$KEXT" ] || { echo "no kext at $KEXT"; exit 1; }

STAMP=$(date +%Y%m%d-%H%M%S)
cp "$CFG" "$EFI/EFI/OC/config.plist.before-mt79-$STAMP"

rm -rf "$DST"
cp -R "$KEXT" "$DST"
chown -R root:wheel "$DST"

# Drop any previous entry, then append a fresh one.
if /usr/libexec/PlistBuddy -c "Print :Kernel:Add" "$CFG" 2>/dev/null | grep -q "BundlePath = MT79.kext"; then
  IDX=0
  while /usr/libexec/PlistBuddy -c "Print :Kernel:Add:$IDX" "$CFG" >/dev/null 2>&1; do
    BP=$(/usr/libexec/PlistBuddy -c "Print :Kernel:Add:$IDX:BundlePath" "$CFG" 2>/dev/null || true)
    if [ "$BP" = "MT79.kext" ]; then
      /usr/libexec/PlistBuddy -c "Delete :Kernel:Add:$IDX" "$CFG"
      break
    fi
    IDX=$((IDX + 1))
  done
fi

COUNT=$(/usr/libexec/PlistBuddy -c "Print :Kernel:Add" "$CFG" 2>/dev/null | grep -c "Dict {" || true)
/usr/libexec/PlistBuddy \
  -c "Add :Kernel:Add:$COUNT dict" \
  -c "Add :Kernel:Add:$COUNT:Arch string Any" \
  -c "Add :Kernel:Add:$COUNT:BundlePath string MT79.kext" \
  -c "Add :Kernel:Add:$COUNT:Comment string MediaTek MT7922 Wi-Fi driver" \
  -c "Add :Kernel:Add:$COUNT:Enabled bool true" \
  -c "Add :Kernel:Add:$COUNT:ExecutablePath string Contents/MacOS/MT79" \
  -c "Add :Kernel:Add:$COUNT:MaxKernel string " \
  -c "Add :Kernel:Add:$COUNT:MinKernel string " \
  -c "Add :Kernel:Add:$COUNT:PlistPath string Contents/Info.plist" \
  "$CFG"

plutil -lint "$CFG" >/dev/null
echo "injected MT79.kext at Kernel:Add:$COUNT (backup: config.plist.before-mt79-$STAMP)"
