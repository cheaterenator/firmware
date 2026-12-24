// Host stand-ins for the LoRa OTA hardware seams (src/modules/LoraOta/OtaXflash.h, OtaInstall.h hw::, appStart()):
// a 2 MB external NOR flash and the nRF52840's 1 MB internal flash, both with NOR semantics (erase sets 0xFF,
// programming only clears bits), so a write over data that was not erased first shows up as corruption.
// Include once per suite, before the LoRa OTA sources the suite compiles in (OTA_HOST_EMU).
#pragma once

#include "modules/LoraOta/OtaInstall.h"
#include "modules/LoraOta/OtaXflash.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

// Stands in for the built resume stub (ota_stub_blob.h): SP, three vectors linked at 0, room for the descriptor, "code".
static const uint32_t OTA_STUB[] = {0x20018000, 0x25, 0x25, 0x25, 0, 0, 0, 0, 0, 0xC0DE0001, 0xC0DE0002, 0xC0DE0003};

namespace lota_emu
{
struct Reset {
}; // thrown by hw::systemReset(): the test catches it where the device would reboot
struct PowerCut {
}; // thrown in the middle of the internal- or external-flash operation a test picked

static std::vector<uint8_t> xchip(2 * 1024 * 1024, 0xFF);
static std::vector<uint8_t> iflash(0x100000, 0xFF);
static uint32_t appStartAddr = 0x27000;
static uint8_t gpregret = 0;
static uint32_t resets = 0;
static uint32_t xErases = 0;
static uint32_t iflashErases = 0;
// Fault injection: external-flash writes touching [failFrom, failTo) fail, as a power cut mid-write would.
static uint32_t failFrom = 0, failTo = 0;
// External-flash byte that always programs to 0 while the write itself reports success; 0 = none.
static uint32_t stuckAt = 0;
// Every internal-flash erase and word write counts as one operation; power is cut in the middle of number `cutAt`.
constexpr uint32_t NEVER = 0xFFFFFFFF;
static uint32_t ops = 0, cutAt = NEVER;
static uint32_t xOps = 0, xCutAt = NEVER; // the same for external-flash erases and page writes
static uint32_t noise = 1;

static uint32_t rnd()
{
    noise ^= noise << 13;
    noise ^= noise >> 17;
    noise ^= noise << 5;
    return noise;
}

static void reset()
{
    std::fill(xchip.begin(), xchip.end(), 0xFF);
    std::fill(iflash.begin(), iflash.end(), 0xFF);
    appStartAddr = 0x27000;
    gpregret = 0;
    resets = xErases = iflashErases = 0;
    failFrom = failTo = stuckAt = 0;
    ops = xOps = 0;
    cutAt = xCutAt = NEVER;
    noise = 1;
}
} // namespace lota_emu

namespace lora_ota
{
uint32_t appStart()
{
    return lota_emu::appStartAddr;
}
uint32_t imageEnd()
{
    return lota_emu::appStartAddr + 0x1000;
}

namespace xflash
{
uint32_t size()
{
    return lota_emu::xchip.size();
}
bool begin()
{
    return true;
}
void sleep() {}
bool read(uint32_t off, void *buf, size_t len)
{
    if ((uint64_t)off + len > lota_emu::xchip.size())
        return false;
    memcpy(buf, &lota_emu::xchip[off], len);
    return true;
}
bool write(uint32_t off, const void *buf, size_t len)
{
    if ((uint64_t)off + len > lota_emu::xchip.size())
        return false;
    if (off < lota_emu::failTo && off + len > lota_emu::failFrom)
        return false;
    const uint8_t *s = static_cast<const uint8_t *>(buf);
    for (size_t i = 0; i < len; i++)
        lota_emu::xchip[off + i] &= s[i];
    if (lota_emu::stuckAt && lota_emu::stuckAt >= off && lota_emu::stuckAt < off + len)
        lota_emu::xchip[lota_emu::stuckAt] = 0;
    if (lota_emu::xOps++ == lota_emu::xCutAt)
        throw lota_emu::PowerCut{};
    return true;
}
bool eraseSector(uint32_t off)
{
    if (off % SECTOR || off >= lota_emu::xchip.size())
        return false;
    if (lota_emu::xOps++ == lota_emu::xCutAt)
        throw lota_emu::PowerCut{};
    memset(&lota_emu::xchip[off], 0xFF, SECTOR);
    lota_emu::xErases++;
    return true;
}
} // namespace xflash

namespace hw
{
uint8_t gpregretGet()
{
    return lota_emu::gpregret;
}
void gpregretSet(uint8_t v)
{
    lota_emu::gpregret = v;
}
void nvmcErase(uint32_t pageAddr)
{
    if (lota_emu::ops++ == lota_emu::cutAt) { // the page is still whole, already empty, or (not page 0) in between
        const uint32_t how = lota_emu::rnd() % (pageAddr == lota_emu::appStartAddr ? 2 : 3);
        for (uint32_t i = 0; how && i < 4096; i++)
            lota_emu::iflash[pageAddr + i] = how == 1 ? 0xFF : lota_emu::iflash[pageAddr + i] | lota_emu::rnd();
        throw lota_emu::PowerCut{};
    }
    memset(&lota_emu::iflash[pageAddr], 0xFF, 4096);
    lota_emu::iflashErases++;
}
void nvmcWrite(uint32_t addr, const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (words[i] == 0xFFFFFFFF)
            continue;
        const bool cut = lota_emu::ops++ == lota_emu::cutAt;
        uint32_t w;
        memcpy(&w, &lota_emu::iflash[addr + 4 * i], 4);
        w &= cut ? words[i] | lota_emu::rnd() : words[i];
        memcpy(&lota_emu::iflash[addr + 4 * i], &w, 4);
        if (cut)
            throw lota_emu::PowerCut{};
    }
}
void watchdogFeed() {}
void irqDisable() {}
[[noreturn]] void systemReset()
{
    lota_emu::resets++;
    throw lota_emu::Reset{};
}
const volatile uint32_t *flashWords(uint32_t addr)
{
    return reinterpret_cast<const volatile uint32_t *>(&lota_emu::iflash[addr]);
}
} // namespace hw
} // namespace lora_ota
