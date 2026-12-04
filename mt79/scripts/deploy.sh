#!/bin/bash
# Deploy MT79.kext to the OpenCore EFI that already has an MT79 entry.
#
# Disk numbers change between boots, and picking the wrong one silently copies
# into a data volume (or worse, someone's Windows ESP). This script probes every
# EFI partition, keeps the one whose config.plist actually contains an MT79
# Kernel>Add entry, and refuses to touch anything else.
set -e

KEXT="${1:-./MT79.kext}"
[ -d "$KEXT" ] || { echo "no kext at $KEXT"; exit 1; }

CANDIDATES=$(diskutil list | awk '/ EFI /{print $NF}' | grep -E '^disk[0-9]+s[0-9]+$' || true)
if [ -z "$CANDIDATES" ]; then
  echo "no EFI partitions found"
  exit 1
fi

TARGET=""
MNT=""
for dev in $CANDIDATES; do
  m="/tmp/mt79efi_$dev"
  mkdir -p "$m"
  diskutil mount -mountPoint "$m" "$dev" >/dev/null 2>&1 || continue
  cfg="$m/EFI/OC/config.plist"
  if [ -f "$cfg" ]; then
    if /usr/libexec/PlistBuddy -c "Print :Kernel:Add" "$cfg" 2>/dev/null | grep -q "MT79.kext"; then
      TARGET="$dev"
      MNT="$m"
      break
    fi
  fi
  diskutil unmount "$m" >/dev/null 2>&1 || true
done

if [ -z "$TARGET" ]; then
  echo "no EFI partition with an MT79 entry; run scripts/oc_inject_mt79.sh first"
  exit 1
fi

echo "target: $TARGET mounted at $MNT"
STAMP=$(date +%Y%m%d-%H%M%S)
cp "$MNT/EFI/OC/config.plist" "$MNT/EFI/OC/config.plist.before-deploy-$STAMP"

rm -rf "$MNT/EFI/OC/Kexts/MT79.kext"
cp -R "$KEXT" "$MNT/EFI/OC/Kexts/MT79.kext"
chown -R root:wheel "$MNT/EFI/OC/Kexts/MT79.kext"

if cmp -s "$KEXT/Contents/MacOS/MT79" "$MNT/EFI/OC/Kexts/MT79.kext/Contents/MacOS/MT79"; then
  echo "binary matches the local build"
else
  echo "WARNING: deployed binary differs from the local build"
fi
/usr/libexec/PlistBuddy -c "Print :OSBundleLibraries" "$MNT/EFI/OC/Kexts/MT79.kext/Contents/Info.plist"

diskutil unmount "$MNT" >/dev/null 2>&1 || true
echo "deployed to $TARGET"
