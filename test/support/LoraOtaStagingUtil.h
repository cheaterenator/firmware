// Helpers for the LoRa OTA suites: a manifest for this build's board, and a real ota_common::OtaReceiver brought to
// "manifest ready" so OtaStaging binds to it as it does on air. No signature verifier: these suites cover staging and
// install, not the admin-key check. Include after the LoRa OTA sources.
#pragma once

#include "modules/LoraOta/OtaStaging.h"
#include "ota_common/transport.h"
#include <cstring>
#include <vector>

struct LotaNullOut : ota_common::IFrameOut {
    void send_frame(const uint8_t *, size_t) override {}
};

static ota_common::Manifest lotaManifest(uint32_t blockSize, uint32_t payloadLen, uint32_t outputLen)
{
    ota_common::Manifest m{};
    m.magic = ota_common::kManifestMagic;
    m.format = ota_common::kManifestFormat;
    m.flags = lora_ota::FLAG_LZMA2 | lora_ota::FLAG_ARMTHUMB;
    strncpy(m.env, optstr(APP_ENV), sizeof(m.env));
    m.block_size = blockSize;
    m.block_count = (payloadLen + blockSize - 1) / blockSize;
    m.payload_length = payloadLen;
    m.output_length = outputLen;
    return m;
}

static void lotaFrame(ota_common::OtaReceiver &rx, ota_common::OtaFrameType type, uint8_t session, uint16_t index, uint16_t off,
                      uint16_t total, const uint8_t *body, size_t n)
{
    std::vector<uint8_t> f(ota_common::kFrameHeaderLen + n);
    ota_common::frame_header_pack({type, session, index, off, total}, f.data());
    memcpy(f.data() + ota_common::kFrameHeaderLen, body, n);
    rx.on_frame(f.data(), f.size());
}

// Start, then the manifest+signature unit in fragments, as a seeder sends them.
static void lotaFeedManifest(ota_common::OtaReceiver &rx, const ota_common::Manifest &m, uint8_t session)
{
    std::vector<uint8_t> start;
    ota_common::start_info_pack(
        {(uint16_t)m.block_size, (uint16_t)m.block_count, m.payload_length, (uint16_t)sizeof(ota_common::Manifest), 64}, start);
    lotaFrame(rx, ota_common::OtaFrameType::Start, session, 0, 0, 0, start.data(), start.size());
    uint8_t unit[sizeof(ota_common::Manifest) + 64] = {0};
    memcpy(unit, &m, sizeof(m));
    for (size_t off = 0; off < sizeof(unit); off += ota_common::kMaxFragment) {
        size_t n = sizeof(unit) - off < ota_common::kMaxFragment ? sizeof(unit) - off : ota_common::kMaxFragment;
        lotaFrame(rx, ota_common::OtaFrameType::Manifest, session, ota_common::kIndexManifest, off, sizeof(unit), unit + off, n);
    }
}

// One receive session over `st`: attach, manifest, ready for put_block().
struct LotaSession {
    LotaNullOut out;
    ota_common::OtaReceiver rx;
    lora_ota::OtaStaging &st;
    LotaSession(lora_ota::OtaStaging &staging, const ota_common::Manifest &m, uint8_t session = 1)
        : rx(staging, out, session, nullptr), st(staging)
    {
        st.attach(&rx);
        lotaFeedManifest(rx, m, session);
    }
    ~LotaSession() { st.detach(); }
};
