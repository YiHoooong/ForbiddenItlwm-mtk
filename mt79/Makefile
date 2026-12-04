# MT79 driver build
#
#   make test     - build and run the host test suite (no KDK needed)
#   make kext     - build MT79.kext (needs a Kernel Debug Kit, see docs/BUILD.md)
#   make clean
#
# The core under src/core is platform-free: the same sources compile here for the
# host tests and inside the kext for macOS.

CXX            ?= clang++
CXXSTD         := -std=c++17
WARN           := -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
OPT            ?= -O2 -g
CORE_DIR       := src/core
TEST_DIR       := tests
BUILD          := build

CORE_SRC       := $(wildcard $(CORE_DIR)/*.cpp)
TEST_SRC       := $(wildcard $(TEST_DIR)/*.cpp)
CORE_OBJ       := $(patsubst $(CORE_DIR)/%.cpp,$(BUILD)/core/%.o,$(CORE_SRC))
TEST_OBJ       := $(patsubst $(TEST_DIR)/%.cpp,$(BUILD)/test/%.o,$(TEST_SRC))
TEST_BIN       := $(BUILD)/mt79_tests

HOST_CXXFLAGS  := $(CXXSTD) $(OPT) $(WARN) -MMD -MP -I$(CORE_DIR) -I$(TEST_DIR)

.PHONY: all test kext clean host-info

all: test

$(BUILD)/core/%.o: $(CORE_DIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(HOST_CXXFLAGS) -c $< -o $@

$(BUILD)/test/%.o: $(TEST_DIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(HOST_CXXFLAGS) -c $< -o $@

$(TEST_BIN): $(CORE_OBJ) $(TEST_OBJ)
	$(CXX) $(CORE_OBJ) $(TEST_OBJ) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN) firmware

clean:
	rm -rf $(BUILD) MT79.kext

.PHONY: ctl

# ---- kext ----------------------------------------------------------------
# Builds against the CommandLineTools SDK. The kernel headers there are complete
# as long as KERNEL is defined: the DriverKit halves of IOPCIDevice.h are behind
# "#if !KERNEL". No Xcode or KDK install is required.
SDK            ?= $(shell xcrun --show-sdk-path 2>/dev/null || echo /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk)
KERNEL_HEADERS := $(SDK)/System/Library/Frameworks/Kernel.framework/Headers
# MacKernelSDK (https://github.com/acidanthera/MacKernelSDK): a complete, fixed
# set of kernel headers. Needed for the IO80211 build only -- Apple's private
# IO80211 headers expect the newer IONetworkingFamily that ships there, not the
# one inside the CommandLineTools SDK.
MKS            ?= ../../MacKernelSDK
KEXT_BUNDLE    := MT79.kext
KEXT_BIN       := $(KEXT_BUNDLE)/Contents/MacOS/MT79
KEXT_SRC       := $(wildcard src/kext/*.cpp) $(BUILD)/gen/Mt79FirmwareBlob.cpp
# IO80211 (Airport) interface: the ForbiddenItlwm route. Subclasses
# IO80211Controller, which is what the system's Wi-Fi UI and, later, AWDL/AirDrop
# need. The class definition must come from Apple80211.h + the macOS26 header
# set: the plain IO80211Controller.h is twelve virtuals short of the running
# family (25G342 has 463 slots) and the kernel rejects the vtable at load time.
# Still needs a reboot test before it is on by default.
IO80211        ?= 0
# Ethernet interface (IOEthernetController): public API, loads on this system.
NETIF          ?= 1
ifeq ($(IO80211),1)
NETIF          := 0
IO80211_INC    := -isystem ../include -iquote ../include/Airport -iquote ../include/Airport/macOS26
IO80211_DEFS   := -DMT79_WITH_IO80211=1 -D__IO80211_TARGET=__MAC_26_0 -DAIRPORT \
                  -DAIRPORT_WCL -DAIRPORT_VTD -DIO80211FAMILY_V2 -DIEEE80211_STA_ONLY \
                  -D__PRIVATE_SPI__
else
IO80211_INC    :=
IO80211_DEFS   := -DMT79_WITH_IO80211=0
endif

ifeq ($(NETIF),1)
NETIF_DEFS     := -DMT79_WITH_NETIF=1
else
NETIF_DEFS     := -DMT79_WITH_NETIF=0
endif

# The IO80211 build compiles against MacKernelSDK instead of the SDK's
# Kernel.framework: same compiler, different (complete) header set.
ifeq ($(IO80211),1)
KEXT_SYSFLAGS  := -nostdinc -nostdinc++ -I$(MKS)/Headers
KEXT_LDFLAGS   := -L$(MKS)/Library/x86_64 -lcc_kext
else
KEXT_SYSFLAGS  := -isysroot $(SDK) -I$(KERNEL_HEADERS)
KEXT_LDFLAGS   := -isysroot $(SDK) -L$(SDK)/usr/lib
endif

KEXT_CXXFLAGS  := $(CXXSTD) -O2 -Wall -Wextra -Wno-unused-parameter \
                  -Wno-inconsistent-missing-override -Wno-deprecated-declarations \
                  -mkernel -fapple-kext -fno-rtti -fno-exceptions -fno-common -nostdinc++ \
                  -DKERNEL=1 -DKERNEL_PRIVATE=1 -D__KERNEL__=1 $(IO80211_DEFS) $(NETIF_DEFS) \
                  -MMD -MP $(KEXT_SYSFLAGS) -I$(CORE_DIR) -Isrc/kext -Iinclude $(IO80211_INC)

kext: host-info firmware-blob
	@mkdir -p $(BUILD)/kext $(KEXT_BUNDLE)/Contents/MacOS $(KEXT_BUNDLE)/Contents/Resources/firmware
	@set -e; for f in $(CORE_SRC) $(KEXT_SRC); do \
	  out=$(BUILD)/kext/$$(basename $$f .cpp).o; \
	  echo "  CXX $$f"; \
	  $(CXX) $(KEXT_CXXFLAGS) -c $$f -o $$out; \
	done
	@echo "  LINK $(KEXT_BIN)"
	$(CXX) -mkernel -fapple-kext -nostdlib -r -Wl,-kext $(KEXT_LDFLAGS) \
	  $(BUILD)/kext/*.o -o $(KEXT_BIN) -lkmodc++ -lkmod
	@cp kext/Info.plist $(KEXT_BUNDLE)/Contents/Info.plist
	@if [ "$(IO80211)" != "1" ]; then \
	  /usr/libexec/PlistBuddy -c "Delete :OSBundleLibraries:com.apple.iokit.IO80211Family" \
	    $(KEXT_BUNDLE)/Contents/Info.plist 2>/dev/null || true; \
	  echo "  deps: kernel + IOPCIFamily + IONetworkingFamily"; \
	fi
	@if [ "$(NETIF)" != "1" ] && [ "$(IO80211)" != "1" ]; then \
	  /usr/libexec/PlistBuddy -c "Delete :OSBundleLibraries:com.apple.iokit.IONetworkingFamily" \
	    $(KEXT_BUNDLE)/Contents/Info.plist 2>/dev/null || true; \
	  echo "  deps: kernel + IOPCIFamily only (no network interface)"; \
	fi
	@if [ -f firmware/WIFI_MT7922_patch_mcu_1_1_hdr.bin ]; then \
	  cp firmware/*.bin $(KEXT_BUNDLE)/Contents/Resources/firmware/; \
	  echo "  bundled firmware into $(KEXT_BUNDLE)/Contents/Resources/firmware"; \
	fi
	@codesign --force --sign - $(KEXT_BUNDLE) 2>/dev/null || echo "  (ad-hoc signing skipped)"
	@echo "built $(KEXT_BUNDLE)"

firmware-blob:
	@mkdir -p $(BUILD)/gen
	@python3 scripts/embed_firmware.py $(BUILD)/gen/Mt79FirmwareBlob.cpp \
	  firmware/WIFI_MT7922_patch_mcu_1_1_hdr.bin firmware/WIFI_RAM_CODE_MT7922_1.bin

# Debug CLI for the user client (user space, links IOKit).
ctl: $(BUILD)
	clang -O2 -Wall -Iinclude tools/mt79ctl.c -o $(BUILD)/mt79ctl \
	  -framework IOKit -framework CoreFoundation

host-info:
	@echo "host: $$(uname -m) $$(sw_vers -productVersion 2>/dev/null)"
	@echo "sdk : $(SDK)"
