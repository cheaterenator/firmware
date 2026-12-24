// The resumable copy step of a LoRa OTA install: raw image in external flash -> application region, page 0 (the stub) last.
// Shared by ota_stub.c (C) and the host tests (C++); they define OTA_RESUME_COPY, the installer needs only the top half.
#pragma once

#include <stddef.h>
#include <stdint.h>

#define OTA_RESUME_PAGE 4096u
#define OTA_RESUME_WORDS (OTA_RESUME_PAGE / 4)
#define OTA_RESUME_MAGIC 0x53544C4Fu // "OLTS"

// Filled in by the installer when it plants the stub.
typedef struct {
    uint32_t magic;
    uint32_t src; // raw image in external flash
    uint32_t len; // whole pages, padded with 0xFF
    uint32_t crc; // CRC-32 of those bytes
    uint32_t app; // start of the application region
} OtaResumeDesc;

static uint32_t otaResumeCrc(uint32_t c, const uint32_t *words, size_t count)
{
    while (count--) {
        c ^= *words++;
        for (int k = 0; k < 32; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return c;
}

#ifdef OTA_RESUME_COPY
// Provided by whoever includes this.
static void otaResumeErase(uint32_t addr);
static void otaResumeWrite(uint32_t addr, const uint32_t *words, size_t count);
static const volatile uint32_t *otaResumeFlash(uint32_t addr);
static int otaResumeRead(uint32_t off, uint32_t *dst); // one page of external flash; 0 on failure
static void otaResumeFeed(void);

static int otaResumeSame(uint32_t addr, const uint32_t *buf)
{
    const volatile uint32_t *f = otaResumeFlash(addr);
    for (uint32_t i = 0; i < OTA_RESUME_WORDS; i++)
        if (f[i] != buf[i])
            return 0;
    return 1;
}

// The first two words go last: while they are erased the bootloader sees no application, not a half-written page 0.
static int otaResumePage(uint32_t addr, const uint32_t *buf)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        if (otaResumeSame(addr, buf))
            return 1;
        otaResumeErase(addr);
        otaResumeWrite(addr + 8, buf + 2, OTA_RESUME_WORDS - 2);
        otaResumeWrite(addr, buf, 2);
        otaResumeFeed();
    }
    return otaResumeSame(addr, buf);
}

// 1 = the new image is in place. 0 = external flash or the copy in it is bad; page 0 still holds the stub.
static int otaResumeRun(const OtaResumeDesc *d, uint32_t *buf)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t off = 0; off < d->len; off += OTA_RESUME_PAGE) { // the whole source first: never spread a bad copy
        if (!otaResumeRead(d->src + off, buf))
            return 0;
        crc = otaResumeCrc(crc, buf, OTA_RESUME_WORDS);
        otaResumeFeed();
    }
    if (~crc != d->crc)
        return 0;
    for (uint32_t off = OTA_RESUME_PAGE; off < d->len; off += OTA_RESUME_PAGE)
        if (!otaResumeRead(d->src + off, buf) || !otaResumePage(d->app + off, buf))
            return 0;
    return otaResumeRead(d->src, buf) && otaResumePage(d->app, buf);
}
#endif
