#pragma once
// External NOR flash that holds the LoRa OTA staging area (two meta sectors + the compressed image), addressed from 0.
// The nRF52840 QSPI implementation is OtaXflashQspi.cpp; host tests (OTA_HOST_EMU) supply their own.

#include <stddef.h>
#include <stdint.h>

namespace lora_ota
{
namespace xflash
{
constexpr uint32_t SECTOR = 4096; // smallest erase unit
constexpr uint32_t PAGE = 256;    // program page; writes are split at page boundaries

uint32_t size(); // bytes; 0 when the chip did not answer
bool begin();    // powers the chip up; idempotent, every call below does it too
void sleep();    // deep power-down until the next access
bool read(uint32_t off, void *buf, size_t len);
bool write(uint32_t off, const void *buf, size_t len); // into erased flash; any alignment
bool eraseSector(uint32_t off);                        // off is a multiple of SECTOR
} // namespace xflash
} // namespace lora_ota
