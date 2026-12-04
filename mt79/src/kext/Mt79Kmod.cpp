// SPDX-License-Identifier: GPL-2.0-only
/*
 * Mt79Kmod.cpp - the kmod entry points every kext binary must export.
 *
 * A kext is not just a Mach-O object: the kernel collection linker looks for a
 * "_kmod_info" symbol describing the module, and refuses to load anything that
 * lacks it ("kexts must have a _kmod_info symbol"). Xcode's kext template
 * generates this; when linking by hand it has to be written out.
 *
 * The actual driver is an IOKit class (com_mt79_driver) matched through
 * IOKitPersonalities; these two functions only need to succeed.
 */
#include <mach/kmod.h>
#include <sys/types.h>

extern "C" {

kern_return_t mt79_kmod_start(kmod_info_t *ki, void *data) {
  (void)ki;
  (void)data;
  return KERN_SUCCESS;
}

kern_return_t mt79_kmod_stop(kmod_info_t *ki, void *data) {
  (void)ki;
  (void)data;
  return KERN_SUCCESS;
}

/* Defines `kmod_info` with C linkage, i.e. the Mach-O symbol `_kmod_info`. */
KMOD_EXPLICIT_DECL(com.mt79.driver, "0.1.0", mt79_kmod_start, mt79_kmod_stop)

} // extern "C"
