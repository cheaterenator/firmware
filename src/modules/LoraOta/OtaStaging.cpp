#include "OtaStaging.h"

#if defined(LORA_OTA_NODE) || defined(OTA_HOST_EMU)

#include <cstdlib>
#include <cstring>

#if !defined(OTA_HOST_EMU)
extern "C" uint32_t __flash_arduino_start;
extern "C" uint32_t __etext;
extern "C" uint32_t __data_start__;
extern "C" uint32_t __data_end__;
#endif

namespace lora_ota
{

namespace
{
// Board part of an env name: everything before the first '-' ("seeed_xiao_nrf52840_kit-ota" -> "seeed_xiao_nrf52840_kit").
size_t boardLen(const char *env, size_t n)
{
    const char *dash = static_cast<const char *>(memchr(env, '-', n));
    return dash ? static_cast<size_t>(dash - env) : n;
}

// Any build of the same board is accepted (an admin-signed variant change); the manifest keeps the image's real env.
bool sameBoard(const char *field, size_t fieldLen, const char *env)
{
    size_t a = boardLen(field, strnlen(field, fieldLen)), b = boardLen(env, strlen(env));
    return a > 0 && a == b && memcmp(field, env, a) == 0;
}
} // namespace

#if !defined(OTA_HOST_EMU)
uint32_t appStart()
{
    return (uint32_t)(uintptr_t)&__flash_arduino_start;
}

uint32_t imageEnd()
{
    return (uint32_t)(uintptr_t)&__etext + (uint32_t)((uintptr_t)&__data_end__ - (uintptr_t)&__data_start__);
}
#endif

uint32_t OtaStaging::crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

Reject OtaStaging::check(const ota_common::Manifest &m)
{
    if ((m.flags & ota_common::kManifestFlagDelta) || !(m.flags & FLAG_LZMA2))
        return Reject::NotFullLzma;
    if (!sameBoard(m.env, sizeof(m.env), optstr(APP_ENV)))
        return Reject::WrongEnv;
    if (m.block_size == 0 || m.block_size > 4096 || m.block_count == 0 ||
        (uint64_t)m.block_size * m.block_count < m.payload_length ||
        (uint64_t)m.block_size * (m.block_count - 1) >= m.payload_length)
        return Reject::Geometry;
    const uint32_t flashSize = xflash::size();
    if (!flashSize)
        return Reject::NoFlash;
    if (m.output_length == 0 || (uint64_t)appStart() + m.output_length > APP_FLASH_END)
        return Reject::TooBig;
    if ((uint64_t)PAYLOAD_OFF + alignUp(m.payload_length) + alignUp(m.output_length) > flashSize)
        return Reject::TooBig;
    return Reject::None;
}

bool OtaStaging::readSlot(uint32_t off, Meta &m)
{
    return xflash::read(off, &m, sizeof(m)) && m.magic == META_MAGIC && m.version == META_VERSION &&
           m.crc == crc32(reinterpret_cast<const uint8_t *>(&m), offsetof(Meta, crc));
}

void OtaStaging::load()
{
    Meta a, b;
    bool okA = readSlot(META_OFF_A, a), okB = readSlot(META_OFF_B, b);
    memset(&meta_, 0, sizeof(meta_));
    slot_ = META_OFF_B; // nothing valid: the first write goes to A
    if (okA && (!okB || (int32_t)(a.seq - b.seq) > 0)) {
        meta_ = a;
        slot_ = META_OFF_A;
    } else if (okB) {
        meta_ = b;
        slot_ = META_OFF_B;
    }
    if (meta_.magic == META_MAGIC && check(meta_.manifest) != Reject::None) {
        uint32_t seq = meta_.seq;
        memset(&meta_, 0, sizeof(meta_));
        meta_.seq = seq;
    }
}

void OtaStaging::attach(const ota_common::OtaReceiver *rx)
{
    rx_ = rx;
    bound_ = false;
    done_ = 0;
    reject_ = Reject::None;
}

bool OtaStaging::ensureBound() const
{
    if (bound_)
        return true;
    if (!rx_ || !rx_->manifest_ready() || reject_ != Reject::None)
        return false;
    const ota_common::Manifest &m = rx_->manifest();
    const bool resumable =
        meta_.state == StagingState::Receiving || meta_.state == StagingState::Ready || meta_.state == StagingState::Installed;
    if (meta_.magic == META_MAGIC && resumable && memcmp(&meta_.manifest, &m, sizeof(m)) == 0) {
        // Resume (a complete image answers every block at once). Bytes past the persisted blocks may hold blocks
        // written after the last meta flush, so the sector holding the next block is erased again before use
        // (prepare() keeps what lies before it).
        done_ = meta_.done;
        erasedTo_ = (done_ * m.block_size) & ~(xflash::SECTOR - 1);
        bound_ = true;
        return true;
    }
    reject_ = check(m);
    if (reject_ != Reject::None)
        return false;
    uint32_t seq = meta_.seq;
    memset(&meta_, 0, sizeof(meta_));
    meta_.magic = META_MAGIC;
    meta_.version = META_VERSION;
    meta_.seq = seq;
    meta_.state = StagingState::Receiving;
    meta_.manifest = m;
    done_ = 0;
    erasedTo_ = 0;
    bound_ = true;
    metaDirty_ = true;
    return true;
}

// Makes payload bytes [off, off + len) writable. A sector that starts before `off` holds stored blocks below it:
// those bytes are copied out and written back around the erase.
bool OtaStaging::prepare(uint32_t off, uint32_t len) const
{
    while (erasedTo_ < off + len) {
        const uint32_t sector = erasedTo_;
        const uint32_t keep = off > sector ? off - sector : 0;
        uint8_t *saved = nullptr;
        if (keep) {
            saved = static_cast<uint8_t *>(malloc(keep));
            if (!saved || !xflash::read(PAYLOAD_OFF + sector, saved, keep)) {
                free(saved);
                return false;
            }
        }
        bool ok = xflash::eraseSector(PAYLOAD_OFF + sector) && (!keep || xflash::write(PAYLOAD_OFF + sector, saved, keep));
        free(saved);
        if (!ok)
            return false;
        erasedTo_ = sector + xflash::SECTOR;
    }
    return true;
}

bool OtaStaging::has_block(uint32_t index) const
{
    return ensureBound() && index < done_;
}

bool OtaStaging::put_block(uint32_t index, const uint8_t *data, uint32_t len)
{
    if (!ensureBound())
        return false;
    if (index < done_)
        return true;
    const ota_common::Manifest &m = meta_.manifest;
    if (index != done_ || index >= m.block_count)
        return false; // receiver always asks for the lowest missing block
    uint32_t off = index * m.block_size;
    uint32_t expect = (off + m.block_size <= m.payload_length) ? m.block_size : m.payload_length - off;
    if (len != expect)
        return false;
    if (!prepare(off, len) || !xflash::write(PAYLOAD_OFF + off, data, len))
        return false;
    done_++;
    meta_.done = done_;
    if (done_ == m.block_count)
        meta_.state = StagingState::Ready;
    if (metaDirty_ || done_ % FLUSH_EVERY == 0 || done_ == m.block_count)
        writeMeta();
    return true;
}

bool OtaStaging::readPayload(uint32_t off, uint8_t *buf, size_t len) const
{
    if (meta_.magic != META_MAGIC || off + len > meta_.manifest.payload_length)
        return false;
    return xflash::read(PAYLOAD_OFF + off, buf, len);
}

void OtaStaging::setState(StagingState s)
{
    if (meta_.magic != META_MAGIC)
        return;
    meta_.state = s;
    if (s == StagingState::Failed) {
        meta_.done = 0;
        done_ = 0;
    }
    writeMeta();
}

void OtaStaging::setSignature(const uint8_t *sig)
{
    if (meta_.magic != META_MAGIC || memcmp(meta_.signature, sig, sizeof(meta_.signature)) == 0)
        return;
    memcpy(meta_.signature, sig, sizeof(meta_.signature));
    metaDirty_ = true;
}

// Into the slot not holding the current meta: a power cut mid-write leaves the previous one valid.
void OtaStaging::writeMeta() const
{
    meta_.seq++;
    meta_.crc = crc32(reinterpret_cast<const uint8_t *>(&meta_), offsetof(Meta, crc));
    const uint32_t next = slot_ == META_OFF_A ? META_OFF_B : META_OFF_A;
    if (xflash::eraseSector(next) && xflash::write(next, &meta_, sizeof(meta_)))
        slot_ = next;
    metaDirty_ = false;
}

} // namespace lora_ota

#endif
