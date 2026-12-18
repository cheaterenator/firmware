# Changelog (cheaterenator/firmware fork)

Fork-specific changes on top of upstream Meshtastic. Upstream release notes live in `debian/changelog`.

## 2026-12-19

### Added

- Shared `[esp32_eco]` build flags in `variants/esp32/esp32.ini` for classic ESP32 boards without PSRAM: 70 nodes, no environment
  DB, MQTT proxy pool 4 slots (about 11 KB back, plus whatever the env's own dedup history setting saves).
- `-eco` envs built on it: `tlora-v2-1-1_6-eco` (also no GPS driver), `nano-g1-eco`, `tbeam0_7-eco` and `heltec-v2_0-eco`
  (GPS kept). All four use a 100-record dedup history (-3.3 KB). `heltec-v2_1-eco` now uses the shared flags too and keeps its
  48-record history.

## 2026-12-18

### Fixed

- TCP API heap guards (client admission, debug log queue) and the NodeDB `isFull()`/`isHalfEmpty()` low-memory checks now use
  the new `MemGet::getFreeByteHeap()`. On classic ESP32 `getFreeHeap()` also counts ~40 KB of IRAM that only takes 32-bit
  accesses. The guards therefore passed while lwIP had no buffers left, and a TCP client stalled after `want_config` with
  `NetworkClient write() errno 11`. Other targets are unchanged.

### Added

- `heltec-v2_1-eco` env: 70 nodes, no environment DB, no GPS driver, MQTT proxy pool 4 slots, dedup history 48 records.

- `tbeam-psram` env (T-Beam v1.x with the on-module PSRAM enabled). Without PSRAM, `tbeam` has about 44 KB of byte-addressable
  heap left before NimBLE starts and about 3 KB after it. Any client (BLE or USB) asking for config then runs out of memory
  and the node aborts and reboots. With PSRAM the same T-Beam v1.1 has 143 KB free at the end of setup and 104 KB after three
  back-to-back full config downloads (58 nodes). `tbeam` stays as is for v0.7 boards, which have no PSRAM.
