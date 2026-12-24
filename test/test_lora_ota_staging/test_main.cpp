// LoRa OTA staging in external NOR flash: lora_ota::OtaStaging in src/modules/LoraOta/OtaStaging.cpp, over the
// OtaXflash seam (here the NOR emulator in test/support/LoraOtaHostEmu.h).
//
// Why: an image arrives over hours, a block at a time, on a node that reboots, loses power and may be handed another
// image half way. Staging must keep exactly the blocks it says it has, resume without corrupting the sector it left
// half written (NOR flash only clears bits until erased), survive a power cut in the middle of a meta write, and refuse
// images this board cannot take.
//
// Regressions guarded:
//   - stored payload differing from what was put, or a complete image not persisting as Ready across a reboot;
//   - a resumed transfer writing over blocks stored after the last meta flush without erasing them first, or erasing
//     away blocks it already claims (the read-modify-erase of the partly used sector);
//   - a torn meta write losing the progress recorded before it (meta written to the slot holding the current one);
//   - a new image written over the old one's bytes without erasing;
//   - check() letting through delta or non-LZMA packages, another board's image, an image larger than the app
//     region (up to the warm-store ring at 0xEA000) or a payload that leaves no room in the external flash for the
//     decompressed copy the installer puts there, or rejecting one exactly at those limits;
//   - put_block() accepting blocks out of order or of the wrong length.
//
// Runs only where ota-common is on the include path ([env:native-windows-lora-ota], [env:coverage-lora-ota]);
// elsewhere the suite is empty.

#include <Arduino.h> // declares setup()/loop() with the linkage the framework calls
#include <unity.h>

#if __has_include("ota_common/manifest.h")

#define OTA_HOST_EMU 1
#include "support/LoraOtaHostEmu.h"

#include "modules/LoraOta/OtaStaging.cpp"

#include "support/LoraOtaStagingUtil.h"

using namespace lora_ota;

static std::vector<uint8_t> blockData(uint32_t index, uint32_t len, uint8_t salt)
{
    std::vector<uint8_t> b(len);
    for (uint32_t i = 0; i < len; i++)
        b[i] = (uint8_t)(index * 31 + i * 7 + salt);
    return b;
}

static void putBlocks(OtaStaging &st, const ota_common::Manifest &m, uint32_t from, uint32_t to, uint8_t salt)
{
    for (uint32_t i = from; i < to; i++) {
        uint32_t off = i * m.block_size;
        uint32_t len = off + m.block_size <= m.payload_length ? m.block_size : m.payload_length - off;
        auto b = blockData(i, len, salt);
        TEST_ASSERT_TRUE_MESSAGE(st.put_block(i, b.data(), len), "put_block refused an in-order block");
    }
}

static void expectBlocks(const OtaStaging &st, const ota_common::Manifest &m, uint32_t from, uint32_t to, uint8_t salt)
{
    for (uint32_t i = from; i < to; i++) {
        uint32_t off = i * m.block_size;
        uint32_t len = off + m.block_size <= m.payload_length ? m.block_size : m.payload_length - off;
        std::vector<uint8_t> got(len);
        TEST_ASSERT_TRUE(st.readPayload(off, got.data(), len));
        auto want = blockData(i, len, salt);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(want.data(), got.data(), len);
    }
}

void setUp(void)
{
    lota_emu::reset();
}

void tearDown(void) {}

void test_staging_storesBlocksAndPersistsReady(void)
{
    const auto m = lotaManifest(1000, 9500, 20000);
    {
        OtaStaging st;
        st.load();
        LotaSession s(st, m);
        TEST_ASSERT_EQUAL(Reject::None, st.rejected());
        putBlocks(st, m, 0, m.block_count, 0xA0);
        TEST_ASSERT_EQUAL(StagingState::Ready, st.state());
        expectBlocks(st, m, 0, m.block_count, 0xA0);
    }
    OtaStaging after; // reboot
    after.load();
    TEST_ASSERT_EQUAL(StagingState::Ready, after.state());
    TEST_ASSERT_EQUAL_UINT32(m.block_count, after.persistedCount());
    TEST_ASSERT_TRUE(after.seedable());
    expectBlocks(after, m, 0, m.block_count, 0xA0);
}

void test_staging_resumeRewritesBlocksPastLastFlush(void)
{
    // 1000-byte blocks: block 16 starts inside the sector that also holds blocks 12-15.
    const auto m = lotaManifest(1000, 40000, 50000);
    {
        OtaStaging st;
        st.load();
        LotaSession s(st, m);
        putBlocks(st, m, 0, 20, 0xA0); // meta flushed at 16; blocks 16-19 reach flash unrecorded
    }
    OtaStaging st; // reboot
    st.load();
    TEST_ASSERT_EQUAL_UINT32(16, st.persistedCount());
    LotaSession s(st, m);
    TEST_ASSERT_TRUE(st.has_block(15));
    TEST_ASSERT_FALSE(st.has_block(16));
    putBlocks(st, m, 16, m.block_count, 0xB0); // other bytes than the unrecorded copies
    TEST_ASSERT_EQUAL(StagingState::Ready, st.state());
    expectBlocks(st, m, 0, 16, 0xA0);
    expectBlocks(st, m, 16, m.block_count, 0xB0);
}

void test_staging_metaSurvivesTornWrite(void)
{
    const auto m = lotaManifest(1000, 40000, 50000);
    {
        OtaStaging st;
        st.load();
        LotaSession s(st, m);
        putBlocks(st, m, 0, 16, 0xA0); // meta with done = 16
        lota_emu::failFrom = META_OFF_A;
        lota_emu::failTo = PAYLOAD_OFF; // every meta write from here fails after its erase
        putBlocks(st, m, 16, 32, 0xA0);
    }
    lota_emu::failFrom = lota_emu::failTo = 0;
    OtaStaging st;
    st.load();
    TEST_ASSERT_EQUAL_MESSAGE(StagingState::Receiving, st.state(), "the meta written before the torn one must survive");
    TEST_ASSERT_EQUAL_UINT32(16, st.persistedCount());
}

void test_staging_newManifestDiscardsOldImage(void)
{
    const auto m1 = lotaManifest(1000, 9500, 20000);
    const auto m2 = lotaManifest(1000, 8000, 16000);
    OtaStaging st;
    st.load();
    {
        LotaSession s(st, m1);
        putBlocks(st, m1, 0, m1.block_count, 0xA0);
    }
    LotaSession s(st, m2, 2);
    TEST_ASSERT_FALSE(st.has_block(0));
    TEST_ASSERT_EQUAL(StagingState::Receiving, st.state());
    putBlocks(st, m2, 0, m2.block_count, 0xC0);
    expectBlocks(st, m2, 0, m2.block_count, 0xC0);
}

void test_staging_checkRejectsWhatThisBoardCannotTake(void)
{
    const uint32_t appRoom = APP_FLASH_END - lota_emu::appStartAddr;
    const uint32_t xRoom = lota_emu::xchip.size() - PAYLOAD_OFF - 5 * OTA_PAGE; // 20000 bytes of image: a 5-page copy
    auto m = lotaManifest(1000, 9500, appRoom);
    TEST_ASSERT_EQUAL_MESSAGE(Reject::None, OtaStaging::check(m), "an image that exactly fills the app region fits");

    m.output_length = appRoom + 1;
    TEST_ASSERT_EQUAL(Reject::TooBig, OtaStaging::check(m));

    m = lotaManifest(4096, xRoom, 20000);
    TEST_ASSERT_EQUAL_MESSAGE(Reject::None, OtaStaging::check(m), "a payload that ends where the image copy starts fits");
    m = lotaManifest(4096, xRoom + 1, 20000);
    TEST_ASSERT_EQUAL(Reject::TooBig, OtaStaging::check(m));

    m = lotaManifest(1000, 9500, 20000);
    m.flags |= ota_common::kManifestFlagDelta;
    TEST_ASSERT_EQUAL(Reject::NotFullLzma, OtaStaging::check(m));
    m.flags = FLAG_ARMTHUMB;
    TEST_ASSERT_EQUAL(Reject::NotFullLzma, OtaStaging::check(m));

    m = lotaManifest(1000, 9500, 20000);
    strncpy(m.env, "other_board-ota", sizeof(m.env));
    TEST_ASSERT_EQUAL(Reject::WrongEnv, OtaStaging::check(m));

    m = lotaManifest(1000, 9500, 20000);
    m.block_count = 9; // 9 x 1000 cannot carry 9500 bytes
    TEST_ASSERT_EQUAL(Reject::Geometry, OtaStaging::check(m));
}

void test_staging_refusesOutOfOrderAndWrongLength(void)
{
    const auto m = lotaManifest(1000, 9500, 20000);
    OtaStaging st;
    st.load();
    LotaSession s(st, m);
    auto b = blockData(1, 1000, 0);
    TEST_ASSERT_FALSE_MESSAGE(st.put_block(1, b.data(), 1000), "block 1 before block 0");
    b = blockData(0, 999, 0);
    TEST_ASSERT_FALSE_MESSAGE(st.put_block(0, b.data(), 999), "short block");
    b = blockData(0, 1000, 0);
    TEST_ASSERT_TRUE(st.put_block(0, b.data(), 1000));
}

void setup()
{
    UNITY_BEGIN();
    RUN_TEST(test_staging_storesBlocksAndPersistsReady);
    RUN_TEST(test_staging_resumeRewritesBlocksPastLastFlush);
    RUN_TEST(test_staging_metaSurvivesTornWrite);
    RUN_TEST(test_staging_newManifestDiscardsOldImage);
    RUN_TEST(test_staging_checkRejectsWhatThisBoardCannotTake);
    RUN_TEST(test_staging_refusesOutOfOrderAndWrongLength);
    exit(UNITY_END());
}

#else // ota-common not on the include path: nothing to run in this env

void setUp(void) {}
void tearDown(void) {}
void setup()
{
    UNITY_BEGIN();
    exit(UNITY_END());
}

#endif

void loop() {}
