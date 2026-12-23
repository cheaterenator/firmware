// OtaXflash on the nRF52840 QSPI peripheral, single-line FASTREAD / PP (no quad-enable bit to set), blocking nrfx calls.
// Pins come from the env (LORA_OTA_QSPI_*); the defaults are the Seeed Xiao nRF52840's on-board P25Q16H.
#include "OtaProtocol.h"

#if defined(LORA_OTA_NODE) && !defined(OTA_HOST_EMU)

#include "OtaXflash.h"
#include <cstring>
// The Adafruit core's nrfx_config.h enables the driver but leaves this out; blocking calls never take the interrupt.
#ifndef NRFX_QSPI_DEFAULT_CONFIG_IRQ_PRIORITY
#define NRFX_QSPI_DEFAULT_CONFIG_IRQ_PRIORITY 6
#endif
#include <nrf_gpio.h>
#include <nrfx_qspi.h>

#ifndef LORA_OTA_QSPI_SCK
#define LORA_OTA_QSPI_SCK 21
#define LORA_OTA_QSPI_CSN 25
#define LORA_OTA_QSPI_IO0 20
#define LORA_OTA_QSPI_IO1 24
#define LORA_OTA_QSPI_IO2 22
#define LORA_OTA_QSPI_IO3 23
#endif

namespace lora_ota
{
namespace xflash
{
namespace
{
constexpr uint8_t CMD_RDSR = 0x05, CMD_JEDEC = 0x9F, CMD_DPD = 0xB9, CMD_RELEASE_DPD = 0xAB;
constexpr uint32_t WIP_POLLS = 2000000; // well past a 4 KB sector erase (P25Q16H: 300 ms max)

bool active = false;
uint32_t chipSize = 0;

// WP# (IO2) and HOLD# (IO3) must stay high while a single-line instruction runs, or the chip holds.
nrf_qspi_cinstr_conf_t cinstr(uint8_t opcode, nrf_qspi_cinstr_len_t len)
{
    nrf_qspi_cinstr_conf_t c = NRFX_QSPI_DEFAULT_CINSTR(opcode, len);
    c.io2_level = true;
    c.io3_level = true;
    return c;
}

void spin(uint32_t n)
{
    for (volatile uint32_t i = 0; i < n; i++) {
    }
}

// Release from deep power-down over plain GPIO, before the QSPI peripheral starts: ACTIVATE polls the status register, a
// sleeping chip leaves that line high (busy), and nrfx_qspi_init() times out before any instruction can be sent.
// Harmless to a chip that is awake. Leaves CSN driven high, which the chip needs while the peripheral is off.
void wake()
{
    nrf_gpio_pin_set(LORA_OTA_QSPI_CSN);
    nrf_gpio_cfg_output(LORA_OTA_QSPI_CSN);
    for (uint32_t pin : {LORA_OTA_QSPI_SCK, LORA_OTA_QSPI_IO0, LORA_OTA_QSPI_IO2, LORA_OTA_QSPI_IO3}) {
        nrf_gpio_pin_write(pin, pin == LORA_OTA_QSPI_IO2 || pin == LORA_OTA_QSPI_IO3); // WP#, HOLD# inactive
        nrf_gpio_cfg_output(pin);
    }
    spin(16);
    nrf_gpio_pin_clear(LORA_OTA_QSPI_CSN);
    for (int bit = 7; bit >= 0; bit--) { // SPI mode 0, MSB first
        nrf_gpio_pin_write(LORA_OTA_QSPI_IO0, (CMD_RELEASE_DPD >> bit) & 1);
        spin(4);
        nrf_gpio_pin_set(LORA_OTA_QSPI_SCK);
        spin(4);
        nrf_gpio_pin_clear(LORA_OTA_QSPI_SCK);
    }
    nrf_gpio_pin_set(LORA_OTA_QSPI_CSN);
    spin(4000); // tRES1 (P25Q16H: 8 us), with a wide margin and no timer needed this early in boot
}

void stop()
{
    nrfx_qspi_uninit();
    *(volatile uint32_t *)0x40029054 = 1; // nRF52840 anomaly 122: QSPI keeps drawing current once disabled
}

bool waitIdle()
{
    auto c = cinstr(CMD_RDSR, NRF_QSPI_CINSTR_LEN_2B);
    for (uint32_t i = 0; i < WIP_POLLS; i++) {
        uint8_t sr = 0xFF;
        if (nrfx_qspi_cinstr_xfer(&c, nullptr, &sr) != NRFX_SUCCESS)
            return false;
        if (!(sr & 0x01)) // WIP
            return true;
    }
    return false;
}
} // namespace

bool begin()
{
    if (active)
        return true;
    nrfx_qspi_config_t cfg = NRFX_QSPI_DEFAULT_CONFIG(LORA_OTA_QSPI_SCK, LORA_OTA_QSPI_CSN, LORA_OTA_QSPI_IO0, LORA_OTA_QSPI_IO1,
                                                      LORA_OTA_QSPI_IO2, LORA_OTA_QSPI_IO3);
    cfg.phy_if.sck_freq = NRF_QSPI_FREQ_DIV4; // 8 MHz
    wake();
    if (nrfx_qspi_init(&cfg, nullptr, nullptr) != NRFX_SUCCESS) {
        stop(); // else the driver stays "initialized" and every later attempt fails
        return false;
    }
    active = true;
    if (!chipSize) {
        uint8_t id[3] = {0};
        auto jedec = cinstr(CMD_JEDEC, NRF_QSPI_CINSTR_LEN_4B);
        if (nrfx_qspi_cinstr_xfer(&jedec, nullptr, id) == NRFX_SUCCESS && id[2] >= 16 && id[2] <= 25)
            chipSize = 1u << id[2]; // capacity byte: log2 of the size in bytes
    }
    if (!chipSize) {
        sleep();
        return false;
    }
    return waitIdle();
}

void sleep()
{
    if (!active)
        return;
    auto dpd = cinstr(CMD_DPD, NRF_QSPI_CINSTR_LEN_1B);
    nrfx_qspi_cinstr_xfer(&dpd, nullptr, nullptr);
    stop();
    active = false;
}

uint32_t size()
{
    begin();
    return chipSize;
}

// EasyDMA wants a word-aligned RAM buffer, a word-aligned address and a length in whole words: anything else
// goes through this bounce buffer, one program page at most.
bool read(uint32_t off, void *buf, size_t len)
{
    if (!begin() || off + len > chipSize)
        return false;
    uint8_t *dst = static_cast<uint8_t *>(buf);
    while (len) {
        if (((reinterpret_cast<uintptr_t>(dst) | off) & 3) == 0 && len >= 4) {
            size_t n = len & ~size_t(3);
            if (n > 0x10000)
                n = 0x10000;
            if (nrfx_qspi_read(dst, n, off) != NRFX_SUCCESS)
                return false;
            dst += n, off += n, len -= n;
            continue;
        }
        alignas(4) uint8_t tmp[PAGE];
        uint32_t a = off & ~uint32_t(3), skip = off - a;
        size_t n = len < sizeof(tmp) - skip ? len : sizeof(tmp) - skip;
        if (nrfx_qspi_read(tmp, (skip + n + 3) & ~size_t(3), a) != NRFX_SUCCESS)
            return false;
        memcpy(dst, tmp + skip, n);
        dst += n, off += n, len -= n;
    }
    return true;
}

bool write(uint32_t off, const void *buf, size_t len)
{
    if (!begin() || off + len > chipSize)
        return false;
    const uint8_t *src = static_cast<const uint8_t *>(buf);
    while (len) {
        // 0xFF around the data leaves the neighbouring bytes as they are: programming only clears bits.
        alignas(4) uint8_t tmp[PAGE];
        uint32_t a = off & ~uint32_t(3), skip = off - a, pageLeft = PAGE - (a % PAGE);
        size_t n = len < pageLeft - skip ? len : pageLeft - skip;
        size_t wlen = (skip + n + 3) & ~size_t(3);
        memset(tmp, 0xFF, wlen);
        memcpy(tmp + skip, src, n);
        if (nrfx_qspi_write(tmp, wlen, a) != NRFX_SUCCESS || !waitIdle())
            return false;
        src += n, off += n, len -= n;
    }
    return true;
}

bool eraseSector(uint32_t off)
{
    if (!begin() || (off % SECTOR) || off >= chipSize)
        return false;
    return nrfx_qspi_erase(NRF_QSPI_ERASE_LEN_4KB, off) == NRFX_SUCCESS && waitIdle();
}

} // namespace xflash
} // namespace lora_ota

#endif
