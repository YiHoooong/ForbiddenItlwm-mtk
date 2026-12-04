// SPDX-License-Identifier: GPL-2.0-only
/*
 * Mt79UserClient - debug channel into the running driver.
 *
 * Bring-up questions ("what is RFCR really set to", "are management frames even
 * reaching the host", "what does this record really look like") are answered
 * orders of magnitude faster with live register access than with a rebuild and a
 * reboot each time. This exists for the bring-up phase; it is not needed once the
 * driver is a normal network interface.
 */
#ifndef MT79_USERCLIENT_HPP
#define MT79_USERCLIENT_HPP

#include <IOKit/IOUserClient.h>

#include "Mt79Driver.hpp"
#include "mt79_ioctl.h"

class com_mt79_userclient : public IOUserClient {
  OSDeclareDefaultStructors(com_mt79_userclient)

public:
  virtual bool initWithTask(task_t owningTask, void *securityID, UInt32 type,
                            OSDictionary *properties) APPLE_KEXT_OVERRIDE;
  virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
  virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
  virtual IOReturn clientClose() APPLE_KEXT_OVERRIDE;
  virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                  IOExternalMethodDispatch *dispatch, OSObject *target,
                                  void *reference) APPLE_KEXT_OVERRIDE;

private:
  com_mt79_driver *fDriver = nullptr;
  task_t fTask = nullptr;
  bool fOpened = false;
};

#endif /* MT79_USERCLIENT_HPP */
