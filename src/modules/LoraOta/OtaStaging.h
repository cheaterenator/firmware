#pragma once
// LoRa OTA staging in external NOR flash (OtaXflash): two meta sectors written in turn, then the LZMA payload. The running image
// is never touched until OtaInstall replaces it at boot, from a decompressed copy it puts at the end of the external flash.

#include "OtaProtocol.h"

#if defined(LORA_OTA_NODE) || defined(OTA_HOST_EMU)

#include "OtaXflash.h"
#include "ota_common/manifest.h"
#include "ota_common/transport.h"
#include <stddef.h>
#include <stdint.h>

namespace lora_ota
{

constexpr uint32_t OTA_PAGE = 4096; // internal flash page
// The app region ends below the 12 KB warm-node-store ring (nrf52840_s140_v*.ld); the image may grow up to it.
constexpr uint32_t APP_FLASH_END = 0xEA000;
// External flash layout: meta A, meta B, payload; at the very end the image copy (imageCopyOff()).
constexpr uint32_t META_OFF_A = 0;
constexpr uint32_t META_OFF_B = xflash::SECTOR;
constexpr uint32_t PAYLOAD_OFF = 2 * xflash::SECTOR;

// Fork manifest flags (bit0 = delta in ota-common); reserved0 low byte = LZMA2 dictionary property.
constexpr uint16_t FLAG_LZMA2 = 0x0002;
constexpr uint16_t FLAG_ARMTHUMB = 0x0004;

// Values 0-5 as in the fork's Status frame. Ready here means every block passed its merkle proof; the decompressed
// image is checked against output_sha256 by the installer, before it erases anything.
enum class StagingState : uint32_t {
    Empty = 0,
    Receiving = 1,
    Received = 2, // not used here: complete blocks go straight to Ready
    Ready = 3,
    Failed = 4,
    Installed = 5,  // the running image is this one (finishInstall() checked its hash)
    Installing = 6, // the installer verified the image and is writing it; finishInstall() settles it after the reboot
};

enum class Reject : uint8_t {
    None = 0,
    NotFullLzma = 1,
    WrongEnv = 2, // built for another board (env prefix before the first '-')
    TooBig = 3,
    Geometry = 4,
    BadSignature = 5, // set by the module: OtaReceiver aborted on the manifest
    NoFlash = 6,      // the external flash did not answer
};

uint32_t appStart(); // ORIGIN(FLASH): 0x26000 with S140 v6, 0x27000 with v7
uint32_t imageEnd();
inline uint32_t alignUp(uint32_t v, uint32_t a = OTA_PAGE)
{
    return (v + a - 1) & ~(a - 1);
}

// Where the installer keeps the decompressed image: the last whole pages of the external flash.
inline uint32_t imageCopyOff(const ota_common::Manifest &m)
{
    return xflash::size() - alignUp(m.output_length);
}

class OtaStaging final : public ota_common::IBlockStore
{
  public:
    void load();
    void attach(const ota_common::OtaReceiver *rx);
    void detach() { rx_ = nullptr; }

    bool has_block(uint32_t index) const override;
    bool put_block(uint32_t index, const uint8_t *data, uint32_t len) override;
    uint32_t stored_count() const override { return bound_ ? done_ : 0; }
    uint32_t persistedCount() const { return bound_ ? done_ : (meta_.magic == META_MAGIC ? meta_.done : 0); }

    Reject rejected() const { return reject_; }
    StagingState state() const { return meta_.state; }
    const ota_common::Manifest &manifest() const { return meta_.manifest; }
    const uint8_t *signature() const { return meta_.signature; }
    void setSignature(const uint8_t *sig);
    bool seedable() const
    {
        return meta_.magic == META_MAGIC && (meta_.state == StagingState::Ready || meta_.state == StagingState::Installed);
    }
    bool hasManifest() const { return meta_.magic == META_MAGIC; }
    bool readPayload(uint32_t off, uint8_t *buf, size_t len) const;

    void setState(StagingState s);

    static Reject check(const ota_common::Manifest &m);

  private:
    static constexpr uint32_t META_MAGIC = 0x584F544C; // "LTOX"
    static constexpr uint32_t META_VERSION = 1;
    static constexpr uint32_t FLUSH_EVERY = 16;

    struct Meta {
        uint32_t magic;
        uint32_t version;
        uint32_t seq; // the valid slot with the higher seq is current
        StagingState state;
        uint32_t done; // contiguous blocks stored from 0
        ota_common::Manifest manifest;
        uint8_t signature[64]; // kept so this node can re-seed the image to its neighbours
        uint32_t crc;
    };

    bool ensureBound() const;
    bool prepare(uint32_t off, uint32_t len) const;
    void writeMeta() const;
    static bool readSlot(uint32_t off, Meta &m);
    static uint32_t crc32(const uint8_t *p, size_t n);

    const ota_common::OtaReceiver *rx_ = nullptr;
    mutable bool bound_ = false;
    mutable uint32_t done_ = 0;
    mutable Reject reject_ = Reject::None;
    mutable bool metaDirty_ = false;
    mutable uint32_t erasedTo_ = 0;      // payload bytes [0, erasedTo_) are erased or written this session
    mutable uint32_t slot_ = META_OFF_B; // slot of the current meta; the next write goes to the other one
    mutable Meta meta_{};
};

} // namespace lora_ota

#endif
