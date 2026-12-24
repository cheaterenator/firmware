// The LoRa OTA boot installer: lora_ota::installIfRequested() and finishInstall() in src/modules/LoraOta/OtaInstall.cpp and the
// resumable copy the page 0 stub runs (stub/OtaResume.h), with the real xz decoder (OtaUnxz.c), over the flash emulators in
// test/support/LoraOtaHostEmu.h. hw::systemReset() throws there, so a test sees where the device would reboot; powerUp() below
// then plays the bootloader. The stub's own hardware code (ota_stub.c) is not covered here.
//
// Why: the installer replaces the running application, on nodes nobody can reach. It must prove the staged image decompresses to
// exactly output_sha256 with an app vector table, and that its plain copy in external flash reads back, before a single page of
// the application is erased. From then on the node must end up on the new image whenever the power fails and returns, except in
// the short moments when page 0 itself is being replaced, where the bootloader must be left waiting for firmware rather than
// starting something half-written.
//
// Regressions guarded:
//   - the image written to the app region differing from the decompressed payload (input refill across INSTALL_IN_CHUNK, page
//     padding, the partial last page, an image of whole pages), or pages past it being touched;
//   - a power cut during the copy, once or many times, leaving anything but the new image after the next boot: page 0 replaced
//     too early, a page skipped or trusted when half written, progress assumed instead of compared;
//   - the vector words of page 0 written first, which makes the bootloader start a half-written page;
//   - a stub planted while the bootloader still checks a CRC (it would refuse the stub), or its settings page rewritten when
//     there is nothing to change;
//   - a copy that failed to store, or was damaged later, being written over the application;
//   - any page erased when the hash, the payload bytes or the vector table are wrong;
//   - an install started without the GPREGRET request, or with an image that is not Ready, or the request surviving the attempt;
//   - finishInstall() calling a mismatching image installed, or losing the staged image when it does not match;
//   - bin/lora-ota.py and the firmware disagreeing on the manifest layout, the XEdDSA signature, the merkle tree or the LZMA
//     options: the fixture is a package that script built, received here through ota_common::OtaReceiver.
//
// Runs only where ota-common is on the include path ([env:native-windows-lora-ota], [env:coverage-lora-ota]); elsewhere the suite
// is empty.

#include <Arduino.h> // declares setup()/loop() with the linkage the framework calls
#include <unity.h>

#if __has_include("ota_common/manifest.h")

#define OTA_HOST_EMU 1
#define OTA_RESUME_COPY // the stub's half of stub/OtaResume.h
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

// Stages the payload as a receive session would; `blocks` short of all leaves it Receiving.
static void stage(const ota_common::Manifest &m, uint32_t blocks, const uint8_t *payload = FIXTURE_PAYLOAD)
{
    OtaStaging st;
    st.load();
    LotaSession s(st, m);
    for (uint32_t i = 0; i < blocks; i++) {
        uint32_t off = i * m.block_size;
        uint32_t len = off + m.block_size <= m.payload_length ? m.block_size : m.payload_length - off;
        TEST_ASSERT_TRUE(st.put_block(i, payload + off, len));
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

// The stub's side of OtaResume.h, over the emulated flash.
static void otaResumeErase(uint32_t addr)
{
    hw::nvmcErase(addr);
}
static void otaResumeWrite(uint32_t addr, const uint32_t *words, size_t count)
{
    hw::nvmcWrite(addr, words, count);
}
static const volatile uint32_t *otaResumeFlash(uint32_t addr)
{
    return hw::flashWords(addr);
}
static int otaResumeRead(uint32_t off, uint32_t *dst)
{
    return xflash::read(off, dst, OTA_RESUME_PAGE);
}
static void otaResumeFeed(void) {}

enum class Runs { OldApp, NewApp, Bootloader, Garbage };

// One power-up: what the Adafruit bootloader 0.6.1 starts, and what the stub makes of it. The bootloader takes page 0 for an
// application unless its first two words are erased, and checks a CRC only if one is stored (setUp()'s stands for one that
// matches the old image).
static Runs powerUp()
{
    const uint32_t app = lota_emu::appStartAddr;
    for (int boots = 0; boots < 3; boots++) {
        uint32_t page[OTA_PAGE / 4];
        memcpy(page, &lota_emu::iflash[app], OTA_PAGE);
        const bool old = appRegionIs(OLD_APP, app, app + 4 * OTA_PAGE);
        BlSettings bl;
        memcpy(&bl, &lota_emu::iflash[BL_SETTINGS_ADDR], sizeof(bl));
        if ((page[0] == 0xFFFFFFFF && page[1] == 0xFFFFFFFF) || bl.bank0 != BANK_VALID_APP || (bl.bank0Crc && !old))
            return Runs::Bootloader;
        if (old)
            return Runs::OldApp;
        if (memcmp(&lota_emu::iflash[app], image, FIXTURE_IMAGE_LEN) == 0)
            return Runs::NewApp;
        OtaResumeDesc d;
        memcpy(&d, page + STUB_VECTORS, sizeof(d));
        const size_t code = STUB_VECTORS + sizeof(d) / 4;
        if (d.magic != OTA_RESUME_MAGIC || page[0] != OTA_STUB[0] || page[1] != OTA_STUB[1] + app ||
            memcmp(page + code, OTA_STUB + code, sizeof(OTA_STUB) - 4 * code) != 0)
            return Runs::Garbage;
        if (!otaResumeRun(&d, page))
            return Runs::Bootloader; // the stub gives up into the bootloader's BLE mode
    }
    return Runs::Garbage;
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
    BlSettings bl{BANK_VALID_APP, 0x1234, 0xFF, 0, 0x30000, 0, 0, 0, 0};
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
    TEST_ASSERT_TRUE_MESSAGE(appRegionIs(OLD_APP, app + OTA_PAGE, app + 4 * OTA_PAGE), "only page 0 may change so far");
    TEST_ASSERT_EQUAL(Runs::NewApp, powerUp());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(image, &lota_emu::iflash[app], FIXTURE_IMAGE_LEN);
    TEST_ASSERT_TRUE_MESSAGE(appRegionIs(0xFF, app + FIXTURE_IMAGE_LEN, app + 3 * OTA_PAGE), "last page padded with 0xFF");
    TEST_ASSERT_TRUE_MESSAGE(appRegionIs(OLD_APP, app + 3 * OTA_PAGE, app + 4 * OTA_PAGE), "pages past the image untouched");

    BlSettings bl;
    memcpy(&bl, &lota_emu::iflash[BL_SETTINGS_ADDR], sizeof(bl));
    TEST_ASSERT_EQUAL_HEX16(BANK_VALID_APP, bl.bank0);
    TEST_ASSERT_EQUAL_HEX16(0, bl.bank0Crc);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0x30000, bl.bank0Size, "the rest of the settings page is kept");

    TEST_ASSERT_EQUAL(StagingState::Installing, stagedState());
    OtaStaging st;
    st.load();
    TEST_ASSERT_TRUE_MESSAGE(finishInstall(st), "the next boot runs the staged image");
    TEST_ASSERT_EQUAL(StagingState::Installed, stagedState());
    std::vector<uint8_t> payload(m.payload_length);
    TEST_ASSERT_TRUE(st.readPayload(0, payload.data(), payload.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(FIXTURE_PAYLOAD, payload.data(), payload.size(), "the package can still be re-seeded");
}

static void clearStoredCrc()
{
    BlSettings bl;
    memcpy(&bl, &lota_emu::iflash[BL_SETTINGS_ADDR], sizeof(bl));
    bl.bank0Crc = 0;
    memcpy(&lota_emu::iflash[BL_SETTINGS_ADDR], &bl, sizeof(bl));
}

void test_install_noStoredCrc_leavesSettingsAlone(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    clearStoredCrc();
    requestInstall();
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_TRUE(reset);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, lota_emu::iflashErases, "page 0 only: a cut during the settings page is a risk too");
    TEST_ASSERT_EQUAL(Runs::NewApp, powerUp());
}

// Images of whole pages, as stored LZMA2 chunks. With one big chunk the end marker is decoded along with the last bytes; with
// two-byte chunks it is the first byte of an input refill, so the decoder reports the end after the last page is out.
void test_install_imageOfWholePages_isInstalled(void)
{
    const struct {
        uint32_t len, chunk;
    } cases[] = {{OTA_PAGE, OTA_PAGE}, {2 * OTA_PAGE, 2}};
    const uint32_t app = lota_emu::appStartAddr;
    for (const auto &c : cases) {
        std::vector<uint8_t> payload;
        for (uint32_t off = 0; off < c.len; off += c.chunk) {
            const uint8_t head[] = {uint8_t(off ? 0x02 : 0x01), uint8_t((c.chunk - 1) >> 8), uint8_t(c.chunk - 1)};
            payload.insert(payload.end(), head, head + 3);
            payload.insert(payload.end(), image + off, image + off + c.chunk);
        }
        if (c.chunk == 2)
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, payload.size() % INSTALL_IN_CHUNK, "the end marker must start a refill");
        payload.push_back(0x00);
        auto m = lotaManifest(1024, payload.size(), c.len);
        m.flags = FLAG_LZMA2;
        ota_common::Sha256::hash(image, c.len, m.output_sha256);
        stage(m, m.block_count, payload.data());
        memset(&lota_emu::iflash[app], OLD_APP, 4 * OTA_PAGE);
        requestInstall();
        InstallResult r = InstallResult::NotRequested;
        bool reset;
        runInstall(&r, &reset);
        TEST_ASSERT_TRUE(reset);
        powerUp(); // its verdict only knows the fixture image
        TEST_ASSERT_EQUAL_UINT8_ARRAY(image, &lota_emu::iflash[app], c.len);
        TEST_ASSERT_TRUE(appRegionIs(OLD_APP, app + c.len, app + 4 * OTA_PAGE));
    }
}

// Installs with the power cut at the given operations, counted from the last boot, and returns what runs in the end.
static Runs installWithCuts(const std::vector<uint32_t> &cuts)
{
    static std::vector<uint8_t> staged;
    if (staged.empty())
        staged.assign(lota_emu::xchip.begin(), lota_emu::xchip.begin() + 2 * xflash::SECTOR);
    std::copy(staged.begin(), staged.end(), lota_emu::xchip.begin()); // Ready again, and the old image back
    memset(&lota_emu::iflash[lota_emu::appStartAddr], OLD_APP, 4 * OTA_PAGE);
    clearStoredCrc();
    size_t next = 0;
    bool installing = true;
    for (;;) {
        lota_emu::ops = 0;
        lota_emu::cutAt = next < cuts.size() ? cuts[next++] : lota_emu::NEVER;
        try {
            if (installing) {
                installing = false;
                requestInstall();
                InstallResult r;
                bool reset;
                runInstall(&r, &reset);
                TEST_ASSERT_TRUE(reset);
            }
            return powerUp();
        } catch (const lota_emu::PowerCut &) {
        }
    }
}

// Operations: planting the stub (one erase, its words), the copy, replacing page 0 (one erase, its words).
static void countOps(uint32_t *plant, uint32_t *lastPage, uint32_t *total)
{
    TEST_ASSERT_EQUAL(Runs::NewApp, installWithCuts({}));
    *total = lota_emu::ops;
    uint32_t words = 0;
    for (uint32_t i = 0; i < OTA_PAGE; i += 4)
        words += memcmp(image + i, "\xFF\xFF\xFF\xFF", 4) != 0;
    *plant = 1 + sizeof(OTA_STUB) / 4;
    *lastPage = *total - 1 - words;
}

void test_install_powerCutAnywhereInTheCopy_endsOnNewImage(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    uint32_t plant, lastPage, total, garbage = 0;
    countOps(&plant, &lastPage, &total);
    TEST_ASSERT_GREATER_THAN_UINT32(plant + 1000, lastPage);
    for (uint32_t k = 0; k < total; k++) {
        const Runs r = installWithCuts({k});
        char at[64];
        snprintf(at, sizeof(at), "power cut at operation %u of %u", (unsigned)k, (unsigned)total);
        if (k >= plant && k < lastPage)
            TEST_ASSERT_EQUAL_MESSAGE(Runs::NewApp, r, at);
        else if (r == Runs::Garbage)
            garbage++;
    }
    // Between the two vector words the bootloader sees one of them: 41 us each time, nothing to be done about it.
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(4, garbage, "page 0 may look valid only once its vector words are in");
}

void test_install_manyPowerCuts_endOnNewImage(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    uint32_t plant, lastPage, total;
    countOps(&plant, &lastPage, &total);
    for (int run = 0; run < 300; run++) {
        std::vector<uint32_t> cuts = {plant + lota_emu::rnd() % 500};
        for (int i = 0; i < 12; i++) // short of what one more page takes, so page 0 is never reached under a cut
            cuts.push_back(lota_emu::rnd() % 700);
        TEST_ASSERT_EQUAL(Runs::NewApp, installWithCuts(cuts));
    }
}

void test_install_powerCutWhileExpanding_keepsOldImage(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    for (uint32_t k = 0; k < 6; k++) { // three pages: an erase and a write each
        requestInstall();
        lota_emu::xOps = 0;
        lota_emu::xCutAt = k;
        bool cut = false;
        try {
            InstallResult r;
            bool reset;
            runInstall(&r, &reset);
        } catch (const lota_emu::PowerCut &) {
            cut = true;
        }
        lota_emu::xCutAt = lota_emu::NEVER;
        TEST_ASSERT_TRUE(cut);
        TEST_ASSERT_EQUAL(Runs::OldApp, powerUp());
        TEST_ASSERT_EQUAL_MESSAGE(StagingState::Ready, stagedState(), "the install can be asked for again");
    }
}

void test_install_copyDamagedAfterPlanting_isNotSpread(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    requestInstall();
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_TRUE(reset);
    lota_emu::xchip[imageCopyOff(m) + 5000] ^= 1;
    TEST_ASSERT_EQUAL(Runs::Bootloader, powerUp());
    TEST_ASSERT_TRUE(appRegionIs(OLD_APP, lota_emu::appStartAddr + OTA_PAGE, lota_emu::appStartAddr + 4 * OTA_PAGE));
}

static void expectRefusedUntouched(InstallResult want)
{
    InstallResult r;
    bool reset;
    runInstall(&r, &reset);
    TEST_ASSERT_FALSE_MESSAGE(reset, "a refused install must not reach the stub");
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

void test_install_copyCannotBeStored_erasesNothing(void)
{
    const auto m = fixtureManifest();
    stage(m, m.block_count);
    lota_emu::failFrom = imageCopyOff(m) + OTA_PAGE; // the write reports it
    lota_emu::failTo = lota_emu::failFrom + 1;
    requestInstall();
    expectRefusedUntouched(InstallResult::NoFlash);
    lota_emu::failFrom = lota_emu::failTo = 0;
    lota_emu::stuckAt = imageCopyOff(m) + 6000; // only reading back shows it (the fixture has text there, not zeros)
    requestInstall();
    expectRefusedUntouched(InstallResult::NoFlash);
    TEST_ASSERT_EQUAL_MESSAGE(StagingState::Ready, stagedState(), "the package itself is still good");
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
    TEST_ASSERT_EQUAL(Runs::NewApp, powerUp());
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
    RUN_TEST(test_install_noStoredCrc_leavesSettingsAlone);
    RUN_TEST(test_install_imageOfWholePages_isInstalled);
    RUN_TEST(test_install_powerCutAnywhereInTheCopy_endsOnNewImage);
    RUN_TEST(test_install_manyPowerCuts_endOnNewImage);
    RUN_TEST(test_install_powerCutWhileExpanding_keepsOldImage);
    RUN_TEST(test_install_copyDamagedAfterPlanting_isNotSpread);
    RUN_TEST(test_install_copyCannotBeStored_erasesNothing);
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
