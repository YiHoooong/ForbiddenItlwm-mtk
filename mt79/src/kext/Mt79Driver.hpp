// SPDX-License-Identifier: GPL-2.0-only
/*
 * Mt79Driver.hpp - macOS kext glue for the MT7922 / MT7921 core.
 *
 * This layer owns exactly four things the core must not know about:
 *   - the IOPCIDevice nub (BAR0 mapping, config space, bus master);
 *   - DMA memory (one 6 MiB physically contiguous, 32-bit addressable arena);
 *   - time (mach_absolute_time) and logging (IOLog);
 *   - the polling work loop that drains the WFDMA rings.
 *
 * The interface is an IOEthernetController, not an IO80211Controller: the
 * Airport family's vtable does not match this SDK (see docs/MILESTONE2.md),
 * while the Ethernet one is public API and loads fine. The cost is that macOS
 * sees a plain Ethernet port; the gain is a working data path today.
 */
#ifndef MT79_DRIVER_HPP
#define MT79_DRIVER_HPP

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOOutputQueue.h>
#include <IOKit/pci/IOPCIDevice.h>

#if MT79_WITH_IO80211
/* Apple80211.h is the entry point that picks the right IO80211Controller per
 * target: with AIRPORT_WCL and __IO80211_TARGET=__MAC_26_0 it pulls
 * macOS26/IO80211ControllerV2.h, whose class carries the twelve virtuals that
 * the plain IO80211Controller.h lacks. Including the latter directly is what
 * produced a vtable six slots shorter than the running family. */
#include "Apple80211.h"

/* The Airport family's control path is built on CoreCapture pipes: start()
 * calls the virtual getLogger() before it does anything else, stores the
 * result in a file-scope global, and every later stage (createIOReporters,
 * setupControlPathLogging, findAndAttachToFaultReporter) reads that global.
 * Returning nullptr there is not "quietly unsupported" -- it hands the family
 * a null logger. These are the pieces the reference driver builds first. */
#include "CCPipe.h"
#include "CCStream.h"
#include "CCLogStream.h"
#include "FaultReporter.h"
#endif

#include "mt79_dev.h"

#if MT79_WITH_IO80211
class com_mt79_driver : public IO80211Controller {
#elif MT79_WITH_NETIF
class com_mt79_driver : public IOEthernetController {
#else
class com_mt79_driver : public IOService {
#endif
  OSDeclareDefaultStructors(com_mt79_driver)

public:
  virtual bool init(OSDictionary *dictionary = nullptr) APPLE_KEXT_OVERRIDE;
  virtual void free() APPLE_KEXT_OVERRIDE;
  virtual IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
  virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
  virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
  virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                 OSDictionary *properties,
                                 IOUserClient **handler) APPLE_KEXT_OVERRIDE;

#if MT79_WITH_NETIF && !MT79_WITH_IO80211
  /* IOEthernetController surface. createInterface()/configureInterface() are
   * called by attachInterface() *after* it has published the packet-filter and
   * MAC-address properties, which IOEthernetInterface::init() requires. */
  virtual IONetworkInterface *createInterface() APPLE_KEXT_OVERRIDE;
  virtual bool configureInterface(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
  virtual UInt32 outputPacket(mbuf_t packet, void *param) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getHardwareAddress(IOEthernetAddress *address) APPLE_KEXT_OVERRIDE;
  virtual IOReturn enable(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
  virtual IOReturn disable(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getPacketFilters(const OSSymbol *group, UInt32 *filters) const APPLE_KEXT_OVERRIDE;
  virtual IOReturn setMulticastMode(bool active) APPLE_KEXT_OVERRIDE;
  virtual IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) APPLE_KEXT_OVERRIDE;
  virtual IOReturn setPromiscuousMode(bool active) APPLE_KEXT_OVERRIDE;
#endif

#if MT79_WITH_IO80211
  /* IO80211 surface, macOS 26 (25G342) shape.
   *
   * The class we derive from is the one Apple80211.h selects for
   * __IO80211_TARGET=__MAC_26_0, i.e. include/Airport/macOS26/IO80211ControllerV2.h.
   * The older include/Airport/IO80211Controller.h (the one the SDK mirrors) is
   * twelve virtuals short, which is what produced the "Malformed vtable" load
   * failure: 457 slots against the running family's 463.
   *
   * Only the pure virtuals are implemented here -- enough for the kernel to
   * accept the vtable and for start() to run. The Apple80211 request surface
   * (scan, associate, keys) is the next milestone. */
  virtual IOReturn getHardwareAddress(IOEthernetAddress *address) APPLE_KEXT_OVERRIDE;
  virtual bool isCommandProhibited(int command) APPLE_KEXT_OVERRIDE;
  virtual SInt32 handleCardSpecific(IO80211SkywalkInterface *interface, unsigned long request,
                                    void *data, bool set) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *interface,
                                     apple80211_version_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *interface,
                                       apple80211_version_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *interface,
                                        apple80211_capability_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getPOWER(IO80211SkywalkInterface *interface,
                            apple80211_power_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn setPOWER(IO80211SkywalkInterface *interface,
                            apple80211_power_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *interface,
                                   apple80211_country_code_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *interface,
                                   apple80211_country_code_data *data) APPLE_KEXT_OVERRIDE;
  virtual IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *interface,
                                     apple80211_debug_command *data) APPLE_KEXT_OVERRIDE;
  virtual CCLogStream *getLogger() const APPLE_KEXT_OVERRIDE;
  virtual CommonFaultReporter *getFaultReporterFromDriver() APPLE_KEXT_OVERRIDE;
  virtual bool getLogPipes(CCPipe **logPipe, CCPipe **eventPipe,
                           CCPipe **snapshotsPipe) APPLE_KEXT_OVERRIDE;

  /* Builds the pipes, the log stream and the fault reporter. Must run before
   * super::start(), because that call is what consumes them. */
  bool initCCLogs();
  void freeCCLogs();

  /* The work loop has to come from the driver: IO80211Controller's own
   * createWorkQueue()/getWorkQueue() are `return 0` stubs, and its
   * createWorkLoop() simply tail-calls createWorkQueue(). Without these four
   * overrides IONetworkController::start() calls createWorkLoop(), gets false,
   * and returns false -- which is exactly what the kernel log shows as
   * "IO80211Controller::start fails". */
  virtual bool createWorkLoop() APPLE_KEXT_OVERRIDE;
  virtual IOWorkLoop *getWorkLoop() const APPLE_KEXT_OVERRIDE;
  virtual bool createWorkQueue() APPLE_KEXT_OVERRIDE;
  virtual IO80211WorkQueue *getWorkQueue() const APPLE_KEXT_OVERRIDE;
#endif

  /* Shared with the debug user client. */
  mt79::Device *device() const { return fDev; }
  IOLock *deviceLock() const { return fLock; }

  /* Called by the HAL shims below. */
  uint32_t barRead(uint32_t off);
  void barWrite(uint32_t off, uint32_t value);
  uint64_t nowMicros();
  void delayMicros(uint32_t us);
  bool dmaAlloc(uint32_t bytes, uint32_t align, mt79::DmaBlock *out);
  void *plainAlloc(uint32_t bytes);
  void plainFree(void *ptr, uint32_t bytes);
  void logLine(const char *msg);

private:
  bool mapBar();
  bool setupDmaArena();
  bool loadFirmwareImages();
  bool startCore();
  void stopCore();
  void armTimer(uint32_t ms);

  static void timerTrampoline(OSObject *owner, IOTimerEventSource *sender);
  static void startGuardTrampoline(OSObject *owner, IOTimerEventSource *sender);
  static void rxTrampoline(void *ctx, const mt79::RxFrame &frame);
  static void rx8023Trampoline(void *ctx, const uint8_t *frame, uint32_t len);
  void timerFired();
  void onFrame(const mt79::RxFrame &frame);
#if MT79_WITH_NETIF && !MT79_WITH_IO80211
  void updateLinkStatus();
#endif
  void publishStats();

#if MT79_WITH_IO80211 || MT79_WITH_NETIF
  IONetworkInterface *fNetIf = nullptr;
#endif
#if MT79_WITH_IO80211
  IO80211Interface *fInterface = nullptr;
#endif
#if MT79_WITH_NETIF && !MT79_WITH_IO80211
  /* Registration outcome, published to the IORegistry: the kernel log is a
   * ring buffer and is gone by the time anyone looks. */
  uint32_t fNetIfStage = 0; /* 0 none, 1 new failed, 2 init failed, 3 attach failed, 4 up */
  bool fEnabled = false;    /* the stack has enabled the interface */
  bool fDataPlane = true;   /* may be turned off with the mt79data boot-arg */
  bool fLinkUp = false;
  uint32_t fRxUp = 0;
  uint32_t fTxDown = 0;
  uint32_t fTxDropped = 0;
#endif
  IOPCIDevice *fProvider = nullptr;
  IOMemoryMap *fBarMap = nullptr;
  volatile uint32_t *fBar = nullptr;
  uint32_t fBarLength = 0;

  IOBufferMemoryDescriptor *fArenaBuf = nullptr;
  uint8_t *fArenaVA = nullptr;
  uint64_t fArenaPA = 0;
  uint32_t fArenaSize = 0;
  uint32_t fArenaUsed = 0;

  const uint8_t *fPatchBlob = nullptr;
  uint32_t fPatchLen = 0;
  const uint8_t *fRamBlob = nullptr;
  uint32_t fRamLen = 0;

  mt79::Device *fDev = nullptr;
  IOLock *fLock = nullptr;
  IOWorkLoop *fWorkLoop = nullptr;
  IOTimerEventSource *fTimer = nullptr;
  /* Fires only if super::start() never returns; see start(). */
  IOTimerEventSource *fStartGuard = nullptr;

#if MT79_WITH_IO80211
  /* Control-path plumbing the Airport family expects to already exist. */
  CCPipe *fLogPipe = nullptr;
  CCPipe *fEventPipe = nullptr;
  CCPipe *fSnapPipe = nullptr;
  CCLogStream *fLogger = nullptr;
  CCStream *fFaultStream = nullptr;
  CommonFaultReporter *fFaultReporter = nullptr;
#endif

  uint32_t fPollIntervalMs = 10;
  uint32_t fPollRuns = 0;
  uint32_t fFramesSeen = 0;
  uint32_t fBeaconsSeen = 0;
  uint32_t fLastPublishRuns = 0;
  uint64_t fStartTime = 0;
};

#endif /* MT79_DRIVER_HPP */
