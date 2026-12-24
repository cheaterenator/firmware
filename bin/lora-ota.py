#!/usr/bin/env python3
"""LoRa OTA from the PC: build signed packages, load them into a node over USB/TCP or LoRa, install and relay them.

  lora-ota.py keygen ota.key                          new signing key (prints its public half)
  lora-ota.py pubkey ota.key                          public key to add to the nodes' security.admin_key
  lora-ota.py pack firmware-ENV-VERSION.uf2 --key ota.key -o fw.mota
  lora-ota.py inspect fw.mota [--pubkey BASE64]
  lora-ota.py load fw.mota --port COM12               stage the image on the attached node (resumes)
  lora-ota.py status --port COM12
  lora-ota.py install fw.mota --port COM12            install it (must be the staged image) and reboot
  lora-ota.py seed !a1b2c3d4 --port COM12             relay the staged image to a 0-hop neighbour over LoRa

With --dest !a1b2c3d4 the attached node is only the radio, and status, load, install and seed act on that node over the
air. Any node running stock firmware will do, meshtasticd included (--host). load needs the target in direct range:
  lora-ota.py load fw.mota --port COM5 --dest !a1b2c3d4 --duty 4.5
  lora-ota.py install fw.mota --port COM5 --dest !a1b2c3d4 --key ota.key

The node accepts a package only when its manifest is signed by one of its admin keys. A key file holds the 32-byte
Curve25519 private key, raw or base64 (the form the apps show); it is only read here, never sent anywhere.
Formats: ota-common docs/guide.md, src/modules/LoraOta/. Transfer needs `pip install meshtastic`; packing needs nothing.
"""

import argparse
import base64
import hashlib
import lzma
import math
import os
import queue
import random
import re
import struct
import sys
import time

PORTNUM = 79  # LORA_OTA_APP
UF2_MAGIC = (0x0A324655, 0x9E5D5157, 0x0AB16F30)
PKG_MAGIC, MANIFEST_MAGIC = 0x41544F4D, 0x4E414D4D
FLAG_LZMA2, FLAG_ARMTHUMB = 0x0002, 0x0004
MANIFEST = struct.Struct("<IHH32s48s16sIII32sI32sII")
HEADER = struct.Struct("<BBHHH")
BLOCK_SIZE = 1024
MAX_FRAGMENT = 225  # over USB; over the air RADIO_FRAGMENT, as the node seeder: room for the PKI overhead
REPLAY_S = 3  # time for the attached node to hand over its queue after connecting
LATE_STATUS_S = 20  # how long a stale Status may precede the answer to Activate
RADIO_FRAGMENT = 200
INDEX_MANIFEST = 0xFFFF
APP_END = 0xEA000
START, MANIFEST_F, BLOCK, PROOF, REQUEST, ACK, DONE, ABORT = range(1, 9)
QUERY, STATUS, ACTIVATE, SEED_TO, SEED_REPORT = 12, 13, 14, 15, 16
PHASES = {0: "idle", 1: "receiving", 2: "verifying", 3: "ready", 4: "failed", 5: "installing"}
STATES = {0: "empty", 1: "receiving", 2: "received", 3: "ready", 4: "failed", 5: "installed", 6: "installing"}
REJECTS = {
    0: "none",
    1: "not a full LZMA image",
    2: "built for another board",
    3: "too big",
    4: "bad geometry",
    5: "bad signature (is the signing key one of the node's admin keys?)",
    6: "external flash did not answer",
}
RELAY = ["idle", "starting", "sending", "sent", "verified", "failed", "aborted", "timeout", "refused", "no-image"]
RELAY += ["stopped", "busy"]
ACTIVATE_TAG = b"LOTA-ACTIVATE"
# modem_preset -> spreading factor, bandwidth (kHz), coding rate 4/x: modemPresetToParams() in src/mesh/MeshRadio.h
PRESETS = {0: (11, 250, 5), 1: (12, 125, 8), 2: (12, 62.5, 8), 3: (10, 250, 5), 4: (9, 250, 5), 5: (8, 250, 5)}
PRESETS |= {6: (7, 250, 5), 7: (11, 125, 8), 8: (7, 500, 5), 9: (11, 500, 8), 10: (9, 125, 5), 11: (10, 125, 5)}
PRESETS |= {12: (7, 62.5, 6), 13: (8, 62.5, 6), 14: (7, 15.6, 5), 15: (8, 15.6, 6), 16: (9, 500, 5)}


# ---------- XEdDSA over Curve25519 keys (Signal spec, sign bit cleared), as ota_xeddsa_verify_raw() checks it

P = 2**255 - 19
Q = 2**252 + 27742317777372353535851937790883648493
D = -121665 * pow(121666, P - 2, P) % P
_BY = 4 * pow(5, P - 2, P) % P


def _x_from_y(y, sign):
    x2 = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P:
        x = x * pow(2, (P - 1) // 4, P) % P
    if (x * x - x2) % P:
        raise ValueError("not a curve point")
    return P - x if x & 1 != sign else x


def _add(a, b):
    x1, y1, z1, t1 = a
    x2, y2, z2, t2 = b
    e1, e2 = (y1 - x1) * (y2 - x2) % P, (y1 + x1) * (y2 + x2) % P
    c, d = 2 * t1 * t2 * D % P, 2 * z1 * z2 % P
    e, f, g, h = e2 - e1, d - c, d + c, e2 + e1
    return e * f % P, g * h % P, f * g % P, e * h % P


def _mul(k, pt):
    r = (0, 1, 1, 0)
    while k:
        if k & 1:
            r = _add(r, pt)
        pt = _add(pt, pt)
        k >>= 1
    return r


def _point(x, y):
    return x, y, 1, x * y % P


def _encode(pt):
    zi = pow(pt[2], P - 2, P)
    x, y = pt[0] * zi % P, pt[1] * zi % P
    return (y | (x & 1) << 255).to_bytes(32, "little")


BASE = _point(_x_from_y(_BY, 0), _BY)


def _hash_int(*parts):
    return int.from_bytes(hashlib.sha512(b"".join(parts)).digest(), "little") % Q


def _clamp(key):
    k = bytearray(key)
    k[0] &= 248
    k[31] = k[31] & 127 | 64
    return int.from_bytes(k, "little")


def public_key(priv):
    y = int.from_bytes(_encode(_mul(_clamp(priv), BASE)), "little") & (2**255 - 1)
    return ((1 + y) * pow(1 - y, P - 2, P) % P).to_bytes(32, "little")


def signed_message(payload):
    return struct.pack("<III", 0, 0, PORTNUM) + payload


def xeddsa_sign(priv, msg):
    a = _clamp(priv) % Q
    pub = _encode(_mul(a, BASE))
    if pub[31] & 0x80:
        a = Q - a
        pub = pub[:31] + bytes([pub[31] & 0x7F])
    r = _hash_int(b"\xfe" + b"\xff" * 31, a.to_bytes(32, "little"), msg, os.urandom(64))
    big_r = _encode(_mul(r, BASE))
    s = (r + _hash_int(big_r, pub, msg) * a) % Q
    return big_r + s.to_bytes(32, "little")


def xeddsa_verify(pub, msg, sig):
    u = int.from_bytes(pub, "little") % P
    y = (u - 1) * pow(u + 1, P - 2, P) % P
    s = int.from_bytes(sig[32:], "little")
    if s >= Q:
        return False
    try:
        minus_a = _point(P - _x_from_y(y, 0), y)
    except ValueError:
        return False
    h = _hash_int(sig[:32], y.to_bytes(32, "little"), msg)
    return _encode(_add(_mul(s, BASE), _mul(h, minus_a))) == sig[:32]


def read_key(path):
    with open(path, "rb") as f:
        raw = f.read()
    if len(raw) != 32:
        raw = decode_key(raw.decode("ascii", "replace"))
    return raw


def decode_key(text):
    text = text.strip()
    raw = base64.b64decode(text[7:] if text.startswith("base64:") else text, validate=True)
    if len(raw) != 32:
        sys.exit("a key is 32 bytes, raw or base64")
    return raw


# ---------- packages


def read_image(path):
    """(image bytes, start address or None)"""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 512 or struct.unpack_from("<I", data)[0] != UF2_MAGIC[0]:
        return data, None
    out, start = bytearray(), None
    for off in range(0, len(data), 512):
        m0, m1, _flags, addr, size, _n, _total, _family = struct.unpack_from("<8I", data, off)
        if (m0, m1, struct.unpack_from("<I", data, off + 508)[0]) != UF2_MAGIC:
            sys.exit(f"{path}: bad UF2 block at {off}")
        if start is None:
            start = addr
        if addr != start + len(out):
            sys.exit(f"{path}: not one contiguous image (gap at 0x{addr:x})")
        out += data[off + 32 : off + 32 + size]
    return bytes(out), start


def dict_props(size):
    for p in range(40):
        if (2 | p & 1) << (p // 2 + 11) == size:
            return p
    sys.exit("dictionary size must be 4, 6, 8, 12, 16, 24, 32, 48 or 64 KB")


def lzma_filters(dict_size):
    return [
        {"id": lzma.FILTER_ARMTHUMB},
        {"id": lzma.FILTER_LZMA2, "preset": 9 | lzma.PRESET_EXTREME, "dict_size": dict_size},
    ]


def merkle_levels(payload):
    level = [hashlib.sha256(payload[i : i + BLOCK_SIZE]).digest() for i in range(0, len(payload), BLOCK_SIZE)]
    levels = [level]
    while len(level) > 1:
        level = [hashlib.sha256(b"".join(level[i : i + 2])).digest() if i + 1 < len(level) else level[i]
                 for i in range(0, len(level), 2)]  # fmt: skip
        levels.append(level)
    return levels


def merkle_proof(levels, idx):
    proof = []
    for level in levels[:-1]:
        if idx ^ 1 < len(level):
            proof.append(level[idx ^ 1])
        idx //= 2
    return b"".join(proof)


def build_package(image, env, version, commit, priv, dict_size):
    payload = lzma.compress(image, format=lzma.FORMAT_RAW, filters=lzma_filters(dict_size))
    manifest = MANIFEST.pack(
        MANIFEST_MAGIC, 1, FLAG_LZMA2 | FLAG_ARMTHUMB, env.encode(), version.encode(), commit.encode(), BLOCK_SIZE,
        -(-len(payload) // BLOCK_SIZE), len(payload), merkle_levels(payload)[-1][0], len(image),
        hashlib.sha256(image).digest(), dict_props(dict_size), 0,
    )  # fmt: skip
    return struct.pack("<IHHII", PKG_MAGIC, 1, 0, len(manifest), 64) + manifest + xeddsa_sign(priv, signed_message(manifest)) + payload


class Package:
    def __init__(self, path):
        with open(path, "rb") as f:
            data = f.read()
        if len(data) < 272 or struct.unpack_from("<IHHII", data) != (PKG_MAGIC, 1, 0, MANIFEST.size, 64):
            sys.exit(f"{path}: not a LoRa OTA package")
        self.manifest, self.signature, self.payload = data[16:208], data[208:272], data[272:]
        f = MANIFEST.unpack(self.manifest)
        self.flags, self.block_count, self.payload_length, self.root = f[2], f[7], f[8], f[9]
        self.env, self.version = (x.rstrip(b"\0").decode() for x in f[3:5])
        self.output_length, self.output_sha256, self.props = f[10], f[11], f[12]
        if f[6] != BLOCK_SIZE or len(self.payload) != self.payload_length:
            sys.exit(f"{path}: truncated, or an unexpected block size")
        self.levels = merkle_levels(self.payload)
        if self.levels[-1][0] != self.root:
            sys.exit(f"{path}: payload does not match the manifest")

    def check_image(self):
        size = (2 | self.props & 1) << (self.props // 2 + 11)
        image = lzma.decompress(self.payload, format=lzma.FORMAT_RAW, filters=lzma_filters(size))
        return len(image) == self.output_length and hashlib.sha256(image).digest() == self.output_sha256


def cmd_keygen(a):
    priv = os.urandom(32)
    with open(a.keyfile, "xb") as f:
        f.write(base64.b64encode(priv) + b"\n")
    print("private key written to", a.keyfile, "- keep it off the nodes and out of git")
    print("admin key (public):", base64.b64encode(public_key(priv)).decode())


def cmd_pubkey(a):
    print(base64.b64encode(public_key(read_key(a.keyfile))).decode())


def cmd_pack(a):
    image, start = read_image(a.image)
    name = re.search(r"firmware-(.+)-(\d+\.\d+\.\d+(?:\.([0-9a-f]+))?)\.\w+$", os.path.basename(a.image))
    env, version = a.env or (name and name[1]), a.version or (name and name[2])
    if not env or not version:
        sys.exit("cannot tell env and version from the file name: pass --env and --version")
    if len(env.encode()) > 31 or len(version.encode()) > 47:
        sys.exit("env (31) or version (47) too long for the manifest")
    sp, reset = struct.unpack_from("<II", image)
    base = start if start is not None else a.base
    if sp >> 20 != 0x200 or not base <= reset < base + len(image):
        sys.exit(f"{a.image}: no application vector table for 0x{base:x} (SoftDevice included, or wrong --base?)")
    if base + len(image) > APP_END:
        sys.exit(f"{a.image}: ends at 0x{base + len(image):x}, past the application region (0x{APP_END:x})")
    data = build_package(image, env, version, (name and name[3]) or "", read_key(a.key), a.dict * 1024)
    with open(a.output, "wb") as f:
        f.write(data)
    print(f"{a.output}: {env} {version}, image {len(image)} B at 0x{base:x} -> payload {len(data) - 272} B "
          f"({(len(data) - 272) / len(image):.0%})")  # fmt: skip


def cmd_inspect(a):
    p = Package(a.package)
    print(f"env      {p.env}\nversion  {p.version}\nimage    {p.output_length} B, sha256 {p.output_sha256.hex()}")
    print(f"payload  {p.payload_length} B in {p.block_count} blocks\nunpacks  {'ok' if p.check_image() else 'MISMATCH'}")
    if a.pubkey:
        ok = xeddsa_verify(decode_key(a.pubkey), signed_message(p.manifest), p.signature)
        print("signed   ", "by this key" if ok else "NOT by this key", sep="")


# ---------- node access


def parse_status(b):
    f = struct.unpack_from("<BBBBHHII4BI8s32s48sI", b)
    s = dict(phase=f[1], state=f[2], reject=f[3], done=f[4], total=f[5], image_end=f[6], app_end=f[7], keys=f[8])
    s.update(relay=f[10], target=f[12], sha8=f[13], app_start=f[16])
    s["env"], s["version"] = (x.rstrip(b"\0").decode("utf-8", "replace") for x in f[14:16])
    return s


def print_status(s):
    print(f"node     {s['env']} {s['version']}, app 0x{s['app_start']:x}-0x{s['image_end']:x}, limit 0x{s['app_end']:x}")
    print(f"staging  {STATES.get(s['state'], s['state'])}, {s['done']}/{s['total']} blocks, image {s['sha8'].hex()}")
    print(f"phase    {PHASES.get(s['phase'], s['phase'])}, last refusal: {REJECTS.get(s['reject'], s['reject'])}")
    print(f"admin    {s['keys']} keys")
    if s["target"]:
        print(f"relay    !{s['target']:08x} {RELAY[s['relay']] if s['relay'] < len(RELAY) else s['relay']}")


def frame_airtime(lora, body):
    """Seconds on air of one OTA frame carrying `body` bytes, from the attached node's LoRa settings."""
    sf, bw, cr = PRESETS.get(lora.modem_preset, PRESETS[0])
    if not lora.use_preset:
        sf, bw, cr = lora.spread_factor, {31: 31.25, 62: 62.5}.get(lora.bandwidth, lora.bandwidth), lora.coding_rate
    symbol = 2**sf / bw / 1000
    size = HEADER.size + body + 34  # LoRa header, PKI tag and nonce, Data protobuf: PACKET_OVERHEAD in LoraOtaModule.cpp
    low_rate = symbol > 0.016
    symbols = math.ceil((8 * size - 4 * sf + 44) / (4 * (sf - 2 * low_rate))) * cr + 8
    return (16 + 4.25 + max(symbols, 8)) * symbol


def block_airtime(lora, proof_len):
    frames = [min(RADIO_FRAGMENT, n - off) for n in (proof_len, BLOCK_SIZE) for off in range(0, n, RADIO_FRAGMENT)]
    return sum(frame_airtime(lora, n) for n in frames) + 2 * frame_airtime(lora, 0)  # and the target's Ack and Request


class Node:
    """Frames to and from the LoRa OTA module of the attached node or, with --dest, of a node it reaches over LoRa."""

    def __init__(self, a):
        from pubsub import pub  # both come with the meshtastic package

        self.rx = queue.Queue()
        self._listener = self._on_receive  # pubsub keeps weak references only
        pub.subscribe(self._listener, "meshtastic.receive")
        if a.host:
            from meshtastic.tcp_interface import TCPInterface

            self.iface = TCPInterface(a.host)
        else:
            from meshtastic.serial_interface import SerialInterface

            self.iface = SerialInterface(a.port)
        self.num = self.iface.myInfo.my_node_num
        self.target = int(a.dest.lstrip("!"), 16) if a.dest else self.num
        self.remote = self.target != self.num
        self.lora = self.iface.localNode.localConfig.lora
        self.gap = a.gap / 1000
        self.fragment = RADIO_FRAGMENT if self.remote else MAX_FRAGMENT
        self.hops = None  # hop limit of our frames: None = the attached node's own setting
        self.sent, self.refusal = set(), None
        if self.remote:
            if not self.lora.region:
                sys.exit("the attached node has no LoRa region set: it cannot transmit")
            self._exchange_keys()
            # The attached node hands over what it queued while no client was connected: old Status frames too.
            time.sleep(REPLAY_S)
            while not self.rx.empty():
                self.rx.get_nowait()

    def _exchange_keys(self):
        """The frames are PKI DMs: each side needs the other's public key, which travels in NodeInfo."""
        from google.protobuf.json_format import ParseDict
        from meshtastic.protobuf import mesh_pb2, portnums_pb2

        def known():
            return (self.iface.nodesByNum.get(self.target) or {}).get("user", {}).get("publicKey")

        if known():
            return
        print(f"no public key for !{self.target:08x} yet, asking for its NodeInfo")
        me = ParseDict(self.iface.nodesByNum[self.num]["user"], mesh_pb2.User(), ignore_unknown_fields=True)
        for _ in range(3):
            self.iface.sendData(me, self.target, portNum=portnums_pb2.NODEINFO_APP, wantResponse=True)
            end = time.monotonic() + 30
            while time.monotonic() < end:
                if known():
                    return
                time.sleep(0.5)
        sys.exit("it did not answer: same region, preset and channel, and in range?")

    def _on_receive(self, packet, interface):
        raw = packet["raw"]
        d = raw.decoded
        if d.portnum == 5 and d.request_id in self.sent:  # ROUTING_APP: the attached node could not send our frame
            reason = packet["decoded"].get("routing", {}).get("errorReason", "NONE")
            if reason != "NONE":
                if reason != self.refusal:
                    print(f"\nthe attached node did not send a frame: {reason}")
                self.refusal = reason
        elif d.portnum == PORTNUM and raw.to == self.num and len(d.payload) >= HEADER.size:
            self.rx.put((getattr(raw, "from"), HEADER.unpack_from(d.payload), d.payload[HEADER.size :]))

    def send(self, kind, body=b"", session=0, index=0, off=0, total=0):
        from meshtastic.protobuf import mesh_pb2

        p = self.iface.sendData(
            HEADER.pack(kind, session, index, off, total) + body, self.target, portNum=PORTNUM, hopLimit=self.hops,
            priority=mesh_pb2.MeshPacket.Priority.DEFAULT,
        )  # fmt: skip
        self.sent.add(p.id)

    def send_unit(self, kind, session, index, data):
        if not data:
            self.send(kind, session=session, index=index)
        for off in range(0, len(data), self.fragment):
            self.send(kind, data[off : off + self.fragment], session, index, off, len(data))
            time.sleep(self.gap)

    def recv(self, timeout):
        """Next frame from the node we talk to, or None."""
        end = time.monotonic() + timeout
        while (left := end - time.monotonic()) > 0:
            try:
                sender, header, body = self.rx.get(timeout=left)
            except queue.Empty:
                return None
            if sender == self.target:
                return header, body
        return None

    def wait(self, kind, timeout):
        end = time.monotonic() + timeout
        while (left := end - time.monotonic()) > 0:
            f = self.recv(left)
            if f and f[0][0] == kind:
                return f[1]
        return None

    def try_status(self, tries=None):
        for _ in range(tries or (5 if self.remote else 3)):
            self.send(QUERY)
            b = self.wait(STATUS, 30 if self.remote else 4)
            if b:
                return parse_status(b)
        return None

    def status(self):
        s = self.try_status()
        if not s and self.remote:
            sys.exit(f"no answer from !{self.target:08x}: out of range, or not an -ota build")
        return s or sys.exit("no answer from the LoRa OTA module: does this node run an -ota build?")


def cmd_status(a, node):
    print_status(node.status())


def duration(seconds):
    m = round(seconds / 60)
    return f"{m // 60} h {m % 60:02d} min" if m >= 60 else f"{m} min" if m else f"{seconds:.0f} s"


def cmd_load(a, node):
    p = Package(a.package)
    if node.remote:
        node.hops = 0  # bulk frames never flood; the first status then also proves the target is in direct range
    s = node.status()
    print_status(s)
    if s["state"] in (3, 5) and s["sha8"] == p.output_sha256[:8]:
        print("this image is already staged")
        return
    duty = round(a.duty * 10)
    rekick, patience = 8, 45  # seconds of silence before another Start, and before giving up
    if node.remote:
        # The target asks for the next block only once the last one fits its airtime share, so silence is normal. A Start
        # also keeps its session open, which it closes after 10 idle minutes.
        per_block = block_airtime(node.lora, 32 * (len(p.levels) - 1)) / (duty / 1000)
        rekick = min(max(60, 2 * per_block), 300)
        patience = max(900, 4 * rekick)
        print(f"at {a.duty:g}% airtime: about {duration(per_block)} a block, {duration(per_block * p.block_count)} in all")
    session = random.randint(1, 255)
    start = struct.pack("<HHIHHB", BLOCK_SIZE, p.block_count, p.payload_length, len(p.manifest), 64, duty)
    began = heard = time.monotonic()
    first, last_sent, silent = None, False, 0
    node.send(START, start, session)
    while True:
        f = node.recv(rekick)
        if not f:
            if time.monotonic() - heard > patience:
                sys.exit("\nthe node stopped answering; run load again, it resumes")
            silent += 1
            if last_sent and silent % 2:
                node.send(QUERY)  # it may be complete, with only its last answers lost
            else:
                node.send(START, start, session)
            continue
        heard, silent = time.monotonic(), 0
        (kind, sess, index, _, _), body = f
        if kind == STATUS:
            s = parse_status(body)
            if s["phase"] == 3 and s["sha8"] == p.output_sha256[:8]:
                print(f"\nstaged {p.env} {p.version} in {duration(heard - began)}; `install` installs it")
                return
            continue
        if sess != session:
            continue
        if kind == ABORT:
            sys.exit(f"\nthe node refused the package: {REJECTS.get(node.status()['reject'], '?')}")
        if kind == DONE:
            node.send(QUERY)  # its own Status follows, but may be lost
        elif kind == REQUEST and index == INDEX_MANIFEST:
            node.send_unit(MANIFEST_F, session, index, p.manifest + p.signature)
        elif kind == REQUEST and index < p.block_count:
            if first is None:
                first, began = index, heard
                if first:
                    print(f"resuming at block {first}")
            node.send_unit(PROOF, session, index, merkle_proof(p.levels, index))
            node.send_unit(BLOCK, session, index, p.payload[index * BLOCK_SIZE : (index + 1) * BLOCK_SIZE])
            last_sent = index == p.block_count - 1
        elif kind == ACK:
            eta = ""
            if first is not None and index > first:
                eta = f", {duration((heard - began) / (index - first) * (p.block_count - index - 1))} left"
            print(f"\r{index + 1}/{p.block_count} blocks{eta}      ", end="", flush=True)


def cmd_install(a, node):
    s = node.status()
    print_status(s)
    if s["state"] != 3:
        sys.exit("no image ready to install")
    # The node matches the full hash, Status carries 8 bytes of it: take it from the package.
    p = Package(a.package)
    if p.output_sha256[:8] != s["sha8"]:
        sys.exit("the staged image is not this package")
    body = p.output_sha256
    if a.key:
        body += xeddsa_sign(read_key(a.key), signed_message(ACTIVATE_TAG + p.output_sha256))
    node.send(ACTIVATE, body)
    # Over radio the first Status may be a late answer to an earlier Query, so a refusal is one that no
    # Installing follows.
    end = time.monotonic() + (60 if node.remote else 5)
    b, accepted = None, False
    while not accepted and (left := end - time.monotonic()) > 0:
        f = node.wait(STATUS, left)
        if f:
            if b is None and node.remote:
                end = min(end, time.monotonic() + LATE_STATUS_S)
            b, accepted = f, parse_status(f)["phase"] == 5
            if not node.remote:
                break
    if b and not accepted:
        hint = " (the attached node is not one of its admins: pass --key)" if node.remote and not a.key else ""
        sys.exit("the node refused to install" + hint)
    if not b and not node.remote:
        sys.exit("no answer to the install command")
    print("installing: the node reboots in 3 s, checks the image and rewrites itself. Keep it powered for a minute.")
    if node.remote:
        time.sleep(60)
        for _ in range(6):
            s = node.try_status(1)
            if s and s["state"] == 5:  # anything else may be a Status sent before the reboot
                break
        if not s:
            sys.exit("no answer after the install; ask again with status")
        print_status(s)
        if s["state"] != 5:
            sys.exit("the staged image is NOT the running one")


def cmd_seed(a, node):
    target = int(a.node.lstrip("!"), 16)
    node.status()  # answers at all?
    node.send(SEED_TO, struct.pack("<IB", target, a.channel))
    while True:
        b = node.wait(SEED_REPORT, 3600)
        if not b:
            sys.exit("no report for an hour")
        _t, state, _phase, acked, total, reject = struct.unpack_from("<IBBHHB", b)
        name = RELAY[state] if state < len(RELAY) else state
        print(f"!{target:08x} {name} {acked}/{total}" + (f", refused: {REJECTS.get(reject, reject)}" if reject else ""))
        if state >= 4:
            sys.exit(0 if state == 4 else 1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    def add(name, fn, node=False):
        c = sub.add_parser(name)
        c.set_defaults(fn=fn, node_cmd=node)
        if node:
            c.add_argument("--port", help="serial port")
            c.add_argument("--host", help="node address, instead of a serial port")
            c.add_argument("--dest", metavar="!ID", help="act on this node over LoRa, through the attached one")
            c.add_argument("--gap", type=float, default=10, help="pause between frames, ms (default 10)")
        return c

    add("keygen", cmd_keygen).add_argument("keyfile")
    add("pubkey", cmd_pubkey).add_argument("keyfile")
    c = add("pack", cmd_pack)
    c.add_argument("image", help="application .uf2, or .bin with --base")
    c.add_argument("--key", required=True, help="private key file")
    c.add_argument("-o", "--output", required=True)
    c.add_argument("--env")
    c.add_argument("--version")
    c.add_argument("--base", type=lambda v: int(v, 0), default=0x27000, help=".bin start address (default 0x27000)")
    c.add_argument("--dict", type=int, default=32, help="LZMA dictionary in KB; the node needs this much RAM at boot")
    c = add("inspect", cmd_inspect)
    c.add_argument("package")
    c.add_argument("--pubkey", help="check the signature against this base64 key")
    add("status", cmd_status, True)
    c = add("load", cmd_load, True)
    c.add_argument("package")
    c.add_argument("--duty", type=float, default=3.5, help="airtime share with --dest, 0.5 to 4.5 %% (default 3.5)")
    c = add("install", cmd_install, True)
    c.add_argument("package")
    c.add_argument("--key", help="sign the command: needed when the attached node is not an admin of --dest")
    c = add("seed", cmd_seed, True)
    c.add_argument("node", help="target node id, e.g. !a1b2c3d4")
    c.add_argument("--channel", type=int, default=0)
    a = ap.parse_args()
    if not a.node_cmd:
        return a.fn(a)
    if a.cmd == "load" and not 0.5 <= a.duty <= 4.5:
        sys.exit("--duty is 0.5 to 4.5 %, the range the node accepts")
    if not a.port and not a.host:
        sys.exit("pass --port or --host: with several nodes attached a guess could hit the wrong one")
    node = Node(a)
    try:
        a.fn(a, node)
    finally:
        node.iface.close()


if __name__ == "__main__":
    main()
