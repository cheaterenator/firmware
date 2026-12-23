#include "DeviceTelemetry.h"
#include "../mesh/generated/meshtastic/telemetry.pb.h"
#include "BluetoothCommon.h"
#include "Default.h"
#include "FSCommon.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "PowerFSM.h"
#include "RadioLibInterface.h"
#include "Router.h"
#include "SPILock.h"
#include "Throttle.h"
#include "TransmitHistory.h"
#include "UptimeClock.h"
#include "configuration.h"
#include "gps/RTC.h"
#include "main.h"
#include "memGet.h"
#include "modules/OnDemandModule.h"
#include <OLEDDisplay.h>
#include <OLEDDisplayUi.h>
#include <meshUtils.h>
#if HAS_WIFI && !defined(ARCH_PORTDUINO)
#include "mesh/wifi/WiFiAPClient.h"
#endif

#define MAGIC_USB_BATTERY_LEVEL 101
static constexpr uint16_t TX_HISTORY_KEY_DEVICE_TELEMETRY = 0x8001;
static constexpr uint16_t TX_HISTORY_KEY_LOCAL_STATS = 0x8007;
static constexpr uint16_t TX_HISTORY_KEY_LOCAL_STATS_EXTENDED = 0x8008;
// Least time between any two of our device metrics / LocalStats / LocalStatsExtended mesh broadcasts.
static constexpr uint32_t MESH_BROADCAST_GAP_MS = 2 * 60 * 1000;
// The random extra delay of a LocalStats(Extended) emission is 0 to this many permille of its interval.
static constexpr long LOCAL_STATS_MAX_EXTRA_DELAY_PERMILLE = 100;

int32_t DeviceTelemetryModule::runOnce()
{
    if (firstRunMs == 0) {
        firstRunMs = Time::stampMillis();
        localStatsExtraDelayPermille = random(0, LOCAL_STATS_MAX_EXTRA_DELAY_PERMILLE + 1);
        localStatsExtendedExtraDelayPermille = random(0, LOCAL_STATS_MAX_EXTRA_DELAY_PERMILLE + 1);
    }

    uint32_t lastTelemetry = transmitHistory ? transmitHistory->getLastSentToMeshMillis(TX_HISTORY_KEY_DEVICE_TELEMETRY) : 0;
    if (((lastTelemetry == 0) || Throttle::hasElapsed(lastTelemetry, Default::getConfiguredOrDefaultMsScaled(
                                                                         moduleConfig.telemetry.device_update_interval,
                                                                         default_telemetry_broadcast_interval_secs,
                                                                         numOnlineNodes, TrafficType::TELEMETRY))) &&
        moduleConfig.telemetry.device_telemetry_enabled && meshBroadcastAllowed()) {
        sendTelemetry();
        lastMeshBroadcastMs = Time::stampMillis();
        if (transmitHistory)
            transmitHistory->setLastSentToMesh(TX_HISTORY_KEY_DEVICE_TELEMETRY);
    } else if (service->hasToPhoneRoomForTelemetry()) {
        // Just send to phone when it's not our time to send to mesh yet
        // Only while the to-phone queue has room (a client is draining it)
        // Local stats are due every 15 min and go first, so a queue that keeps only one slot for telemetry cannot
        // starve them; the reading then waits a minute
        if (lastSentStatsToPhone == 0 || Throttle::hasElapsed(lastSentStatsToPhone, sendStatsToPhoneIntervalMs)) {
            sendLocalStatsToPhone();
            lastSentStatsToPhone = Time::skipZero(Time::getMillis());
        }
        if (service->hasToPhoneRoomForTelemetry())
            sendTelemetry(NODENUM_BROADCAST, true);
    }

    // LocalStats and LocalStatsExtended follow their own switches and intervals (OnDemandModule holds
    // them), not device metrics'. The gap in meshBroadcastAllowed() lets at most one go per pass.
    if (onDemandModule) {
        const meshtastic_LocalStatsBroadcastConfig &cfg = onDemandModule->getLocalStatsBroadcastConfig();
        maybeSendLocalStatsToMesh(false, cfg.local_stats_enabled, cfg.local_stats_interval_secs, localStatsExtraDelayPermille);
        maybeSendLocalStatsToMesh(true, cfg.local_stats_extended_enabled, cfg.local_stats_extended_interval_secs,
                                  localStatsExtendedExtraDelayPermille);
    }
    return sendToPhoneIntervalMs;
}

bool DeviceTelemetryModule::localStatsBroadcastDue(uint32_t nowMs, uint32_t lastSentMs, uint32_t startMs, uint32_t intervalMs,
                                                   uint32_t extraDelayMs)
{
    if (lastSentMs == 0)
        return nowMs - startMs >= extraDelayMs;
    return nowMs - lastSentMs >= intervalMs + extraDelayMs;
}

bool DeviceTelemetryModule::meshBroadcastAllowed()
{
    // Cheap checks first: the airtime ones log a warning whenever they refuse.
    return config.device.role != meshtastic_Config_DeviceConfig_Role_CLIENT_HIDDEN &&
           (lastMeshBroadcastMs == 0 || Throttle::hasElapsed(lastMeshBroadcastMs, MESH_BROADCAST_GAP_MS)) &&
           airTime->isTxAllowedChannelUtil(!isSensorOrRouterRole()) && airTime->isTxAllowedAirUtil();
}

bool DeviceTelemetryModule::maybeSendLocalStatsToMesh(bool extended, bool enabled, uint32_t intervalSecs,
                                                      uint32_t &extraDelayPermille)
{
    if (!enabled)
        return false;
    const uint16_t key = extended ? TX_HISTORY_KEY_LOCAL_STATS_EXTENDED : TX_HISTORY_KEY_LOCAL_STATS;
    uint32_t lastSent = transmitHistory ? transmitHistory->getLastSentToMeshMillis(key) : 0;
    // intervalSecs * permille is the delay in ms; OnDemandModule caps intervalSecs so neither this nor
    // the interval plus it can overflow.
    if (!localStatsBroadcastDue(Time::getMillis(), lastSent, firstRunMs, intervalSecs * 1000UL,
                                intervalSecs * extraDelayPermille) ||
        !meshBroadcastAllowed())
        return false;
    if (!(extended ? sendLocalStatsExtendedToMesh() : sendLocalStatsToMesh()))
        return false;
    lastMeshBroadcastMs = Time::stampMillis();
    if (transmitHistory)
        transmitHistory->setLastSentToMesh(key);
    extraDelayPermille = random(0, LOCAL_STATS_MAX_EXTRA_DELAY_PERMILLE + 1);
    return true;
}

bool DeviceTelemetryModule::handleReceivedProtobuf(const meshtastic_MeshPacket &mp, meshtastic_Telemetry *t)
{
    if (t->which_variant == meshtastic_Telemetry_device_metrics_tag) {
        // A request sets the variant with no fields: it is not a reading, so it must not replace the sender's metrics.
        // ProtobufModule zeroes the struct before decoding, so an empty one compares equal to init_zero.
        static const meshtastic_DeviceMetrics empty = meshtastic_DeviceMetrics_init_zero;
        if (memcmp(&t->variant.device_metrics, &empty, sizeof(empty)) == 0)
            return false;
#if defined(DEBUG_PORT) && !defined(DEBUG_MUTE)
        const char *sender = getSenderShortName(mp);

        LOG_INFO("(Received from %s): air_util_tx=%f, channel_utilization=%f, battery_level=%i, voltage=%f", sender,
                 t->variant.device_metrics.air_util_tx, t->variant.device_metrics.channel_utilization,
                 t->variant.device_metrics.battery_level, t->variant.device_metrics.voltage);
#endif
        nodeDB->updateTelemetry(getFrom(&mp), *t, RX_SRC_RADIO);
    }
    return false; // Let others look at this message also if they want
}

meshtastic_MeshPacket *DeviceTelemetryModule::allocReply()
{
    if (currentRequest) {
        if (isMultiHopBroadcastRequest() && !isSensorOrRouterRole()) {
            ignoreRequest = true;
            return NULL;
        }
        auto req = *currentRequest;
        const auto &p = req.decoded;
        meshtastic_Telemetry scratch;
        meshtastic_Telemetry *decoded = NULL;
        memset(&scratch, 0, sizeof(scratch));
        if (pb_decode_from_bytes(p.payload.bytes, p.payload.size, &meshtastic_Telemetry_msg, &scratch)) {
            decoded = &scratch;
        } else {
            LOG_ERROR("Error decoding DeviceTelemetry module");
            return NULL;
        }
        // Check for a request for device metrics
        if (decoded->which_variant == meshtastic_Telemetry_device_metrics_tag) {
            LOG_INFO("Device telemetry reply to request");
            return allocDataProtobuf(getDeviceTelemetry());
        } else if (decoded->which_variant == meshtastic_Telemetry_local_stats_tag) {
            LOG_INFO("Device telemetry reply w/ LocalStats to request");
            return allocDataProtobuf(getLocalStatsTelemetry());
        } else if (decoded->which_variant == meshtastic_Telemetry_local_stats_extended_tag) {
            LOG_INFO("Device telemetry reply w/ LocalStatsExtended to request");
            return allocDataProtobuf(getLocalStatsExtendedTelemetry());
        }
    }
    return NULL;
}

meshtastic_Telemetry DeviceTelemetryModule::getDeviceTelemetry()
{
    meshtastic_Telemetry t = meshtastic_Telemetry_init_zero;
    t.which_variant = meshtastic_Telemetry_device_metrics_tag;
    t.time = getValidTime(RTCQualityFromNet); // 0 (field omitted) until the clock is set, never a boot-relative 1970 time
    t.variant.device_metrics = meshtastic_DeviceMetrics_init_zero;
    t.variant.device_metrics.has_air_util_tx = true;
    t.variant.device_metrics.has_battery_level = true;
    t.variant.device_metrics.has_channel_utilization = true;
    t.variant.device_metrics.has_uptime_seconds = true;
    t.variant.device_metrics.air_util_tx = airTime->utilizationTXPercent();
    t.variant.device_metrics.battery_level = (!powerStatus->getHasBattery() || powerStatus->getIsCharging())
                                                 ? MAGIC_USB_BATTERY_LEVEL
                                                 : powerStatus->getBatteryChargePercent();
    t.variant.device_metrics.channel_utilization = airTime->channelUtilizationPercent();
    // Only populate voltage when we actually have a battery reading. Previously this assigned
    // -0.001 (from -1 mV / 1000) whenever the ADC returned -1, leaking a sentinel onto the wire
    // that clients then displayed as a real negative voltage. See GH #7958.
    int32_t batteryMv = powerStatus->getBatteryVoltageMv();
    if (powerStatus->getHasBattery() && batteryMv > 0) {
        t.variant.device_metrics.has_voltage = true;
        t.variant.device_metrics.voltage = batteryMv / 1000.0f;
    }
    t.variant.device_metrics.uptime_seconds = Time::getUptimeSecs();
    return t;
}

meshtastic_Telemetry DeviceTelemetryModule::getLocalStatsTelemetry()
{
    meshtastic_Telemetry telemetry = meshtastic_Telemetry_init_zero;
    telemetry.which_variant = meshtastic_Telemetry_local_stats_tag;
    telemetry.variant.local_stats = meshtastic_LocalStats_init_zero;
    telemetry.time = getValidTime(RTCQualityFromNet);
    telemetry.variant.local_stats.uptime_seconds = Time::getUptimeSecs();
    telemetry.variant.local_stats.channel_utilization = airTime->channelUtilizationPercent();
    telemetry.variant.local_stats.air_util_tx = airTime->utilizationTXPercent();
    telemetry.variant.local_stats.num_online_nodes = numOnlineNodes;
    telemetry.variant.local_stats.num_total_nodes = nodeDB->getNumMeshNodes();
    if (RadioLibInterface::instance) {
        RadioLibInterface::instance->updateNoiseFloor();
        telemetry.variant.local_stats.noise_floor = RadioLibInterface::instance->getAverageNoiseFloor();
        telemetry.variant.local_stats.num_packets_tx = RadioLibInterface::instance->txGood;
        telemetry.variant.local_stats.num_packets_rx = RadioLibInterface::instance->rxGood + RadioLibInterface::instance->rxBad;
        telemetry.variant.local_stats.num_packets_rx_bad = RadioLibInterface::instance->rxBad;
        telemetry.variant.local_stats.num_tx_relay = RadioLibInterface::instance->txRelay;
        telemetry.variant.local_stats.num_tx_dropped = RadioLibInterface::instance->txDrop;
    }
#ifdef ARCH_PORTDUINO
    if (SimRadio::instance) {
        if (!RadioLibInterface::instance)
            telemetry.variant.local_stats.noise_floor = SimRadio::instance->getCurrentRSSI();
        telemetry.variant.local_stats.num_packets_tx = SimRadio::instance->txGood;
        telemetry.variant.local_stats.num_packets_rx = SimRadio::instance->rxGood + SimRadio::instance->rxBad;
        telemetry.variant.local_stats.num_packets_rx_bad = SimRadio::instance->rxBad;
        telemetry.variant.local_stats.num_tx_relay = SimRadio::instance->txRelay;
        telemetry.variant.local_stats.num_tx_dropped = SimRadio::instance->txDrop;
    }
#else
    telemetry.variant.local_stats.heap_total_bytes = memGet.getHeapSize();
    telemetry.variant.local_stats.heap_free_bytes = memGet.getFreeHeap();
#endif
    if (router) {
        telemetry.variant.local_stats.num_rx_dupe = router->rxDupe;
        telemetry.variant.local_stats.num_tx_relay_canceled = router->txRelayCanceled;
    }

    LOG_INFO("Sending local stats: uptime=%i, channel_utilization=%f, air_util_tx=%f, num_online_nodes=%i, num_total_nodes=%i, "
             "noise_floor=%d",
             telemetry.variant.local_stats.uptime_seconds, telemetry.variant.local_stats.channel_utilization,
             telemetry.variant.local_stats.air_util_tx, telemetry.variant.local_stats.num_online_nodes,
             telemetry.variant.local_stats.num_total_nodes, telemetry.variant.local_stats.noise_floor);

    LOG_INFO("num_packets_tx=%i, num_packets_rx=%i, num_packets_rx_bad=%i", telemetry.variant.local_stats.num_packets_tx,
             telemetry.variant.local_stats.num_packets_rx, telemetry.variant.local_stats.num_packets_rx_bad);

    return telemetry;
}

meshtastic_Telemetry DeviceTelemetryModule::getLocalStatsExtendedTelemetry()
{
    meshtastic_Telemetry telemetry = meshtastic_Telemetry_init_zero;
    telemetry.which_variant = meshtastic_Telemetry_local_stats_extended_tag;
    telemetry.variant.local_stats_extended = meshtastic_LocalStatsExtended_init_zero;
    telemetry.time = getValidTime(RTCQualityFromNet);

    #if defined(ARCH_ESP32)
        telemetry.variant.local_stats_extended.memory_free_cheap = memGet.getFreeHeap();
        telemetry.variant.local_stats_extended.memory_total = memGet.getHeapSize();
        spiLock->lock();
        telemetry.variant.local_stats_extended.flash_used_bytes = FSCom.usedBytes();
        telemetry.variant.local_stats_extended.flash_total_bytes = FSCom.totalBytes(); 
        spiLock->unlock();
        telemetry.variant.local_stats_extended.memory_psram_free = memGet.getFreePsram();
        telemetry.variant.local_stats_extended.memory_psram_total = memGet.getPsramSize();     
    #endif

    #if defined(ARCH_NRF52)
        telemetry.variant.local_stats_extended.memory_free_cheap = memGet.getFreeHeap();
        telemetry.variant.local_stats_extended.memory_total = memGet.getHeapSize();
        telemetry.variant.local_stats_extended.flash_used_bytes = calculateNRF5xUsedBytes();
        telemetry.variant.local_stats_extended.flash_used_bytes = calculateNRF5xUsedBytes(); 
        telemetry.variant.local_stats_extended.flash_total_bytes =  getNRF5xTotalBytes(); 
        telemetry.variant.local_stats_extended.memory_psram_free = memGet.getFreePsram();
        telemetry.variant.local_stats_extended.memory_psram_total = memGet.getPsramSize();    
    #endif

    telemetry.variant.local_stats_extended.cpu_usage_percent = CpuHwUsagePercent;

#if HAS_WIFI && !defined(ARCH_PORTDUINO)
    // Left at 0 (not sent) when we're not a connected station - SoftAP-only or still associating.
    if (WiFi.status() == WL_CONNECTED)
        telemetry.variant.local_stats_extended.wifi_rssi = WiFi.RSSI();
#endif
#if HAS_WIFI && defined(ARCH_ESP32)
    telemetry.variant.local_stats_extended.wifi_drops = getWifiDropCount();
    telemetry.variant.local_stats_extended.wifi_drop_reason = getWifiDropReason();
#endif
    // 0 (not sent) unless a phone is connected over BLE.
    telemetry.variant.local_stats_extended.ble_rssi = getConnectedBleRssi();

    LOG_INFO("local stats extended: memory_free=%i, total_memory=%i, cpu=%i, flash_used=%i, flash_total=%i, wifi_rssi=%i, "
             "wifi_drops=%u, wifi_drop_reason=%u, ble_rssi=%i",
             telemetry.variant.local_stats_extended.memory_free_cheap, telemetry.variant.local_stats_extended.memory_total,
             CpuHwUsagePercent, telemetry.variant.local_stats_extended.flash_used_bytes,
             telemetry.variant.local_stats_extended.flash_total_bytes, telemetry.variant.local_stats_extended.wifi_rssi,
             telemetry.variant.local_stats_extended.wifi_drops, telemetry.variant.local_stats_extended.wifi_drop_reason,
             telemetry.variant.local_stats_extended.ble_rssi);

    return telemetry;
}



void DeviceTelemetryModule::sendLocalStatsToPhone()
{
    meshtastic_MeshPacket *p = allocDataProtobuf(getLocalStatsTelemetry());
    if (!p)
        return;
    p->to = NODENUM_BROADCAST;
    p->decoded.want_response = false;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;

    service->sendToPhone(p);
}

bool DeviceTelemetryModule::sendLocalStatsToMesh()
{
    meshtastic_MeshPacket *p = allocDataProtobuf(getLocalStatsTelemetry());
    if (!p)
        return false;
    p->to = NODENUM_BROADCAST;
    p->decoded.want_response = false;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;

    service->sendToMesh(p, RX_SRC_LOCAL, true);
    return true;
}

bool DeviceTelemetryModule::sendLocalStatsExtendedToMesh()
{
    LOG_INFO("Sending local stats extended to mesh");
    meshtastic_MeshPacket *p = allocDataProtobuf(getLocalStatsExtendedTelemetry());
    if (!p)
        return false;
    p->to = NODENUM_BROADCAST;
    p->decoded.want_response = false;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;
    service->sendToMesh(p, RX_SRC_LOCAL, true);
    return true;
}




bool DeviceTelemetryModule::sendTelemetry(NodeNum dest, bool phoneOnly)
{
    meshtastic_Telemetry telemetry = getDeviceTelemetry();
    LOG_INFO("Send: air_util_tx=%f, channel_utilization=%f, battery_level=%i, voltage=%f, uptime=%i",
             telemetry.variant.device_metrics.air_util_tx, telemetry.variant.device_metrics.channel_utilization,
             telemetry.variant.device_metrics.battery_level, telemetry.variant.device_metrics.voltage,
             telemetry.variant.device_metrics.uptime_seconds);

    DEBUG_HEAP_BEFORE;
    meshtastic_MeshPacket *p = allocDataProtobuf(telemetry);
    DEBUG_HEAP_AFTER("DeviceTelemetryModule::sendTelemetry", p);

    if (!p)
        return false;
    p->to = dest;
    p->decoded.want_response = false;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;

    nodeDB->updateTelemetry(nodeDB->getNodeNum(), telemetry, RX_SRC_LOCAL);
    if (phoneOnly) {
        LOG_INFO("Send packet to phone");
        service->sendToPhone(p);
    } else {
        LOG_INFO("Send packet to mesh");
        service->sendToMesh(p, RX_SRC_LOCAL, true);
    }
    return true;
}
