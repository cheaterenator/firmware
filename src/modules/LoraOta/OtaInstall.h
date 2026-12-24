#pragma once
// Installs a staged image at boot, before the SoftDevice: decompresses it into a checked copy in external flash, then puts a stub
// (stub/ota_stub.c) in page 0 of the application, which writes the copy in and goes on by itself after a power cut. Only a cut
// while page 0 is replaced, about 0.2 s in all, leaves the bootloader waiting for firmware over USB.

#include "OtaProtocol.h"

#if defined(LORA_OTA_NODE) || defined(OTA_HOST_EMU)

#include <stddef.h>
#include <stdint.h>

namespace lora_ota
{

class OtaStaging;

constexpr uint8_t INSTALL_MAGIC = 0xC5; // GPREGRET: not one of the OTAFIX bootloader's values, so it survives the reset
constexpr uint32_t BL_SETTINGS_ADDR = 0xFF000;
constexpr size_t INSTALL_IN_CHUNK = 4096; // compressed bytes read from external flash at a time

// Why an armed install did not start (NoFlash also covers a copy that does not read back). Once the stub is being written,
// installIfRequested() never returns.
enum class InstallResult : uint8_t { NotRequested, NoImage, NoFlash, NoMemory, VerifyFailed };

// Arms the install for the next boot; the caller then reboots.
void requestInstall();

// Checks GPREGRET and, if armed and the staged image is Ready and verifies, installs it and resets.
InstallResult installIfRequested();

// First boot after an install: Installing becomes Installed when the running image hashes to output_sha256,
// else Ready again (the staged image is still whole). Returns true when this boot runs the staged image.
bool finishInstall(OtaStaging &st);

// Hardware access, provided by the firmware (OtaInstall.cpp) or by the host test.
namespace hw
{
uint8_t gpregretGet();
void gpregretSet(uint8_t v);
void nvmcErase(uint32_t pageAddr);
void nvmcWrite(uint32_t addr, const uint32_t *words, size_t count);
void watchdogFeed();
void irqDisable();
[[noreturn]] void systemReset();
#if defined(OTA_HOST_EMU)
const volatile uint32_t *flashWords(uint32_t addr);
#else
__attribute__((always_inline)) inline const volatile uint32_t *flashWords(uint32_t addr)
{
    return reinterpret_cast<const volatile uint32_t *>(addr);
}
#endif
} // namespace hw

} // namespace lora_ota

#endif
