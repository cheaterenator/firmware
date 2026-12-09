#include "OnDemandModule.h"
#include "BluetoothCommon.h"
#include "Default.h"
#include "FSCommon.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "NoiseMonitor.h"
#include "PhoneAPI.h"
#include "PowerStatus.h"
#include "RadioLibInterface.h"
#include "Router.h"
#include "SPILock.h"
#include "Throttle.h"
#include "TransmitHistory.h"
#include "UptimeClock.h"
#include "airtime.h"
#include "configuration.h"
#include "gps/RTC.h"
#include "main.h"
#include "memGet.h"
#include "mesh/AdminKeys.h"
#include "modules/RoutingModule.h"
#include <cstring>
#include <pb_decode.h>
#include <pb_encode.h>
#if HAS_WIFI && !defined(ARCH_PORTDUINO)
#include "mesh/wifi/WiFiAPClient.h"
#endif
#if HAS_ETHERNET && defined(ETH_SHARED_SPI)
#include "platform/esp32/SharedBusEthernet.h"
#endif
#if !MESHTASTIC_EXCLUDE_MQTT
#include "mqtt/MQTT.h"
#endif

OnDemandModule *onDemandModule;

static const size_t MAX_PACKET_SIZE = 190;
#define NUM_ONLINE_SECS (60 * 60 * 2)
#define ONDEMAND_MAGIC_USB_BATTERY_LEVEL 101
// Capability signal for the companion app: bump whenever a query/command is added to this protocol so
// the app can tell (via REQUEST_FW_PLUS_VERSION) whether the connected node supports it. 3 = adds
// REQUEST_(SET_)LOCAL_STATS_BROADCAST_CONFIG, 4 = adds REQUEST_LAN_STATS, 5 = adds presence
// (REQUEST_PRESENCE, REQUEST_(SET_)PRESENCE_CONFIG and the RESPONSE_PRESENCE broadcasts).
#define FW_PLUS_VERSION 4

static constexpr uint16_t TX_HISTORY_KEY_ONDEMAND_NODE_STATS = 0x8006;
// A configured interval below this floor is clamped up - mirrors min_default_telemetry_interval_secs'
// role for moduleConfig.telemetry, applied here since this broadcast isn't part of that message.
static constexpr uint32_t MIN_NODE_STATS_BROADCAST_INTERVAL_SECS = min_default_telemetry_interval_secs;
// Keeps interval + DeviceTelemetryModule's random extra delay (up to a tenth more) well inside the
// 32-bit millis() span the send throttle measures in.
static constexpr uint32_t MAX_LOCAL_STATS_BROADCAST_INTERVAL_SECS = 30UL * 24 * 60 * 60;

// Factory defaults for the LocalStats / LocalStatsExtended broadcasts, used until a
// REQUEST_SET_LOCAL_STATS_BROADCAST_CONFIG is saved: the interval in seconds, 0 = off.
#ifndef USERPREFS_LOCAL_STATS_BROADCAST_SECS
#define USERPREFS_LOCAL_STATS_BROADCAST_SECS 0
#endif
#ifndef USERPREFS_LOCAL_STATS_EXTENDED_BROADCAST_SECS
#define USERPREFS_LOCAL_STATS_EXTENDED_BROADCAST_SECS 0
#endif

// Factory default for the presence switch, used until a REQUEST_SET_PRESENCE_CONFIG is saved.
#ifndef USERPREFS_PRESENCE_ENABLED
#define USERPREFS_PRESENCE_ENABLED false
#endif
// A presence broadcast goes out once the state has held this long (so a short Wi-Fi/BLE dropout sends
// nothing)...
static constexpr uint32_t PRESENCE_SETTLE_MS = 5 * 60 * 1000UL;
// ...and no sooner than this after the previous one.
static constexpr uint32_t PRESENCE_MIN_GAP_MS = 30 * 60 * 1000UL;

// 0 = default, then the same floor as the NodeStats broadcast, and the cap above.
static uint32_t normalizeLocalStatsIntervalSecs(uint32_t secs)
{
    secs = Default::getConfiguredOrMinimumValue(
        Default::getConfiguredOrDefault(secs, default_ondemand_local_stats_broadcast_interval_secs),
        MIN_NODE_STATS_BROADCAST_INTERVAL_SECS);
    return secs > MAX_LOCAL_STATS_BROADCAST_INTERVAL_SECS ? MAX_LOCAL_STATS_BROADCAST_INTERVAL_SECS : secs;
}

OnDemandModule::OnDemandModule() : ProtobufModule("OnDemand", meshtastic_PortNum_FWPLUS_APP, &meshtastic_OnDemand_msg),
                                    concurrency::OSThread("OnDemand")
{
    nodeStatsBroadcastIntervalSecs = default_ondemand_node_stats_broadcast_interval_secs;
    loadNodeStatsBroadcastConfig();

    localStatsBroadcastConfig.local_stats_enabled = USERPREFS_LOCAL_STATS_BROADCAST_SECS > 0;
    localStatsBroadcastConfig.local_stats_interval_secs = normalizeLocalStatsIntervalSecs(USERPREFS_LOCAL_STATS_BROADCAST_SECS);
    localStatsBroadcastConfig.local_stats_extended_enabled = USERPREFS_LOCAL_STATS_EXTENDED_BROADCAST_SECS > 0;
    localStatsBroadcastConfig.local_stats_extended_interval_secs =
        normalizeLocalStatsIntervalSecs(USERPREFS_LOCAL_STATS_EXTENDED_BROADCAST_SECS);
    loadLocalStatsBroadcastConfig();

    presenceEnabled = USERPREFS_PRESENCE_ENABLED;
    presenceChangedMs = millis();
    loadPresenceConfig();
}

bool OnDemandModule::handleReceivedProtobuf(const meshtastic_MeshPacket &mp, meshtastic_OnDemand *t)
{
    if (t->which_variant != meshtastic_OnDemand_request_tag) {
        LOG_DEBUG("OnDemand: rx from=0x%08x, which_variant=%d (not a request, ignoring)", mp.from, (int)t->which_variant);
        return false;
    }

    LOG_INFO("OnDemand: rx request_type=%d from=0x%08x channel=%d", (int)t->variant.request.request_type, mp.from, mp.channel);

    // Every request type below answers via sendPacketToRequester(), outside the want_response path
    // (allocReply() is NULL), so without this callModules() would also NAK it with NO_RESPONSE.
    ignoreRequest = true;

    switch (t->variant.request.request_type) {
    case meshtastic_OnDemandType_REQUEST_NODE_STATS:
        sendPacketToRequester(prepareNodeStats(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_PACKET_EXCHANGE_HISTORY:
        sendPacketToRequester(preparePacketHistoryLog(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_PORT_COUNTER_HISTORY:
        sendPacketToRequester(preparePortCounterHistory(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_NODES_ONLINE:
        sendSegmentedNodeList(mp);
        break;
    case meshtastic_OnDemandType_REQUEST_FAVORITE_IGNORED_NODES:
        // Who the owner favors or blocks is theirs to see: same gate as REQUEST_SET_LOCAL_STATS_BROADCAST_CONFIG.
        if (!mayChangeLocalStatsBroadcastConfig(mp)) {
            LOG_WARN("OnDemand: ignoring REQUEST_FAVORITE_IGNORED_NODES from=0x%08x pki=%d: not an admin key", mp.from,
                     mp.pki_encrypted);
            if (routingModule)
                routingModule->sendAckNak(mp.pki_encrypted ? meshtastic_Routing_Error_ADMIN_PUBLIC_KEY_UNAUTHORIZED
                                                           : meshtastic_Routing_Error_NOT_AUTHORIZED,
                                          getFrom(&mp), mp.id, mp.channel, routingModule->getHopLimitForResponse(mp));
            break;
        }
        sendSegmentedFavoriteIgnoredList(mp);
        break;
    case meshtastic_OnDemandType_REQUEST_PING:
        sendPacketToRequester(preparePingResponse(mp), mp, false);
        break;
    case meshtastic_OnDemandType_REQUEST_PING_ACK:
        sendPacketToRequester(preparePingResponseAck(mp), mp, true);
        break;
    case meshtastic_OnDemandType_REQUEST_ROUTING_ERRORS:
        sendPacketToRequester(prepareRoutingErrorResponse(), mp, true);
        break;
    case meshtastic_OnDemandType_REQUEST_FW_PLUS_VERSION:
        sendPacketToRequester(prepareFwPlusVersion(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_AIR_ACTIVITY_HISTORY:
        sendPacketToRequester(prepareAirActivityHistoryLog(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_RX_AVG_TIME:
        sendPacketToRequester(prepareRxAvgTimeHistory(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_PACKET_RX_HISTORY:
        sendPacketToRequester(prepareRxPacketHistory(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_SNIFFER_ENABLE:
    case meshtastic_OnDemandType_REQUEST_SNIFFER_DISABLE:
        // Local-only: sniffer forwards overheard mesh traffic to whatever's on the other end of this
        // link, so only the phone actually attached to this node (mp.from == 0) may flip it - a remote
        // mesh node asking for it is silently ignored (falls through to the state response below,
        // reporting whatever the flag already was).
        if (mp.from == 0) {
            snifferEnabled = (t->variant.request.request_type == meshtastic_OnDemandType_REQUEST_SNIFFER_ENABLE);
            LOG_INFO("OnDemand: sniffer_enabled set to %d (local request)", snifferEnabled);
        } else {
            LOG_WARN("OnDemand: ignoring sniffer enable/disable from remote node 0x%08x (local-only)", mp.from);
        }
        sendPacketToRequester(prepareSnifferState(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_SNIFFER_STATE:
        sendPacketToRequester(prepareSnifferState(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_NODE_STATS_BROADCAST_CONFIG:
        sendPacketToRequester(prepareNodeStatsBroadcastConfig(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_SET_NODE_STATS_BROADCAST_CONFIG:
        // Unlike REQUEST_SNIFFER_ENABLE/DISABLE, honored from any node in range (this only toggles
        // an unsolicited stats broadcast, not a phone-traffic tap).
        if (t->variant.request.has_node_stats_broadcast_config) {
            applyNodeStatsBroadcastConfig(t->variant.request.node_stats_broadcast_config);
        } else {
            LOG_WARN("OnDemand: REQUEST_SET_NODE_STATS_BROADCAST_CONFIG from=0x%08x had no config payload, ignoring",
                      mp.from);
        }
        sendPacketToRequester(prepareNodeStatsBroadcastConfig(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_LOCAL_STATS_BROADCAST_CONFIG:
        sendPacketToRequester(prepareLocalStatsBroadcastConfig(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_SET_LOCAL_STATS_BROADCAST_CONFIG:
        // Unlike REQUEST_SET_NODE_STATS_BROADCAST_CONFIG, only from our own phone or an admin key. Anyone
        // else gets the routing error AdminModule would answer with, and no config.
        if (!mayChangeLocalStatsBroadcastConfig(mp)) {
            LOG_WARN("OnDemand: ignoring REQUEST_SET_LOCAL_STATS_BROADCAST_CONFIG from=0x%08x pki=%d: not an admin key", mp.from,
                     mp.pki_encrypted);
            if (routingModule)
                routingModule->sendAckNak(mp.pki_encrypted ? meshtastic_Routing_Error_ADMIN_PUBLIC_KEY_UNAUTHORIZED
                                                           : meshtastic_Routing_Error_NOT_AUTHORIZED,
                                          getFrom(&mp), mp.id, mp.channel, routingModule->getHopLimitForResponse(mp));
            break;
        }
        if (t->variant.request.has_local_stats_broadcast_config) {
            applyLocalStatsBroadcastConfig(t->variant.request.local_stats_broadcast_config);
        } else {
            LOG_WARN("OnDemand: REQUEST_SET_LOCAL_STATS_BROADCAST_CONFIG from=0x%08x had no config payload, ignoring", mp.from);
        }
        sendPacketToRequester(prepareLocalStatsBroadcastConfig(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_LAN_STATS:
        sendPacketToRequester(prepareLanStats(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_PRESENCE:
        sendPacketToRequester(preparePresence(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_PRESENCE_CONFIG:
        sendPacketToRequester(preparePresenceConfig(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_SET_PRESENCE_CONFIG:
        // Whether this node tells the mesh when its user is around is the owner's call: same gate as
        // REQUEST_SET_LOCAL_STATS_BROADCAST_CONFIG.
        if (!mayChangeLocalStatsBroadcastConfig(mp)) {
            LOG_WARN("OnDemand: ignoring REQUEST_SET_PRESENCE_CONFIG from=0x%08x pki=%d: not an admin key", mp.from,
                     mp.pki_encrypted);
            if (routingModule)
                routingModule->sendAckNak(mp.pki_encrypted ? meshtastic_Routing_Error_ADMIN_PUBLIC_KEY_UNAUTHORIZED
                                                           : meshtastic_Routing_Error_NOT_AUTHORIZED,
                                          getFrom(&mp), mp.id, mp.channel, routingModule->getHopLimitForResponse(mp));
            break;
        }
        if (t->variant.request.has_presence_config) {
            applyPresenceConfig(t->variant.request.presence_config);
        } else {
            LOG_WARN("OnDemand: REQUEST_SET_PRESENCE_CONFIG from=0x%08x had no config payload, ignoring", mp.from);
        }
        sendPacketToRequester(preparePresenceConfig(), mp);
        break;
    case meshtastic_OnDemandType_REQUEST_NOISE_MONITOR:
        // Local-only, like the sniffer: several batches a second for the attached client's chart, no answer
        // of its own (the batches are the answer)
        if (mp.from != 0) {
            LOG_WARN("OnDemand: ignoring REQUEST_NOISE_MONITOR from remote node 0x%08x (local-only)", mp.from);
            break;
        }
        if (!noiseMonitor)
            noiseMonitor = new NoiseMonitor();
        noiseMonitor->request(t->variant.request.noise_monitor_config);
        break;
    default: {
        meshtastic_OnDemand unknown = meshtastic_OnDemand_init_zero;
        unknown.which_variant = meshtastic_OnDemand_response_tag;
        unknown.variant.response.response_type = meshtastic_OnDemandType_UNKNOWN_TYPE;
        sendPacketToRequester(unknown, mp);
    }
    }
    return false; // let other (promiscuous) modules still see this packet
}

meshtastic_MeshPacket *OnDemandModule::allocReply()
{
    return NULL; // We always answer directly via sendPacketToRequester(), not the want_response path
}

bool OnDemandModule::fitsInPacket(const meshtastic_OnDemand &onDemand, size_t maxSize)
{
    uint8_t buffer[512];
    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
    if (!pb_encode(&stream, meshtastic_OnDemand_fields, &onDemand))
        return false;
    return stream.bytes_written <= maxSize;
}

uint32_t OnDemandModule::sinceLastSeen(const meshtastic_NodeInfoLite *n, uint32_t now)
{
    int32_t delta = (int32_t)(now - n->last_heard);
    return delta < 0 ? 0 : (uint32_t)delta;
}

// Fills node_list with the online nodes from nodeDB index `idx` on, until node_list is full or the next
// entry would push the encoded response past MAX_PACKET_SIZE. Returns the index of the first node not
// consumed. node_list_count is checked against the array capacity before each write: with more than
// max_count nodes online, writing node_list[max_count] lands past the end of the meshtastic_OnDemand
// local - on nRF52 straight onto the caller's saved registers and LR, a silent HardFault reset on return.
int OnDemandModule::fillNodeListSegment(meshtastic_OnDemand &onDemand, int idx, uint32_t now)
{
    const int totalNodes = nodeDB->getNumMeshNodes();
    const NodeNum ourNodeNum = nodeDB->getNodeNum();
    auto &list = onDemand.variant.response.response_data.node_list;
    const pb_size_t capacity = sizeof(list.node_list) / sizeof(list.node_list[0]);
    list.node_list_count = 0;

    while (idx < totalNodes && list.node_list_count < capacity) {
        meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(idx);
        // A node with an unknown hop count (e.g. only ever heard relayed through a channel we can't decode)
        // is omitted rather than reported as hops=0, which would misrepresent a multi-hop node as a direct
        // neighbor (and pair it with the SNR of whichever relay we actually heard).
        if (!node || sinceLastSeen(node, now) >= NUM_ONLINE_SECS || node->num == ourNodeNum || !node->has_hops_away) {
            idx++;
            continue;
        }

        // memset, not `= meshtastic_NodeEntry_init_zero;` - see the comment in prepareNodeStats() for why an
        // assignment (as opposed to a declaration initializer) from a macro with bare "" array-member
        // literals is not portable across toolchains.
        meshtastic_NodeEntry &entry = list.node_list[list.node_list_count];
        memset(&entry, 0, sizeof(entry));
        entry.node_id = node->num;
        entry.last_heard = sinceLastSeen(node, now);
        entry.hops = node->hops_away;
        entry.snr = node->hops_away == 0 ? node->snr : 0;
        // NodeInfoLite has no nested `user` (fields are flattened directly onto it).
        strncpy(entry.long_name, node->long_name, sizeof(entry.long_name) - 1);
        strncpy(entry.short_name, node->short_name, sizeof(entry.short_name) - 1);
        list.node_list_count++;

        if (!fitsInPacket(onDemand, MAX_PACKET_SIZE)) {
            list.node_list_count--;
            break;
        }
        idx++;
    }
    return idx;
}

// Two passes over one stack-allocated response: the first only counts the segments (packet_total), the
// second rebuilds and sends each one. Both fill real entries through fillNodeListSegment() with the same
// `now` and the same header size, so they split the list at the same nodes - a count made from blank
// entries packs far more nodes per segment than the names allow, and the send pass then stops after that
// many segments with the rest of the list unsent. allocDataProtobuf()/sendPacketToRequester() go through
// the existing packetPool, same as any other module's reply.
void OnDemandModule::sendSegmentedNodeList(const meshtastic_MeshPacket &mp)
{
    const int totalNodes = nodeDB->getNumMeshNodes();
    const uint32_t now = getTime();

    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_NODES_ONLINE;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_node_list_tag;
    onDemand.has_packet_index = true;
    onDemand.has_packet_total = true;

    // Segments are sized with packet_index/packet_total at their widest encoding (packet_total is a uint8_t
    // on the wire, hence the cap), so the real values set before sending can only make a segment smaller.
    uint32_t totalPackets = 0;
    for (int idx = 0; idx < totalNodes && totalPackets < UINT8_MAX;) {
        onDemand.packet_index = onDemand.packet_total = UINT8_MAX;
        idx = fillNodeListSegment(onDemand, idx, now);
        if (onDemand.variant.response.response_data.node_list.node_list_count == 0)
            break; // no online node left
        totalPackets++;
    }

    LOG_INFO("OnDemand: NodesList request - totalNodes=%d (from nodeDB), totalPackets=%u segments needed", totalNodes,
             totalPackets);
    if (totalPackets == 0) {
        // Either nodeDB has nothing but ourselves/stale entries (sinceLastSeen >= NUM_ONLINE_SECS), or
        // totalNodes itself is 0. Answer with one empty list, as for favorite/ignored nodes, so the
        // requester can tell "nobody online" from a lost answer.
        LOG_INFO("OnDemand: NodesList has 0 online nodes to report - answering with an empty list");
        onDemand.variant.response.response_data.node_list.node_list_count = 0;
        onDemand.packet_index = onDemand.packet_total = 1;
        sendPacketToRequester(onDemand, mp);
        return;
    }

    int idx = 0;
    for (uint32_t packetIndex = 1; packetIndex <= totalPackets; packetIndex++) {
        onDemand.packet_index = onDemand.packet_total = UINT8_MAX;
        idx = fillNodeListSegment(onDemand, idx, now);
        if (onDemand.variant.response.response_data.node_list.node_list_count == 0)
            break;
        onDemand.packet_index = packetIndex;
        onDemand.packet_total = totalPackets;
        sendPacketToRequester(onDemand, mp);
    }
}

// Same as fillNodeListSegment(), for the nodes marked favorite and/or ignored in nodeDB, whatever their
// last_heard (an ignored node is usually never heard again).
int OnDemandModule::fillFavoriteIgnoredSegment(meshtastic_OnDemand &onDemand, int idx)
{
    const int totalNodes = nodeDB->getNumMeshNodes();
    const NodeNum ourNodeNum = nodeDB->getNodeNum();
    auto &list = onDemand.variant.response.response_data.favorite_ignored_list;
    const pb_size_t capacity = sizeof(list.nodes) / sizeof(list.nodes[0]);
    list.nodes_count = 0;

    while (idx < totalNodes && list.nodes_count < capacity) {
        const meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(idx);
        const bool favorite = nodeInfoLiteIsFavorite(node);
        const bool ignored = nodeInfoLiteIsIgnored(node);
        if (!node || node->num == ourNodeNum || (!favorite && !ignored)) {
            idx++;
            continue;
        }

        meshtastic_FavoriteIgnoredEntry &entry = list.nodes[list.nodes_count];
        entry.node_id = node->num;
        entry.favorite = favorite;
        entry.ignored = ignored;
        list.nodes_count++;

        if (!fitsInPacket(onDemand, MAX_PACKET_SIZE)) {
            list.nodes_count--;
            break;
        }
        idx++;
    }
    return idx;
}

// Same two passes as sendSegmentedNodeList(), except that with no favorite/ignored node at all one packet
// with an empty list still goes out: an app asking a remote node can then tell "none" from a lost answer.
void OnDemandModule::sendSegmentedFavoriteIgnoredList(const meshtastic_MeshPacket &mp)
{
    const int totalNodes = nodeDB->getNumMeshNodes();

    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_FAVORITE_IGNORED_NODES;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_favorite_ignored_list_tag;
    onDemand.has_packet_index = true;
    onDemand.has_packet_total = true;
    auto &list = onDemand.variant.response.response_data.favorite_ignored_list;

    uint32_t totalPackets = 0;
    for (int idx = 0; idx < totalNodes && totalPackets < UINT8_MAX;) {
        onDemand.packet_index = onDemand.packet_total = UINT8_MAX;
        idx = fillFavoriteIgnoredSegment(onDemand, idx);
        if (list.nodes_count == 0)
            break; // no favorite/ignored node left
        totalPackets++;
    }

    LOG_INFO("OnDemand: FavoriteIgnoredList request - totalNodes=%d (from nodeDB), totalPackets=%u segments needed", totalNodes,
             totalPackets);
    if (totalPackets == 0) {
        list.nodes_count = 0;
        onDemand.packet_index = onDemand.packet_total = 1;
        sendPacketToRequester(onDemand, mp);
        return;
    }

    int idx = 0;
    for (uint32_t packetIndex = 1; packetIndex <= totalPackets; packetIndex++) {
        onDemand.packet_index = onDemand.packet_total = UINT8_MAX;
        idx = fillFavoriteIgnoredSegment(onDemand, idx);
        if (list.nodes_count == 0)
            break;
        onDemand.packet_index = packetIndex;
        onDemand.packet_total = totalPackets;
        sendPacketToRequester(onDemand, mp);
    }
}

meshtastic_OnDemand OnDemandModule::prepareNodeStats()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_NODE_STATS;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_node_stats_tag;
    auto &s = onDemand.variant.response.response_data.node_stats;
    // meshtastic_OnDemand_init_zero above only zeroes the `request` arm of the outer oneof (the
    // smallest union member); `response_data.node_stats` is still uninitialized stack memory until we
    // zero it explicitly. Without this, every optional field we don't set below (ch1..ch3
    // voltage/current, num_tx_relay, fw_plus_version, ...) would carry garbage has_/value pairs onto
    // the wire instead of being correctly omitted.
    // memset rather than `s = meshtastic_NodeStats_init_zero;`: that macro expands to a flat brace
    // list with a bare "" for the char firmware_version[18] member, which some toolchains (seen on
    // nrf52_promicro's arm-none-eabi-g++) reject as an operator= argument even though the same macro
    // is fine as a declaration initializer. meshtastic_NodeStats is a plain POD struct, so an
    // all-zero-bytes memset is bit-identical to what the macro would produce.
    memset(&s, 0, sizeof(s));

    s.has_battery_level = s.has_channel_utilization = s.has_air_util_tx = s.has_uptime_seconds =
        s.has_num_packets_tx = s.has_num_packets_rx = s.has_num_packets_rx_bad = s.has_num_online_nodes =
            s.has_num_total_nodes = s.has_num_rx_dupe = s.has_num_tx_relay_canceled = s.has_reboots =
                s.has_memory_free_cheap = s.has_memory_total = s.has_cpu_usage_percent = s.has_flood_counter =
                    s.has_nexthop_counter = s.has_firmware_version = s.has_blocked_by_hoplimit = true;

    s.battery_level = (!powerStatus->getHasBattery() || powerStatus->getIsCharging())
                          ? ONDEMAND_MAGIC_USB_BATTERY_LEVEL
                          : powerStatus->getBatteryChargePercent();
    // Same guard DeviceTelemetryModule uses (see GH #7958): only report a voltage reading when we
    // actually have a battery, so an absent-battery -1 mV sentinel never leaks onto the wire as -0.001V.
    int32_t batteryMv = powerStatus->getBatteryVoltageMv();
    if (powerStatus->getHasBattery() && batteryMv > 0) {
        s.has_voltage = true;
        s.voltage = batteryMv / 1000.0f;
    }
    s.channel_utilization = airTime->channelUtilizationPercent();
    s.air_util_tx = airTime->utilizationTXPercent();
    s.uptime_seconds = Time::getUptimeSecs();
    if (RadioLibInterface::instance) {
        s.num_packets_tx = RadioLibInterface::instance->txGood;
        s.num_packets_rx = RadioLibInterface::instance->rxGood + RadioLibInterface::instance->rxBad;
        s.num_packets_rx_bad = RadioLibInterface::instance->rxBad;
    }
    s.num_online_nodes = nodeDB->getNumOnlineMeshNodes(true);
    s.num_total_nodes = nodeDB->getNumMeshNodes();
    if (router) {
        s.num_rx_dupe = router->rxDupe;
        s.num_tx_relay_canceled = router->txRelayCanceled;
        s.flood_counter = router->flood_counter;
        s.nexthop_counter = router->nexthop_counter;
        s.blocked_by_hoplimit = router->blocked_by_hoplimit;
    }
    s.reboots = myNodeInfo.reboot_count;
    // Lets a client that only sees NodeStats from a remote node (no REQUEST_FW_PLUS_VERSION round
    // trip) tell which OnDemand requests that node answers.
    s.has_fw_plus_version = true;
    s.fw_plus_version = FW_PLUS_VERSION;
    s.memory_free_cheap = memGet.getFreeHeap();
    s.memory_total = memGet.getHeapSize();
    s.cpu_usage_percent = CpuHwUsagePercent;
    strncpy(s.firmware_version, optstr(APP_VERSION_SHORT), sizeof(s.firmware_version) - 1);

#if defined(ARCH_ESP32)
    s.has_flash_used_bytes = s.has_flash_total_bytes = s.has_memory_psram_free = s.has_memory_psram_total = true;
    spiLock->lock();
    s.flash_used_bytes = FSCom.usedBytes();
    s.flash_total_bytes = FSCom.totalBytes();
    spiLock->unlock();
    s.memory_psram_free = memGet.getFreePsram();  // 0 on hardware without PSRAM - expected
    s.memory_psram_total = memGet.getPsramSize();
#endif

#if HAS_WIFI && !defined(ARCH_PORTDUINO)
    // Omitted unless we're a connected station - SoftAP-only or still associating has no AP link to measure.
    if (WiFi.status() == WL_CONNECTED) {
        s.has_wifi_rssi = true;
        s.wifi_rssi = WiFi.RSSI();
    }
#endif
#if HAS_WIFI && defined(ARCH_ESP32)
    // Same condition initWifi() uses to bring the station up; without it there's no link to drop.
    if (config.network.wifi_enabled && config.network.wifi_ssid[0]) {
        s.has_wifi_drops = true;
        s.wifi_drops = getWifiDropCount();
        s.has_wifi_drop_reason = s.wifi_drops > 0;
        s.wifi_drop_reason = getWifiDropReason();
    }
#endif
    // Omitted unless a phone is connected over BLE (getConnectedBleRssi() is 0 otherwise).
    s.ble_rssi = getConnectedBleRssi();
    s.has_ble_rssi = s.ble_rssi != 0;

    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareAirActivityHistoryLog()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_AIR_ACTIVITY_HISTORY;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_air_activity_history_tag;
    auto &hist = onDemand.variant.response.response_data.air_activity_history;

    // AirTime::getActivityWindowCount() (10) matches ondemand.options' AirActivityHistory max_count:10.
    constexpr uint8_t n = AirTime::getActivityWindowCount();
    ActivityTime windows[n] = {};
    bool ok = airTime->activityWindowReport(windows, n);
    hist.air_activity_history_count = ok ? n : 0;
    for (uint8_t i = 0; i < hist.air_activity_history_count; i++) {
        hist.air_activity_history[i].tx_time = windows[i].tx_time;
        hist.air_activity_history[i].rx_time = windows[i].rx_time;
        hist.air_activity_history[i].rxBad_time = windows[i].rx_bad_time;
        // idle_time has no wire slot in meshtastic_AirActivityEntry (ondemand.proto) - not sent.
    }
    LOG_INFO("OnDemand: AirActivityHistory response has %u/%u window(s) (activityWindowReport ok=%d)",
             hist.air_activity_history_count, n, ok);
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareRxAvgTimeHistory()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_RX_AVG_TIME;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_rx_avg_time_history_tag;
    auto &hist = onDemand.variant.response.response_data.rx_avg_time_history;

    // AirTime::getRxWindowCount() (40) matches ondemand.options' RxAvgTimeHistory max_count:40.
    constexpr uint8_t n = AirTime::getRxWindowCount();
    uint32_t averages[n] = {0};
    bool ok = airTime->rxWindowAveragesReport(averages, n);
    hist.rx_avg_history_count = ok ? n : 0;
    for (uint8_t i = 0; i < hist.rx_avg_history_count; i++) {
        hist.rx_avg_history[i] = averages[i];
    }
    LOG_INFO("OnDemand: RxAvgTimeHistory response has %u/%u window(s) (rxWindowAveragesReport ok=%d)",
             hist.rx_avg_history_count, n, ok);
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareRxPacketHistory()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PACKET_RX_HISTORY;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_rx_packet_history_tag;
    auto &hist = onDemand.variant.response.response_data.rx_packet_history;

    // Count of RX+TX mesh packets per 10-minute window - see AirTime::logPacketSeen() (fed from
    // Router::sniffReceived()/Router::send(), not logAirtime()). getPacketCountWindowSize() (40)
    // matches ondemand.options' RxPacketHistory max_count:40.
    constexpr uint8_t n = AirTime::getPacketCountWindowSize();
    uint32_t counts[n] = {0};
    bool ok = airTime->packetCountWindowReport(counts, n);
    hist.rx_packet_history_count = ok ? n : 0;
    for (uint8_t i = 0; i < hist.rx_packet_history_count; i++) {
        hist.rx_packet_history[i] = counts[i];
    }
    LOG_INFO("OnDemand: RxPacketHistory response has %u/%u window(s) (packetCountWindowReport ok=%d)",
             hist.rx_packet_history_count, n, ok);
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::preparePacketHistoryLog()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PACKET_EXCHANGE_HISTORY;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_exchange_packet_log_tag;
    auto &log = onDemand.variant.response.response_data.exchange_packet_log;
    log.exchange_list_count = PacketHistoryLog::CAPACITY;
    uint32_t nonEmpty = 0;
    for (size_t i = 0; i < PacketHistoryLog::CAPACITY; i++) {
        const auto &e = nodeDB->packetHistoryLog.entries[i];
        log.exchange_list[i].from_node = e.from_node;
        log.exchange_list[i].to_node = e.to_node;
        log.exchange_list[i].port_num = e.port_num;
        if (e.from_node || e.to_node || e.port_num)
            nonEmpty++;
    }
    // If this is 0, RoutingModule::handleReceivedProtobuf() never called packetHistoryLog.addEntry()
    // for this node - check the "OnDemand/Sniffer: skip port/history capture" / "recorded ..." lines in
    // RoutingModule.cpp for why (rebroadcast-mode gate, licensed-user gate, or simply no traffic yet).
    LOG_INFO("OnDemand: PacketHistoryLog response has %u/%u non-empty entries", nonEmpty, (unsigned)PacketHistoryLog::CAPACITY);
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::preparePortCounterHistory()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PORT_COUNTER_HISTORY;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_port_counter_history_tag;

    uint8_t entryCount = 0;
    for (uint32_t i = 0; i < MAX_PORTS && entryCount < 20; i++) {
        if (portCounters[i] > 0) {
            onDemand.variant.response.response_data.port_counter_history.port_counter_history[entryCount].port = i;
            onDemand.variant.response.response_data.port_counter_history.port_counter_history[entryCount].count =
                portCounters[i];
            entryCount++;
        }
    }
    onDemand.variant.response.response_data.port_counter_history.port_counter_history_count = entryCount;
    // If entryCount is 0, no packet ever hit the `if (port < MAX_PORTS) ++portCounters[port];` line in
    // RoutingModule::handleReceivedProtobuf() - same root cause as an empty PacketHistoryLog response.
    LOG_INFO("OnDemand: PortCounterHistory response has %u port(s) with traffic", entryCount);
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareRoutingErrorResponse()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_ROUTING_ERRORS;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_routing_errors_tag;
    auto &errs = onDemand.variant.response.response_data.routing_errors;
    // meshtastic_Routing_Error currently runs 0..39 (see mesh.pb.h); packetErrorCounters and this
    // response are both sized to 40 to match, with no gap left for a future error code to overflow.
    errs.routing_errors_count = 40;
    if (router) {
        for (uint16_t i = 0; i < 40; i++) {
            errs.routing_errors[i].num = i;
            errs.routing_errors[i].counter = router->packetErrorCounters[i];
        }
    }
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::preparePingResponse(const meshtastic_MeshPacket &mp)
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PING;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_ping_tag;
    // Same reasoning as prepareNodeStats(): zero the union member explicitly before conditionally
    // populating it, so the has_rx_rssi/has_snr flags are reliably false when we don't set them below,
    // rather than whatever was on the stack. memset for the same cross-toolchain reason noted there
    // (moot for this particular struct - no array members - but kept consistent).
    memset(&onDemand.variant.response.response_data.ping, 0, sizeof(onDemand.variant.response.response_data.ping));
    int8_t hops = getHopsAway(mp);
    if (mp.from != 0x0 && mp.from != nodeDB->getNodeNum() && mp.hop_limit == mp.hop_start) {
        onDemand.variant.response.response_data.ping.has_rx_rssi = true;
        onDemand.variant.response.response_data.ping.has_snr = true;
        onDemand.variant.response.response_data.ping.rx_rssi = mp.rx_rssi;
        onDemand.variant.response.response_data.ping.snr = mp.rx_snr;
    }
    if (hops >= 0) {
        onDemand.variant.response.response_data.ping.has_hop_count = true;
        onDemand.variant.response.response_data.ping.hop_count = hops;
    }
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::preparePingResponseAck(const meshtastic_MeshPacket &mp)
{
    meshtastic_OnDemand onDemand = preparePingResponse(mp);
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PING_ACK;
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareFwPlusVersion()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_FW_PLUS_VERSION;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_fw_plus_version_tag;
    onDemand.variant.response.response_data.fw_plus_version.version_number = FW_PLUS_VERSION;
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareSnifferState()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_SNIFFER_STATE;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_sniffer_state_tag;
    onDemand.variant.response.response_data.sniffer_state.enabled = snifferEnabled;
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::prepareNodeStatsBroadcastConfig()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_NODE_STATS_BROADCAST_CONFIG;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_node_stats_broadcast_config_tag;
    onDemand.variant.response.response_data.node_stats_broadcast_config.enabled = nodeStatsBroadcastEnabled;
    onDemand.variant.response.response_data.node_stats_broadcast_config.interval_secs = nodeStatsBroadcastIntervalSecs;
    return onDemand;
}

// First octet in the lowest byte, the layout DeviceConnectionStatus' ip_address uses. Built from the
// octets rather than IPAddress' uint32_t conversion, which not every core's IPAddress has.
template <typename Address> static uint32_t ipv4ToFixed32(const Address &ip)
{
    return (uint32_t)ip[0] | ((uint32_t)ip[1] << 8) | ((uint32_t)ip[2] << 16) | ((uint32_t)ip[3] << 24);
}

meshtastic_OnDemand OnDemandModule::prepareLanStats()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_LAN_STATS;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_lan_stats_tag;
    // Zeroed for the same reason as in prepareNodeStats(): init_zero above leaves this union arm unset.
    auto &lan = onDemand.variant.response.response_data.lan_stats;
    memset(&lan, 0, sizeof(lan));

    // Ethernet first, as UdpMulticastHandler and the WiFi screen prefer it when both are up.
    uint32_t ip = 0;
#if HAS_ETHERNET && (defined(USE_WS5500) || defined(USE_CH390D))
    if (ETH.linkUp() && (ip = ipv4ToFixed32(ETH.localIP())) != 0)
        lan.link = meshtastic_LanStats_Link_ETHERNET;
#elif HAS_ETHERNET
    if (Ethernet.linkStatus() == LinkON && (ip = ipv4ToFixed32(Ethernet.localIP())) != 0)
        lan.link = meshtastic_LanStats_Link_ETHERNET;
#endif
#if HAS_WIFI && !defined(ARCH_PORTDUINO)
    if (ip == 0 && WiFi.status() == WL_CONNECTED && (ip = ipv4ToFixed32(WiFi.localIP())) != 0)
        lan.link = meshtastic_LanStats_Link_WIFI;
#endif
    lan.has_ip_address = ip != 0;
    lan.ip_address = ip;

#if HAS_UDP_MULTICAST
    lan.udp_enabled = config.network.enabled_protocols & meshtastic_Config_NetworkConfig_ProtocolFlags_UDP_BROADCAST;
#endif
#if !MESHTASTIC_EXCLUDE_MQTT
    lan.mqtt_enabled = moduleConfig.mqtt.enabled;
    lan.mqtt_connected = mqtt && mqtt->isConnectedDirectly();
#endif
    LOG_INFO("OnDemand: LanStats response ip=%u.%u.%u.%u link=%d udp=%d mqtt=%d mqtt_connected=%d", ip & 0xff, (ip >> 8) & 0xff,
             (ip >> 16) & 0xff, ip >> 24, (int)lan.link, lan.udp_enabled, lan.mqtt_enabled, lan.mqtt_connected);
    return onDemand;
}

void OnDemandModule::applyNodeStatsBroadcastConfig(const meshtastic_NodeStatsBroadcastConfig &cfg)
{
    nodeStatsBroadcastEnabled = cfg.enabled;
    nodeStatsBroadcastIntervalSecs = Default::getConfiguredOrMinimumValue(
        Default::getConfiguredOrDefault(cfg.interval_secs, default_ondemand_node_stats_broadcast_interval_secs),
        MIN_NODE_STATS_BROADCAST_INTERVAL_SECS);
    LOG_INFO("OnDemand: NodeStats broadcast config set to enabled=%d interval_secs=%u", nodeStatsBroadcastEnabled,
             nodeStatsBroadcastIntervalSecs);
    saveNodeStatsBroadcastConfig();
}

bool OnDemandModule::mayChangeLocalStatsBroadcastConfig(const meshtastic_MeshPacket &mp)
{
    // pki_encrypted is set only by our own PKI decrypt (Router::perhapsDecode; radio, UDP and MQTT
    // ingress all clear it), which fills public_key with the key that actually opened the packet.
    return mp.from == 0 || (mp.pki_encrypted && AdminKeys::isAuthorized(mp.public_key.bytes));
}

meshtastic_OnDemand OnDemandModule::prepareLocalStatsBroadcastConfig()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_LOCAL_STATS_BROADCAST_CONFIG;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_local_stats_broadcast_config_tag;
    onDemand.variant.response.response_data.local_stats_broadcast_config = localStatsBroadcastConfig;
    return onDemand;
}

void OnDemandModule::applyLocalStatsBroadcastConfig(const meshtastic_LocalStatsBroadcastConfig &cfg)
{
    localStatsBroadcastConfig.local_stats_enabled = cfg.local_stats_enabled;
    localStatsBroadcastConfig.local_stats_interval_secs = normalizeLocalStatsIntervalSecs(cfg.local_stats_interval_secs);
    localStatsBroadcastConfig.local_stats_extended_enabled = cfg.local_stats_extended_enabled;
    localStatsBroadcastConfig.local_stats_extended_interval_secs =
        normalizeLocalStatsIntervalSecs(cfg.local_stats_extended_interval_secs);
    LOG_INFO("OnDemand: LocalStats broadcast config set to enabled=%d interval_secs=%u, extended enabled=%d interval_secs=%u",
             localStatsBroadcastConfig.local_stats_enabled, localStatsBroadcastConfig.local_stats_interval_secs,
             localStatsBroadcastConfig.local_stats_extended_enabled,
             localStatsBroadcastConfig.local_stats_extended_interval_secs);
    saveLocalStatsBroadcastConfig();
}

meshtastic_OnDemand OnDemandModule::preparePresence()
{
    updatePresence();
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PRESENCE;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_presence_tag;
    // Zeroed for the same reason as in prepareNodeStats(): init_zero above leaves this union arm unset.
    auto &presence = onDemand.variant.response.response_data.presence;
    memset(&presence, 0, sizeof(presence));
    // Switched off: UNKNOWN, and nothing about when the user was last around.
    if (presenceEnabled) {
        presence.state = presenceOnline ? meshtastic_Presence_State_ONLINE : meshtastic_Presence_State_OFFLINE;
        presence.has_secs_since_change = true;
        presence.secs_since_change = (millis() - presenceChangedMs) / 1000;
    }
    return onDemand;
}

meshtastic_OnDemand OnDemandModule::preparePresenceConfig()
{
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_PRESENCE_CONFIG;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_presence_config_tag;
    onDemand.variant.response.response_data.presence_config.enabled = presenceEnabled;
    return onDemand;
}

void OnDemandModule::applyPresenceConfig(const meshtastic_PresenceConfig &cfg)
{
    if (cfg.enabled != presenceEnabled) {
        // Switched on: announce the current state (PRESENCE_MIN_GAP_MS still holds). Switched off: nothing
        // goes out, but the next switch-on announces again.
        presenceSentState = meshtastic_Presence_State_UNKNOWN;
    }
    presenceEnabled = cfg.enabled;
    LOG_INFO("OnDemand: presence config set to enabled=%d", presenceEnabled);
    savePresenceConfig();
}

void OnDemandModule::updatePresence()
{
    bool online = PhoneAPI::getConnectedClientCount() > 0;
    if (online != presenceOnline) {
        presenceOnline = online;
        presenceChangedMs = millis();
        LOG_INFO("OnDemand: user presence now %s", online ? "ONLINE" : "OFFLINE");
    }
}

bool OnDemandModule::presenceBroadcastDue(uint32_t nowMs, meshtastic_Presence_State state, meshtastic_Presence_State sentState,
                                          uint32_t changedMs, bool everSent, uint32_t sentMs)
{
    // Back to what the last broadcast said (a dropout shorter than PRESENCE_SETTLE_MS): nothing to tell.
    return state != sentState && nowMs - changedMs >= PRESENCE_SETTLE_MS && (!everSent || nowMs - sentMs >= PRESENCE_MIN_GAP_MS);
}

void OnDemandModule::runPresence()
{
    updatePresence();
    if (!presenceEnabled || config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_HIDDEN) {
        return;
    }

    const meshtastic_Presence_State state = presenceOnline ? meshtastic_Presence_State_ONLINE : meshtastic_Presence_State_OFFLINE;
    if (!presenceBroadcastDue(millis(), state, presenceSentState, presenceChangedMs, presenceEverSent, presenceSentMs) ||
        !airTime->isTxAllowedChannelUtil(true) || !airTime->isTxAllowedAirUtil()) {
        return;
    }

    meshtastic_OnDemand onDemand = preparePresence();
    // How long the state has held only matters to someone asking (REQUEST_PRESENCE); left out here to
    // keep the broadcast as small as it gets.
    onDemand.variant.response.response_data.presence.has_secs_since_change = false;
    meshtastic_MeshPacket *p = allocDataProtobuf(onDemand);
    if (!p) {
        LOG_WARN("OnDemand: packetPool exhausted, dropping presence broadcast");
        return;
    }
    p->to = NODENUM_BROADCAST;
    p->decoded.want_response = false;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;
    LOG_INFO("OnDemand: broadcasting presence %s to mesh", state == meshtastic_Presence_State_ONLINE ? "ONLINE" : "OFFLINE");
    service->sendToMesh(p, RX_SRC_LOCAL, true);
    presenceSentState = state;
    presenceEverSent = true;
    presenceSentMs = millis();
}

bool OnDemandModule::isPresencePacket(const meshtastic_Data &d)
{
    if (d.portnum != meshtastic_PortNum_FWPLUS_APP) {
        return false;
    }
    // Walks the encoding for OnDemand.response.response_type rather than decoding a whole
    // meshtastic_OnDemand, whose largest response arm would cost several hundred bytes of stack on
    // Router's send path.
    pb_istream_t stream = pb_istream_from_buffer(d.payload.bytes, d.payload.size);
    pb_wire_type_t wireType;
    uint32_t tag;
    bool eof;
    while (pb_decode_tag(&stream, &wireType, &tag, &eof)) {
        if (tag == meshtastic_OnDemand_response_tag && wireType == PB_WT_STRING) {
            pb_istream_t response;
            if (!pb_make_string_substream(&stream, &response)) {
                return false;
            }
            bool presence = false;
            while (pb_decode_tag(&response, &wireType, &tag, &eof)) {
                if (tag == meshtastic_OnDemandResponse_response_type_tag && wireType == PB_WT_VARINT) {
                    uint32_t type;
                    presence = pb_decode_varint32(&response, &type) && type == meshtastic_OnDemandType_RESPONSE_PRESENCE;
                    break;
                }
                if (!pb_skip_field(&response, wireType)) {
                    break;
                }
            }
            pb_close_string_substream(&stream, &response);
            return presence;
        }
        if (!pb_skip_field(&stream, wireType)) {
            return false;
        }
    }
    return false;
}

void OnDemandModule::broadcastNodeStats()
{
    meshtastic_MeshPacket *p = allocDataProtobuf(prepareNodeStats());
    if (!p) {
        LOG_WARN("OnDemand: packetPool exhausted, dropping periodic NodeStats broadcast");
        return;
    }
    p->to = NODENUM_BROADCAST;
    p->decoded.want_response = false;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;
    LOG_INFO("OnDemand: broadcasting NodeStats to mesh (interval_secs=%u)", nodeStatsBroadcastIntervalSecs);
    service->sendToMesh(p, RX_SRC_LOCAL, true);
}

#ifdef FSCom
namespace
{
// Own on-disk format, not a pb_encode of NodeStatsBroadcastConfig - two scalars don't need a
// protobuf round-trip; a magic+version header plus a packed struct suffices (see TransmitHistory).
constexpr const char *NODE_STATS_BROADCAST_CONFIG_FILENAME = "/prefs/ondemand_stats_bcast.dat";
constexpr uint32_t NODE_STATS_BROADCAST_CONFIG_MAGIC = 0x4E534243; // "NSBC"
constexpr uint8_t NODE_STATS_BROADCAST_CONFIG_VERSION = 1;

struct __attribute__((packed)) NodeStatsBroadcastConfigFile {
    uint32_t magic;
    uint8_t version;
    uint8_t enabled;
    uint32_t intervalSecs;
};

// Same scheme for LocalStatsBroadcastConfig. Its file existing at all means the app has set it, so
// the USERPREFS_LOCAL_STATS_* factory defaults no longer apply.
constexpr const char *LOCAL_STATS_BROADCAST_CONFIG_FILENAME = "/prefs/ondemand_localstats_bcast.dat";
constexpr uint32_t LOCAL_STATS_BROADCAST_CONFIG_MAGIC = 0x4C534243; // "LSBC"
constexpr uint8_t LOCAL_STATS_BROADCAST_CONFIG_VERSION = 1;

// Same scheme for PresenceConfig. Its file existing at all means the app has set it, so
// USERPREFS_PRESENCE_ENABLED no longer applies.
constexpr const char *PRESENCE_CONFIG_FILENAME = "/prefs/ondemand_presence.dat";
constexpr uint32_t PRESENCE_CONFIG_MAGIC = 0x50525343; // "PRSC"
constexpr uint8_t PRESENCE_CONFIG_VERSION = 1;

struct __attribute__((packed)) PresenceConfigFile {
    uint32_t magic;
    uint8_t version;
    uint8_t enabled;
};

struct __attribute__((packed)) LocalStatsBroadcastConfigFile {
    uint32_t magic;
    uint8_t version;
    uint8_t localStatsEnabled;
    uint32_t localStatsIntervalSecs;
    uint8_t localStatsExtendedEnabled;
    uint32_t localStatsExtendedIntervalSecs;
};
} // namespace

void OnDemandModule::loadNodeStatsBroadcastConfig()
{
    spiLock->lock();
    auto file = FSCom.open(NODE_STATS_BROADCAST_CONFIG_FILENAME, FILE_O_READ);
    if (file) {
        NodeStatsBroadcastConfigFile stored{};
        bool ok = file.read((uint8_t *)&stored, sizeof(stored)) == sizeof(stored);
        if (ok && stored.magic == NODE_STATS_BROADCAST_CONFIG_MAGIC && stored.version == NODE_STATS_BROADCAST_CONFIG_VERSION) {
            nodeStatsBroadcastEnabled = stored.enabled;
            nodeStatsBroadcastIntervalSecs = Default::getConfiguredOrMinimumValue(
                Default::getConfiguredOrDefault(stored.intervalSecs, default_ondemand_node_stats_broadcast_interval_secs),
                MIN_NODE_STATS_BROADCAST_INTERVAL_SECS);
            LOG_INFO("OnDemand: loaded NodeStats broadcast config from disk: enabled=%d interval_secs=%u",
                     nodeStatsBroadcastEnabled, nodeStatsBroadcastIntervalSecs);
        } else {
            LOG_WARN("OnDemand: invalid NodeStats broadcast config file, using defaults");
        }
        file.close();
    } else {
        LOG_INFO("OnDemand: no NodeStats broadcast config file found, using defaults (enabled=%d interval_secs=%u)",
                 nodeStatsBroadcastEnabled, nodeStatsBroadcastIntervalSecs);
    }
    spiLock->unlock();
}

void OnDemandModule::saveNodeStatsBroadcastConfig()
{
    spiLock->lock();
    FSCom.mkdir("/prefs");
    if (FSCom.exists(NODE_STATS_BROADCAST_CONFIG_FILENAME)) {
        FSCom.remove(NODE_STATS_BROADCAST_CONFIG_FILENAME);
    }
    auto file = FSCom.open(NODE_STATS_BROADCAST_CONFIG_FILENAME, FILE_O_WRITE);
    if (file) {
        NodeStatsBroadcastConfigFile stored{};
        stored.magic = NODE_STATS_BROADCAST_CONFIG_MAGIC;
        stored.version = NODE_STATS_BROADCAST_CONFIG_VERSION;
        stored.enabled = nodeStatsBroadcastEnabled;
        stored.intervalSecs = nodeStatsBroadcastIntervalSecs;
        file.write((uint8_t *)&stored, sizeof(stored));
        file.flush();
        file.close();
        LOG_DEBUG("OnDemand: saved NodeStats broadcast config to disk");
    } else {
        LOG_WARN("OnDemand: failed to open NodeStats broadcast config file for writing");
    }
    spiLock->unlock();
}

void OnDemandModule::loadLocalStatsBroadcastConfig()
{
    auto &cfg = localStatsBroadcastConfig;
    spiLock->lock();
    auto file = FSCom.open(LOCAL_STATS_BROADCAST_CONFIG_FILENAME, FILE_O_READ);
    if (file) {
        LocalStatsBroadcastConfigFile stored{};
        bool ok = file.read((uint8_t *)&stored, sizeof(stored)) == sizeof(stored);
        if (ok && stored.magic == LOCAL_STATS_BROADCAST_CONFIG_MAGIC && stored.version == LOCAL_STATS_BROADCAST_CONFIG_VERSION) {
            cfg.local_stats_enabled = stored.localStatsEnabled;
            cfg.local_stats_interval_secs = normalizeLocalStatsIntervalSecs(stored.localStatsIntervalSecs);
            cfg.local_stats_extended_enabled = stored.localStatsExtendedEnabled;
            cfg.local_stats_extended_interval_secs = normalizeLocalStatsIntervalSecs(stored.localStatsExtendedIntervalSecs);
            LOG_INFO("OnDemand: loaded LocalStats broadcast config from disk: enabled=%d interval_secs=%u, extended "
                     "enabled=%d interval_secs=%u",
                     cfg.local_stats_enabled, cfg.local_stats_interval_secs, cfg.local_stats_extended_enabled,
                     cfg.local_stats_extended_interval_secs);
        } else {
            LOG_WARN("OnDemand: invalid LocalStats broadcast config file, using defaults");
        }
        file.close();
    } else {
        LOG_INFO("OnDemand: no LocalStats broadcast config file found, using defaults (enabled=%d interval_secs=%u, extended "
                 "enabled=%d interval_secs=%u)",
                 cfg.local_stats_enabled, cfg.local_stats_interval_secs, cfg.local_stats_extended_enabled,
                 cfg.local_stats_extended_interval_secs);
    }
    spiLock->unlock();
}

void OnDemandModule::saveLocalStatsBroadcastConfig()
{
    spiLock->lock();
    FSCom.mkdir("/prefs");
    if (FSCom.exists(LOCAL_STATS_BROADCAST_CONFIG_FILENAME)) {
        FSCom.remove(LOCAL_STATS_BROADCAST_CONFIG_FILENAME);
    }
    auto file = FSCom.open(LOCAL_STATS_BROADCAST_CONFIG_FILENAME, FILE_O_WRITE);
    if (file) {
        LocalStatsBroadcastConfigFile stored{};
        stored.magic = LOCAL_STATS_BROADCAST_CONFIG_MAGIC;
        stored.version = LOCAL_STATS_BROADCAST_CONFIG_VERSION;
        stored.localStatsEnabled = localStatsBroadcastConfig.local_stats_enabled;
        stored.localStatsIntervalSecs = localStatsBroadcastConfig.local_stats_interval_secs;
        stored.localStatsExtendedEnabled = localStatsBroadcastConfig.local_stats_extended_enabled;
        stored.localStatsExtendedIntervalSecs = localStatsBroadcastConfig.local_stats_extended_interval_secs;
        file.write((uint8_t *)&stored, sizeof(stored));
        file.flush();
        file.close();
        LOG_DEBUG("OnDemand: saved LocalStats broadcast config to disk");
    } else {
        LOG_WARN("OnDemand: failed to open LocalStats broadcast config file for writing");
    }
    spiLock->unlock();
}

void OnDemandModule::loadPresenceConfig()
{
    spiLock->lock();
    auto file = FSCom.open(PRESENCE_CONFIG_FILENAME, FILE_O_READ);
    if (file) {
        PresenceConfigFile stored{};
        bool ok = file.read((uint8_t *)&stored, sizeof(stored)) == sizeof(stored);
        if (ok && stored.magic == PRESENCE_CONFIG_MAGIC && stored.version == PRESENCE_CONFIG_VERSION) {
            presenceEnabled = stored.enabled;
            LOG_INFO("OnDemand: loaded presence config from disk: enabled=%d", presenceEnabled);
        } else {
            LOG_WARN("OnDemand: invalid presence config file, using defaults");
        }
        file.close();
    } else {
        LOG_INFO("OnDemand: no presence config file found, using defaults (enabled=%d)", presenceEnabled);
    }
    spiLock->unlock();
}

void OnDemandModule::savePresenceConfig()
{
    spiLock->lock();
    FSCom.mkdir("/prefs");
    if (FSCom.exists(PRESENCE_CONFIG_FILENAME)) {
        FSCom.remove(PRESENCE_CONFIG_FILENAME);
    }
    auto file = FSCom.open(PRESENCE_CONFIG_FILENAME, FILE_O_WRITE);
    if (file) {
        PresenceConfigFile stored{};
        stored.magic = PRESENCE_CONFIG_MAGIC;
        stored.version = PRESENCE_CONFIG_VERSION;
        stored.enabled = presenceEnabled;
        file.write((uint8_t *)&stored, sizeof(stored));
        file.flush();
        file.close();
        LOG_DEBUG("OnDemand: saved presence config to disk");
    } else {
        LOG_WARN("OnDemand: failed to open presence config file for writing");
    }
    spiLock->unlock();
}
#else
// No filesystem available on this arch - config stays in-memory only for the boot session.
void OnDemandModule::loadNodeStatsBroadcastConfig() {}
void OnDemandModule::saveNodeStatsBroadcastConfig() {}
void OnDemandModule::loadLocalStatsBroadcastConfig() {}
void OnDemandModule::saveLocalStatsBroadcastConfig() {}
void OnDemandModule::loadPresenceConfig() {}
void OnDemandModule::savePresenceConfig() {}
#endif

int32_t OnDemandModule::runOnce()
{
    // Idle poll cadence while disabled/waiting - cheap, and fine-grained enough for any interval
    // this broadcast is configured to (floored at MIN_NODE_STATS_BROADCAST_INTERVAL_SECS minutes), and
    // for presence's PRESENCE_SETTLE_MS / PRESENCE_MIN_GAP_MS.
    static constexpr int32_t POLL_MS = 60 * 1000;

    runPresence();

    if (!nodeStatsBroadcastEnabled || config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_HIDDEN) {
        return POLL_MS;
    }

    uint32_t lastSent = transmitHistory ? transmitHistory->getLastSentToMeshMillis(TX_HISTORY_KEY_ONDEMAND_NODE_STATS) : 0;
    if ((lastSent == 0 || Throttle::hasElapsed(lastSent, nodeStatsBroadcastIntervalSecs * 1000UL)) &&
        airTime->isTxAllowedChannelUtil(true) && airTime->isTxAllowedAirUtil()) {
        broadcastNodeStats();
        if (transmitHistory)
            transmitHistory->setLastSentToMesh(TX_HISTORY_KEY_ONDEMAND_NODE_STATS);
    }
    return POLL_MS;
}

void OnDemandModule::sendPacketToRequester(const meshtastic_OnDemand &demand_packet, const meshtastic_MeshPacket &mp,
                                           bool wantAck)
{
    meshtastic_MeshPacket *p = allocDataProtobuf(demand_packet);
    if (!p) { // pool exhausted; drop like any other module would
        LOG_WARN("OnDemand: packetPool exhausted, dropping response_type=%d to=0x%08x",
                 (int)demand_packet.variant.response.response_type, mp.from);
        return;
    }
    p->to = getFrom(&mp); // mp.from is always 0 for phone-originated requests; resolve to our own node
    p->decoded.want_response = false;
    // As setReplyTo() does for every want_response reply: lets the requester match this answer to its
    // request, which a client talking to a remote node may need to tell it from a timeout.
    p->decoded.request_id = mp.id;
    p->want_ack = wantAck;
    p->channel = mp.channel;
    p->priority = meshtastic_MeshPacket_Priority_BACKGROUND;
    LOG_INFO("OnDemand: tx response_type=%d to=0x%08x channel=%d want_ack=%d payload_size=%u",
             (int)demand_packet.variant.response.response_type, p->to, p->channel, wantAck, p->decoded.payload.size);
    service->sendToMesh(p, RX_SRC_LOCAL, false);
}
