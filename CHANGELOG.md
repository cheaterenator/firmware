# Changelog (cheaterenator/firmware fork, branch `gdfu-2.8.4`)

Changes on top of the official Meshtastic 2.8.4 (`v2.8.4.24904d0`). Upstream release notes live in `debian/changelog`.

## 2026-12-26

### Added

- The firmware can replace the bootloader with [GDFU Bootloader](https://github.com/jbrazio/gdfu-bootloader) 2026.12.3-mt1
  (868 MHz), which takes firmware updates over GFSK radio. Envs `rak4631-gdfu`, `seeed_xiao_nrf52840_kit-gdfu` and
  `nrf52_promicro_diy_tcxo-gdfu`. Firmware and settings stay in place.
  - `bootloader install` answers with the installed and the embedded version, `bootloader install yes` installs. Both are
    direct messages, accepted only when PKI encrypted and sent by a node whose key is in `security.admin_key`.
  - Refused when that version is already installed, the image is damaged, the flash layout is unknown or the supply voltage
    is too low.
  - Afterwards the usual remote DFU command (`meshtastic --enter-dfu`) starts radio DFU, and updates over Bluetooth no
    longer work.
  - The ProMicro env supports SX126x radios only: the image does not fit next to the LR11x0, LR2021 and SX127x drivers.
  - The XIAO env has one image for the XIAO and the XIAO Sense, so a plain XIAO calls itself Sense in the UF2 drive.
  - Checked in an emulator with Nordic's own MBR code, not yet on hardware.
