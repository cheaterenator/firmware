#include "GDFUInstaller.h"

#ifdef GDFU_BOOTLOADER

#include <Arduino.h>
#include <nrf_mbr.h>
#include <nrf_sdm.h>

namespace
{
constexpr uint32_t BOOTLOADER_START = 0xF4000;
constexpr uint32_t BOOTLOADER_END = 0xFE000; // the MBR's parameter page
constexpr uint32_t NOT_SET = 0xFFFFFFFF;
} // namespace

// The image is followed by its CRC-32. extra_scripts/nrf52_lto.py keeps this file out of LTO, which cannot see these symbols.
asm(".section .rodata.gdfu_image,\"a\"\n"
    ".balign 4\n"
    "gdfu_image:\n"
    ".incbin \"" GDFU_BOOTLOADER "\"\n"
    ".balign 4\n"
    "gdfu_image_end:\n"
    ".previous\n");
extern "C" const uint32_t gdfu_image[];
extern "C" const uint32_t gdfu_image_end[];

static size_t imageWords()
{
    return gdfu_image_end - gdfu_image - 1;
}

static uint32_t crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFF;
    while (len--) {
        crc ^= *data++;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
    }
    return ~crc;
}

/// Reads the version out of the INFO_UF2.TXT text every UF2 bootloader carries.
static bool findVersion(const void *start, const void *end, char *version, size_t maxLen)
{
    static const char marker[] = "UF2 Bootloader ";
    const size_t len = sizeof(marker) - 1;
    const char *const last = (const char *)end;
    for (const char *p = (const char *)start; p + len < last; p++) {
        if (memcmp(p, marker, len) != 0)
            continue;
        size_t n = 0;
        for (p += len; n < maxLen - 1 && p < last && *p > ' ' && *p < 0x7F; n++)
            version[n] = *p++;
        version[n] = 0;
        return n > 0;
    }
    strlcpy(version, "?", maxLen);
    return false;
}

/// Where the MBR will look: in its own page first, then in UICR.
static uint32_t mbrSetting(uint32_t address, uint32_t uicr)
{
    // The address goes through a volatile: GCC takes a constant one in the first page for a null pointer
    const volatile uint32_t *volatile const setting = (const volatile uint32_t *)address;
    const uint32_t value = *setting;
    return value != NOT_SET ? value : uicr;
}

const char *gdfuInstallCheck(char *installed, char *embedded, size_t maxLen)
{
    const size_t words = imageWords();
    findVersion((const void *)BOOTLOADER_START, (const void *)BOOTLOADER_END, installed, maxLen);
    if (!findVersion(gdfu_image, gdfu_image + words, embedded, maxLen) || words * 4 > BOOTLOADER_END - BOOTLOADER_START ||
        gdfu_image[words] != crc32((const uint8_t *)gdfu_image, words * 4))
        return "image damaged";
    // By version, not by content: the XIAO and XIAO Sense builds of one version differ only in names and USB IDs
    if (strcmp(installed, embedded) == 0)
        return "already installed";
    // A chip that keeps its bootloader elsewhere would end up without one
    if (mbrSetting(MBR_BOOTLOADER_ADDR, NRF_UICR->NRFFW[0]) != BOOTLOADER_START ||
        mbrSetting(MBR_PARAM_PAGE_ADDR, NRF_UICR->NRFFW[1]) != BOOTLOADER_END)
        return "unknown flash layout";
    return nullptr;
}

void gdfuInstall()
{
    uint8_t enabled = 0;
    sd_softdevice_is_enabled(&enabled);
    if (enabled)
        sd_softdevice_disable();

    // The MBR notes the job in its parameter page first, so it resumes after a power cut
    static sd_mbr_command_t command;
    command.command = SD_MBR_COMMAND_COPY_BL;
    command.params.copy_bl.bl_src = const_cast<uint32_t *>(gdfu_image);
    command.params.copy_bl.bl_len = imageWords();
    sd_mbr_command(&command);
}

#endif // GDFU_BOOTLOADER
