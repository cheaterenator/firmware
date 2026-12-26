#pragma once

#include <stddef.h>

// Replaces the bootloader with the GDFU bootloader embedded in this firmware (build flag GDFU_BOOTLOADER).

/// Fills in the installed ("?" if unknown) and embedded versions.
/// @return nullptr when gdfuInstall() can go ahead, otherwise why not.
const char *gdfuInstallCheck(char *installed, char *embedded, size_t maxLen);

/// Has the MBR copy the image over the bootloader and reset. Returns only if the MBR refuses.
/// Call with the flash quiet (nrf52FlashQuiesce()); it turns the SoftDevice off.
void gdfuInstall();
