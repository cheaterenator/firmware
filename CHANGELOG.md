# Changelog (cheaterenator/firmware fork)

Fork-specific changes on top of upstream Meshtastic. Upstream release notes live in `debian/changelog`.

## 2026-12-18

### Added

- `tbeam-psram` env (T-Beam v1.x with the on-module PSRAM enabled). Without PSRAM, `tbeam` has about 44 KB of byte-addressable
  heap left before NimBLE starts and about 3 KB after it. Any client (BLE or USB) asking for config then runs out of memory
  and the node aborts and reboots. With PSRAM the same T-Beam v1.1 has 143 KB free at the end of setup and 104 KB after three
  back-to-back full config downloads (58 nodes). `tbeam` stays as is for v0.7 boards, which have no PSRAM.
