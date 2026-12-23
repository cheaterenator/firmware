#include "LoraOtaModule.h"

#if defined(LORA_OTA_NODE)

#include "MeshService.h"
#include "NodeDB.h"
#include "OtaInstall.h"
#include "RadioLibInterface.h"
#include "UptimeClock.h"
#include "airtime.h"
#include "gps/RTC.h"
#include "main.h"
#include "mesh/Throttle.h"
#include "modules/NodeInfoModule.h"
#include "ota_common/sha256.h"
#include <algorithm>
#include <cstring>

LoraOtaModule *loraOtaModule;

using namespace lora_ota;
using ota_common::OtaFrameHeader;
using ota_common::OtaFrameType;

namespace
{
constexpr uint32_t POLL_MIN_MS = 3 * 1000;
constexpr uint32_t POLL_MAX_MS = 30 * 1000;
constexpr uint32_t GAP_INITIAL_MS = 2000;
constexpr uint32_t SESSION_IDLE_MS = 10 * 60 * 1000;
constexpr uint32_t NEIGHBOR_QUERY_INTERVAL_MS = 30 * 1000;
constexpr uint32_t STATUS_JITTER_MIN_MS = 300;
constexpr uint32_t STATUS_JITTER_MAX_MS = 4000;
constexpr uint32_t KEY_REQUEST_INTERVAL_MS = 60 * 1000;
constexpr uint32_t PACKET_OVERHEAD = 16 + 12 + 6; // header, PKI tag/nonce, Data protobuf around our payload
// Receiver side of the airtime share the seeder asks for in Start (OtaProtocol.h): default and clamp.
constexpr uint16_t RX_DUTY_DEFAULT_PERMILLE = 35, RX_DUTY_MIN_PERMILLE = 5, RX_DUTY_MAX_PERMILLE = 45;
constexpr uint32_t POLL_BACKOFF_MAX_MS = 60 * 1000;
constexpr uint32_t INSTALL_REBOOT_DELAY_MS = 3000; // lets the Installing status leave the radio
const char ACTIVATE_TAG[] = "LOTA-ACTIVATE";
} // namespace

LoraOtaModule::LoraOtaModule() : SinglePortModule("loraota", meshtastic_PortNum_LORA_OTA_APP), concurrency::OSThread("LoraOta")
{
    staging.load();
    if (staging.state() == StagingState::Installing)
        LOG_INFO("LoRa OTA: staged image %s", finishInstall(staging) ? "installed" : "not installed, kept as ready");
    if (staging.state() == StagingState::Ready)
        phase = Phase::Ready;
    loadAdminKeys();
    LOG_INFO("LoRa OTA: app 0x%x-0x%x, external flash %u KB, staging state %u", appStart(), imageEnd(),
             (unsigned)(xflash::size() / 1024), (unsigned)staging.state());
    xflash::sleep();
}

void LoraOtaModule::loadAdminKeys()
{
    verifier = ota_common::AdminKeyVerifier();
    for (pb_size_t i = 0; i < config.security.admin_key_count; i++) {
        if (config.security.admin_key[i].size == 32)
            verifier.add_key(config.security.admin_key[i].bytes);
    }
}

void LoraOtaModule::sendTo(NodeNum to, uint8_t channel, const uint8_t *data, size_t len, bool zeroHop)
{
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p)
        return;
    if (len > sizeof(p->decoded.payload.bytes)) {
        packetPool.release(p);
        return;
    }
    if (isLocal(to)) {
        p->to = nodeDB->getNodeNum();
        p->decoded.payload.size = len;
        memcpy(p->decoded.payload.bytes, data, len);
        service->sendToPhone(p); // never on air
        return;
    }
    p->to = to;
    p->channel = channel;
    int hops = zeroHop ? 0 : hopsTo(to);
    if (hops >= 0)
        p->hop_limit = hops; // bulk frames never flood; replies go no further than the asker is
    p->want_ack = false;
    p->decoded.payload.size = len;
    memcpy(p->decoded.payload.bytes, data, len);
    service->sendToMesh(p);
}

void LoraOtaModule::sendSimple(NodeNum to, uint8_t channel, uint8_t type, uint8_t session, uint16_t index, bool zeroHop)
{
    OtaFrameHeader h{static_cast<OtaFrameType>(type), session, index, 0, 0};
    uint8_t f[ota_common::kFrameHeaderLen];
    ota_common::frame_header_pack(h, f);
    sendTo(to, channel, f, sizeof(f), zeroHop);
}

uint32_t LoraOtaModule::frameAirMs(size_t len)
{
    return RadioLibInterface::instance ? RadioLibInterface::instance->getPacketTime(len + PACKET_OVERHEAD) : 0;
}

uint32_t LoraOtaModule::requestWaitMs() const
{
    if (isLocal(seeder))
        return 0; // no airtime involved
    uint32_t need = reqAirMs * 1000 / rxDutyPermille, since = millis() - reqFromMs;
    return reqFromMs && since < need ? need - since : 0;
}

void LoraOtaModule::sendRequestNow(const uint8_t *data, size_t len)
{
    sendTo(seeder, seederChannel, data, len, true);
    reqFromMs = lastPollMs = millis();
    reqAirMs = frameAirMs(len);
    pendingReqLen = 0;
}

void LoraOtaModule::send_frame(const uint8_t *data, size_t len)
{
    if (len && data[0] == static_cast<uint8_t>(OtaFrameType::Request) && len <= sizeof(pendingReq)) {
        uint32_t wait = requestWaitMs();
        if (!wait) {
            sendRequestNow(data, len);
        } else { // the latest request wins; it goes out when the airtime share allows
            memcpy(pendingReq, data, len);
            pendingReqLen = len;
            setIntervalFromNow(wait);
        }
        return;
    }
    sendTo(seeder, seederChannel, data, len, true);
    reqAirMs += frameAirMs(len);
}

// Our replies are DMs, and the router refuses a DM to a node whose public key it lacks (only traceroute,
// NodeInfo, position and routing are exempt). Swap NodeInfo so the peer's next retry gets an answer.
void LoraOtaModule::requestKey(NodeNum peer, uint8_t channel)
{
#if !MESHTASTIC_EXCLUDE_PKI
    meshtastic_NodeInfoLite_public_key_t key;
    if (!nodeInfoModule || isBroadcast(peer) || nodeDB->copyPublicKey(peer, key))
        return;
    if (peer == keyAsked && Throttle::isWithinTimespanMs(keyAskedMs, KEY_REQUEST_INTERVAL_MS))
        return;
    LOG_INFO("LoRa OTA: no public key for 0x%08x, requesting its NodeInfo", peer);
    // Short timeout: the routine path skips a NodeInfo sent in the last ~30 min, e.g. the one sent at boot.
    // Only a NodeInfo that went out starts the hold-off; a skipped one is retried on the peer's next frame.
    if (nodeInfoModule->sendOurNodeInfo(peer, true, channel, true)) {
        keyAsked = peer;
        keyAskedMs = millis();
    }
#else
    (void)peer;
    (void)channel;
#endif
}

void LoraOtaModule::noteHops(const meshtastic_MeshPacket &mp)
{
    if (mp.hop_start < mp.hop_limit)
        return;
    uint8_t hops = mp.hop_start - mp.hop_limit;
    for (auto &e : peerHops)
        if (e.node == mp.from) {
            e.hops = hops;
            return;
        }
    peerHops[peerHopsNext] = {mp.from, hops};
    peerHopsNext = (peerHopsNext + 1) % (sizeof(peerHops) / sizeof(peerHops[0]));
}

int LoraOtaModule::hopsTo(NodeNum peer) const
{
    for (const auto &e : peerHops)
        if (e.node == peer && peer)
            return e.hops;
    return -1; // unknown: the node's default hop limit
}

bool LoraOtaModule::isLocal(NodeNum n)
{
    return n == 0 || n == nodeDB->getNodeNum();
}

bool LoraOtaModule::isAdminCommand(const meshtastic_MeshPacket &mp) const
{
    if (mp.from == 0) // an attached client, trusted as AdminModule trusts it; the image still needs an admin signature
        return !config.security.is_managed;
    if (!mp.pki_encrypted || mp.public_key.size != 32)
        return false;
    for (pb_size_t i = 0; i < config.security.admin_key_count; i++) {
        const auto &k = config.security.admin_key[i];
        if (k.size == 32 && memcmp(k.bytes, mp.public_key.bytes, 32) == 0)
            return true;
    }
    return false;
}

void LoraOtaModule::sendStatus(NodeNum to, uint8_t channel, NodeNum via, int8_t viaSnrQ)
{
    uint8_t b[ota_common::kFrameHeaderLen + STATUS_LEN] = {0};
    OtaFrameHeader h{static_cast<OtaFrameType>(LoraOtaExtFrame::Status), sessionId, 0, 0, 0};
    ota_common::frame_header_pack(h, b);
    uint8_t *p = b + ota_common::kFrameHeaderLen;
    const ota_common::Manifest &m = staging.manifest();
    p[0] = STATUS_VERSION;
    p[1] = static_cast<uint8_t>(phase);
    p[2] = static_cast<uint8_t>(staging.state());
    p[3] = lastReject;
    putLe16(p + 4, staging.persistedCount());
    putLe16(p + 6, staging.hasManifest() ? m.block_count : 0);
    putLe32(p + 8, imageEnd());
    putLe32(p + 12, APP_FLASH_END); // the fork reports its staging meta page here; the image may grow up to this
    loadAdminKeys();                // keys may have changed via admin since boot
    p[16] = verifier.key_count();
    p[17] = config.security.admin_key_count;
    p[18] = static_cast<uint8_t>(relay.state);
    p[19] = relay.targetPhase;
    putLe32(p + 20, relay.target);
    if (staging.hasManifest())
        memcpy(p + 24, m.output_sha256, 8);
    strncpy(reinterpret_cast<char *>(p + 32), optstr(APP_ENV), 32);
    strncpy(reinterpret_cast<char *>(p + 64), optstr(APP_VERSION), 48);
    putLe32(p + 112, appStart());           // lets the panel check that a package fits before sending it
    putLe32(p + 116, via);                  // node whose 0-hop Query we answer (a remote neighbour query), else 0
    p[120] = static_cast<uint8_t>(viaSnrQ); // SNR of that Query here, dB * 4
    auto sat8 = [](uint16_t v) { return static_cast<uint8_t>(v > 255 ? 255 : v); };
    p[121] = sat8(keyRestores);          // peer keys put back into the node database (since boot)
    p[122] = sat8(relay.nodeInfoPushes); // our NodeInfo sent to a silent relay target
    p[123] = sat8(relay.resumes);        // relay target answered again after going silent
    p[124] = sat8(rxResumes);            // receive sessions resumed from flash (since boot)
    sendTo(to, channel, b, sizeof(b), false);
}

void LoraOtaModule::handleQuery(const meshtastic_MeshPacket &mp, const uint8_t *p, size_t n)
{
    NodeNum to = mp.from, via = 0;
    int8_t snrQ = 0;
    if (n >= 4) { // relayed neighbour query: answer the node that asked for it, say whose broadcast we heard
        NodeNum replyTo = (NodeNum)p[0] | (NodeNum)p[1] << 8 | (NodeNum)p[2] << 16 | (NodeNum)p[3] << 24;
        if (replyTo && replyTo != nodeDB->getNodeNum()) {
            to = replyTo;
            via = mp.from;
            float q = mp.rx_snr * 4;
            snrQ = static_cast<int8_t>(q > 127 ? 127 : q < -128 ? -128 : q);
            requestKey(to, mp.channel);
        }
    }
    if (!isBroadcast(mp.to)) {
        sendStatus(to, mp.channel, via, snrQ);
        return;
    }
    pendingStatus = {to, mp.channel, via, snrQ, millis(), (uint32_t)random(STATUS_JITTER_MIN_MS, STATUS_JITTER_MAX_MS)};
    setIntervalFromNow(pendingStatus.delayMs);
}

void LoraOtaModule::handleQueryNeighbors(const meshtastic_MeshPacket &mp, const uint8_t *p, size_t n)
{
    if (!isAdminCommand(mp)) {
        LOG_WARN("LoRa OTA: QueryNeighbors from 0x%08x refused (not an admin key over PKI)", mp.from);
        return;
    }
    if (lastNeighborQueryMs && Throttle::isWithinTimespanMs(lastNeighborQueryMs, NEIGHBOR_QUERY_INTERVAL_MS))
        return;
    lastNeighborQueryMs = millis();
    NodeNum replyTo = n >= 4 ? (NodeNum)p[0] | (NodeNum)p[1] << 8 | (NodeNum)p[2] << 16 | (NodeNum)p[3] << 24 : mp.from;
    uint8_t f[ota_common::kFrameHeaderLen + 4];
    OtaFrameHeader h{static_cast<OtaFrameType>(LoraOtaExtFrame::Query), 0, 0, 0, 0};
    ota_common::frame_header_pack(h, f);
    putLe32(f + ota_common::kFrameHeaderLen, replyTo);
    LOG_INFO("LoRa OTA: neighbour query for 0x%08x", replyTo);
    sendTo(NODENUM_BROADCAST, mp.channel, f, sizeof(f), true);
}

void LoraOtaModule::startSession(const meshtastic_MeshPacket &mp, uint8_t session)
{
    loadAdminKeys();
    rx.reset();
    seeder = mp.from;
    seederChannel = mp.channel;
    sessionId = session;
    lastReject = 0;
    frameGapMs = GAP_INITIAL_MS;
    rxDutyPermille = RX_DUTY_DEFAULT_PERMILLE; // the Start being handled may set it
    reqFromMs = reqAirMs = 0;
    pendingReqLen = 0;
    unansweredPolls = 0;
    rx.reset(new ota_common::OtaReceiver(staging, *this, session, &verifier));
    staging.attach(rx.get());
    phase = Phase::Receiving;
    if (staging.state() == StagingState::Receiving && staging.persistedCount() > 0 && rxResumes < UINT16_MAX)
        rxResumes++;
    rxKey.reset(mp.from);
    rxKey.from(mp);
    LOG_INFO("LoRa OTA: session 0x%x from 0x%08x (%u admin keys)", session, seeder, (unsigned)verifier.key_count());
}

void LoraOtaModule::endSession()
{
    staging.detach();
    rx.reset();
    rxKey = lora_ota::KeyGuard{};
    if (phase == Phase::Receiving)
        phase = Phase::Idle;
}

void LoraOtaModule::captureManifest(const OtaFrameHeader &h, const uint8_t *p, size_t n)
{
    // OtaReceiver keeps only the manifest; the signature is needed to re-seed this image later.
    if (h.total != sizeof(manifestBuf) || h.off != manifestFill || h.off + n > sizeof(manifestBuf)) {
        if (h.off == 0 && h.total == sizeof(manifestBuf) && n <= sizeof(manifestBuf)) {
            manifestFill = 0;
        } else {
            return;
        }
    }
    memcpy(manifestBuf + manifestFill, p, n);
    manifestFill += n;
}

void LoraOtaModule::afterFrame()
{
    if (rx->manifest_ready() && manifestFill == sizeof(manifestBuf) &&
        memcmp(manifestBuf, &rx->manifest(), sizeof(ota_common::Manifest)) == 0)
        staging.setSignature(manifestBuf + sizeof(ota_common::Manifest));
    if (staging.rejected() != Reject::None) {
        lastReject = static_cast<uint8_t>(staging.rejected());
        LOG_WARN("LoRa OTA: manifest rejected (%u)", lastReject);
        sendSimple(seeder, seederChannel, static_cast<uint8_t>(OtaFrameType::Abort), sessionId, 0, true);
        endSession();
        return;
    }
    if (rx->aborted()) {
        LOG_WARN("LoRa OTA: session aborted (bad signature or geometry)");
        lastReject = static_cast<uint8_t>(Reject::BadSignature);
        sendSimple(seeder, seederChannel, static_cast<uint8_t>(OtaFrameType::Abort), sessionId, 0, true);
        endSession();
        return;
    }
    if (rx->complete()) {
        // Every block passed its merkle proof; the installer checks the decompressed image before it erases anything.
        LOG_INFO("LoRa OTA: all %u blocks received, image ready", (unsigned)rx->blocks_total());
        NodeNum to = seeder;
        uint8_t channel = seederChannel;
        endSession();
        phase = Phase::Ready;
        sendStatus(to, channel);
    }
}

ProcessMessage LoraOtaModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    // from == 0: a client attached over USB, BLE or TCP. It may act as the seeder (bin/lora-ota.py load), which is how
    // the first image gets into a mesh. As in AdminModule, callModules() has to vouch for the origin.
    const bool local = mp.from == 0;
    if (local ? !(currentRequest == &mp && currentRequestSource == RX_SRC_USER) : isFromUs(&mp))
        return ProcessMessage::STOP;
    OtaFrameHeader h;
    const uint8_t *data = mp.decoded.payload.bytes;
    size_t len = mp.decoded.payload.size;
    if (!ota_common::frame_header_unpack(data, len, h))
        return ProcessMessage::STOP;
    const uint8_t *body = data + ota_common::kFrameHeaderLen;
    size_t bodyLen = len - ota_common::kFrameHeaderLen;
    uint8_t type = static_cast<uint8_t>(h.type);
    if (!local) {
        noteHops(mp);
        requestKey(mp.from, mp.channel);
    }

    if (type == static_cast<uint8_t>(LoraOtaExtFrame::Query)) {
        handleQuery(mp, body, bodyLen);
        return ProcessMessage::STOP;
    }
    if (type == static_cast<uint8_t>(LoraOtaExtFrame::QueryNeighbors)) {
        handleQueryNeighbors(mp, body, bodyLen);
        return ProcessMessage::STOP;
    }
    if (type == static_cast<uint8_t>(LoraOtaExtFrame::SeedTo)) {
        handleSeedTo(mp, body, bodyLen);
        return ProcessMessage::STOP;
    }
    if (type == static_cast<uint8_t>(LoraOtaExtFrame::Activate)) {
        handleActivate(mp, body, bodyLen);
        return ProcessMessage::STOP;
    }
    if (relayActive() && mp.from == relay.target) {
        relayKey.from(mp);
        relay.frame(h, body, bodyLen);
        return ProcessMessage::STOP;
    }

    bool sessionLive = rx && Throttle::isWithinTimespanMs(lastFrameMs, SESSION_IDLE_MS);
    if (h.type == OtaFrameType::Start) {
        if (relayActive() || phase == Phase::Installing)
            return ProcessMessage::STOP; // the staged image is in use
        if (sessionLive && mp.from != seeder && !local)
            return ProcessMessage::STOP; // busy with another seeder (an attached client takes over)
        if (!rx || mp.from != seeder || h.session != sessionId) {
            startSession(mp, h.session);
            manifestFill = 0;
        }
    }
    if (!rx || mp.from != seeder)
        return ProcessMessage::STOP;
    rxKey.from(mp);

    uint32_t now = millis();
    uint32_t gap = now - lastFrameMs;
    if (gap < POLL_MAX_MS) // learn the seeder's frame pacing; a lost fragment is re-requested after a few gaps
        frameGapMs = (frameGapMs * 4 + gap) / 5;
    lastFrameMs = lastPollMs = now;
    if (h.type == OtaFrameType::Manifest)
        captureManifest(h, body, bodyLen);
    if (h.type == OtaFrameType::Start) {
        uint16_t d = bodyLen >= 13 ? body[12] : RX_DUTY_DEFAULT_PERMILLE;
        rxDutyPermille = d < RX_DUTY_MIN_PERMILLE ? RX_DUTY_MIN_PERMILLE : d > RX_DUTY_MAX_PERMILLE ? RX_DUTY_MAX_PERMILLE : d;
    }
    if (!local)
        reqAirMs += frameAirMs(len); // the seeder's airtime counts against our share
    unansweredPolls = 0;
    rx->on_frame(data, len);
    afterFrame();
    return ProcessMessage::STOP;
}

void LoraOtaModule::handleActivate(const meshtastic_MeshPacket &mp, const uint8_t *p, size_t n)
{
    const ota_common::Manifest &m = staging.manifest();
    bool ready = phase != Phase::Installing && !rx && !relayActive() && staging.state() == StagingState::Ready;
    bool imageMatches = n >= 32 && staging.hasManifest() && memcmp(p, m.output_sha256, 32) == 0;
    bool authorized = isAdminCommand(mp);
    if (!authorized && n >= 32 + 64) {
        uint8_t msg[sizeof(ACTIVATE_TAG) - 1 + 32];
        memcpy(msg, ACTIVATE_TAG, sizeof(ACTIVATE_TAG) - 1);
        memcpy(msg + sizeof(ACTIVATE_TAG) - 1, p, 32);
        loadAdminKeys();
        authorized = verifier.verify(msg, sizeof(msg), p + 32, 64);
    }
    if (!ready || !imageMatches || !authorized) {
        LOG_WARN("LoRa OTA: Activate from 0x%08x refused (ready=%d image=%d auth=%d)", mp.from, ready, imageMatches, authorized);
        sendStatus(mp.from, mp.channel);
        return;
    }
    LOG_INFO("LoRa OTA: installing staged image on reboot (requested by 0x%08x)", mp.from);
    phase = Phase::Installing;
    sendStatus(mp.from, mp.channel);
    installNow(INSTALL_REBOOT_DELAY_MS);
}

void LoraOtaModule::installNow(uint32_t rebootDelayMs)
{
    phase = Phase::Installing;
    requestInstall();
    rebootAtMsec = Time::timerEndsAtMillis(rebootDelayMs);
}

bool LoraOtaModule::relayActive() const
{
    return relay.active();
}

void LoraOtaModule::handleSeedTo(const meshtastic_MeshPacket &mp, const uint8_t *p, size_t n)
{
    NodeNum target = n >= 4 ? (NodeNum)p[0] | (NodeNum)p[1] << 8 | (NodeNum)p[2] << 16 | (NodeNum)p[3] << 24 : 0;
    uint8_t channel = n >= 5 ? p[4] : 0;
    RelayState refusal = RelayState::Idle;
    if (!isAdminCommand(mp))
        refusal = RelayState::Denied;
    else if (target == 0) {
        if (relayActive())
            relay.finish(RelayState::Cancelled);
        return;
    } else if (relayActive() && target == relay.target) {
        relayCtl.commander = getFrom(&mp);
        relayCtl.commanderChannel = mp.channel;
        relayReport(true);
        return;
    }
    if (refusal == RelayState::Idle)
        refusal = beginRelay(target, channel, RELAY_DUTY_PERMILLE);
    if (refusal != RelayState::Starting) {
        LOG_WARN("LoRa OTA: SeedTo 0x%08x from 0x%08x refused (%u)", target, mp.from, (unsigned)refusal);
        sendSeedReport(mp.from, mp.channel, target, refusal, 0xFF, 0, 0, 0, 0);
        return;
    }
    relayCtl.commander = getFrom(&mp); // our own number for an attached client: 0 means nobody to report to
    relayCtl.commanderChannel = mp.channel;
    LOG_INFO("LoRa OTA: seeding staged image to 0x%08x for 0x%08x", target, mp.from);
    relayReport(true);
}

RelayState LoraOtaModule::beginRelay(NodeNum target, uint8_t channel, uint8_t dutyPermille)
{
    if (relayActive() || rx || phase == Phase::Installing)
        return RelayState::Busy;
    if (!staging.seedable() || target == 0 || target == nodeDB->getNodeNum())
        return RelayState::NoImage;
    relayCtl = RelayCtl{};
    if (!relay.begin(target, channel, dutyPermille, &stagingSource))
        return RelayState::NoImage;
    relayKey.reset(target);
    setIntervalFromNow(0);
    return RelayState::Starting;
}

bool LoraOtaModule::StagingSource::read(uint32_t off, uint8_t *buf, size_t len)
{
    return st_.readPayload(off, buf, len);
}

void LoraOtaModule::seedSend(NodeNum to, uint8_t channel, const uint8_t *data, size_t len)
{
    sendTo(to, channel, data, len, true);
}

bool LoraOtaModule::seedPushNodeInfo(NodeNum to, uint8_t channel)
{
#if !MESHTASTIC_EXCLUDE_PKI
    return nodeInfoModule && nodeInfoModule->sendOurNodeInfo(to, true, channel, true);
#else
    (void)to;
    (void)channel;
    return false;
#endif
}

void LoraOtaModule::seedFinished(RelayState s)
{
    LOG_INFO("LoRa OTA: seeding 0x%08x ended: %s %u/%u", relay.target, relayStateName(s), relay.ackedCount, relay.total());
    relayReport(true);
}

void LoraOtaModule::sendSeedReport(NodeNum to, uint8_t channel, NodeNum target, RelayState state, uint8_t targetPhase,
                                   uint16_t acked, uint16_t total, uint8_t reject, uint8_t session)
{
    uint8_t f[ota_common::kFrameHeaderLen + 12];
    OtaFrameHeader h{static_cast<OtaFrameType>(LoraOtaExtFrame::SeedReport), session, 0, 0, 0};
    ota_common::frame_header_pack(h, f);
    uint8_t *b = f + ota_common::kFrameHeaderLen;
    putLe32(b, target);
    b[4] = static_cast<uint8_t>(state);
    b[5] = targetPhase;
    putLe16(b + 6, acked);
    putLe16(b + 8, total);
    b[10] = reject;
    b[11] = 0;
    sendTo(to, channel, f, sizeof(f), false);
}

void LoraOtaModule::relayReport(bool force)
{
    if (!relayCtl.commander)
        return;
    const uint16_t total = relay.total();
    uint8_t decile = total ? (uint8_t)(relay.ackedCount * 10 / total) : 0;
    if (!force && decile == relayCtl.lastReportDecile)
        return; // at most ~10 progress reports per session over the multi-hop path
    relayCtl.lastReportDecile = decile;
    sendSeedReport(relayCtl.commander, relayCtl.commanderChannel, relay.target, relay.state, relay.targetPhase, relay.ackedCount,
                   total, relay.targetReject, relay.session);
}

int32_t LoraOtaModule::runOnce()
{
    if (pendingStatus.to && !Throttle::isWithinTimespanMs(pendingStatus.setMs, pendingStatus.delayMs)) {
        PendingStatus s = pendingStatus;
        pendingStatus.to = 0;
        sendStatus(s.to, s.channel, s.via, s.viaSnrQ);
    }
    if (rx && rxKey.keep() && keyRestores < UINT16_MAX)
        keyRestores++;
    if (relayActive() && relayKey.keep() && keyRestores < UINT16_MAX)
        keyRestores++;
    relay.tick();
    if (rx) {
        if (Throttle::hasElapsed(lastFrameMs, SESSION_IDLE_MS)) {
            LOG_INFO("LoRa OTA: session idle, progress kept (%u/%u)", (unsigned)rx->blocks_have(), (unsigned)rx->blocks_total());
            endSession();
        } else if (pendingReqLen && !requestWaitMs()) {
            sendRequestNow(pendingReq, pendingReqLen);
        } else {
            // A poll left unanswered (seeder silent or out of airtime) doubles the interval, up to a minute.
            uint32_t interval = std::min(POLL_MAX_MS, std::max(POLL_MIN_MS, 4 * frameGapMs))
                                << std::min<uint8_t>(unansweredPolls, 5);
            if (!pendingReqLen && Throttle::hasElapsed(lastPollMs, std::min(interval, POLL_BACKOFF_MAX_MS))) {
                lastPollMs = millis();
                if (unansweredPolls < 255)
                    unansweredPolls++;
                rx->poll();
            }
        }
    }
    if (!rx && !relayActive())
        xflash::sleep(); // no transfer either way: deep power-down until the next access
    return 1000;
}

#endif
