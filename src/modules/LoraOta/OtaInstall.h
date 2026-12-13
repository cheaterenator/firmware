#pragma once
// Installs a staged image over the application at boot, before the SoftDevice and FreeRTOS start. Two passes over the
// payload in external flash: the first decompresses it and checks the vector table and output_sha256 without writing
// anything (a bad image leaves the node as it was); the second runs from RAM and rewrites the application flash.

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

// Why an armed install did not start. Once the second pass starts, installIfRequested() never returns.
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
// External flash read usable while the application flash is being rewritten (RAM code, no driver calls).
// off, dst and bytes are word aligned; xflash::begin() has run.
void xflashReadWords(uint32_t off, uint32_t *dst, size_t bytes);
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
