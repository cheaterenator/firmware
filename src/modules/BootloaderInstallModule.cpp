#include "BootloaderInstallModule.h"
#ifdef GDFU_BOOTLOADER
#include "BootloaderCommand.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "RoutingModule.h"
#include "UptimeClock.h"
#include "main.h"
#include "mesh/AdminKeys.h"
#include "platform/nrf52/gdfu/GDFUInstaller.h"
#include "power/PowerHAL.h"

/// Leaves time for the answer and its retransmissions on slow presets.
static constexpr uint32_t INSTALL_DELAY_MS = 20 * 1000;

bool BootloaderInstallModule::requested = false;

ProcessMessage BootloaderInstallModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    const BootloaderCommand command = parseBootloaderCommand(mp.decoded.payload.bytes, mp.decoded.payload.size);
    if (command == BootloaderCommand::None)
        return ProcessMessage::CONTINUE;

    // For a remote packet the router sets pki_encrypted and public_key itself, after decrypting with that key
    if (isFromUs(&mp) || !mp.pki_encrypted || !AdminKeys::isAuthorized(mp.public_key.bytes)) {
        LOG_WARN("Ignore bootloader command from 0x%08x: not a PKI message from an admin", mp.from);
        return ProcessMessage::CONTINUE;
    }

    char installed[32], embedded[32], text[128];
    const char *problem = gdfuInstallCheck(installed, embedded, sizeof(installed));
    if (!problem && !powerHAL_isPowerLevelSafe())
        problem = "battery too low";

    if (problem) {
        snprintf(text, sizeof(text), "Bootloader %s, not installing %s: %s", installed, embedded, problem);
    } else if (command == BootloaderCommand::Check) {
        snprintf(text, sizeof(text), "Bootloader %s -> %s. To install, send: bootloader install yes", installed, embedded);
    } else {
        snprintf(text, sizeof(text), "OK, installing bootloader %s. Back in about 1 min", embedded);
        requested = true;
        rebootAtMsec = Time::timerEndsAtMillis(INSTALL_DELAY_MS);
    }
    LOG_INFO("%s", text);
    reply(mp, text);
    return ProcessMessage::CONTINUE;
}

void BootloaderInstallModule::reply(const meshtastic_MeshPacket &request, const char *text)
{
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p)
        return;
    p->to = getFrom(&request);
    p->channel = request.channel;
    p->hop_limit = routingModule->getHopLimitForResponse(request);
    p->want_ack = true;
    p->pki_encrypted = true; // never fall back to the channel key
    p->decoded.payload.size = strlen(text);
    memcpy(p->decoded.payload.bytes, text, p->decoded.payload.size);
    service->sendToMesh(p);
}

void BootloaderInstallModule::installIfRequested()
{
    if (requested && powerHAL_isPowerLevelSafe())
        gdfuInstall();
}
#endif // GDFU_BOOTLOADER
