// The LoRa OTA boot installer: lora_ota::installIfRequested() and finishInstall() in src/modules/LoraOta/OtaInstall.cpp,
// with the real xz decoder (OtaUnxz.c), over the flash emulators in test/support/LoraOtaHostEmu.h. hw::systemReset()
// throws there, so a test sees where the device would reboot.
//
// Why: the installer rewrites the running application. The first pass must prove the staged image decompresses to
// exactly output_sha256 with an app vector table before a single page is erased: past that point a bad image leaves
// the node in the bootloader, which on a mast means a climb. The second pass must write that image, mark the
// bootloader bank valid, and the next boot must recognise the new image as the staged one.
//
// Regressions guarded:
//   - the image written to the app region differing from the decompressed payload (input refill across
//     INSTALL_IN_CHUNK, page padding, the partial last page), or pages past it being touched;
//   - the bootloader settings not marked valid with the image size and CRC 0;
//   - any page erased when the hash, the payload bytes or the vector table are wrong (first pass skipped or ignored);
//   - an install started without the GPREGRET request, or with an image that is not Ready, or the request surviving
//     the attempt;
//   - finishInstall() calling a mismatching image installed, or losing the staged image when it does not match.
//
// Runs only where ota-common is on the include path ([env:native-windows-lora-ota], [env:coverage-lora-ota]);
// elsewhere the suite is empty.

#include <Arduino.h> // declares setup()/loop() with the linkage the framework calls
#include <unity.h>

#if __has_include("ota_common/manifest.h")

#define OTA_HOST_EMU 1
#include "support/LoraOtaHostEmu.h"

#include "modules/LoraOta/OtaInstall.cpp"
#include "modules/LoraOta/OtaStaging.cpp"

#include "fixture_image.h"
#include "ota_common/sha256.h"
#include "support/LoraOtaStagingUtil.h"

using namespace lora_ota;

static constexpr uint8_t OLD_APP = 0xAB;
static uint8_t image[FIXTURE_IMAGE_LEN];

static ota_common::Manifest fixtureManifest()
{
    auto m = lotaManifest(1024, sizeof(FIXTURE_PAYLOAD), FIXTURE_IMAGE_LEN);
    m.reserved0 = FIXTURE_DICT_PROPS;
    ota_common::Sha256::hash(image, FIXTURE_IMAGE_LEN, m.output_sha256);
    return m;
}

// Stages the fixture payload as a receive session would; `blocks` short of all leaves it Receiving.
static void stage(const ota_common::Manifest &m, uint32_t blocks)
{
    OtaStaging st;
    st.load();
    LotaSession s(st, m);
    for (uint32_t i = 0; i < blocks; i++) {
        uint32_t off = i * m.block_size;
        uint32_t len = off + m.block_size <= m.payload_length ? m.block_size : m.payload_length - off;
        TEST_ASSERT_TRUE(st.put_block(i, FIXTURE_PAYLOAD + off, len));
    }
}

static StagingState stagedState()
{
    OtaStaging st;
    st.load();
    return st.state();
}

static bool appRegionIs(uint8_t v, uint32_t from, uint32_t to)
{
    for (uint32_t a = from; a < to; a++)
        if (lota_emu::iflash[a] != v)
            return false;
    return true;
}

static void runInstall(InstallResult *result, bool *reset)
{
    *reset = false;
    try {
        *result = installIfRequested();
    } catch (const lota_emu::Reset &) {
        *reset = true;
    }
}

void setUp(void)
{
    lota_emu::reset();
    makeFixtureImage(image);
    const uint32_t app = lota_emu::appStartAddr;
    memset(&lota_emu::iflash[app], OLD_APP, 4 * OTA_PAGE); // the running image, a page longer than the new one
    BlSettings bl{BANK_VALID_APP, 0x1234, BANK_INVALID_APP, 0, 0x30000, 0, 0, 0, 0};
    memcpy(&lota_emu::iflash[BL_SETTINGS_ADDR], &bl, sizeof(bl));
}

void tearDown(void) {}

void test_install_notArmed_doesNothing(void)
{
    stage(fixtureManifest(), sizeof(FIXTURE_PAYLOAD) / 1024 + 1);
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_FALSE(reset);
    TEST_ASSERT_EQUAL(InstallResult::NotRequested, r);
    TEST_ASSERT_EQUAL_UINT32(0, lota_emu::iflashErases);
}

void test_install_writesImageAndValidatesBank(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    requestInstall();
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_TRUE_MESSAGE(reset, "the installer ends in a reset");
    TEST_ASSERT_EQUAL_UINT8(0, lota_emu::gpregret);

    const uint32_t app = lota_emu::appStartAddr;
    TEST_ASSERT_EQUAL_UINT8_ARRAY(image, &lota_emu::iflash[app], FIXTURE_IMAGE_LEN);
    TEST_ASSERT_TRUE_MESSAGE(appRegionIs(0xFF, app + FIXTURE_IMAGE_LEN, app + 3 * OTA_PAGE), "last page padded with 0xFF");
    TEST_ASSERT_TRUE_MESSAGE(appRegionIs(OLD_APP, app + 3 * OTA_PAGE, app + 4 * OTA_PAGE), "pages past the image untouched");

    BlSettings bl;
    memcpy(&bl, &lota_emu::iflash[BL_SETTINGS_ADDR], sizeof(bl));
    TEST_ASSERT_EQUAL_HEX16(BANK_VALID_APP, bl.bank0);
    TEST_ASSERT_EQUAL_HEX16(0, bl.bank0Crc);
    TEST_ASSERT_EQUAL_UINT32(FIXTURE_IMAGE_LEN, bl.bank0Size);

    TEST_ASSERT_EQUAL(StagingState::Installing, stagedState());
    OtaStaging st;
    st.load();
    TEST_ASSERT_TRUE_MESSAGE(finishInstall(st), "the next boot runs the staged image");
    TEST_ASSERT_EQUAL(StagingState::Installed, stagedState());
}

static void expectRefusedUntouched(InstallResult want)
{
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_FALSE_MESSAGE(reset, "a refused install must not reach the second pass");
    TEST_ASSERT_EQUAL(want, r);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, lota_emu::iflashErases, "no page may be erased before the image is proven");
    TEST_ASSERT_TRUE(appRegionIs(OLD_APP, lota_emu::appStartAddr, lota_emu::appStartAddr + 4 * OTA_PAGE));
    TEST_ASSERT_EQUAL_UINT8(0, lota_emu::gpregret);
}

void test_install_hashMismatch_erasesNothing(void)
{
    auto m = fixtureManifest();
    m.output_sha256[0] ^= 1;
    stage(m, m.block_count);
    requestInstall();
    expectRefusedUntouched(InstallResult::VerifyFailed);
    TEST_ASSERT_EQUAL(StagingState::Failed, stagedState());
}

void test_install_corruptPayload_erasesNothing(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    lota_emu::xchip[PAYLOAD_OFF + 3000] ^= 0x40; // as if flash rotted after the merkle check
    requestInstall();
    expectRefusedUntouched(InstallResult::VerifyFailed);
}

void test_install_vectorTableOutsideApp_erasesNothing(void)
{
    // The fixture's reset handler sits just past 0x27000: an app linked at 0x30000 would not contain it.
    lota_emu::appStartAddr = 0x30000;
    memset(&lota_emu::iflash[0x30000], OLD_APP, 4 * OTA_PAGE);
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    requestInstall();
    expectRefusedUntouched(InstallResult::VerifyFailed);
}

void test_install_imageNotReady_erasesNothing(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count - 1);
    requestInstall();
    expectRefusedUntouched(InstallResult::NoImage);
    TEST_ASSERT_EQUAL(StagingState::Receiving, stagedState());
}

void test_finishInstall_mismatchKeepsImageReady(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    OtaStaging st;
    st.load();
    st.setState(StagingState::Installing); // the old image still runs: the install never happened
    TEST_ASSERT_FALSE(finishInstall(st));
    TEST_ASSERT_EQUAL(StagingState::Ready, stagedState());
}

void setup()
{
    UNITY_BEGIN();
    RUN_TEST(test_install_notArmed_doesNothing);
    RUN_TEST(test_install_writesImageAndValidatesBank);
    RUN_TEST(test_install_hashMismatch_erasesNothing);
    RUN_TEST(test_install_corruptPayload_erasesNothing);
    RUN_TEST(test_install_vectorTableOutsideApp_erasesNothing);
    RUN_TEST(test_install_imageNotReady_erasesNothing);
    RUN_TEST(test_finishInstall_mismatchKeepsImageReady);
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
