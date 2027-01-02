# Changelog (cheaterenator/firmware fork)

Fork-specific changes on top of upstream Meshtastic. Upstream release notes live in `debian/changelog`.

## 2027-01-02

### Added

- `Fork Release Linux` workflow (manual only): builds `meshtasticd` for `native` and `native-tft` and attaches it to a Release
  of this fork. Default is arm64 for Raspberry Pi, on Debian trixie (Raspberry Pi OS 13) and bookworm (Raspberry Pi OS 12);
  amd64 is optional. Each package lists the runtime libraries it needs in `apt-packages.txt`.

### Fixed

- `Fork Release Windows` asks for the MSI again. Upstream made it opt-in (`build_msi`), so the release job had no installer to
  download.

### Changed

- Merged upstream `develop` up to 2a21e6da4 (21 commits since 30ff12ee1). No conflicts, all fork changes are kept. What it
  brings:
  - LR11x0: a damaged frame could make the chip read every later frame 4 bytes early until it was reset. The firmware now
    restarts RX or resets the chip, and no longer wipes the next frame while reading the current one. Frames addressed to node
    0 are dropped on every radio.
  - MQTT downlink: a packet is accepted only if the channel it actually decodes on has downlink enabled. Before, only the
    channel named in the topic was checked.
  - Key verification with a node whose key is not known yet has one more step: the other side confirms the security number
    before the final prompt. An older node can no longer start such a first verification with an updated one; the other way
    round still works.
  - nRF52: builds use GCC 14, and packets over 240 bytes are encrypted in software instead of by the CC310.
  - On boards with a raised cutoff a deeply discharged battery no longer reads as absent, so the low-battery shutdown works.
  - Retransmissions no longer touch a pending record that the send itself has freed.
  - Web server: file requests stay inside the web root and node names are escaped. The bundled web client is 2.8.3.
  - Local ESP32 builds lock each other out (`extra_scripts/build_guard.py`), so two checkouts can no longer mix framework libs.
  - MeshPager X2 fixes (barometer, compass, battery curve, keys), +8 dBm BLE on the MeshTracker X1, no web server on the
    Cardputer ADV.

## 2026-12-27

### Changed

- Merged upstream `develop` up to 30ff12ee1 (12 commits since 069a8b4ca). All fork changes are kept. What it brings:
  - LR2021: frames whose RX FIFO holds fewer bytes than the chip reports are dropped instead of being read as filler.
  - Meshnology W15 drives the LR2021 TCXO at 2.2 V. Wio Tracker L1 Pro 1W caps the SX1262 drive at 12 dBm (more can damage the
    PA) and has a corrected PA gain table.
  - Trackball and joystick directions repeat and roll over properly, games pause when another frame or a banner takes the
    input, and they fit 128x128 screens. The position screen hides fix age and heading when the position is fixed.
  - `meshtasticd` has a `Virtual` display panel for BaseUI without hardware (`variants/native/portduino/VIRTUAL_DISPLAY.md`),
    with `native-baseui-*` envs for the different screen classes. They sit next to the fork's `native-openwrt` and `native-json`.
- `native-windows-tft` and `native-windows-mui` set `MESHTASTIC_USE_SDL=1`. Upstream now builds the SDL panel only with that
  flag, and without it the BaseUI window would be missing.

### Fixed

- Transmit power on boards with an external PA: `limitPower()` starts from the configured power again, so re-initializing the
  radio chip no longer subtracts the PA gain a second time. Upstream fixed this in #11782 and the fork had lost it. A very low
  `tx_power` also no longer wraps around to full drive (upstream #12833).

## 2026-12-23

### Added (experimental, only in env `seeed_xiao_nrf52840_kit-ota`)

- LoRa OTA for the Seeed Xiao nRF52840 kit, env `seeed_xiao_nrf52840_kit-ota`: a signed, LZMA2-compressed firmware image
  is received over LoRa from a direct neighbor, staged in the on-board 2 MB QSPI flash and installed at boot after its
  SHA-256 is checked. The full firmware stays, except for the OLED emoji bitmaps (`EXCLUDE_EMOJI`, 7 KB), without which
  only 0.5 KB of flash was left. Port of formiification/firmware's LoRaOTA.
- `bin/lora-ota.py` builds and signs packages from a `.uf2`, loads them into the attached node over USB or TCP (resumes
  after an interruption), and starts the install or the relay to a neighbor. The node takes a package only when one of its
  `security.admin_key` entries signed it.
- An attached client can act as the seeder: its frames get the same signature and merkle checks as frames off the air,
  and the answers go to the client only, never on air. On a managed node (`security.is_managed`) a local client cannot
  start an install or a relay.
- Checked on a Xiao nRF52840 kit: a full 450 KB package loaded over USB in about 6 minutes, an interrupted load resumed
  where it stopped, and the image installed at boot; the node was back 36 s later on the new version. The Seeed bootloader
  accepts it. A package signed by a key that is not an admin key is refused.
- The install goes on by itself after a power cut. The running firmware first unpacks the image into the spare part of the
  QSPI flash and checks it there; then a 1 KB program takes the first page of the application, copies the image in, and
  replaces itself last. If the power fails, the stock bootloader starts that program again and it carries on, however many
  times it takes. It also waits while the supply is under 2.7 V. What is left is about 0.2 s in all, when that first page is
  being replaced: a cut there still leaves the node waiting for a `.uf2` on USB, and may need a double tap on reset.
  Before, any cut in the 25 s of writing did that (checked on the Xiao by pulling the plug). An install now takes about
  45 s instead of 36. The protection is there for updates started from a firmware that already has it. Checked on the
  Xiao by pulling the plug three times during one install: it came back on the new version 14 s after the last time, with no
  help. In a simulation, power was cut at every single flash write.

- `bin/lora-ota.py --dest !id` works on a node over LoRa through any attached node with stock firmware, `meshtasticd`
  included (`--host`): the attached node is only the radio, so no hub firmware is needed. `load --duty` sets the airtime
  share (0.5 to 4.5%) the target paces itself to, and `install --key` signs the install command, so the attached node does
  not have to be an admin. A full image takes about 4 hours at 4.5% on ShortFast and, by calculation, about 41 on
  LongFast. Checked over the air on ShortFast, at bench range, through a Heltec V3 with the fork's ordinary 2.8.2
  firmware: 440 blocks in just under 4 hours, two interrupted transfers resumed where they stopped, an unsigned install
  command was refused, and a signed one installed the image. Heavy frame loss (up to 25%) was checked only in a
  simulation.

### Fixed (LoRa OTA)

- The Xiao's QSPI flash was found on the first boot only: once the firmware had put it into deep power-down, it could not
  be woken again. It is now woken over GPIO before the QSPI peripheral starts.
- `bin/lora-ota.py install --dest` said "the node refused to install" while the node was installing: it took a late answer
  to an earlier query for the answer to its command. It now waits for the real answer. It also drops the old status frames
  the attached node had queued while no client was connected, which could show an outdated state.

### Changed

- Merged upstream `develop` up to 069a8b4ca (72 commits since 24b3e7584). All fork changes are kept. Where both sides touched
  the same code:
  - Router: upstream now also answers a `want_ack` PKI message that does not decrypt with the key we hold (`NO_CHANNEL`).
    The fork's rate limits still count only the `PKI_UNKNOWN_PUBKEY` answers.
  - RoutingModule: remote admin packets addressed to us reach the client only through AdminModule (upstream). The sniffer
    leaves them alone and still forwards transit traffic, admin included.
  - NodeInfo: the reply window starts only once a reply packet exists (upstream), next to the fork's configurable window and
    its fallback for unanswered requests.
  - device-ui stays pinned to the fork (`fwplus`), which now includes upstream's 71ec6f5: the screen unlocks after a wake
    from blank on every board, LVGL 9.6 warnings are fixed, and the ESP32-P4 frame callback stays in IRAM.
  - Tests: three new upstream cases follow the fork's behavior (60 s gate for NodeInfo requests to us, no precision cap on
    public channels, no DMs to MQTT). `test_mqtt` compiles again; two calls had been missing an argument since 2026-10-14.

### Added

- `platformio.local.ini` (gitignored, optional) carries private build settings, the way `userPrefs.local.jsonc` does for
  userPrefs. `platformio.ini` pulls it in through `extra_configs`, and `bin/platformio-local.py` merges its
  `[local]` (every env) and `[local:<env>]` build flags into the env's own. `-DNAME=VALUE` replaces an existing `-DNAME`,
  and `-UNAME` removes one. Other options, such as `upload_port`, can be overridden in `[env:<name>]` sections there.
  The build log shows `platformio.local.ini build flags: ...` when it applies. Format and examples are in
  `platformio.local.ini.example`. Editing the file triggers a full rebuild, as an edit to `platformio.ini` does.

- `bin/serial-reset-watch.py`: logs a node's serial console with PC timestamps and writes an event file for every reset,
  holding the console before it and the first two minutes after it. It catches the ESP32 ROM reset banner (with its
  reason), panics and backtraces, brownout, watchdogs, the firmware's own reboots, an uptime that went backwards, and long
  silence. It also notes radio bus recovery and the PC losing the port. DTR and RTS stay deasserted, so opening the port
  does not reset an auto-reset board. Run it with PlatformIO's Python, e.g.
  `~/.platformio/penv/Scripts/python.exe bin/serial-reset-watch.py COM93`. Output goes to `serial-watch/` (ignored by
  git). It was written while chasing the heltec-v2_1 `power-on (1)` resets. A pulse on the EN pin from the USB-UART logs
  that same reason. The likely trigger was an Android emulator on the same PC whose USB filter drivers reset USB devices:
  the node has run 3 days without a reset since.

## 2026-12-19

### Fixed

- SX127x (RF95) radios whose SPI bus dies no longer get stuck receiving garbage until a reboot. Since upstream #12334 turned
  RadioLib's paranoid SPI mode off, no write is read back. On a heltec-v2_1 whose VSPI lost its clock, every read came back
  as 0xFF: the IRQ register showed RX_DONE plus a CRC error, and each fake frame was logged as 1271 ms of airtime (channel
  utilization 2400%). The re-arm after each one still reported success, so the bus restart recovery never ran.
  `RF95Interface::startReceive()` now reads the VERSION register after arming RX. A reading of 0x00 or 0xFF goes down the
  chip-state-loss recovery path, which restarts the bus.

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
