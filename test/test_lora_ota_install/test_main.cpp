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
//   - finishInstall() calling a mismatching image installed, or losing the staged image when it does not match;
//   - bin/lora-ota.py and the firmware disagreeing on the manifest layout, the XEdDSA signature, the merkle tree or the
//     LZMA options: the fixture is a package that script built, received here through ota_common::OtaReceiver.
//
// Runs only where ota-common is on the include path ([env:native-windows-lora-ota], [env:coverage-lora-ota]);
// elsewhere the suite is empty.

#include <Arduino.h> // declares setup()/loop() with the linkage the framework calls
#include <unity.h>

#if __has_include("ota_common/manifest.h")

#define OTA_HOST_EMU 1
#include "support/LoraOtaHostEmu.h"

#undef APP_ENV
#define APP_ENV testboard // the fixture package is signed for this board, whatever env runs the suite

#include "modules/LoraOta/OtaInstall.cpp"
#include "modules/LoraOta/OtaStaging.cpp"

#include "fixture_image.h"
#include "ota_common/admin_key_verifier.h"
#include "ota_common/sha256.h"
#include "support/LoraOtaStagingUtil.h"

using namespace lora_ota;

static constexpr uint8_t OLD_APP = 0xAB;
static uint8_t image[FIXTURE_IMAGE_LEN];

static ota_common::Manifest fixtureManifest()
{
    ota_common::Manifest m;
    memcpy(&m, FIXTURE_PACKAGE + FIXTURE_MANIFEST_OFF, sizeof(m));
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
    stage(fixtureManifest(), fixtureManifest().block_count);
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

// Answers the receiver's requests from the fixture package, the way bin/lora-ota.py load and the node seeder do.
struct PackageSeeder : ota_common::IFrameOut {
    ota_common::OtaReceiver *rx = nullptr;
    std::vector<uint16_t> requests;
    void send_frame(const uint8_t *data, size_t len) override
    {
        ota_common::OtaFrameHeader h;
        TEST_ASSERT_TRUE(ota_common::frame_header_unpack(data, len, h));
        if (h.type == ota_common::OtaFrameType::Request)
            requests.push_back(h.index);
    }
    void unit(ota_common::OtaFrameType type, uint16_t index, const uint8_t *data, size_t len)
    {
        for (size_t off = 0; off < len; off += ota_common::kMaxFragment) {
            size_t n = len - off < ota_common::kMaxFragment ? len - off : ota_common::kMaxFragment;
            lotaFrame(*rx, type, 1, index, off, len, data + off, n);
        }
    }
    void run(const ota_common::Manifest &m)
    {
        std::vector<ota_common::Hash256> leaves;
        for (uint32_t off = 0; off < m.payload_length; off += 1024)
            leaves.push_back(ota_common::hash_leaf(FIXTURE_PAYLOAD + off, std::min<size_t>(1024, m.payload_length - off)));
        rx->poll();
        while (!requests.empty()) {
            uint16_t i = requests.back();
            requests.clear();
            if (i == ota_common::kIndexManifest) {
                unit(ota_common::OtaFrameType::Manifest, i, FIXTURE_PACKAGE + FIXTURE_MANIFEST_OFF, sizeof(m) + 64);
                continue;
            }
            auto proof = ota_common::merkle_proof(leaves, i);
            unit(ota_common::OtaFrameType::Proof, i, reinterpret_cast<const uint8_t *>(proof.data()), proof.size() * 32);
            uint32_t off = i * 1024;
            unit(ota_common::OtaFrameType::Block, i, FIXTURE_PAYLOAD + off, std::min<size_t>(1024, m.payload_length - off));
        }
    }
};

void test_toolPackage_isReceivedVerifiedAndInstalled(void)
{
    ota_common::AdminKeyVerifier verifier;
    verifier.add_key(FIXTURE_PUBKEY);
    OtaStaging st;
    st.load();
    PackageSeeder seeder;
    ota_common::OtaReceiver rx(st, seeder, 1, &verifier);
    seeder.rx = &rx;
    st.attach(&rx);
    seeder.run(fixtureManifest());
    TEST_ASSERT_FALSE_MESSAGE(rx.aborted(), "the script's signature must verify against its public key");
    TEST_ASSERT_TRUE_MESSAGE(rx.complete(), "every block must pass its merkle proof");
    TEST_ASSERT_EQUAL(StagingState::Ready, st.state());
    requestInstall();
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_TRUE(reset);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(image, &lota_emu::iflash[lota_emu::appStartAddr], FIXTURE_IMAGE_LEN);
}

void test_toolPackage_isRefusedWithoutItsAdminKey(void)
{
    uint8_t other[32];
    memcpy(other, FIXTURE_PUBKEY, sizeof(other));
    other[5] ^= 1;
    ota_common::AdminKeyVerifier verifier;
    verifier.add_key(other);
    OtaStaging st;
    st.load();
    PackageSeeder seeder;
    ota_common::OtaReceiver rx(st, seeder, 1, &verifier);
    seeder.rx = &rx;
    st.attach(&rx);
    seeder.run(fixtureManifest());
    TEST_ASSERT_TRUE(rx.aborted());
    TEST_ASSERT_EQUAL(StagingState::Empty, st.state());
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
    RUN_TEST(test_toolPackage_isReceivedVerifiedAndInstalled);
    RUN_TEST(test_toolPackage_isRefusedWithoutItsAdminKey);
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
