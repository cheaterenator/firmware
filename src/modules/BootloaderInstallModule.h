#pragma once
#include "configuration.h"
#ifdef GDFU_BOOTLOADER
#include "SinglePortModule.h"

/**
 * Installs the GDFU bootloader embedded in this firmware on request of an admin.
 *
 * Takes the text messages "bootloader install" (shows the versions) and "bootloader install yes", only as a PKI encrypted
 * DM from a node whose key is in security.admin_key.
 */
class BootloaderInstallModule : public SinglePortModule
{
  public:
    BootloaderInstallModule() : SinglePortModule("bootloader", meshtastic_PortNum_TEXT_MESSAGE_APP) {}

    /// Called by Power::reboot() as its last step; does nothing unless an install was requested.
    static void installIfRequested();

  protected:
    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;

  private:
    static bool requested;
    void reply(const meshtastic_MeshPacket &request, const char *text);
};
#endif // GDFU_BOOTLOADER
