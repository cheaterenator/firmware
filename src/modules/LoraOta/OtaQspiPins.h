// QSPI flash pins for LoRa OTA staging (port 0). An env may set them; the defaults are the Seeed Xiao nRF52840's P25Q16H.
#pragma once

#ifndef LORA_OTA_QSPI_SCK
#define LORA_OTA_QSPI_SCK 21
#define LORA_OTA_QSPI_CSN 25
#define LORA_OTA_QSPI_IO0 20
#define LORA_OTA_QSPI_IO1 24
#define LORA_OTA_QSPI_IO2 22
#define LORA_OTA_QSPI_IO3 23
#endif
