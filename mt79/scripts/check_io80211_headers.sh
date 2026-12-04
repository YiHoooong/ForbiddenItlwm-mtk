#!/bin/bash
# Prove the IO80211 private headers from include/Airport still compile in kernel
# mode with the local SDK, before any controller code is written.
#
# Run from the repository root (ForbiddenItlwm-mtk/):  bash mt79/scripts/check_io80211_headers.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SDK="${SDK:-$(xcrun --show-sdk-path 2>/dev/null || echo /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk)}"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/probe.cpp" <<'EOF'
#include <IOKit/IOService.h>
#include "IO80211Controller.h"

class MT79ProbeController : public IO80211Controller {
  OSDeclareDefaultStructors(MT79ProbeController)
public:
  virtual SInt32 apple80211Request(unsigned int, int, IO80211Interface *, void *) APPLE_KEXT_OVERRIDE;
  virtual SInt32 stopDMA() APPLE_KEXT_OVERRIDE;
  virtual UInt32 hardwareOutputQueueDepth(IO80211Interface *) APPLE_KEXT_OVERRIDE;
  virtual SInt32 performCountryCodeOperation(IO80211Interface *, IO80211CountryCodeOp) APPLE_KEXT_OVERRIDE;
  virtual SInt32 enableFeature(IO80211FeatureCode, void *) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(MT79ProbeController, IO80211Controller)
SInt32 MT79ProbeController::apple80211Request(unsigned int, int, IO80211Interface *, void *) { return 0; }
SInt32 MT79ProbeController::stopDMA() { return 0; }
UInt32 MT79ProbeController::hardwareOutputQueueDepth(IO80211Interface *) { return 0; }
SInt32 MT79ProbeController::performCountryCodeOperation(IO80211Interface *, IO80211CountryCodeOp) { return 0; }
SInt32 MT79ProbeController::enableFeature(IO80211FeatureCode, void *) { return 0; }
EOF

# NOTE: __PRIVATE_SPI__ is deliberately NOT defined - it pulls in an
# IONetworkController private method that this SDK does not declare. See
# mt79/docs/MILESTONE2.md.
clang++ -mkernel -fapple-kext -fno-rtti -fno-exceptions -fno-common -nostdinc++ -std=c++14 \
  -DKERNEL=1 -DKERNEL_PRIVATE=1 -D__KERNEL__=1 -D__IO80211_TARGET=__MAC_26_0 \
  -DAIRPORT -DAIRPORT_WCL -DAIRPORT_VTD -DIO80211FAMILY_V2 -DIEEE80211_STA_ONLY \
  -Wno-inconsistent-missing-override -Wno-deprecated-declarations \
  -isysroot "$SDK" \
  -I"$ROOT/include/Airport" \
  -I"$SDK/System/Library/Frameworks/Kernel.framework/Headers" \
  -c "$TMP/probe.cpp" -o "$TMP/probe.o"

echo "OK: IO80211 private headers compile in kernel mode ($(stat -f%z "$TMP/probe.o") bytes)"
