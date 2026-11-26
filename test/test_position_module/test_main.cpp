// PositionModule's broadcast-policy and conversion helpers (src/modules/PositionModule.cpp):
// positionWithinPrecisionCell(), effectiveBroadcastIntervalMs(), shouldSendPositionToPhone(),
// copyAltitudeFields(), groundSpeedKmhToCmPerSec() and allocAtakPli()'s speed field.
//
// Why: these decide how often a node sends its position and what the payload carries.
// Regression guarded: jitter inside the precision cell counted as movement, the stationary
// interval floor not applied, the phone cadence ignored or broken by millis() rollover,
// altitude presence lost, and ground speed sent in the wrong unit. Receive handling, NodeDB
// updates and publication are not exercised here.

#include "TestUtil.h"
#include "mesh/NodeDB.h"
#include "mesh/Router.h"
#include "mesh/generated/meshtastic/atak.pb.h"
#include "modules/PositionModule.h"
#include <cstring>
#include <unity.h>

// These exercise PositionModule's pure broadcast-policy helpers (stationary detection and the
// interval floor). They take plain values, so no device globals or fake clock are needed.

// Coordinates sharing the top `precision` bits land in the same grid cell.
static void test_withinPrecisionCell_jitterStaysInCell()
{
    // At precision 16 the top 16 bits define the cell; the low 16 bits are GPS jitter.
    TEST_ASSERT_TRUE(PositionModule::positionWithinPrecisionCell(0x12340000, 0x22340000, 0x1234ABCD, 0x2234EF01, 16));
}

static void test_withinPrecisionCell_movingLatLeavesCell()
{
    TEST_ASSERT_FALSE(PositionModule::positionWithinPrecisionCell(0x12340000, 0x22340000, 0x12350000, 0x22340000, 16));
}

static void test_withinPrecisionCell_movingLonLeavesCell()
{
    TEST_ASSERT_FALSE(PositionModule::positionWithinPrecisionCell(0x12340000, 0x22340000, 0x12340000, 0x22350000, 16));
}

// precision 0 means position sharing is off - never treat as stationary/suppressible.
static void test_withinPrecisionCell_zeroPrecisionNeverSuppresses()
{
    TEST_ASSERT_FALSE(PositionModule::positionWithinPrecisionCell(0x12340000, 0x22340000, 0x12340000, 0x22340000, 0));
}

// Full precision (>=32): any difference matters, and identical full-precision coords still aren't
// "stationary" because there's no coarse cell to hold within.
static void test_withinPrecisionCell_fullPrecisionNeverSuppresses()
{
    TEST_ASSERT_FALSE(PositionModule::positionWithinPrecisionCell(0x12340000, 0x22340000, 0x12340000, 0x22340000, 32));
}

static void test_effectiveInterval_stationaryRaisesToFloor()
{
    TEST_ASSERT_EQUAL_UINT32(43200000U, PositionModule::effectiveBroadcastIntervalMs(60000U, true, 43200000U));
}

static void test_effectiveInterval_movingKeepsConfigured()
{
    TEST_ASSERT_EQUAL_UINT32(60000U, PositionModule::effectiveBroadcastIntervalMs(60000U, false, 43200000U));
}

// A configured interval already longer than the floor is never shortened.
static void test_effectiveInterval_longConfiguredWinsOverFloor()
{
    TEST_ASSERT_EQUAL_UINT32(50000000U, PositionModule::effectiveBroadcastIntervalMs(50000000U, true, 43200000U));
}

static void test_effectiveInterval_zeroFloorIsNoOp()
{
    TEST_ASSERT_EQUAL_UINT32(60000U, PositionModule::effectiveBroadcastIntervalMs(60000U, true, 0U));
}

// Local phone/UI play: positions are opt-in on the mesh, but our own position still streams to
// the connected phone at a fixed cadence (mirroring telemetry's local delivery).

// A never-sent state streams immediately once a valid position exists, regardless of the clock.
static void test_sendToPhone_firstSendIsImmediate()
{
    TEST_ASSERT_TRUE(PositionModule::shouldSendPositionToPhone(true, true, false, 5000U, 0U, 60000U));
    TEST_ASSERT_TRUE(PositionModule::shouldSendPositionToPhone(true, true, false, 0U, 0U, 60000U));
}

static void test_sendToPhone_holdsUntilCadenceElapses()
{
    TEST_ASSERT_FALSE(PositionModule::shouldSendPositionToPhone(true, true, true, 59999U, 1U, 60000U));
}

static void test_sendToPhone_sendsWhenCadenceElapses()
{
    TEST_ASSERT_TRUE(PositionModule::shouldSendPositionToPhone(true, true, true, 60001U, 1U, 60000U));
}

// No valid local position yet (e.g. GPS has no fix since boot): nothing to stream.
static void test_sendToPhone_requiresValidPosition()
{
    TEST_ASSERT_FALSE(PositionModule::shouldSendPositionToPhone(false, true, true, 60001U, 1U, 60000U));
}

// A backed-up toPhone queue means no client is draining it; don't pile on.
static void test_sendToPhone_requiresIdlePhoneQueue()
{
    TEST_ASSERT_FALSE(PositionModule::shouldSendPositionToPhone(true, false, true, 60001U, 1U, 60000U));
}

// millis() rollover: unsigned subtraction keeps the elapsed math correct across the wrap.
static void test_sendToPhone_survivesMillisRollover()
{
    constexpr uint32_t lastSent = UINT32_MAX - 29999U; // exactly 30,000 ms before the wrap to 0
    // "now" 40s after the wrap: 70,000 ms elapsed >= the 60s cadence, so it sends.
    TEST_ASSERT_TRUE(PositionModule::shouldSendPositionToPhone(true, true, true, 40000U, lastSent, 60000U));
    // "now" 10s after the wrap: only 40,000 ms elapsed, still held.
    TEST_ASSERT_FALSE(PositionModule::shouldSendPositionToPhone(true, true, true, 10000U, lastSent, 60000U));
}

// Regression: a send stamped at millis()==0 must still hold the cadence - the never-sent state
// is the everSentToPhone flag, not a lastSentMs==0 sentinel.
static void test_sendToPhone_sentAtTimeZeroStillHoldsCadence()
{
    TEST_ASSERT_FALSE(PositionModule::shouldSendPositionToPhone(true, true, true, 30000U, 0U, 60000U));
    TEST_ASSERT_TRUE(PositionModule::shouldSendPositionToPhone(true, true, true, 60000U, 0U, 60000U));
}

// Mesh time from GPS- or phone-sourced positions is trusted regardless of the fixed-position pref.
static void test_meshTime_gpsAndPhoneSourcesAlwaysTrusted()
{
    TEST_ASSERT_TRUE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_INTERNAL, false));
    TEST_ASSERT_TRUE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_EXTERNAL, false));
    TEST_ASSERT_TRUE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_INTERNAL, true));
    TEST_ASSERT_TRUE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_EXTERNAL, true));
}

// Upstream default: a fixed-position sender (e.g. an NTP-synced gateway) never sets our clock.
static void test_meshTime_fixedSourceRejectedByDefault()
{
    TEST_ASSERT_FALSE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_MANUAL, false));
}

// USERPREFS_MESH_TIME_RELAXED opts fixed-position senders in.
static void test_meshTime_fixedSourceAcceptedWhenOptedIn()
{
    TEST_ASSERT_TRUE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_MANUAL, true));
}

// An unset source says nothing about the sender's clock, so the opt-in does not cover it.
static void test_meshTime_unsetSourceNeverTrusted()
{
    TEST_ASSERT_FALSE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_UNSET, false));
    TEST_ASSERT_FALSE(PositionModule::meshTimeSourceTrusted(meshtastic_Position_LocSource_LOC_UNSET, true));
}

// The primary channel carries usable mesh time whatever its key and the pref.
static void test_meshTimeChannel_primaryAlwaysTrusted()
{
    TEST_ASSERT_TRUE(PositionModule::meshTimeChannelTrusted(true, true, false));
    TEST_ASSERT_TRUE(PositionModule::meshTimeChannelTrusted(true, false, false));
    TEST_ASSERT_TRUE(PositionModule::meshTimeChannelTrusted(true, true, true));
}

// Upstream default: no secondary channel sets our clock, private key or not.
static void test_meshTimeChannel_secondaryRejectedByDefault()
{
    TEST_ASSERT_FALSE(PositionModule::meshTimeChannelTrusted(false, false, false));
    TEST_ASSERT_FALSE(PositionModule::meshTimeChannelTrusted(false, true, false));
}

// USERPREFS_MESH_TIME_RELAXED admits a secondary channel only when its key is private.
static void test_meshTimeChannel_privateSecondaryAcceptedWhenOptedIn()
{
    TEST_ASSERT_TRUE(PositionModule::meshTimeChannelTrusted(false, false, true));
    TEST_ASSERT_FALSE(PositionModule::meshTimeChannelTrusted(false, true, true));
}

// Time beacon (USERPREFS_TIME_BEACON_SECS): off at interval 0, whatever else holds.
static void test_timeBeacon_offWhenIntervalZero()
{
    TEST_ASSERT_FALSE(PositionModule::shouldSendTimeBeacon(0U, true, false, 5000U, 0U));
}

// A stale clock (no NTP/GPS/phone set in the past day) never vouches for the mesh.
static void test_timeBeacon_requiresFreshClock()
{
    TEST_ASSERT_FALSE(PositionModule::shouldSendTimeBeacon(3600000U, false, false, 5000U, 0U));
    TEST_ASSERT_FALSE(PositionModule::shouldSendTimeBeacon(3600000U, false, true, 9000000U, 0U));
}

// The first beacon goes out as soon as the clock is fresh; later ones hold to the cadence.
static void test_timeBeacon_firstIsImmediateThenHoldsCadence()
{
    TEST_ASSERT_TRUE(PositionModule::shouldSendTimeBeacon(3600000U, true, false, 0U, 0U));
    TEST_ASSERT_FALSE(PositionModule::shouldSendTimeBeacon(3600000U, true, true, 3600000U, 1U));
    TEST_ASSERT_TRUE(PositionModule::shouldSendTimeBeacon(3600000U, true, true, 3600001U, 1U));
}

static void test_timeBeacon_survivesMillisRollover()
{
    constexpr uint32_t lastSent = UINT32_MAX - 999U; // 1,000 ms before the wrap to 0
    TEST_ASSERT_TRUE(PositionModule::shouldSendTimeBeacon(3600000U, true, true, 3599000U, lastSent));
    TEST_ASSERT_FALSE(PositionModule::shouldSendTimeBeacon(3600000U, true, true, 3598999U, lastSent));
}

// The payload is our time with a source stock firmware trusts, and nothing that locates us.
static void test_timeBeacon_payloadIsTimeAndExternalSourceOnly()
{
    meshtastic_Position p = PositionModule::makeTimeBeacon(1790000000U);
    TEST_ASSERT_EQUAL_UINT32(1790000000U, p.time);
    TEST_ASSERT_EQUAL(meshtastic_Position_LocSource_LOC_EXTERNAL, p.location_source);
    TEST_ASSERT_TRUE(PositionModule::meshTimeSourceTrusted(p.location_source, false));
    TEST_ASSERT_FALSE(p.has_latitude_i);
    TEST_ASSERT_FALSE(p.has_longitude_i);
    TEST_ASSERT_FALSE(p.has_altitude);
    TEST_ASSERT_EQUAL_INT32(0, p.latitude_i);
    TEST_ASSERT_EQUAL_INT32(0, p.longitude_i);
    TEST_ASSERT_EQUAL_UINT32(0, p.timestamp);
}

// copyAltitudeFields() carries each altitude field's presence from localPosition into the broadcast.
// A phone that sends a fix without an altitude, or a GGA with an empty altitude field, leaves the
// field absent; forcing presence on broadcast that as a reading of 0 m.
static constexpr uint32_t kAltMsl = meshtastic_Config_PositionConfig_PositionFlags_ALTITUDE |
                                    meshtastic_Config_PositionConfig_PositionFlags_ALTITUDE_MSL |
                                    meshtastic_Config_PositionConfig_PositionFlags_GEOIDAL_SEPARATION;
static constexpr uint32_t kAltHae =
    meshtastic_Config_PositionConfig_PositionFlags_ALTITUDE | meshtastic_Config_PositionConfig_PositionFlags_GEOIDAL_SEPARATION;

static void test_copyAltitude_absentStaysAbsent()
{
    const meshtastic_Position from = meshtastic_Position_init_default;
    meshtastic_Position msl = meshtastic_Position_init_default;
    meshtastic_Position hae = meshtastic_Position_init_default;
    PositionModule::copyAltitudeFields(msl, from, kAltMsl);
    PositionModule::copyAltitudeFields(hae, from, kAltHae);
    TEST_ASSERT_FALSE(msl.has_altitude);
    TEST_ASSERT_FALSE(msl.has_altitude_geoidal_separation);
    TEST_ASSERT_FALSE(hae.has_altitude_hae);
}

// 0 m is a reading: presence, not the value, decides whether it goes out.
static void test_copyAltitude_presentZeroStaysPresent()
{
    meshtastic_Position from = meshtastic_Position_init_default;
    from.has_altitude = true;
    meshtastic_Position to = meshtastic_Position_init_default;
    PositionModule::copyAltitudeFields(to, from, kAltMsl);
    TEST_ASSERT_TRUE(to.has_altitude);
    TEST_ASSERT_EQUAL_INT32(0, to.altitude);
}

static void test_copyAltitude_flagsPickMslOrHae()
{
    meshtastic_Position from = meshtastic_Position_init_default;
    from.has_altitude = true;
    from.altitude = 545;
    from.has_altitude_hae = true;
    from.altitude_hae = 591;
    from.has_altitude_geoidal_separation = true;
    from.altitude_geoidal_separation = 46;

    meshtastic_Position msl = meshtastic_Position_init_default;
    PositionModule::copyAltitudeFields(msl, from, kAltMsl);
    TEST_ASSERT_TRUE(msl.has_altitude);
    TEST_ASSERT_EQUAL_INT32(545, msl.altitude);
    TEST_ASSERT_FALSE(msl.has_altitude_hae);
    TEST_ASSERT_EQUAL_INT32(46, msl.altitude_geoidal_separation);

    meshtastic_Position hae = meshtastic_Position_init_default;
    PositionModule::copyAltitudeFields(hae, from, kAltHae);
    TEST_ASSERT_FALSE(hae.has_altitude);
    TEST_ASSERT_TRUE(hae.has_altitude_hae);
    TEST_ASSERT_EQUAL_INT32(591, hae.altitude_hae);
}

static void test_copyAltitude_noAltitudeFlagCopiesNothing()
{
    meshtastic_Position from = meshtastic_Position_init_default;
    from.has_altitude = true;
    from.altitude = 545;
    meshtastic_Position to = meshtastic_Position_init_default;
    PositionModule::copyAltitudeFields(to, from, meshtastic_Config_PositionConfig_PositionFlags_ALTITUDE_MSL);
    TEST_ASSERT_FALSE(to.has_altitude);
}

// groundSpeedKmhToCmPerSec() in src/modules/PositionModule.cpp feeds TAKPacketV2.speed in allocAtakPli().
// Position.ground_speed is km/h (GPS.cpp stores reader.speed.kmph()) and TAKPacketV2.speed is cm/s
// (atak.proto; TAKPacket-SDK divides by 100 to write CoT <track speed> in m/s). Guards against the raw
// km/h value landing in the cm/s field again, which a cm/s decoder reads as ~28x too slow.

static void test_groundSpeedKmhToCmPerSec_zeroStaysZero()
{
    TEST_ASSERT_EQUAL_UINT32(0U, PositionModule::groundSpeedKmhToCmPerSec(0U));
}

static void test_groundSpeedKmhToCmPerSec_exactMultiples()
{
    TEST_ASSERT_EQUAL_UINT32(250U, PositionModule::groundSpeedKmhToCmPerSec(9U));
    TEST_ASSERT_EQUAL_UINT32(1000U, PositionModule::groundSpeedKmhToCmPerSec(36U));
}

// 1 km/h is 27.78 cm/s and 100 km/h is 2777.78 cm/s: round to nearest, not truncate.
static void test_groundSpeedKmhToCmPerSec_roundsToNearest()
{
    TEST_ASSERT_EQUAL_UINT32(28U, PositionModule::groundSpeedKmhToCmPerSec(1U));
    TEST_ASSERT_EQUAL_UINT32(2778U, PositionModule::groundSpeedKmhToCmPerSec(100U));
}

// kmh * 250 overflows 32 bits above ~17M km/h; the result saturates instead of wrapping.
static void test_groundSpeedKmhToCmPerSec_saturatesAtMax()
{
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, PositionModule::groundSpeedKmhToCmPerSec(UINT32_MAX));
}

// The PLI itself: allocAtakPli() must put the converted value in TAKPacketV2.speed. The helper tests
// above would still pass with the raw km/h copied into the field, so this one decodes the packet.
class AtakPliProbe : public PositionModule
{
  public:
    using PositionModule::allocAtakPli;
};

static void test_allocAtakPli_speedIsCmPerSec()
{
    NodeDB *savedNodeDB = nodeDB;
    Router *savedRouter = router;
    meshtastic_LocalConfig savedConfig = config;
    meshtastic_LocalModuleConfig savedModuleConfig = moduleConfig;
    meshtastic_User savedOwner = owner;
    meshtastic_MyNodeInfo savedMyNodeInfo = myNodeInfo;
    meshtastic_Position savedLocalPosition = localPosition;

    nodeDB = new NodeDB(); // its constructor loads the globals, so they are set afterwards
    router = new Router();
    memset(&config, 0, sizeof(config));
    memset(&moduleConfig, 0, sizeof(moduleConfig));
    memset(&owner, 0, sizeof(owner));
    memset(&myNodeInfo, 0, sizeof(myNodeInfo));
    myNodeInfo.my_node_num = 0x11111111;
    localPosition = meshtastic_Position_init_zero;
    localPosition.has_ground_speed = true;
    localPosition.ground_speed = 100; // km/h
    AtakPliProbe *probe = new AtakPliProbe();

    meshtastic_MeshPacket *mp = probe->allocAtakPli();
    meshtastic_TAKPacketV2 tak = meshtastic_TAKPacketV2_init_zero;
    bool decoded = false;
    meshtastic_PortNum portnum = meshtastic_PortNum_UNKNOWN_APP;
    uint8_t flags = 0;
    if (mp) {
        portnum = mp->decoded.portnum;
        flags = mp->decoded.payload.bytes[0];
        decoded =
            pb_decode_from_bytes(mp->decoded.payload.bytes + 1, mp->decoded.payload.size - 1, &meshtastic_TAKPacketV2_msg, &tak);
        packetPool.release(mp);
    }

    // Globals are restored before asserting: a failed assertion longjmps past anything after it.
    delete probe;
    delete router;
    delete nodeDB;
    nodeDB = savedNodeDB;
    router = savedRouter;
    config = savedConfig;
    moduleConfig = savedModuleConfig;
    owner = savedOwner;
    myNodeInfo = savedMyNodeInfo;
    localPosition = savedLocalPosition;

    TEST_ASSERT_NOT_NULL(mp);
    TEST_ASSERT_EQUAL(meshtastic_PortNum_ATAK_PLUGIN_V2, portnum);
    TEST_ASSERT_EQUAL_HEX8(0xFF, flags);
    TEST_ASSERT_TRUE(decoded);
    TEST_ASSERT_EQUAL_UINT32(2778U, tak.speed); // 100 km/h in cm/s, not the raw 100
}

void setUp(void) {}

void tearDown(void) {}

extern "C" {
void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_withinPrecisionCell_jitterStaysInCell);
    RUN_TEST(test_withinPrecisionCell_movingLatLeavesCell);
    RUN_TEST(test_withinPrecisionCell_movingLonLeavesCell);
    RUN_TEST(test_withinPrecisionCell_zeroPrecisionNeverSuppresses);
    RUN_TEST(test_withinPrecisionCell_fullPrecisionNeverSuppresses);
    RUN_TEST(test_effectiveInterval_stationaryRaisesToFloor);
    RUN_TEST(test_effectiveInterval_movingKeepsConfigured);
    RUN_TEST(test_effectiveInterval_longConfiguredWinsOverFloor);
    RUN_TEST(test_effectiveInterval_zeroFloorIsNoOp);
    RUN_TEST(test_sendToPhone_firstSendIsImmediate);
    RUN_TEST(test_sendToPhone_holdsUntilCadenceElapses);
    RUN_TEST(test_sendToPhone_sendsWhenCadenceElapses);
    RUN_TEST(test_sendToPhone_requiresValidPosition);
    RUN_TEST(test_sendToPhone_requiresIdlePhoneQueue);
    RUN_TEST(test_sendToPhone_survivesMillisRollover);
    RUN_TEST(test_sendToPhone_sentAtTimeZeroStillHoldsCadence);
    RUN_TEST(test_meshTime_gpsAndPhoneSourcesAlwaysTrusted);
    RUN_TEST(test_meshTime_fixedSourceRejectedByDefault);
    RUN_TEST(test_meshTime_fixedSourceAcceptedWhenOptedIn);
    RUN_TEST(test_meshTime_unsetSourceNeverTrusted);
    RUN_TEST(test_meshTimeChannel_primaryAlwaysTrusted);
    RUN_TEST(test_meshTimeChannel_secondaryRejectedByDefault);
    RUN_TEST(test_meshTimeChannel_privateSecondaryAcceptedWhenOptedIn);
    RUN_TEST(test_timeBeacon_offWhenIntervalZero);
    RUN_TEST(test_timeBeacon_requiresFreshClock);
    RUN_TEST(test_timeBeacon_firstIsImmediateThenHoldsCadence);
    RUN_TEST(test_timeBeacon_survivesMillisRollover);
    RUN_TEST(test_timeBeacon_payloadIsTimeAndExternalSourceOnly);
    RUN_TEST(test_copyAltitude_absentStaysAbsent);
    RUN_TEST(test_copyAltitude_presentZeroStaysPresent);
    RUN_TEST(test_copyAltitude_flagsPickMslOrHae);
    RUN_TEST(test_copyAltitude_noAltitudeFlagCopiesNothing);
    RUN_TEST(test_groundSpeedKmhToCmPerSec_zeroStaysZero);
    RUN_TEST(test_groundSpeedKmhToCmPerSec_exactMultiples);
    RUN_TEST(test_groundSpeedKmhToCmPerSec_roundsToNearest);
    RUN_TEST(test_groundSpeedKmhToCmPerSec_saturatesAtMax);
    RUN_TEST(test_allocAtakPli_speedIsCmPerSec);
    exit(UNITY_END());
}

void loop() {}
}
