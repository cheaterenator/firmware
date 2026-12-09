#pragma once
#include "concurrency/OSThread.h"
#include "mesh/generated/meshtastic/ondemand.pb.h"

/**
 * fw+ noise monitor (OnDemand REQUEST_NOISE_MONITOR): while the locally-attached client keeps asking for it,
 * reads the channel's RSSI every few milliseconds and hands the readings to that client in batches
 * (RESPONSE_NOISE_SAMPLES), never to the mesh. Created on the first request; idle (disabled) otherwise.
 */
class NoiseMonitor : private concurrency::OSThread
{
  public:
    NoiseMonitor();

    /** A REQUEST_NOISE_MONITOR from the local client: starts, keeps up or stops the monitor. */
    void request(const meshtastic_NoiseMonitorConfig &cfg);

  protected:
    int32_t runOnce() override;

  private:
    void stop();
    void sample();
    void flush();
    void resetBatch();
    static void sendToClient(const meshtastic_NoiseSamples &samples);

    bool running = false;
    uint32_t intervalMs = 0;
    uint32_t lastRequestMs = 0;
    uint32_t lastFlushMs = 0;
    uint32_t taken = 0; // readings taken since the start, numbers the batches (first_seq)
    meshtastic_NoiseSamples batch = meshtastic_NoiseSamples_init_zero;
};
