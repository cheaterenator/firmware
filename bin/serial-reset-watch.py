#!/usr/bin/env python3
"""Watch a node's serial console and catch every reset with what led up to it.

Logs the whole console with PC timestamps (ANSI colours stripped) and, on each reset sign, writes an event file
holding the lines before it and the first minutes after it, so the cause is on record even if the reset comes
hours later. DTR and RTS stay deasserted: on boards with the usual USB-UART auto-reset circuit (Heltec, T-LoRa,
T-Beam...) opening the port with them asserted would reset the board itself.

What counts as a reset:
  rom-banner    ESP32 ROM boot line "rst:0x.. (REASON)" - printed whatever the firmware was doing
  panic         Guru Meditation, backtrace, abort(), assert, heap corruption, stack overflow
  brownout      ESP32 brownout detector
  watchdog      task / interrupt / RTC watchdog
  sw-reboot     the firmware's own reboot paths ("Rebooting", AutoReboot, radio-deaf reboot)
  uptime-reset  the log's uptime column went backwards (catches resets whose banner was missed)
  silence       no output for --silence seconds (a hang, or the board lost power)
Logged as notes only: radio recovery lines and the PC losing the port (a USB filter driver rescanning, an
emulator or VM grabbing USB) - the uptime check tells whether the board really reset.

Reading the result (ESP32 classic):
  rst:0x1 POWERON_RESET  real power loss OR the EN pin pulled low (USB-UART DTR/RTS glitch, RST button);
                         the firmware logs it as "Last reset reason: power-on (1)". No panic lines before it.
  rst:0xc SW_CPU_RESET   panic or ESP.restart(): look for the backtrace and decode it with
                         bin/exception_decoder.py -e .pio/build/<env>/firmware.elf <event file>
  rst:0xf                brownout: supply sagged
  rst:0x7/0x8/0x10       watchdogs

Needs pyserial; PlatformIO's own Python has it:
  ~/.platformio/penv/Scripts/python.exe bin/serial-reset-watch.py COM93          (Windows)
  ~/.platformio/penv/bin/python bin/serial-reset-watch.py /dev/ttyUSB0             (Linux/macOS)
Stop with Ctrl+C. Files go to ./serial-watch/ unless -o is given.
"""

import argparse
import collections
import datetime
import os
import re
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial missing: run this with PlatformIO's Python (see --help) or `pip install pyserial`")

ANSI = re.compile(r"\x1b\[[0-9;]*m")
# "INFO  | 09:52:40 304 [Power] ..." - the second number is the uptime in seconds
UPTIME = re.compile(r"\|\s+\S+\s+(\d+)\s")
ROM_RESET = re.compile(r"rst:0x([0-9a-f]+) \((\w+)\)")
MARKERS = [
    ("rom-banner", re.compile(r"rst:0x[0-9a-f]+ \(|ets \w+ +\d+ \d+ \d+:\d+:\d+")),
    (
        "panic",
        re.compile(
            r"Guru Meditation|Backtrace:|abort\(\) was called|assert failed|CORRUPT HEAP|Stack canary|stack overflow",
            re.I,
        ),
    ),
    ("brownout", re.compile(r"Brownout", re.I)),
    ("watchdog", re.compile(r"Task watchdog|Interrupt wdt|TG\dWDT|RTCWDT", re.I)),
    ("sw-reboot", re.compile(r"Rebooting|AutoReboot|still deaf", re.I)),
    (
        "radio",
        re.compile(
            r"Radio chip state lost|Radio bus|RF95 probe|Radio SPI bus|Radio (revived|still dead)|RF95 startReceive"
            r"|RX offline"
        ),
    ),
    ("reset-reason", re.compile(r"Last reset reason:")),
]
NOTE_KINDS = ("radio", "port-lost", "reset-reason")


def stamp():
    return datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]


class Watcher:
    def __init__(self, args):
        self.args = args
        os.makedirs(args.out, exist_ok=True)
        self.log = open(os.path.join(args.out, "console.log"), "a", encoding="utf-8", buffering=1)
        self.ring = collections.deque(maxlen=args.pre_lines)
        self.event = None  # (file, deadline)
        self.events = 0
        self.last_uptime = None
        self.last_rx = time.time()
        self.silent = False

    def emit(self, line):
        stamped = f"{stamp()} {line}"
        self.log.write(stamped + "\n")
        self.ring.append(stamped)
        if self.event:
            self.event[0].write(stamped + "\n")
        if self.args.echo:
            print(stamped, flush=True)

    def trigger(self, kind, detail):
        note = f"### {kind}: {detail}"
        if kind in NOTE_KINDS or self.event:
            # Inside an open event window a second sign (banner, then uptime drop) is the same reset
            self.emit(note)
            if kind != "radio" and not self.args.echo:
                print(f"{stamp()} note {kind}: {detail}", flush=True)
            return
        self.events += 1
        name = f"event_{datetime.datetime.now():%Y%m%d_%H%M%S}_{kind}.log"
        f = open(os.path.join(self.args.out, name), "w", encoding="utf-8", buffering=1)
        for line in self.ring:
            f.write(line + "\n")
        self.event = (f, time.time() + self.args.post_secs)
        self.emit(note)
        print(f"{stamp()} RESET #{self.events} {kind}: {detail}  -> {name}", flush=True)

    def close_event_if_due(self):
        if self.event and time.time() > self.event[1]:
            self.event[0].close()
            self.event = None
            return True
        return False

    def open_port(self):
        s = serial.Serial()
        s.port = self.args.port
        s.baudrate = self.args.baud
        s.timeout = 0.5
        s.dtr = False  # set before open(), so the lines never assert
        s.rts = False
        s.open()
        return s

    def handle_line(self, raw):
        line = ANSI.sub("", raw.decode("utf-8", "replace")).rstrip("\r")
        self.emit(line)
        for kind, rx in MARKERS:
            if rx.search(line):
                detail = line.strip()[:200]
                m = ROM_RESET.search(line)
                if m:
                    detail = f"rst:0x{m.group(1)} {m.group(2)}"
                self.trigger(kind, detail)
                if kind == "rom-banner":
                    self.last_uptime = None  # the reset is on record; don't count its uptime drop again
                break
        m = UPTIME.search(line)
        if m:
            up = int(m.group(1))
            if self.last_uptime is not None and up + 5 < self.last_uptime:
                self.trigger("uptime-reset", f"uptime {self.last_uptime} -> {up}")
            self.last_uptime = up

    def run(self):
        print(f"{stamp()} watching {self.args.port} @ {self.args.baud}, files in {os.path.abspath(self.args.out)}", flush=True)
        self.emit(f"### watcher start on {self.args.port}")
        ser = None
        buf = b""
        while True:
            if self.close_event_if_due() and self.args.exit_after and self.events >= self.args.exit_after:
                print(f"{stamp()} {self.events} reset(s) caught, exiting", flush=True)
                return
            if ser is None:
                try:
                    ser = self.open_port()
                    self.emit("### port open")
                    self.last_rx = time.time()
                except serial.SerialException:
                    time.sleep(1)
                    continue
            try:
                chunk = ser.read(4096)
            except serial.SerialException as e:
                self.trigger("port-lost", str(e))
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                continue
            if not chunk:
                if not self.silent and time.time() - self.last_rx > self.args.silence:
                    self.silent = True
                    self.trigger("silence", f"no serial output for {self.args.silence}s")
                continue
            self.last_rx = time.time()
            if self.silent:
                self.silent = False
                self.emit("### output resumed")
            buf += chunk
            *lines, buf = buf.split(b"\n")
            for raw in lines:
                self.handle_line(raw)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("port", help="serial port, e.g. COM93 or /dev/ttyUSB0")
    p.add_argument("-b", "--baud", type=int, default=115200)
    p.add_argument("-o", "--out", default="serial-watch", help="output directory (default: ./serial-watch)")
    p.add_argument("--pre-lines", type=int, default=600, help="console lines kept before each reset (default 600)")
    p.add_argument("--post-secs", type=int, default=120, help="seconds recorded after each reset (default 120)")
    p.add_argument("--silence", type=int, default=60, help="seconds without output that count as a hang (default 60)")
    p.add_argument("--exit-after", type=int, default=0, metavar="N", help="exit once N resets are recorded (default: never)")
    p.add_argument("--echo", action="store_true", help="also print every console line")
    args = p.parse_args()
    try:
        Watcher(args).run()
    except KeyboardInterrupt:
        print(f"\n{stamp()} stopped", flush=True)


if __name__ == "__main__":
    main()
