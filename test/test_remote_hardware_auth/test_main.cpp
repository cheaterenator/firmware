// Unit tests for RemoteHardwareModule::isAuthorizedRequest() in src/modules/RemoteHardwareModule.cpp.
//
// Why this behavior is required: Remote Hardware drives real GPIOs (relays, gates). It used to rely on
// boundChannel = "gpio" alone, which a PKI DM can never satisfy because it decodes as channel index 0.
// The module now checks the channel itself and, when USERPREFS_REMOTE_HARDWARE_PKI is set, also takes a
// PKI DM whose sender key is in AdminKeys.
//
// Regressions guarded if these assertions are deleted or relaxed:
//   - any PKI sender authorized: every node that has our key could toggle our pins.
//   - a PKI DM authorized by channel name: with the primary channel named "gpio", channel 0 matches.
//   - the gpio channel still honored in PKI-only mode, or the local API client refused in it.
#include "Arduino.h"
#include "TestUtil.h"
#include "mesh/AdminKeys.h"
#include "mesh/Channels.h"
#include "mesh/NodeDB.h"
#include "modules/RemoteHardwareModule.h"
#ifdef ARCH_PORTDUINO
#include "platform/portduino/PortduinoGlue.h"
#endif
#include <cstring>
#include <unity.h>

static constexpr NodeNum REMOTE_NODE = 0x12345678;

static void setAdminKey(uint8_t fill)
{
    memset(config.security.admin_key[0].bytes, fill, 32);
    config.security.admin_key[0].size = 32;
    config.security.admin_key_count = 1;
}

static void nameChannel(uint8_t index, const char *name)
{
    meshtastic_Channel &ch = channels.getByIndex(index);
    ch.role = index == 0 ? meshtastic_Channel_Role_PRIMARY : meshtastic_Channel_Role_SECONDARY;
    ch.has_settings = true;
    strncpy(ch.settings.name, name, sizeof(ch.settings.name) - 1);
}

static meshtastic_MeshPacket packetFrom(NodeNum from, uint8_t channel)
{
    meshtastic_MeshPacket mp = meshtastic_MeshPacket_init_zero;
    mp.from = from;
    mp.to = REMOTE_NODE + 1;
    mp.channel = channel;
    mp.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    mp.decoded.portnum = meshtastic_PortNum_REMOTE_HARDWARE_APP;
    return mp;
}

static meshtastic_MeshPacket pkiPacketFrom(NodeNum from, uint8_t keyFill)
{
    meshtastic_MeshPacket mp = packetFrom(from, 0);
    mp.pki_encrypted = true;
    memset(mp.public_key.bytes, keyFill, 32);
    mp.public_key.size = 32;
    return mp;
}

void setUp(void)
{
    for (size_t slot = 0; slot < AdminKeys::PROTOBUF_SLOTS; slot++) {
        memset(config.security.admin_key[slot].bytes, 0, 32);
        config.security.admin_key[slot].size = 0;
    }
    config.security.admin_key_count = 0;
#ifdef ARCH_PORTDUINO
    portduino_config.admin_keys.clear();
#endif
    channels.initDefaults();
    nameChannel(1, Channels::gpioChannel);
}

void tearDown(void)
{
    channels.initDefaults();
}

// --- PKI DM ---

void test_pki_admin_key_sender_is_authorized()
{
    setAdminKey(0xAA);
    TEST_ASSERT_TRUE(RemoteHardwareModule::isAuthorizedRequest(pkiPacketFrom(REMOTE_NODE, 0xAA), true, true));
}

void test_pki_unknown_key_sender_is_refused()
{
    setAdminKey(0xAA);
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(pkiPacketFrom(REMOTE_NODE, 0xBB), true, true));
}

void test_pki_refused_when_not_opted_in()
{
    setAdminKey(0xAA);
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(pkiPacketFrom(REMOTE_NODE, 0xAA), false, true));
}

void test_pki_refused_without_any_admin_key()
{
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(pkiPacketFrom(REMOTE_NODE, 0x00), true, true));
}

void test_pki_not_authorized_by_primary_named_gpio()
{
    // A PKI DM decodes as channel 0; naming the primary "gpio" must not let any key holder in.
    setAdminKey(0xAA);
    nameChannel(0, Channels::gpioChannel);
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(pkiPacketFrom(REMOTE_NODE, 0xBB), true, true));
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(pkiPacketFrom(REMOTE_NODE, 0xBB), false, true));
}

// --- gpio channel ---

void test_gpio_channel_is_authorized()
{
    TEST_ASSERT_TRUE(RemoteHardwareModule::isAuthorizedRequest(packetFrom(REMOTE_NODE, 1), false, true));
}

void test_gpio_channel_name_is_case_insensitive()
{
    nameChannel(1, "GPIO");
    TEST_ASSERT_TRUE(RemoteHardwareModule::isAuthorizedRequest(packetFrom(REMOTE_NODE, 1), false, true));
}

void test_other_channel_is_refused()
{
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(packetFrom(REMOTE_NODE, 0), true, true));
}

void test_gpio_channel_refused_in_pki_only_mode()
{
    TEST_ASSERT_FALSE(RemoteHardwareModule::isAuthorizedRequest(packetFrom(REMOTE_NODE, 1), true, false));
}

// --- local API client ---

void test_local_client_is_authorized_in_every_mode()
{
    TEST_ASSERT_TRUE(RemoteHardwareModule::isAuthorizedRequest(packetFrom(0, 0), false, true));
    TEST_ASSERT_TRUE(RemoteHardwareModule::isAuthorizedRequest(packetFrom(0, 0), true, false));
}

// --- Unity lifecycle ---

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_pki_admin_key_sender_is_authorized);
    RUN_TEST(test_pki_unknown_key_sender_is_refused);
    RUN_TEST(test_pki_refused_when_not_opted_in);
    RUN_TEST(test_pki_refused_without_any_admin_key);
    RUN_TEST(test_pki_not_authorized_by_primary_named_gpio);
    RUN_TEST(test_gpio_channel_is_authorized);
    RUN_TEST(test_gpio_channel_name_is_case_insensitive);
    RUN_TEST(test_other_channel_is_refused);
    RUN_TEST(test_gpio_channel_refused_in_pki_only_mode);
    RUN_TEST(test_local_client_is_authorized_in_every_mode);
    exit(UNITY_END());
}

void loop() {}
