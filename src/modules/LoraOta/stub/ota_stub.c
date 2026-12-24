// The LoRa OTA resume stub: a stand-alone program that takes page 0 of the application, and so its place in the boot, until the
// copy (OtaResume.h) is complete. Built apart by extra_scripts/lora_ota_stub.py; empty in the firmware's own build. Runs from
// RAM; linked at 0, the installer relocates its vector table and boot() finds its own load address.
#ifdef LORA_OTA_STUB_BUILD

#include "../OtaQspiPins.h"
#define OTA_RESUME_COPY
#include "OtaResume.h"
#include "nrf.h"
#include "nrf52840_bitfields.h"

#define PIN(n) (1u << (n))
#define DFU_MAGIC_OTA_RESET 0xA8u // Adafruit bootloader: wait for firmware over BLE

// Never read through this name: the linker puts it near 0, boot() passes on where it really is.
__attribute__((section(".desc"), used)) const OtaResumeDesc stubDesc = {OTA_RESUME_MAGIC, 0, 0, 0, 0};
static uint32_t pageBuf[OTA_RESUME_WORDS];

static void nvmcWait(void)
{
    while (!NRF_NVMC->READY) {
    }
}

static void otaResumeErase(uint32_t addr)
{
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Een;
    nvmcWait();
    NRF_NVMC->ERASEPAGE = addr;
    nvmcWait();
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
}

static void otaResumeWrite(uint32_t addr, const uint32_t *words, size_t count)
{
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Wen;
    nvmcWait();
    for (volatile uint32_t *dst = (volatile uint32_t *)addr; count--; dst++, words++) {
        if (*words != 0xFFFFFFFFu) {
            *dst = *words;
            nvmcWait();
        }
    }
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
}

static const volatile uint32_t *otaResumeFlash(uint32_t addr)
{
    return (const volatile uint32_t *)addr;
}

static void otaResumeFeed(void)
{
    // The watchdog keeps running across the soft reset that started us.
    if (NRF_WDT->RUNSTATUS)
        for (int i = 0; i < 8; i++)
            NRF_WDT->RR[i] = WDT_RR_RR_Reload;
}

static int qspiReady(void)
{
    for (uint32_t i = 0; i < 4000000; i++)
        if (NRF_QSPI->EVENTS_READY)
            return 1;
    return 0;
}

static int otaResumeRead(uint32_t off, uint32_t *dst)
{
    NRF_QSPI->READ.SRC = off;
    NRF_QSPI->READ.DST = (uint32_t)dst;
    NRF_QSPI->READ.CNT = OTA_RESUME_PAGE;
    NRF_QSPI->EVENTS_READY = 0;
    NRF_QSPI->TASKS_READSTART = 1;
    return qspiReady();
}

static void spin(uint32_t n)
{
    for (volatile uint32_t i = 0; i < n; i++) {
    }
}

// Same steps as wake() and begin() in OtaXflashQspi.cpp: the chip may be in deep power-down, where ACTIVATE hangs.
static int qspiStart(void)
{
    const uint32_t high = PIN(LORA_OTA_QSPI_CSN) | PIN(LORA_OTA_QSPI_IO2) | PIN(LORA_OTA_QSPI_IO3);
    const uint32_t out = high | PIN(LORA_OTA_QSPI_SCK) | PIN(LORA_OTA_QSPI_IO0);
    NRF_QSPI->ENABLE = 0; // a retry: give the pins back to GPIO
    NRF_P0->OUTSET = high;
    NRF_P0->OUTCLR = PIN(LORA_OTA_QSPI_SCK);
    for (int p = 0; p < 32; p++)
        if (out & PIN(p))
            NRF_P0->PIN_CNF[p] = GPIO_PIN_CNF_DIR_Output | (GPIO_PIN_CNF_INPUT_Disconnect << GPIO_PIN_CNF_INPUT_Pos);
    spin(16);
    NRF_P0->OUTCLR = PIN(LORA_OTA_QSPI_CSN);
    for (int bit = 7; bit >= 0; bit--) { // 0xAB, release from deep power-down: SPI mode 0, MSB first
        if ((0xAB >> bit) & 1)
            NRF_P0->OUTSET = PIN(LORA_OTA_QSPI_IO0);
        else
            NRF_P0->OUTCLR = PIN(LORA_OTA_QSPI_IO0);
        spin(4);
        NRF_P0->OUTSET = PIN(LORA_OTA_QSPI_SCK);
        spin(4);
        NRF_P0->OUTCLR = PIN(LORA_OTA_QSPI_SCK);
    }
    NRF_P0->OUTSET = PIN(LORA_OTA_QSPI_CSN);
    spin(4000);

    NRF_QSPI->PSEL.SCK = LORA_OTA_QSPI_SCK;
    NRF_QSPI->PSEL.CSN = LORA_OTA_QSPI_CSN;
    NRF_QSPI->PSEL.IO0 = LORA_OTA_QSPI_IO0;
    NRF_QSPI->PSEL.IO1 = LORA_OTA_QSPI_IO1;
    NRF_QSPI->PSEL.IO2 = LORA_OTA_QSPI_IO2;
    NRF_QSPI->PSEL.IO3 = LORA_OTA_QSPI_IO3;
    NRF_QSPI->IFCONFIG0 = 0;                                                     // FASTREAD, 24-bit addresses
    NRF_QSPI->IFCONFIG1 = (NRF_QSPI->IFCONFIG1 & 0x00FFFF00u) | 5u | (3u << 28); // mode 0, 8 MHz, as the firmware uses
    NRF_QSPI->ENABLE = 1;
    NRF_QSPI->EVENTS_READY = 0;
    NRF_QSPI->TASKS_ACTIVATE = 1;
    return qspiReady();
}

// Holds the copy back while the supply is under 2.7 V: a cut during the last page still needs a visit to the node.
static void waitForPower(void)
{
    NRF_POWER->POFCON = POWER_POFCON_POF_Enabled | (POWER_POFCON_THRESHOLD_V27 << POWER_POFCON_THRESHOLD_Pos);
    do {
        NRF_POWER->EVENTS_POFWARN = 0;
        spin(2000000);
        otaResumeFeed();
    } while (NRF_POWER->EVENTS_POFWARN);
    NRF_POWER->POFCON = 0;
}

__attribute__((used, noreturn)) void stubMain(const OtaResumeDesc *inPage0)
{
    OtaResumeDesc d = *inPage0; // a copy: page 0 is erased at the end
    int done = 0;
    for (int attempt = 0; attempt < 3 && !done; attempt++) {
        waitForPower();
        done = qspiStart() && otaResumeRun(&d, pageBuf);
    }
    if (!done)
        NRF_POWER->GPREGRET = DFU_MAGIC_OTA_RESET; // reachable without a cable; a power cycle starts the stub again
    __DSB();
    SCB->AIRCR = (0x5FAu << SCB_AIRCR_VECTKEY_Pos) | SCB_AIRCR_SYSRESETREQ_Msk;
    for (;;) {
    }
}

// Copies the RAM part out of flash, clears .bss, enters stubMain. No stack needed until then.
__attribute__((section(".boot"), naked, used)) void boot(void)
{
    __asm volatile("  cpsid i\n"
                   "  adr   r0, 9f\n"
                   "  ldr   r1, =9f\n"
                   "  subs  r0, r0, r1\n" // where page 0 is: the stub is linked at 0
                   "  ldr   r5, =stubDesc\n"
                   "  add   r5, r0\n"
                   "  ldr   r1, =stubLoad\n"
                   "  add   r0, r1\n"
                   "  ldr   r1, =stubRamStart\n"
                   "  ldr   r2, =stubDataEnd\n"
                   "  ldr   r3, =stubBssEnd\n"
                   "1: cmp  r1, r2\n"
                   "  bhs   2f\n"
                   "  ldr   r4, [r0], #4\n"
                   "  str   r4, [r1], #4\n"
                   "  b     1b\n"
                   "2: movs r4, #0\n"
                   "3: cmp  r1, r3\n"
                   "  bhs   4f\n"
                   "  str   r4, [r1], #4\n"
                   "  b     3b\n"
                   "4: mov  r0, r5\n"
                   "  ldr   r1, =stubMain\n"
                   "  bx    r1\n"
                   "  .align 2\n"
                   "9: .word 0\n"
                   "  .ltorg\n");
}

extern uint32_t stubStackTop[];
// NMI and HardFault start over. The installer adds the application's address to every entry but the first.
__attribute__((section(".vectors"), used))
const uintptr_t stubVectors[4] = {(uintptr_t)stubStackTop, (uintptr_t)boot, (uintptr_t)boot, (uintptr_t)boot};

#endif
