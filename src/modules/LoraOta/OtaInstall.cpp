#include "OtaInstall.h"

#if defined(LORA_OTA_NODE) || defined(OTA_HOST_EMU)

#include "OtaStaging.h"
#include "OtaUnxz.h"
#include "ota_common/sha256.h"
#include "stub/OtaResume.h"
#include <cstdlib>
#include <cstring>

#if !defined(OTA_HOST_EMU)
#include "nrf.h"
#include "nrf_sdm.h"
#include "nrf_soc.h"
#include "ota_stub_blob.h" // generated: extra_scripts/lora_ota_stub.py
#define OTA_RAMFUNC __attribute__((section(".data.ota_ramfunc"), noinline))
#else
#define OTA_RAMFUNC
#endif

namespace lora_ota
{

namespace
{
constexpr size_t STUB_VECTORS = 4; // words in the stub's vector table; the descriptor follows (stub/ota_stub.ld)
constexpr uint16_t BANK_VALID_APP = 0x01;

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

struct PlantCtx {
    const uint32_t *stub; // in RAM, vector table and descriptor filled in
    size_t words;
    uint32_t app;
};

// Replaces page 0 with the stub and resets into it. From RAM, as that page holds running code; first two words last, as in
// otaResumePage().
[[noreturn]] OTA_RAMFUNC void ramPlantStub(const PlantCtx *c)
{
    hw::nvmcErase(c->app);
    hw::nvmcWrite(c->app + 8, c->stub + 2, c->words - 2);
    hw::nvmcWrite(c->app, c->stub, 2);
    hw::watchdogFeed();
    hw::systemReset();
}

// The bootloader starts page 0 without a checksum only when the stored CRC is 0. It is, except after a serial DFU.
void clearBank0Crc(uint32_t *buf)
{
    memcpy(buf, const_cast<const uint32_t *>(hw::flashWords(BL_SETTINGS_ADDR)), OTA_PAGE);
    BlSettings *s = reinterpret_cast<BlSettings *>(buf);
    if (s->bank0 == BANK_VALID_APP && s->bank0Crc == 0)
        return;
    s->bank0 = BANK_VALID_APP;
    s->bank0Crc = 0;
    hw::nvmcErase(BL_SETTINGS_ADDR);
    hw::nvmcWrite(BL_SETTINGS_ADDR, buf, OTA_PAGE / 4);
}

bool vectorTableIsApp(const uint8_t *image, uint32_t appStart, uint32_t outLen)
{
    uint32_t sp, reset;
    memcpy(&sp, image, 4);
    memcpy(&reset, image + 4, 4);
    return (sp & 0xFFF00000) == 0x20000000 && reset >= appStart && reset < appStart + outLen;
}

// Decompresses the payload into the image copy (whole pages, 0xFF-padded), checks it and reads it back. NotRequested means no
// objection: *crc is then the copy's CRC-32.
InstallResult expandImage(const ota_common::Manifest &m, uint32_t *inBuf, uint32_t *pageBuf, uint32_t *crc)
{
    ota_unxz *dec = ota_unxz_create(m.reserved0 & 0xFF, (m.flags & FLAG_ARMTHUMB) != 0);
    if (!dec)
        return InstallResult::NoMemory;
    uint8_t *in = reinterpret_cast<uint8_t *>(inBuf), *page = reinterpret_cast<uint8_t *>(pageBuf);
    const uint32_t copy = imageCopyOff(m), copyLen = alignUp(m.output_length);
    ota_common::Sha256 sha;
    size_t inPos = 0, inLen = 0;
    uint32_t src = 0, total = 0;
    bool end = false, readable = true, stored = true, isApp = false;
    *crc = 0xFFFFFFFFu;
    while (!end) {
        size_t fill = 0;
        while (fill < OTA_PAGE && !end) {
            if (inPos == inLen) {
                if (src >= m.payload_length)
                    break; // truncated
                inLen = m.payload_length - src < INSTALL_IN_CHUNK ? m.payload_length - src : INSTALL_IN_CHUNK;
                inPos = 0;
                readable = xflash::read(PAYLOAD_OFF + src, in, inLen);
                if (!readable)
                    break;
                src += inLen;
            }
            const ota_unxz_ret r = ota_unxz_run(dec, in, &inPos, inLen, page, &fill, OTA_PAGE);
            if (r != OTA_UNXZ_OK && r != OTA_UNXZ_END)
                break; // corrupt
            end = r == OTA_UNXZ_END;
        }
        if ((!end && fill < OTA_PAGE) || total + fill > m.output_length) {
            end = false;
            break;
        }
        if (fill == 0)
            break;
        if (total == 0)
            isApp = fill >= 8 && vectorTableIsApp(page, appStart(), m.output_length);
        sha.update(page, fill);
        memset(page + fill, 0xFF, OTA_PAGE - fill);
        *crc = otaResumeCrc(*crc, pageBuf, OTA_PAGE / 4);
        stored = xflash::eraseSector(copy + total) && xflash::write(copy + total, page, OTA_PAGE);
        if (!stored)
            break;
        total += fill;
        hw::watchdogFeed();
    }
    ota_unxz_destroy(dec);
    if (!readable || !stored)
        return InstallResult::NoFlash;
    uint8_t digest[ota_common::kSha256Len];
    sha.finish(digest);
    if (!end || !isApp || total != m.output_length || memcmp(digest, m.output_sha256, sizeof(digest)) != 0)
        return InstallResult::VerifyFailed;

    uint32_t back = 0xFFFFFFFFu;
    for (uint32_t off = 0; off < copyLen; off += OTA_PAGE) {
        if (!xflash::read(copy + off, pageBuf, OTA_PAGE))
            return InstallResult::NoFlash;
        back = otaResumeCrc(back, pageBuf, OTA_PAGE / 4);
        hw::watchdogFeed();
    }
    if (back != *crc)
        return InstallResult::NoFlash;
    *crc = ~*crc;
    return InstallResult::NotRequested;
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
    uint32_t crc = 0;
    InstallResult r = inBuf && pageBuf ? expandImage(m, inBuf, pageBuf, &crc) : InstallResult::NoMemory;
    if (r != InstallResult::NotRequested) {
        if (r == InstallResult::VerifyFailed)
            st.setState(StagingState::Failed);
        free(inBuf);
        free(pageBuf);
        return r;
    }

    static_assert(sizeof(OTA_STUB) <= OTA_PAGE && INSTALL_IN_CHUNK >= OTA_PAGE, "the stub is one page");
    memcpy(pageBuf, OTA_STUB, sizeof(OTA_STUB));
    for (size_t i = 1; i < STUB_VECTORS; i++)
        pageBuf[i] += appStart(); // linked at 0
    const OtaResumeDesc desc = {OTA_RESUME_MAGIC, imageCopyOff(m), alignUp(m.output_length), crc, appStart()};
    memcpy(pageBuf + STUB_VECTORS, &desc, sizeof(desc));

    st.setState(StagingState::Installing);
    hw::irqDisable();
    clearBank0Crc(inBuf);
    const PlantCtx c = {pageBuf, sizeof(OTA_STUB) / 4, appStart()};
    ramPlantStub(&c);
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
        if (words[i] == 0xFFFFFFFF)
            continue;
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

} // namespace hw

// Before setup(), the SoftDevice and FreeRTOS: nothing else touches either flash yet.
__attribute__((constructor)) static void loraOtaInstallAtBoot()
{
    installIfRequested();
}
#endif

} // namespace lora_ota

#endif
