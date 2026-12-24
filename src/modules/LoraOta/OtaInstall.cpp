#include "OtaInstall.h"

#if defined(LORA_OTA_NODE) || defined(OTA_HOST_EMU)

#include "OtaStaging.h"
#include "OtaUnxz.h"
#include "ota_common/sha256.h"
#include <cstdlib>
#include <cstring>

#if !defined(OTA_HOST_EMU)
#include "nrf.h"
#include "nrf_sdm.h"
#include "nrf_soc.h"
#define OTA_RAMFUNC __attribute__((section(".data.ota_ramfunc"), noinline, optimize("no-tree-loop-distribute-patterns")))
#else
#define OTA_RAMFUNC
#endif

namespace lora_ota
{

namespace
{
constexpr uint32_t PAGE_WORDS = OTA_PAGE / 4;
constexpr uint16_t BANK_VALID_APP = 0x01;
constexpr uint16_t BANK_INVALID_APP = 0xFF;

// OTAFIX bootloader_settings_t (sdk11 bootloader_types.h), at the start of BL_SETTINGS_ADDR.
struct BlSettings {
    uint16_t bank0;
    uint16_t bank0Crc; // 0 = the bootloader does not check the CRC
    uint16_t bank1;
    uint16_t pad;
    uint32_t bank0Size;
    uint32_t sdImageSize;
    uint32_t blImageSize;
    uint32_t appImageSize;
    uint32_t sdImageStart;
};
static_assert(sizeof(BlSettings) == 28, "bootloader settings layout");

struct InstallCtx {
    ota_unxz *dec;
    uint32_t *inBuf;   // INSTALL_IN_CHUNK bytes
    uint32_t *pageBuf; // OTA_PAGE bytes
    uint32_t payloadOff;
    uint32_t payloadLen;
    uint32_t appStart;
    uint32_t outLen;
};

// ---------- second pass: everything below runs once the application flash starts being erased; RAM only.

OTA_RAMFUNC void ramCopyFromFlash(uint32_t addr, uint32_t *buf)
{
    const volatile uint32_t *src = hw::flashWords(addr);
    for (uint32_t i = 0; i < PAGE_WORDS; i++)
        buf[i] = src[i];
}

OTA_RAMFUNC void ramWritePage(uint32_t addr, const uint32_t *buf)
{
    hw::nvmcErase(addr);
    hw::nvmcWrite(addr, buf, PAGE_WORDS);
    hw::watchdogFeed();
}

OTA_RAMFUNC void ramSetBank0(uint32_t *buf, uint16_t bank0, uint32_t size)
{
    ramCopyFromFlash(BL_SETTINGS_ADDR, buf);
    BlSettings *s = reinterpret_cast<BlSettings *>(buf);
    s->bank0 = bank0;
    s->bank0Crc = 0;
    s->bank1 = BANK_INVALID_APP;
    if (bank0 == BANK_VALID_APP) {
        s->bank0Size = size;
        s->sdImageSize = s->blImageSize = s->appImageSize = s->sdImageStart = 0;
    }
    ramWritePage(BL_SETTINGS_ADDR, buf);
}

[[noreturn]] OTA_RAMFUNC void ramInstall(const InstallCtx *c)
{
    // Invalid first: after a power cut from here until the end the bootloader starts no half-written image, it waits for
    // a new one. Stock Adafruit/Seeed bootloaders wait on USB only, not on BLE.
    ramSetBank0(c->pageBuf, BANK_INVALID_APP, 0);
    const uint8_t *in = reinterpret_cast<const uint8_t *>(c->inBuf);
    size_t inPos = 0, inLen = 0;
    uint32_t src = 0, out = c->appStart, total = 0;
    bool end = false;
    while (!end) {
        uint8_t *buf = reinterpret_cast<uint8_t *>(c->pageBuf);
        size_t fill = 0;
        while (fill < OTA_PAGE) {
            if (inPos == inLen) {
                if (src >= c->payloadLen)
                    hw::systemReset(); // truncated stream: stays invalid, bootloader waits in DFU
                uint32_t n = c->payloadLen - src < INSTALL_IN_CHUNK ? c->payloadLen - src : INSTALL_IN_CHUNK;
                hw::xflashReadWords(c->payloadOff + src, c->inBuf, (n + 3) & ~3u);
                src += n;
                inPos = 0;
                inLen = n;
            }
            ota_unxz_ret r = ota_unxz_run(c->dec, in, &inPos, inLen, buf, &fill, OTA_PAGE);
            if (r == OTA_UNXZ_END) {
                end = true;
                break;
            }
            if (r != OTA_UNXZ_OK)
                hw::systemReset(); // corrupt stream: stays invalid, bootloader waits in DFU
        }
        if (fill == 0)
            break;
        for (size_t i = fill; i < OTA_PAGE; i++)
            buf[i] = 0xFF;
        ramWritePage(out, c->pageBuf);
        out += OTA_PAGE;
        total += fill;
    }
    if (total != c->outLen)
        hw::systemReset();
    ramSetBank0(c->pageBuf, BANK_VALID_APP, total);
    hw::systemReset();
}

// ---------- first pass: ordinary code, nothing written yet.

bool vectorTableIsApp(const uint8_t v[8], uint32_t appStart, uint32_t outLen)
{
    uint32_t sp, reset;
    memcpy(&sp, v, 4);
    memcpy(&reset, v + 4, 4);
    return (sp & 0xFFF00000) == 0x20000000 && reset >= appStart && reset < appStart + outLen;
}

bool verifyImage(const ota_common::Manifest &m, uint8_t *inBuf, uint8_t *outBuf)
{
    ota_unxz *dec = ota_unxz_create(m.reserved0 & 0xFF, (m.flags & FLAG_ARMTHUMB) != 0);
    if (!dec)
        return false;
    ota_common::Sha256 sha;
    uint8_t vectors[8];
    size_t vecFill = 0, inPos = 0, inLen = 0;
    uint32_t src = 0, total = 0;
    bool ok = false;
    for (;;) {
        if (inPos == inLen && src < m.payload_length) {
            uint32_t n = m.payload_length - src < INSTALL_IN_CHUNK ? m.payload_length - src : INSTALL_IN_CHUNK;
            if (!xflash::read(PAYLOAD_OFF + src, inBuf, n))
                break;
            src += n;
            inPos = 0;
            inLen = n;
        }
        size_t outPos = 0;
        ota_unxz_ret r = ota_unxz_run(dec, inBuf, &inPos, inLen, outBuf, &outPos, OTA_PAGE);
        for (size_t i = 0; i < outPos && vecFill < sizeof(vectors); i++)
            vectors[vecFill++] = outBuf[i];
        total += outPos;
        if (total > m.output_length)
            break;
        sha.update(outBuf, outPos);
        hw::watchdogFeed();
        if (r == OTA_UNXZ_END) {
            uint8_t digest[ota_common::kSha256Len];
            sha.finish(digest);
            ok = total == m.output_length && vecFill == sizeof(vectors) &&
                 vectorTableIsApp(vectors, appStart(), m.output_length) && memcmp(digest, m.output_sha256, sizeof(digest)) == 0;
            break;
        }
        if (r != OTA_UNXZ_OK || (outPos == 0 && inPos == inLen && src >= m.payload_length))
            break; // corrupt or truncated
    }
    ota_unxz_destroy(dec);
    return ok;
}
} // namespace

void requestInstall()
{
    hw::gpregretSet(INSTALL_MAGIC);
}

InstallResult installIfRequested()
{
    if (hw::gpregretGet() != INSTALL_MAGIC)
        return InstallResult::NotRequested;
    hw::gpregretSet(0); // one attempt per request, whatever happens
    if (!xflash::begin())
        return InstallResult::NoFlash;
    OtaStaging st;
    st.load();
    if (st.state() != StagingState::Ready)
        return InstallResult::NoImage;
    const ota_common::Manifest m = st.manifest();
    uint32_t *inBuf = static_cast<uint32_t *>(malloc(INSTALL_IN_CHUNK));
    uint32_t *pageBuf = static_cast<uint32_t *>(malloc(OTA_PAGE));
    if (!inBuf || !pageBuf) {
        free(inBuf);
        free(pageBuf);
        return InstallResult::NoMemory;
    }
    if (!verifyImage(m, reinterpret_cast<uint8_t *>(inBuf), reinterpret_cast<uint8_t *>(pageBuf))) {
        st.setState(StagingState::Failed);
        free(inBuf);
        free(pageBuf);
        return InstallResult::VerifyFailed;
    }
    InstallCtx c{};
    c.dec = ota_unxz_create(m.reserved0 & 0xFF, (m.flags & FLAG_ARMTHUMB) != 0);
    if (!c.dec) {
        free(inBuf);
        free(pageBuf);
        return InstallResult::NoMemory;
    }
    st.setState(StagingState::Installing);
    c.inBuf = inBuf;
    c.pageBuf = pageBuf;
    c.payloadOff = PAYLOAD_OFF;
    c.payloadLen = m.payload_length;
    c.appStart = appStart();
    c.outLen = m.output_length;
    hw::irqDisable();
    ramInstall(&c);
}

bool finishInstall(OtaStaging &st)
{
    if (st.state() != StagingState::Installing)
        return st.state() == StagingState::Installed;
    const ota_common::Manifest &m = st.manifest();
    const uint8_t *app = reinterpret_cast<const uint8_t *>(const_cast<const uint32_t *>(hw::flashWords(appStart())));
    uint8_t digest[ota_common::kSha256Len];
    ota_common::Sha256::hash(app, m.output_length, digest);
    const bool installed = memcmp(digest, m.output_sha256, sizeof(digest)) == 0;
    st.setState(installed ? StagingState::Installed : StagingState::Ready);
    return installed;
}

#if !defined(OTA_HOST_EMU)
namespace hw
{
uint8_t gpregretGet()
{
    return NRF_POWER->GPREGRET & 0xFF;
}

void gpregretSet(uint8_t v)
{
    uint8_t sd = 0;
    sd_softdevice_is_enabled(&sd);
    if (sd) {
        sd_power_gpregret_clr(0, 0xFF);
        sd_power_gpregret_set(0, v);
    } else {
        NRF_POWER->GPREGRET = v;
    }
}

OTA_RAMFUNC void nvmcErase(uint32_t pageAddr)
{
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Een;
    while (!NRF_NVMC->READY) {
    }
    NRF_NVMC->ERASEPAGE = pageAddr;
    while (!NRF_NVMC->READY) {
    }
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
}

OTA_RAMFUNC void nvmcWrite(uint32_t addr, const uint32_t *words, size_t count)
{
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Wen;
    volatile uint32_t *dst = reinterpret_cast<volatile uint32_t *>(addr);
    for (size_t i = 0; i < count; i++) {
        dst[i] = words[i];
        while (!NRF_NVMC->READY) {
        }
    }
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
}

OTA_RAMFUNC void watchdogFeed()
{
    // The WDT keeps running across the soft reset that started us; reload every enabled channel.
    if (NRF_WDT->RUNSTATUS)
        for (int i = 0; i < 8; i++)
            if (NRF_WDT->RREN & (1u << i))
                NRF_WDT->RR[i] = WDT_RR_RR_Reload;
}

void irqDisable()
{
    __disable_irq();
}

OTA_RAMFUNC void systemReset()
{
    __DSB();
    SCB->AIRCR = (0x5FAUL << SCB_AIRCR_VECTKEY_Pos) | SCB_AIRCR_SYSRESETREQ_Msk;
    __DSB();
    for (;;) {
    }
}

// The QSPI READ task straight from registers: the peripheral is configured and the chip awake (xflash::begin()).
OTA_RAMFUNC void xflashReadWords(uint32_t off, uint32_t *dst, size_t bytes)
{
    NRF_QSPI->READ.SRC = off;
    NRF_QSPI->READ.DST = reinterpret_cast<uint32_t>(dst);
    NRF_QSPI->READ.CNT = bytes;
    NRF_QSPI->EVENTS_READY = 0;
    NRF_QSPI->TASKS_READSTART = 1;
    while (!NRF_QSPI->EVENTS_READY) {
    }
}
} // namespace hw

// Before setup(), the SoftDevice and FreeRTOS: nothing else touches either flash yet.
__attribute__((constructor)) static void loraOtaInstallAtBoot()
{
    installIfRequested();
}
#endif

} // namespace lora_ota

#endif
