// SPDX-License-Identifier: GPL-2.0-only
#include "Mt79Driver.hpp"
#include "Mt79UserClient.hpp"

#include <sys/mbuf.h>

#include "Mt79FwBlob.h"

#include <kern/clock.h>
#include <pexpert/pexpert.h>

#if MT79_WITH_IO80211
#define super IO80211Controller
#elif MT79_WITH_NETIF
#define super IOEthernetController
#else
#define super IOService
#endif

#if MT79_WITH_IO80211
OSDefineMetaClassAndStructors(com_mt79_driver, IO80211Controller)
#elif MT79_WITH_NETIF
OSDefineMetaClassAndStructors(com_mt79_driver, IOEthernetController)
#else
OSDefineMetaClassAndStructors(com_mt79_driver, IOService)
#endif

namespace {

constexpr uint32_t kDefaultChannel = 149;
constexpr uint32_t kDefaultWidth = 80;

/* ---- HAL shims ---------------------------------------------------------- */

uint32_t halRead32(void *ctx, uint32_t off) {
  return static_cast<com_mt79_driver *>(ctx)->barRead(off);
}

void halWrite32(void *ctx, uint32_t off, uint32_t val) {
  static_cast<com_mt79_driver *>(ctx)->barWrite(off, val);
}

uint64_t halNowUs(void *ctx) { return static_cast<com_mt79_driver *>(ctx)->nowMicros(); }

void halDelayUs(void *ctx, uint32_t us) { static_cast<com_mt79_driver *>(ctx)->delayMicros(us); }

void halBarrier(void *) { OSSynchronizeIO(); }

bool halDmaAlloc(void *ctx, uint32_t bytes, uint32_t align, mt79::DmaBlock *out) {
  return static_cast<com_mt79_driver *>(ctx)->dmaAlloc(bytes, align, out);
}

void *halAlloc(void *ctx, uint32_t bytes) { return static_cast<com_mt79_driver *>(ctx)->plainAlloc(bytes); }

void halDealloc(void *ctx, void *ptr, uint32_t bytes) {
  static_cast<com_mt79_driver *>(ctx)->plainFree(ptr, bytes);
}

void halLog(void *ctx, const char *msg) { static_cast<com_mt79_driver *>(ctx)->logLine(msg); }

} // namespace

/* ------------------------------------------------------------------------ */
/* Lifecycle                                                                */
/* ------------------------------------------------------------------------ */

bool com_mt79_driver::init(OSDictionary *dictionary) {
  if (!super::init(dictionary)) return false;
  fPollIntervalMs = 10;
  return true;
}

void com_mt79_driver::free() {
  stopCore();

  if (fStartGuard != nullptr) {
    fStartGuard->cancelTimeout();
    if (fWorkLoop != nullptr) fWorkLoop->removeEventSource(fStartGuard);
    fStartGuard->release();
    fStartGuard = nullptr;
  }
  if (fTimer != nullptr) {
    fTimer->release();
    fTimer = nullptr;
  }
#if MT79_WITH_IO80211
  /* Before the work loop: the fault reporter holds a reference to it. */
  freeCCLogs();
#endif
  if (fWorkLoop != nullptr) {
    fWorkLoop->release();
    fWorkLoop = nullptr;
  }
  if (fLock != nullptr) {
    IOLockFree(fLock);
    fLock = nullptr;
  }
  if (fArenaBuf != nullptr) {
    fArenaBuf->release();
    fArenaBuf = nullptr;
  }
  if (fBarMap != nullptr) {
    fBarMap->release();
    fBarMap = nullptr;
  }
  super::free();
}

IOService *com_mt79_driver::probe(IOService *provider, SInt32 *score) {
  /* Progress is recorded as properties on the provider, not in the log.
   * IOLog from this kext does not survive into either the boot console or the
   * unified log (searched: zero "MT79:" entries in four hours of log), while
   * the family's own IOLog does. The IOPCIDevice node stays in the registry no
   * matter what start() decides, so `ioreg -n pci14c3,616` reports exactly how
   * far the driver got -- readable on the next boot, hang or not. */
  if (provider != nullptr) provider->setProperty("MT79Probe", "entered");

  IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
  if (pci == nullptr) return nullptr;

  /* The personality already filters on vendor/device; double-check here so an
   * accidental broad match can never touch another card. */
  const UInt16 vendor = pci->configRead16(kIOPCIConfigVendorID);
  if (vendor != mt79::PCI_VENDOR_MEDIATEK) {
    IOLog("MT79: probe rejected, vendor 0x%04x is not MediaTek\n", vendor);
    return nullptr;
  }

  if (score != nullptr) *score = 9000;
  return this;
}

bool com_mt79_driver::start(IOService *provider) {
  /* First statement in the whole driver, deliberately. A hang leaves no panic
   * report and no nvram record, so the only way to tell "the driver ran and then
   * blocked" from "the driver never ran" is to have a line on the boot console
   * that precedes everything else. If this line is missing from a frozen screen,
   * nothing below it executed. */
  IOLog("MT79: start entered, provider %p\n", provider);
  if (provider != nullptr) provider->setProperty("MT79Start", "entered");

  /* `mt79mode` walks the bring-up one rung at a time, because a hang leaves
   * nothing behind to read afterwards -- no panic report, no nvram record, and
   * (measured) no unified-log entry from this kext. Each rung is a yes/no boot:
   *  0  presence test -- the bundle loads and matches, then refuses the device.
   *     Nothing below runs: no work loop, no IO80211, no hardware.
   *  1  work loop only -- build the Airport work queue, then refuse. Isolates
   *     loop creation from everything the family does with it.
   *  2  work loop + super::start(), then mt79stage decides how far into the
   *     device bring-up it goes (0 leaves the hardware untouched).
   *  3  the stand-alone build's behaviour (no IO80211 involvement). */
  int mode = MT79_WITH_IO80211 ? 2 : 3;
  PE_parse_boot_argn("mt79mode", &mode, sizeof(mode));
  setProperty("MT79Mode", (uint64_t)mode, 32);
  if (mode == 0) {
    IOLog("MT79: mt79mode=0, presence test only, refusing the device\n");
    if (provider != nullptr) provider->setProperty("MT79Start", "mode0-stop");
    return false;
  }

  /* Safety gate: `mt79=0` in boot-args makes the driver do nothing at all, so a
   * bad bring-up can never lock the machine out of a normal boot. Checked before
   * anything else, including the Airport work loop. */
  int enable = 1;
  PE_parse_boot_argn("mt79", &enable, sizeof(enable));
  if (enable == 0) {
    IOLog("MT79: disabled by boot-arg mt79=0, not touching the device\n");
    return false;
  }

#if MT79_WITH_IO80211
  /* The Airport family does not create the work loop for us. IONetworkController
   * ::start() calls createWorkLoop() and returns false when it gets nothing, and
   * IO80211Controller implements createWorkLoop() as a tail call into
   * createWorkQueue(), whose body is `xor eax, eax; ret`. Building the loop here,
   * before super::start(), also matches the order the reference driver uses: it
   * puts its CC log pipes on this loop and only then lets the family chain run. */
  if (!createWorkQueue()) {
    IOLog("MT79: cannot create the Airport work queue\n");
    return false;
  }
  IOLog("MT79: work loop %p ready before super::start\n", fWorkLoop);
  provider->setProperty("MT79Start", "workqueue-ok");
  if (mode == 1) {
    /* The loop exists now. If the machine comes up, loop creation is innocent
     * and everything that hangs is inside the family chain below. */
    IOLog("MT79: mt79mode=1, work loop built, refusing before super::start\n");
    provider->setProperty("MT79Start", "mode1-stop");
    return false;
  }
#endif

#if MT79_WITH_IO80211
  /* The family reads getLogger()/getLogPipes() during start(), so the pipes
   * have to exist before the call. Building them after is useless. */
  if (!initCCLogs()) {
    IOLog("MT79: cannot build the Airport control-path plumbing\n");
    provider->setProperty("MT79Start", "cclogs-failed");
    return false;
  }
  provider->setProperty("MT79Start", "cclogs-ok");
  IOLog("MT79: control path ready (logger %p, reporter %p), entering IO80211Controller::start\n",
        fLogger, fFaultReporter);
  /* Dead-man switch. A hang inside the family chain leaves nothing at all
   * behind: no panic report, no nvram record, no log entry (measured -- this
   * kext's IOLog never reaches either console or unified log). So do not wait
   * for evidence that will never appear: force a panic from our own work loop
   * if the call has not returned by the deadline. A panic dumps every thread's
   * stack, including the boot thread parked inside Apple's code, which is
   * exactly the question being asked. */
  fStartGuard = IOTimerEventSource::timerEventSource(this, &com_mt79_driver::startGuardTrampoline);
  if (fStartGuard != nullptr && fWorkLoop != nullptr &&
      fWorkLoop->addEventSource(fStartGuard) == kIOReturnSuccess) {
    fStartGuard->setTimeoutMS(30000);
  } else {
    IOLog("MT79: start guard unavailable, a hang here will be silent\n");
    OSSafeReleaseNULL(fStartGuard);
  }
#endif
  const bool family_started = super::start(provider);
#if MT79_WITH_IO80211
  if (fStartGuard != nullptr) {
    fStartGuard->cancelTimeout();
    fWorkLoop->removeEventSource(fStartGuard);
    fStartGuard->release();
    fStartGuard = nullptr;
  }
#endif
  if (!family_started) {
#if MT79_WITH_IO80211
    IOLog("MT79: IO80211Controller::start refused; work loop was %p\n", fWorkLoop);
    provider->setProperty("MT79Start", "super-start-failed");
#endif
    return false;
  }
#if MT79_WITH_IO80211
  IOLog("MT79: IO80211Controller::start returned true\n");
  provider->setProperty("MT79Start", "super-start-ok");
#endif

  fProvider = OSDynamicCast(IOPCIDevice, provider);
  if (fProvider == nullptr) {
    IOLog("MT79: provider is not an IOPCIDevice\n");
    return false;
  }

  /* Memory space + bus master: without the latter the WFDMA cannot fetch a
   * single descriptor, and the bring-up fails in a confusing way. */
  UInt16 command = fProvider->configRead16(kIOPCIConfigCommand);
  command |= kIOPCICommandMemorySpace | kIOPCICommandBusMaster;
  fProvider->configWrite16(kIOPCIConfigCommand, command);

  if (!mapBar()) return false;
  if (!setupDmaArena()) return false;

  fLock = IOLockAlloc();
  if (fLock == nullptr) {
    IOLog("MT79: cannot allocate device lock\n");
    return false;
  }

  /* super::start() already asked us for one through createWorkLoop(); only the
   * stand-alone (non-IO80211) build gets here without a loop. */
  if (fWorkLoop == nullptr) fWorkLoop = IOWorkLoop::workLoop();
  if (fWorkLoop == nullptr) {
    IOLog("MT79: cannot create work loop\n");
    return false;
  }
  fTimer = IOTimerEventSource::timerEventSource(this, &com_mt79_driver::timerTrampoline);
  if (fTimer == nullptr || fWorkLoop->addEventSource(fTimer) != kIOReturnSuccess) {
    IOLog("MT79: cannot create poll timer\n");
    return false;
  }

  /* Staged bring-up. A lock-up gives no log at all, so "did the family chain
   * pass?" and "did the device come up?" have to be two separate boots.
   * mt79stage=0 stops right after super::start() with the device untouched,
   * 1 adds firmware + core, 2 is the full path. The default is 0 on the Airport
   * build: an unpowered controller cannot hang the machine. */
  int stage = MT79_WITH_IO80211 ? 0 : 2;
  PE_parse_boot_argn("mt79stage", &stage, sizeof(stage));
  setProperty("MT79Stage", (uint64_t)stage, 32);
  if (stage < 1) {
    IOLog("MT79: mt79stage=%d, family chain passed, device left untouched\n", stage);
    registerService();
    return true;
  }
  IOLog("MT79: mt79stage=%d, starting firmware and core\n", stage);

  if (!loadFirmwareImages()) return false;
  if (!startCore()) return false;

  fStartTime = nowMicros();
  armTimer(fPollIntervalMs);

#if MT79_WITH_NETIF && !MT79_WITH_IO80211
  /* Register the Ethernet interface. attachInterface() prepares the controller
   * (publishing kIOPacketFilters and kIOMACAddress), then calls our
   * createInterface(); building the interface before that fails inside
   * IOEthernetInterface::init because those properties are not there yet. */
  {
    int data_on = 1;
    PE_parse_boot_argn("mt79data", &data_on, sizeof(data_on));
    fDataPlane = (data_on != 0);

    fNetIf = nullptr;
    if (attachInterface(&fNetIf, true) && fNetIf != nullptr) {
      fNetIfStage = 4;
      /* Only now is there an interface to hand frames to: connecting the sink
       * any earlier means the core can call inputPacket() on a half-built
       * interface, which is how the first attempt panicked. */
      if (fDataPlane && fDev != nullptr) {
        fDev->set_data_sink(&com_mt79_driver::rx8023Trampoline, this);
      }
      IOLog("MT79: ethernet interface registered (data plane %s)\n",
            fDataPlane ? "on" : "off");
    } else {
      fNetIfStage = 3;
      IOLog("MT79: attachInterface failed\n");
      OSSafeReleaseNULL(fNetIf);
    }
    setProperty("MT79NetIfStage", fNetIfStage, 32);
  }
#endif

#if MT79_WITH_IO80211
  /* No interface yet: the primary interface has to be an IO80211SkywalkInterface
   * subclass (Apple's, slot for slot), and building that correctly is the next
   * milestone. This build exists to answer one question -- does the kernel accept
   * this vtable at all -- so it loads, brings the radio up, and stops there. */
  IOLog("MT79: IO80211 controller started without an interface (vtable test build)\n");
#endif

  setProperty("MT79State", "running");
  registerService();
  IOLog("MT79: service registered, polling every %u ms\n", fPollIntervalMs);
  return true;
}

void com_mt79_driver::stop(IOService *provider) {
  if (fTimer != nullptr) fTimer->cancelTimeout();
#if MT79_WITH_NETIF && !MT79_WITH_IO80211
  fEnabled = false;
  if (fDev != nullptr) fDev->set_data_sink(nullptr, nullptr);
#endif
#if MT79_WITH_IO80211 || MT79_WITH_NETIF
  if (fNetIf != nullptr) {
    detachInterface(fNetIf, true);
    OSSafeReleaseNULL(fNetIf);
#if MT79_WITH_IO80211
    fInterface = nullptr;
#endif
  }
#endif
  stopCore();
  if (fWorkLoop != nullptr) fWorkLoop->removeEventSource(fTimer);
  super::stop(provider);
}

/* ------------------------------------------------------------------------ */
/* Platform resources                                                       */
/* ------------------------------------------------------------------------ */

bool com_mt79_driver::mapBar() {
  IOMemoryDescriptor *mem = fProvider->getDeviceMemoryWithIndex(0);
  if (mem == nullptr) {
    IOLog("MT79: BAR0 memory descriptor missing\n");
    return false;
  }
  fBarMap = fProvider->mapDeviceMemoryWithIndex(0);
  if (fBarMap == nullptr) {
    IOLog("MT79: BAR0 map failed\n");
    return false;
  }
  fBar = reinterpret_cast<volatile uint32_t *>(fBarMap->getVirtualAddress());
  fBarLength = static_cast<uint32_t>(fBarMap->getLength());
  IOLog("MT79: BAR0 mapped, %u bytes at %p\n", fBarLength, (void *)fBar);
  return fBarLength >= 0x100000;
}

bool com_mt79_driver::setupDmaArena() {
  /* One physically contiguous, 32-bit addressable arena: the WFDMA descriptors
   * carry 32-bit buffer pointers, so the whole pool must sit below 4 GiB. */
  fArenaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, kIOMemoryPhysicallyContiguous, mt79::MT79_DMA_ARENA_BYTES,
      0x00000000FFFFF000ull);
  if (fArenaBuf == nullptr) {
    IOLog("MT79: DMA arena allocation failed (%u bytes below 4 GiB)\n", mt79::MT79_DMA_ARENA_BYTES);
    return false;
  }

  IOPhysicalAddress seg_len = 0;
  const IOPhysicalAddress base = fArenaBuf->getPhysicalSegment(0, &seg_len, 0);
  if (base == 0 || seg_len < mt79::MT79_DMA_ARENA_BYTES) {
    IOLog("MT79: DMA arena is not contiguous (segment %u of %u)\n", (unsigned)seg_len,
          mt79::MT79_DMA_ARENA_BYTES);
    return false;
  }

  fArenaVA = static_cast<uint8_t *>(fArenaBuf->getBytesNoCopy());
  fArenaPA = base;
  fArenaSize = mt79::MT79_DMA_ARENA_BYTES;
  fArenaUsed = 0;
  IOLog("MT79: DMA arena %u bytes, physical 0x%llx\n", fArenaSize, (unsigned long long)fArenaPA);
  return true;
}

uint32_t com_mt79_driver::barRead(uint32_t off) {
  if (fBar == nullptr || off + 4 > fBarLength) return 0xffffffffu;
  return fBar[off >> 2];
}

void com_mt79_driver::barWrite(uint32_t off, uint32_t value) {
  if (fBar == nullptr || off + 4 > fBarLength) return;
  fBar[off >> 2] = value;
}

uint64_t com_mt79_driver::nowMicros() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000ull;
}

void com_mt79_driver::delayMicros(uint32_t us) {
  if (us >= 1000) {
    IOSleep(us / 1000);
  } else if (us > 0) {
    IODelay(us);
  }
}

bool com_mt79_driver::dmaAlloc(uint32_t bytes, uint32_t align, mt79::DmaBlock *out) {
  if (out == nullptr || bytes == 0) return false;
  if (align < 16) align = 16;

  const uint32_t start = (fArenaUsed + align - 1) & ~(align - 1);
  if (start + bytes > fArenaSize) {
    IOLog("MT79: DMA arena exhausted (%u + %u > %u)\n", start, bytes, fArenaSize);
    return false;
  }
  fArenaUsed = start + bytes;

  out->va = fArenaVA + start;
  out->pa = fArenaPA + start;
  out->len = bytes;
  return true;
}

void *com_mt79_driver::plainAlloc(uint32_t bytes) { return IOMalloc(bytes); }

void com_mt79_driver::plainFree(void *ptr, uint32_t bytes) {
  if (ptr != nullptr) IOFree(ptr, bytes);
}

void com_mt79_driver::logLine(const char *msg) { IOLog("%s\n", msg); }

/* ------------------------------------------------------------------------ */
/* Core bring-up                                                            */
/* ------------------------------------------------------------------------ */

bool com_mt79_driver::loadFirmwareImages() {
  fPatchBlob = mt79::kMt7922PatchBlob;
  fPatchLen = mt79::kMt7922PatchBlobLen;
  fRamBlob = mt79::kMt7922RamBlob;
  fRamLen = mt79::kMt7922RamBlobLen;

  if (fPatchLen == 0 || fRamLen == 0) {
    IOLog("MT79: kext was built without embedded firmware "
          "(put the MT7922 blobs in firmware/ and rebuild)\n");
    return false;
  }
  IOLog("MT79: embedded firmware patch=%u ram=%u bytes\n", fPatchLen, fRamLen);
  return true;
}

bool com_mt79_driver::startCore() {
  mt79::Hal hal;
  hal.ctx = this;
  hal.read32 = halRead32;
  hal.write32 = halWrite32;
  hal.monotonic_us = halNowUs;
  hal.delay_us = halDelayUs;
  hal.barrier = halBarrier;
  hal.dma_alloc = halDmaAlloc;
  hal.alloc = halAlloc;
  hal.dealloc = halDealloc;
  hal.log = halLog;

  mt79::Str err;
  fDev = mt79::device_create(hal, &err);
  if (fDev == nullptr) {
    IOLog("MT79: device_create failed: %s\n", err.c_str());
    return false;
  }

  mt79::OpenParams params;
  params.patch.data = fPatchBlob;
  params.patch.len = fPatchLen;
  params.ram.data = fRamBlob;
  params.ram.len = fRamLen;
  params.channel = kDefaultChannel;
  params.width_mhz = kDefaultWidth;
  params.verbose = true;
  /* Milestone 1 goal is "is the radio alive": sweep until beacons appear,
   * then park. Disable with the MT79NoScan property once association exists. */
  params.scan = (OSDynamicCast(OSBoolean, getProperty("MT79NoScan")) != kOSBooleanTrue);
  params.scan_dwell_ms = 400;

  /* Optional overrides, e.g. "MT79Channel" = 44 in the device properties. */
  OSNumber *ch = OSDynamicCast(OSNumber, getProperty("MT79Channel"));
  if (ch != nullptr) params.channel = static_cast<uint8_t>(ch->unsigned32BitValue());
  OSNumber *bw = OSDynamicCast(OSNumber, getProperty("MT79Width"));
  if (bw != nullptr) params.width_mhz = static_cast<uint16_t>(bw->unsigned32BitValue());

  const uint64_t t0 = nowMicros();
  if (!fDev->boot(params, &err)) {
    IOLog("MT79: bring-up failed after %llu ms: %s\n", (unsigned long long)((nowMicros() - t0) / 1000),
          err.c_str());
    return false;
  }
  IOLog("MT79: bring-up took %llu ms\n", (unsigned long long)((nowMicros() - t0) / 1000));

  {
    /* MAC as text: several bring-up questions came down to "what address did
     * the firmware actually give us". */
    char m[18];
    for (int i = 0; i < 6; i++) {
      static const char kHex[] = "0123456789abcdef";
      m[i * 3] = kHex[(fDev->mac[i] >> 4) & 0xf];
      m[i * 3 + 1] = kHex[fDev->mac[i] & 0xf];
      m[i * 3 + 2] = (i == 5) ? '\0' : ':';
    }
    setProperty("MT79Mac", m);
  }

  setProperty("MT79ChipId", fDev->chip_id, 32);
  setProperty("MT79HwRev", fDev->hw_rev, 32);
  setProperty("MT79Channel", static_cast<uint32_t>(fDev->channel), 32);
  setProperty("MT79Width", static_cast<uint32_t>(fDev->width_mhz), 32);
  return true;
}

void com_mt79_driver::stopCore() {
  if (fDev != nullptr) {
    fDev->shutdown();
    mt79::device_destroy(fDev);
    fDev = nullptr;
  }
}

/* ------------------------------------------------------------------------ */
/* Polling                                                                  */
/* ------------------------------------------------------------------------ */

void com_mt79_driver::timerTrampoline(OSObject *owner, IOTimerEventSource *sender) {
  (void)sender;
  static_cast<com_mt79_driver *>(owner)->timerFired();
}

void com_mt79_driver::startGuardTrampoline(OSObject *owner, IOTimerEventSource *sender) {
  (void)owner;
  (void)sender;
  /* Deliberate panic: the machine is already unusable at this point, and this
   * is the only way to learn where the boot thread is stuck. The panic string
   * also names this driver, so a panic log on the ESP is unambiguous. */
  panic("MT79: IO80211Controller::start() did not return within 30s");
}

void com_mt79_driver::armTimer(uint32_t ms) {
  if (fTimer != nullptr) fTimer->setTimeoutMS(ms);
}

void com_mt79_driver::timerFired() {
  if (fDev == nullptr) return;

  if (fLock != nullptr) IOLockLock(fLock);
  (void)fDev->poll(&com_mt79_driver::rxTrampoline, this);
  fPollRuns++;
  const bool publish = ((fPollRuns & 0xffu) == 0);
  if (publish) publishStats();
#if MT79_WITH_NETIF && !MT79_WITH_IO80211
  updateLinkStatus();
#endif
  if (fLock != nullptr) IOLockUnlock(fLock);

  armTimer(fPollIntervalMs);
}

IOReturn com_mt79_driver::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                        OSDictionary *properties, IOUserClient **handler) {
  (void)type;
  (void)properties;

  auto *client = new com_mt79_userclient;
  if (client == nullptr) return kIOReturnNoMemory;

  if (!client->initWithTask(owningTask, securityID, 0, properties) || !client->attach(this) ||
      !client->start(this)) {
    client->detach(this);
    client->release();
    return kIOReturnError;
  }

  *handler = client;
  return kIOReturnSuccess;
}

void com_mt79_driver::rxTrampoline(void *ctx, const mt79::RxFrame &frame) {
  static_cast<com_mt79_driver *>(ctx)->onFrame(frame);
}

void com_mt79_driver::onFrame(const mt79::RxFrame &frame) {
  fFramesSeen++;

  const bool is_beacon =
      frame.len >= 24 && (frame.data[0] & 0xfcu) == 0x80u && (frame.data[0] >> 4) == 0x08u;
  if (is_beacon) {
    fBeaconsSeen++;
    /* Rate-limit: one line per 16 beacons, so a scan does not flood dmesg. */
    if ((fBeaconsSeen & 0x0fu) == 1u) {
      IOLog("MT79: beacon #%u len=%u rssi=%d dBm ch=%u\n", fBeaconsSeen, frame.len, frame.dbm,
            frame.channel);
    }
    return;
  }

  /* First few non-beacon frames, to see what the radio actually hears. */
  if (frame.len >= 2 && fFramesSeen <= 8) {
    IOLog("MT79: frame fc=0x%02x%02x len=%u ch=%u rssi=%d\n", frame.data[1], frame.data[0],
          frame.len, frame.channel, frame.dbm);
  }
}

void com_mt79_driver::publishStats() {
  if (fDev == nullptr) return;

  setProperty("MT79Frames", fFramesSeen, 32);
  setProperty("MT79Beacons", fBeaconsSeen, 32);
  setProperty("MT79TxOk", fDev->stats.tx_ok, 32);
  setProperty("MT79TxFull", fDev->stats.tx_full, 32);
  setProperty("MT79RxOk", fDev->stats.rx_ok, 32);
  setProperty("MT79RxBad", fDev->stats.rx_bad, 32);
  setProperty("MT79McuSent", fDev->stats.mcu_sent, 32);
  setProperty("MT79McuFailed", fDev->stats.mcu_failed, 32);
  setProperty("MT79McuEvents", fDev->stats.rx_mcu_events, 32);
  setProperty("MT79RxMgmt", fDev->stats.rx_mgmt, 32);
  setProperty("MT79RxData", fDev->stats.rx_data_frames, 32);
  setProperty("MT79RxCtrl", fDev->stats.rx_ctrl, 32);
  setProperty("MT79LastFc", static_cast<uint32_t>(fDev->last_fc0) |
                                 (static_cast<uint32_t>(fDev->last_fc1) << 8), 32);
  setProperty("MT79LastLen", static_cast<uint32_t>(fDev->last_len), 32);
  setProperty("MT79LastDbm", static_cast<uint32_t>(static_cast<uint8_t>(fDev->last_dbm)), 32);
  setProperty("MT79LastCh", static_cast<uint32_t>(fDev->last_ch), 32);
  setProperty("MT79ChannelNow", static_cast<uint32_t>(fDev->channel), 32);

  /* Station state, so a post-boot check can tell "no association" from
   * "association in progress" without the user client. */
  setProperty("MT79StaState", static_cast<uint32_t>(fDev->sta.state), 32);
  setProperty("MT79StaAid", static_cast<uint32_t>(fDev->sta.aid), 32);
  /* The AP's answer, whatever it is: a rejection status is diagnostic gold. */
  setProperty("MT79StaStatus", static_cast<uint32_t>(fDev->sta.last_status), 32);
  setProperty("MT79StaAuth", fDev->sta.auth_rsp, 32);
  setProperty("MT79StaAssoc", fDev->sta.assoc_rsp, 32);
  setProperty("MT79StaRspLen", fDev->sta_rsp_len, 32);
  setProperty("MT79Eapol", fDev->sta.eapol_rx, 32);
  setProperty("MT79ProgramTries", fDev->program_tries, 32);
  if (fDev->sta_rsp_hex[0] != '\0') setProperty("MT79StaRsp", fDev->sta_rsp_hex);
  setProperty("MT79StaRssi", static_cast<uint32_t>(static_cast<uint8_t>(fDev->sta.rssi)), 32);
  setProperty("MT79StaTx", fDev->sta.tx_data, 32);
  setProperty("MT79StaRx", fDev->sta.rx_data, 32);
  if (fDev->sta_cfg.ssid_len > 0) {
    char ssid[34];
    memcpy(ssid, fDev->sta_cfg.ssid, fDev->sta_cfg.ssid_len);
    ssid[fDev->sta_cfg.ssid_len] = '\0';
    setProperty("MT79StaSsid", ssid);
  }
  setProperty("MT79WidthNow", static_cast<uint32_t>(fDev->width_mhz), 32);

  /* Filter A/B: counts collected after the RX filters were cleared. */
  setProperty("MT79MgmtP2", fDev->stats.rx_mgmt - fDev->mgmt_at_scan_end, 32);
  setProperty("MT79BcnP2", fDev->stats.rx_beacons - fDev->beacons_at_scan_end, 32);
  setProperty("MT79FilterCleared", fDev->diag_unfiltered ? 1 : 0, 32);
  setProperty("MT79DumpTotal", fDev->dump_total, 32);
  if (fDev->rxd_hex[0] != '\0') setProperty("MT79RxDump", fDev->rxd_hex);
  if (fDev->frm_hex[0] != '\0') setProperty("MT79FrmDump", fDev->frm_hex);

  {
    char hist[128];
    int n = snprintf(hist, sizeof(hist), "mgmt");
    size_t used = (n > 0) ? (size_t)n : 0;
    for (uint32_t i = 0; i < 16 && used + 10 < sizeof(hist); i++) {
      if (fDev->mgmt_sub[i] == 0) continue;
      n = snprintf(hist + used, sizeof(hist) - used, " %u:%u", i, fDev->mgmt_sub[i]);
      if (n <= 0) break;
      used += (size_t)n;
    }
    setProperty("MT79FcHist", hist);
  }

  {
    char off[160];
    int n = snprintf(off, sizeof(off), "bcnfc");
    size_t used = (n > 0) ? (size_t)n : 0;
    for (uint32_t i = 0; i < 40 && used + 10 < sizeof(off); i++) {
      if (fDev->bcn_fc_off[i] == 0) continue;
      n = snprintf(off + used, sizeof(off) - used, " %u:%u", i, fDev->bcn_fc_off[i]);
      if (n <= 0) break;
      used += (size_t)n;
    }
    setProperty("MT79BcnFcOff", off);
  }

  /* MIB airtime counters: prove whether the radio demodulates anything at all,
   * independent of what the host managed to dequeue. */
  setProperty("MT79MibRx", fDev->read_reg(0x820ed058u) & 0xffffffu, 32);
  setProperty("MT79MibTx", fDev->read_reg(0x820ed054u) & 0xffffffu, 32);
  setProperty("MT79RxRingIdx", fDev->read_reg(mt79::MT_RX_DATA_RING_BASE + mt79::MT_RING_DMA_IDX),
              32);
  setProperty("MT79RxRingCpu", fDev->read_reg(mt79::MT_RX_DATA_RING_BASE + mt79::MT_RING_CPU_IDX),
              32);

  {
    char scanbuf[192];
    int n = snprintf(scanbuf, sizeof(scanbuf), "%s%s", fDev->scan.active ? "sweeping" :
                     (fDev->scan.done ? "done" : "idle"), "");
    size_t used = (n > 0) ? static_cast<size_t>(n) : 0;
    for (uint32_t i = 0; i < fDev->scan.count && used + 24 < sizeof(scanbuf); i++) {
      n = snprintf(scanbuf + used, sizeof(scanbuf) - used, " %u:%u/%u",
                   fDev->scan.entries[i].channel, fDev->scan.entries[i].frames,
                   fDev->scan.entries[i].beacons);
      if (n <= 0) break;
      used += static_cast<size_t>(n);
    }
    if (scanbuf[0] != '\0') setProperty("MT79Scan", scanbuf);
  }
  setProperty("MT79UptimeMs",
              static_cast<uint32_t>((nowMicros() - fStartTime) / 1000ull), 32);

  if (fLastPublishRuns != fPollRuns) {
    fLastPublishRuns = fPollRuns;
    IOLog("MT79: poll=%u ch=%u frames=%u mgmt=%u beacons=%u data=%u mcu=%u/%u p2mgmt=%u p2bcn=%u\n",
          fPollRuns, fDev->channel, fDev->stats.rx_ok, fDev->stats.rx_mgmt,
          fDev->stats.rx_beacons, fDev->stats.rx_data_frames, fDev->stats.mcu_sent,
          fDev->stats.mcu_failed, fDev->stats.rx_mgmt - fDev->mgmt_at_scan_end,
          fDev->stats.rx_beacons - fDev->beacons_at_scan_end);
  }
}

#if MT79_WITH_NETIF && !MT79_WITH_IO80211
/* ------------------------------------------------------------------------ */
/* IOEthernetController surface                                            */
/* ------------------------------------------------------------------------ */

IONetworkInterface *com_mt79_driver::createInterface() {
  auto *iface = new IOEthernetInterface;
  if (iface == nullptr) return nullptr;
  if (!iface->init(this)) {
    iface->release();
    return nullptr;
  }
  return iface;
}

bool com_mt79_driver::configureInterface(IONetworkInterface *interface) {
  return super::configureInterface(interface);
}

UInt32 com_mt79_driver::outputPacket(mbuf_t packet, void *param) {
  (void)param;
  if (packet == nullptr) return kIOReturnOutputSuccess;

  UInt32 result = kIOReturnOutputDropped;
  const bool usable = (mbuf_type(packet) != MBUF_TYPE_FREE) &&
                      ((mbuf_flags(packet) & MBUF_PKTHDR) != 0);
  if (usable && fDev != nullptr && fLock != nullptr &&
      fDev->sta.state == mt79::StaState::linked) {
    const size_t total = mbuf_pkthdr_len(packet);
    const size_t len = (total != 0) ? total : mbuf_len(packet);
    if (len >= 14 && len <= mt79::MT79_MAX_TX_DATA) {
      uint8_t frame[mt79::MT79_MAX_TX_DATA];
      if (mbuf_copydata(packet, 0, len, frame) == 0) {
        IOLockLock(fLock);
        if (fDev->sta_send_data(frame, static_cast<uint32_t>(len))) {
          result = kIOReturnOutputSuccess;
          fTxDown++;
        }
        IOLockUnlock(fLock);
      }
    }
  }

  if (result != kIOReturnOutputSuccess) fTxDropped++;
  if (mbuf_type(packet) != MBUF_TYPE_FREE) freePacket(packet);
  return result;
}

IOReturn com_mt79_driver::getHardwareAddress(IOEthernetAddress *address) {
  if (address == nullptr || fDev == nullptr) return kIOReturnNotReady;
  memcpy(address->bytes, fDev->mac, 6);
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::enable(IONetworkInterface *interface) {
  (void)interface;
  /* The stack is ready to receive; until this point inputPacket() has no
   * business being called. */
  fEnabled = true;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::disable(IONetworkInterface *interface) {
  (void)interface;
  fEnabled = false;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::getPacketFilters(const OSSymbol *group, UInt32 *filters) const {
  if (group == nullptr || filters == nullptr) return kIOReturnBadArgument;
  if (group != gIONetworkFilterGroup) return kIOReturnUnsupported;
  *filters = kIOPacketFilterUnicast | kIOPacketFilterBroadcast | kIOPacketFilterMulticast |
             kIOPacketFilterPromiscuous;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::setMulticastMode(bool active) {
  (void)active;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
  (void)addrs;
  (void)count;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::setPromiscuousMode(bool active) {
  (void)active;
  return kIOReturnSuccess;
}

/* 802.3 frame from the core -> mbuf -> interface input queue. */
void com_mt79_driver::rx8023Trampoline(void *ctx, const uint8_t *frame, uint32_t len) {
  auto *self = static_cast<com_mt79_driver *>(ctx);
  if (self == nullptr || frame == nullptr || len == 0) return;
  /* Nothing may reach the stack before the interface is enabled, and never
   * after stop() has dropped the reference. */
  if (!self->fEnabled || self->fNetIf == nullptr) return;

  mbuf_t packet = nullptr;
  if (mbuf_allocpacket(MBUF_DONTWAIT, len, nullptr, &packet) != 0 || packet == nullptr) return;
  if ((mbuf_flags(packet) & MBUF_PKTHDR) == 0) {
    mbuf_freem(packet); /* not a packet header mbuf: unusable as an input frame */
    return;
  }
  if (mbuf_copyback(packet, 0, len, frame, MBUF_DONTWAIT) != 0) {
    mbuf_freem(packet);
    return;
  }

  /* inputPacket() takes ownership of the mbuf. */
  self->fNetIf->inputPacket(packet, len);
  self->fRxUp++;
}

/* Association state drives the ifnet link flag, so DHCP only starts once the
 * AP accepted us. */
void com_mt79_driver::updateLinkStatus() {
  if (fDev == nullptr || fNetIf == nullptr) return;

  const bool linked = (fDev->sta.state == mt79::StaState::linked);
  if (linked == fLinkUp) return;
  fLinkUp = linked;

  if (linked) {
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive);
    IOLog("MT79: link up, aid %u rssi %d\n", fDev->sta.aid, fDev->sta.rssi);
  } else {
    setLinkStatus(kIONetworkLinkValid);
    IOLog("MT79: link down (sta state %u)\n", static_cast<unsigned>(fDev->sta.state));
  }
  setProperty("MT79LinkUp", linked ? 1 : 0, 32);
}
#endif /* MT79_WITH_NETIF */

#if MT79_WITH_IO80211

/* ------------------------------------------------------------------------ */
/* IO80211 surface (macOS 26 shape)                                          */
/* ------------------------------------------------------------------------ */

IOReturn com_mt79_driver::getHardwareAddress(IOEthernetAddress *address) {
  if (address == nullptr) return kIOReturnBadArgument;
  if (fDev == nullptr) return kIOReturnNotReady;
  memcpy(address->bytes, fDev->mac, 6);
  return kIOReturnSuccess;
}

/* Commands the Airport stack must not send to a driver that has no offload for
 * them yet. Returning false means "allowed", which for a card that implements
 * none of the special ones is harmless: they would come back unsupported. */
bool com_mt79_driver::isCommandProhibited(int command) {
  (void)command;
  return false;
}

/* The catch-all for requests without a dedicated virtual. Everything the UI
 * needs (scan, associate, keys) arrives here or through the typed getters below;
 * until the Apple80211 layer is written they answer "unsupported" so the UI
 * degrades instead of hanging. */
SInt32 com_mt79_driver::handleCardSpecific(IO80211SkywalkInterface *interface, unsigned long request,
                                           void *data, bool set) {
  (void)interface;
  (void)request;
  (void)data;
  (void)set;
  return kIOReturnUnsupported;
}

IOReturn com_mt79_driver::getDRIVER_VERSION(IO80211SkywalkInterface *interface,
                                            apple80211_version_data *data) {
  (void)interface;
  if (data == nullptr) return kIOReturnBadArgument;
  memset(data, 0, sizeof(*data));
  const char kVersion[] = "mt79-0.1";
  data->string_len = sizeof(kVersion) - 1;
  memcpy(data->string, kVersion, data->string_len);
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::getHARDWARE_VERSION(IO80211SkywalkInterface *interface,
                                             apple80211_version_data *data) {
  (void)interface;
  if (data == nullptr) return kIOReturnBadArgument;
  memset(data, 0, sizeof(*data));
  const char kHardware[] = "MT7922";
  data->string_len = sizeof(kHardware) - 1;
  memcpy(data->string, kHardware, data->string_len);
  return kIOReturnSuccess;
}

/* Only the bits that are true: no 802.11k reporting, no monitor mode, no wowlan.
 * Claiming a capability the driver does not have makes airportd send frames that
 * never get answered. */
IOReturn com_mt79_driver::getCARD_CAPABILITIES(IO80211SkywalkInterface *interface,
                                               apple80211_capability_data *data) {
  (void)interface;
  if (data == nullptr) return kIOReturnBadArgument;
  memset(data, 0, sizeof(*data));
  data->capabilities[0] = 0;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::getPOWER(IO80211SkywalkInterface *interface,
                                   apple80211_power_data *data) {
  (void)interface;
  if (data == nullptr) return kIOReturnBadArgument;
  memset(data, 0, sizeof(*data));
  data->num_radios = 1;
  data->power_state[0] = (fDev != nullptr && fDev->dma_running) ? 1 : 0;
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::setPOWER(IO80211SkywalkInterface *interface,
                                   apple80211_power_data *data) {
  (void)interface;
  if (data == nullptr || data->num_radios < 1) return kIOReturnBadArgument;
  /* The radio is either down (stop the core) or up (start it). Power saving is
   * the firmware's job; this only mirrors the switch. */
  if (data->power_state[0] == 0) {
    if (fDev != nullptr && fDev->dma_running) stopCore();
  } else if (fDev != nullptr && !fDev->dma_running) {
    if (!startCore()) return kIOReturnError;
  }
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::getCOUNTRY_CODE(IO80211SkywalkInterface *interface,
                                          apple80211_country_code_data *data) {
  (void)interface;
  if (data == nullptr) return kIOReturnBadArgument;
  memset(data, 0, sizeof(*data));
  memcpy(data->cc, "US", 2); /* fixed by the MCU channel domain */
  return kIOReturnSuccess;
}

IOReturn com_mt79_driver::setCOUNTRY_CODE(IO80211SkywalkInterface *interface,
                                          apple80211_country_code_data *data) {
  (void)interface;
  (void)data;
  return kIOReturnUnsupported; /* one domain, set at boot */
}

IOReturn com_mt79_driver::setGET_DEBUG_INFO(IO80211SkywalkInterface *interface,
                                            apple80211_debug_command *data) {
  (void)interface;
  (void)data;
  return kIOReturnUnsupported;
}

/* ------------------------------------------------------------------------ */
/* Airport control path (CoreCapture pipes, log stream, fault reporter)      */
/* ------------------------------------------------------------------------ */

/* Ported from the reference driver's initCCLogs(). The shapes matter more than
 * the names: the pipe whose log_data_type is 1 feeds the logger, the one with
 * log_data_type 0 carries datapath events, and the 128-byte one carries state
 * snapshots and backs the fault reporter. */
bool com_mt79_driver::initCCLogs() {
  if (fWorkLoop == nullptr) return false;

  if (fLogPipe == nullptr) {
    CCPipeOptions opts = {};
    opts.pipe_type = 0;
    opts.log_data_type = 1;
    opts.pipe_size = 0x200000;
    opts.min_log_size_notify = 0xccccc;
    opts.notify_threshold = 1000;
    strlcpy(opts.file_name, "Mt79_Logs", sizeof(opts.file_name));
    snprintf(opts.name, sizeof(opts.name), "wlan%d", 0);
    strlcpy(opts.directory_name, "WiFi", sizeof(opts.directory_name));
    opts.pad9 = 0x1000000;
    opts.pad10 = 2;
    opts.file_options = 0;
    opts.log_policy = 0;
    fLogPipe = CCPipe::withOwnerNameCapacity(this, "com.mt79.driver", "DriverLogs", &opts);
    if (fLogPipe == nullptr || !fLogPipe->CCPipe::startPipe()) return false;
  }

  if (fLogger == nullptr) {
    CCStreamOptions streamOpts = {};
    CCStream *stream = CCStream::withPipeAndName(fLogPipe, "MT79", &streamOpts);
    fLogger = OSDynamicCast(CCLogStream, stream);
    if (fLogger == nullptr) {
      OSSafeReleaseNULL(stream);
      return false;
    }
  }

  if (fEventPipe == nullptr) {
    CCPipeOptions opts = {};
    opts.pipe_type = 0;
    opts.log_data_type = 0;
    opts.pipe_size = 0x200000;
    opts.min_log_size_notify = 0xccccc;
    opts.notify_threshold = 1000;
    strlcpy(opts.file_name, "Mt79_Datapath", sizeof(opts.file_name));
    strlcpy(opts.directory_name, "WiFi", sizeof(opts.directory_name));
    /* The reference passes these two halves as a single 64-bit constant. */
    opts.pad9 = 0x2;
    opts.pad10 = 0x02800000;
    fEventPipe = CCPipe::withOwnerNameCapacity(this, "com.mt79.driver", "DatapathEvents", &opts);
    if (fEventPipe == nullptr || !fEventPipe->CCPipe::startPipe()) return false;
  }

  if (fSnapPipe == nullptr) {
    CCPipeOptions opts = {};
    opts.pipe_type = 0x200000001ULL;
    opts.log_data_type = 2;
    opts.pipe_size = 128;
    strlcpy(opts.file_name, "StateSnapshots", sizeof(opts.file_name));
    strlcpy(opts.name, "0", sizeof(opts.name));
    strlcpy(opts.directory_name, "WiFi", sizeof(opts.directory_name));
    fSnapPipe = CCPipe::withOwnerNameCapacity(this, "com.mt79.driver", "StateSnapshots", &opts);
    if (fSnapPipe == nullptr || !fSnapPipe->CCPipe::startPipe()) return false;
  }

  if (fFaultReporter == nullptr) {
    if (fFaultStream == nullptr) {
      CCStreamOptions faultOpts = {};
      faultOpts.stream_type = 1;
      faultOpts.console_level = 0xFFFFFFFFFFFFFFFFULL;
      fFaultStream = CCStream::withPipeAndName(fSnapPipe, "FaultReporter", &faultOpts);
      if (fFaultStream == nullptr) return false;
    }
    CCDataStream *data = OSDynamicCast(CCDataStream, fFaultStream);
    if (data == nullptr) return false;
    CCFaultReporter *core = CCFaultReporter::withStreamWorkloop(data, fWorkLoop);
    if (core == nullptr) return false;
    fFaultReporter = IO80211FaultReporter::allocWithParams(core);
    if (fFaultReporter == nullptr) return false;
  }

  return true;
}

void com_mt79_driver::freeCCLogs() {
  OSSafeReleaseNULL(fFaultReporter);
  OSSafeReleaseNULL(fFaultStream);
  OSSafeReleaseNULL(fLogger);
  OSSafeReleaseNULL(fSnapPipe);
  OSSafeReleaseNULL(fEventPipe);
  OSSafeReleaseNULL(fLogPipe);
}

CCLogStream *com_mt79_driver::getLogger() const { return fLogger; }

CommonFaultReporter *com_mt79_driver::getFaultReporterFromDriver() { return fFaultReporter; }

bool com_mt79_driver::getLogPipes(CCPipe **logPipe, CCPipe **eventPipe,
                                  CCPipe **snapshotsPipe) {
  bool any = false;
  if (logPipe != nullptr) {
    *logPipe = fLogPipe;
    any = any || (fLogPipe != nullptr);
  }
  if (eventPipe != nullptr) {
    *eventPipe = fEventPipe;
    any = any || (fEventPipe != nullptr);
  }
  if (snapshotsPipe != nullptr) {
    *snapshotsPipe = fSnapPipe;
    any = any || (fSnapPipe != nullptr);
  }
  return any;
}

/* ------------------------------------------------------------------------ */
/* Work loop                                                                */
/* ------------------------------------------------------------------------ */
/*
 * IONetworkController::start() calls createWorkLoop() and gives up if it
 * returns false; IO80211Controller implements it as a tail call to
 * createWorkQueue(), whose body is `xor eax, eax; ret`. So the base class
 * cannot supply a loop -- the driver has to. Apple's own Wi-Fi drivers do the
 * same, which is why the Airport surface exposes both spellings.
 *
 * IO80211WorkQueue is what the rest of the family expects (LQM, WCL and the
 * Skywalk glue all take IO80211WorkQueue *), so prefer its factory and fall
 * back to a plain IOWorkLoop if the factory ever declines.
 */
bool com_mt79_driver::createWorkQueue() {
  if (fWorkLoop == nullptr) {
    fWorkLoop = IO80211WorkQueue::workQueue();
    if (fWorkLoop == nullptr) fWorkLoop = IOWorkLoop::workLoop();
  }
  IOLog("MT79: work loop %p (%s)\n", fWorkLoop, fWorkLoop != nullptr ? "ready" : "unavailable");
  return fWorkLoop != nullptr;
}

IO80211WorkQueue *com_mt79_driver::getWorkQueue() const {
  return OSDynamicCast(IO80211WorkQueue, fWorkLoop);
}

bool com_mt79_driver::createWorkLoop() { return createWorkQueue(); }

IOWorkLoop *com_mt79_driver::getWorkLoop() const { return fWorkLoop; }

#endif /* MT79_WITH_IO80211 */

#if MT79_WITH_NETIF && !MT79_WITH_IO80211
/* Declared here to keep the surface list in the header short. */
#endif
