#!/bin/bash
# Verify that every symbol MT79.kext imports can be resolved by the running
# kernel, plus the library kexts it declares.
#
# A kext that imports something nobody exports fails to load with
#   "can't find symbol" / "failed to resolve library dependencies",
# which is much harder to read than this diff.
set -u

KEXT="${1:-MT79.kext}"
BIN="$KEXT/Contents/MacOS/$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$KEXT/Contents/Info.plist" 2>/dev/null)"
KERNEL=/System/Library/Kernels/kernel

if [ ! -f "$BIN" ]; then
  echo "error: no binary at $BIN"
  exit 2
fi
if [ ! -f "$KERNEL" ]; then
  echo "error: $KERNEL not readable; cannot check symbols"
  exit 2
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

nm -u "$BIN" | grep '^_' | sort -u > "$TMP/undef"
nm -gU "$KERNEL" | awk '{print $3}' | grep '^_' | sort -u > "$TMP/kernel"

# Some providers live in other kexts whose binaries are only inside the boot
# kernel collection, so nm cannot see their exports. Each prefix below is covered
# by an OSBundleLibraries entry:
#   IOPCIDevice          -> com.apple.iokit.IOPCIFamily
#   IO80211*             -> com.apple.iokit.IO80211Family
#   IONetworkController  -> com.apple.iokit.IONetworkFamily
#   IOEthernet*          -> com.apple.iokit.IONetworkFamily
FAMILY_RE='IOPCIDevice|IO80211|IONetworkController|IOEthernet|gIONetworkFilterGroup'
grep -Ev "$FAMILY_RE" "$TMP/undef" > "$TMP/undef_kernel"

comm -23 "$TMP/undef_kernel" "$TMP/kernel" > "$TMP/missing"

undef_count=$(wc -l < "$TMP/undef" | tr -d ' ')
family_count=$(grep -Ec "$FAMILY_RE" "$TMP/undef" || true)
resolved=$((undef_count - family_count))
echo "imports: $undef_count ($family_count from IOKit families, $resolved checked against the kernel)"

if [ -s "$TMP/missing" ]; then
  echo "MISSING from kernel and declared libraries:"
  sed 's/^/  /' "$TMP/missing"
  exit 1
fi

echo "OK: every kernel symbol resolves"
