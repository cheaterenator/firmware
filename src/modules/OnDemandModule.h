#pragma once
#include "ProtobufModule.h"
#include "concurrency/OSThread.h"
#include "mesh/generated/meshtastic/ondemand.pb.h"

// Private mesh port for the fw+ diagnostics/sniffer protocol (MT-SW). Defined here rather than as a
// named entry in portnums.proto, so protobufs/ (the meshtastic/protobufs submodule) stays an unmodified
// checkout of upstream; meshtastic_OnDemand itself lives in protobufs-private/meshtastic/ondemand.proto,
// this fork's own file, not part of that submodule. 354 falls inside the range portnums.proto reserves
// for private/unregistered apps (>= 256, see PRIVATE_APP) but isn't literally PRIVATE_APP (256) itself,
// because that value is already claimed on this firmware by GamesModule - two SinglePortModules can't
// share one portnum (see MeshModule::callModules()/wantPacket()).
constexpr meshtastic_PortNum meshtastic_PortNum_FWPLUS_APP = static_cast<meshtastic_PortNum>(354);

class NoiseMonitor;

/**
 * OnDemand diagnostics/query protocol (MT-SW): request/response port (FWPLUS_APP) that lets any
 * node in range ask this node for stats, recent history, or a ping - on demand, instead of waiting for
 * this node's own periodic broadcasts. Mostly pure request/response, like RoutingModule; the one
 * periodic job it does run is the opt-in NodeStats broadcast below, so it mixes in OSThread just for
 * that (see DeviceTelemetryModule for the same pattern).
 *
 * Also owns the sniffer on/off switch (see RoutingModule.cpp): snifferEnabled is RAM-only (declared in
 * NodeDB.h/.cpp), so it always starts false after a boot, and REQUEST_SNIFFER_ENABLE/DISABLE are only
 * ever honored when they arrive from the locally-attached phone (mp.from == 0) - unlike the rest of this
 * protocol, which intentionally answers any node in range.
 */
class OnDemandModule : public ProtobufModule<meshtastic_OnDemand>, private concurrency::OSThread
{
  public:
    OnDemandModule();

    // Switches + intervals (already defaulted and clamped) for the LocalStats / LocalStatsExtended
    // broadcasts. DeviceTelemetryModule sends those, since it builds the payloads; this module only
    // stores the config and serves REQUEST_(SET_)LOCAL_STATS_BROADCAST_CONFIG.
    const meshtastic_LocalStatsBroadcastConfig &getLocalStatsBroadcastConfig() const { return localStatsBroadcastConfig; }

    // Whether mp may change the LocalStats broadcast config: it comes from the phone attached to us
    // (mp.from == 0), or PKI-authenticated from a node whose key is one of our admin keys - the same
    // check remote admin passes (AdminModule).
    static bool mayChangeLocalStatsBroadcastConfig(const meshtastic_MeshPacket &mp);

    // Whether d carries a RESPONSE_PRESENCE (a presence broadcast or an answer to REQUEST_PRESENCE). Says
    // when someone's user is around, so Router clears ok_to_mqtt on ours and MQTT never uplinks any.
    static bool isPresencePacket(const meshtastic_Data &d);

    // Presence broadcast cadence: `state` goes out once it differs from sentState (what the last broadcast
    // said, UNKNOWN for none), has held 5 min since changedMs, and 30 min have passed since sentMs (only
    // counted when everSent). So a dropout shorter than 5 min sends nothing.
    static bool presenceBroadcastDue(uint32_t nowMs, meshtastic_Presence_State state, meshtastic_Presence_State sentState,
                                     uint32_t changedMs, bool everSent, uint32_t sentMs);

  protected:
    virtual bool handleReceivedProtobuf(const meshtastic_MeshPacket &mp, meshtastic_OnDemand *p) override;
    virtual meshtastic_MeshPacket *allocReply() override;
    virtual int32_t runOnce() override;

    meshtastic_OnDemand prepareNodeStats();
    void sendSegmentedNodeList(const meshtastic_MeshPacket &mp);
    int fillNodeListSegment(meshtastic_OnDemand &onDemand, int idx, uint32_t now);
    void sendSegmentedFavoriteIgnoredList(const meshtastic_MeshPacket &mp);
    int fillFavoriteIgnoredSegment(meshtastic_OnDemand &onDemand, int idx);
    uint32_t sinceLastSeen(const meshtastic_NodeInfoLite *n, uint32_t now);
    meshtastic_OnDemand preparePingResponse(const meshtastic_MeshPacket &mp);
    meshtastic_OnDemand preparePingResponseAck(const meshtastic_MeshPacket &mp);
    meshtastic_OnDemand preparePortCounterHistory();
    meshtastic_OnDemand preparePacketHistoryLog();
    meshtastic_OnDemand prepareAirActivityHistoryLog();
    meshtastic_OnDemand prepareRxAvgTimeHistory();
    meshtastic_OnDemand prepareRxPacketHistory();
    meshtastic_OnDemand prepareFwPlusVersion();
    meshtastic_OnDemand prepareRoutingErrorResponse();
    meshtastic_OnDemand prepareSnifferState();
    meshtastic_OnDemand prepareLanStats();
    void sendPacketToRequester(const meshtastic_OnDemand &demand_packet, const meshtastic_MeshPacket &mp, bool wantAck = true);
    bool fitsInPacket(const meshtastic_OnDemand &onDemand, size_t maxSize);

    // Periodic unsolicited RESPONSE_NODE_STATS broadcast (independent switch + interval from
    // moduleConfig.telemetry), for listeners that can observe mesh traffic but can't send a request.
    meshtastic_OnDemand prepareNodeStatsBroadcastConfig();
    void applyNodeStatsBroadcastConfig(const meshtastic_NodeStatsBroadcastConfig &cfg);
    void broadcastNodeStats();
    void loadNodeStatsBroadcastConfig();
    void saveNodeStatsBroadcastConfig();

    bool nodeStatsBroadcastEnabled = false;
    uint32_t nodeStatsBroadcastIntervalSecs = 0; // default_ondemand_node_stats_broadcast_interval_secs resolves this in the .cpp

    meshtastic_OnDemand prepareLocalStatsBroadcastConfig();
    void applyLocalStatsBroadcastConfig(const meshtastic_LocalStatsBroadcastConfig &cfg);
    void loadLocalStatsBroadcastConfig();
    void saveLocalStatsBroadcastConfig();

    // Factory defaults from USERPREFS_LOCAL_STATS_(EXTENDED_)BROADCAST_SECS, set in the constructor.
    meshtastic_LocalStatsBroadcastConfig localStatsBroadcastConfig = meshtastic_LocalStatsBroadcastConfig_init_zero;

    // User presence (see Presence in ondemand.proto): ONLINE while PhoneAPI counts an attached client.
    meshtastic_OnDemand preparePresence();
    meshtastic_OnDemand preparePresenceConfig();
    void applyPresenceConfig(const meshtastic_PresenceConfig &cfg);
    void loadPresenceConfig();
    void savePresenceConfig();
    void updatePresence();
    void runPresence();

    bool presenceEnabled = false;   // factory default from USERPREFS_PRESENCE_ENABLED, set in the constructor
    bool presenceOnline = false;    // as of the last updatePresence()
    uint32_t presenceChangedMs = 0; // millis() when presenceOnline last flipped, or boot
    // What the last broadcast said; UNKNOWN = none since boot or since presence was switched on.
    meshtastic_Presence_State presenceSentState = meshtastic_Presence_State_UNKNOWN;
    bool presenceEverSent = false; // presenceSentMs is valid
    uint32_t presenceSentMs = 0;

    NoiseMonitor *noiseMonitor = nullptr; // made on the first REQUEST_NOISE_MONITOR
};

extern OnDemandModule *onDemandModule;
