#include "NoiseMonitor.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "RadioLibInterface.h"
#include "Router.h"
#include "Throttle.h"
#include "UptimeClock.h"
#include "mesh/mesh-pb-constants.h"
#include "modules/OnDemandModule.h"
#include <algorithm>

namespace
{
constexpr uint32_t DEFAULT_INTERVAL_MS = 25;
constexpr uint32_t MIN_INTERVAL_MS = 10;
constexpr uint32_t MAX_INTERVAL_MS = 1000;
constexpr uint32_t KEEPALIVE_MS = 10 * 1000; // stops this long after the client's last request
constexpr uint32_t FLUSH_MS = 250;           // a batch goes out at least this often
constexpr pb_size_t BATCH_MAX = sizeof(meshtastic_NoiseSamples::rssi) / sizeof(meshtastic_NoiseSamples::rssi[0]);
} // namespace

NoiseMonitor::NoiseMonitor() : concurrency::OSThread("NoiseMonitor")
{
    disable();
}

void NoiseMonitor::request(const meshtastic_NoiseMonitorConfig &cfg)
{
    if (!cfg.enabled) {
        stop();
        return;
    }
    if (!RadioLibInterface::instance) {
        // Nothing to sample (simulator, no radio): say so once, with interval_ms 0
        sendToClient(meshtastic_NoiseSamples_init_zero);
        return;
    }
    const uint32_t interval =
        std::min(std::max(cfg.interval_ms ? cfg.interval_ms : DEFAULT_INTERVAL_MS, MIN_INTERVAL_MS), MAX_INTERVAL_MS);
    lastRequestMs = Time::getMillis();
    if (running && interval == intervalMs)
        return; // a keep-alive
    if (running) {
        flush(); // what was read at the old pace goes out first
    } else {
        running = true;
        taken = 0;
        resetBatch();
        lastFlushMs = Time::getMillis();
        LOG_INFO("NoiseMonitor: start, %u ms", interval);
    }
    intervalMs = interval;
    enabled = true;
    setIntervalFromNow(0);
}

void NoiseMonitor::stop()
{
    if (!running)
        return;
    flush();
    running = false;
    LOG_INFO("NoiseMonitor: stop after %u readings", taken);
}

int32_t NoiseMonitor::runOnce()
{
    if (!running)
        return disable();
    if (!Throttle::isWithinTimespanMs(lastRequestMs, KEEPALIVE_MS)) {
        LOG_INFO("NoiseMonitor: no request for %u s", KEEPALIVE_MS / 1000);
        stop();
        return disable();
    }
    sample();
    if (batch.rssi_count >= BATCH_MAX || !Throttle::isWithinTimespanMs(lastFlushMs, FLUSH_MS))
        flush();
    return intervalMs;
}

void NoiseMonitor::sample()
{
    RadioLibInterface *radio = RadioLibInterface::instance;
    int16_t rssi = 0;
    bool busy = false;
    if (!radio || !radio->sampleRssiNow(rssi, busy)) {
        batch.skipped++;
        return;
    }
    if (busy)
        batch.busy_mask |= 1ULL << batch.rssi_count;
    batch.rssi[batch.rssi_count++] = (int8_t)std::min<int16_t>(std::max<int16_t>(rssi, INT8_MIN), INT8_MAX);
    taken++;
}

void NoiseMonitor::flush()
{
    lastFlushMs = Time::getMillis();
    if (batch.rssi_count == 0 && batch.skipped == 0)
        return;
    batch.interval_ms = intervalMs;
    sendToClient(batch);
    resetBatch();
}

void NoiseMonitor::resetBatch()
{
    batch = meshtastic_NoiseSamples_init_zero;
    batch.first_seq = taken;
}

void NoiseMonitor::sendToClient(const meshtastic_NoiseSamples &samples)
{
    // Leave the queue to mesh traffic when it fills: the client sees the lost batch as a first_seq jump
    if (!service->hasToPhoneRoomForTelemetry())
        return;
    meshtastic_OnDemand onDemand = meshtastic_OnDemand_init_zero;
    onDemand.which_variant = meshtastic_OnDemand_response_tag;
    onDemand.variant.response.response_type = meshtastic_OnDemandType_RESPONSE_NOISE_SAMPLES;
    onDemand.variant.response.which_response_data = meshtastic_OnDemandResponse_noise_samples_tag;
    onDemand.variant.response.response_data.noise_samples = samples;

    meshtastic_MeshPacket *p = router->allocForSending();
    if (!p)
        return;
    p->to = nodeDB->getNodeNum();
    p->decoded.portnum = meshtastic_PortNum_FWPLUS_APP;
    p->decoded.payload.size =
        pb_encode_to_bytes(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_OnDemand_msg, &onDemand);
    if (p->decoded.payload.size == 0) {
        packetPool.release(p);
        return;
    }
    service->sendToPhone(p);
}
