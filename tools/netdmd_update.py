#!/usr/bin/env python3
"""Build, sign and install netdmd: the display's board and its WiFi module as
one version. docs/updates.md.

  netdmd_update.py build                     everything, into out/
  netdmd_update.py push HOST [FILE]          over the network, then wait
                                             until the display has kept it
  netdmd_update.py status HOST               what runs there
  netdmd_update.py keygen                    once: your own signing key

build writes two files:
  netdmd-VERSION.update   for push: the firmware for slot A, then for slot B
  netdmd-VERSION.usb.bin  for the ST-Link, at 0x08000000: bootloader and
                          slot A. For the first installation and for rescue.

The signing key is a file outside the repository, by default
~/.config/netdmd/update-signing.pem. The board has only the public half
(src/target/update_key.h).

Python 3 standard library, the openssl command and PlatformIO.
"""

import argparse
import hashlib
import os
import pathlib
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time

REPO = pathlib.Path(__file__).resolve().parent.parent
KEY = pathlib.Path(os.environ.get(
    "NETDMD_UPDATE_KEY", "~/.config/netdmd/update-signing.pem")).expanduser()
KEY_HEADER = REPO / "src/target/update_key.h"
OUT = REPO / "out"

# lib/slots/include/netdmd/slots/layout.h
FLASH = 0x08000000
SLOT_ADDRESS = (0x08010000, 0x08110000)
SLOT_BYTES = 0xF0000
BOOT_BYTES = 0x4000
HEADER_BYTES = 512
SIGNED_BYTES = 448
MAGIC = 0x4C53444E
FORMAT = 1
HARDWARE = 0x04390001
FIELDS = struct.Struct("<12I48s32s320x")
ENVS = ("nucleo_f439zi", "nucleo_f439zi_b")
PORT = 3240


def die(text):
    sys.exit("netdmd_update: " + text)


def run(args, **kw):
    done = subprocess.run(args, cwd=REPO, capture_output=True, **kw)
    if done.returncode != 0:
        sys.stderr.buffer.write(done.stdout + done.stderr)
        die("failed: " + " ".join(map(str, args[:4])))
    return done.stdout


# ---- the signing key -------------------------------------------------------

def public_key():
    der = run(["openssl", "pkey", "-in", str(KEY), "-pubout", "-outform", "DER"])
    return der[-32:]  # the key is the end of the structure


def keygen(args):
    if KEY.exists():
        print("using the key that is there. For a new one, move it away first; "
              "the display is then programmed over USB once")
    else:
        KEY.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        old = os.umask(0o077)
        run(["openssl", "genpkey", "-algorithm", "ed25519", "-out", str(KEY)])
        os.umask(old)
    rows = [", ".join("0x%02x" % b for b in public_key()[i:i + 8]) for i in range(0, 32, 8)]
    KEY_HEADER.write_text(
        "// The public half of the key that updates are signed with. Written by\n"
        "// tools/netdmd_update.py keygen. Neither half is in the repository.\n"
        "// docs/updates.md, \"The signing key\".\n"
        "#pragma once\n\n#include <cstdint>\n\nnamespace netdmd {\nnamespace platform {\n\n"
        "constexpr std::uint8_t kUpdateKey[32] = {\n    " + ",\n    ".join(rows) + "};\n\n"
        "}  // namespace platform\n}  // namespace netdmd\n")
    print("private key: %s\npublic key:  %s" % (KEY, KEY_HEADER))


def sign(data):
    with tempfile.NamedTemporaryFile() as f:
        f.write(data)
        f.flush()
        return run(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", str(KEY), "-in", f.name])


# ---- images ----------------------------------------------------------------

def crc_words(data):
    """The STM32's CRC unit: CRC-32/MPEG-2 over words, high byte first."""
    table = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7 if c & 0x80000000 else c << 1) & 0xFFFFFFFF
        table.append(c)
    crc = 0xFFFFFFFF
    swapped = bytearray(data)
    swapped[0::4], swapped[1::4], swapped[2::4], swapped[3::4] = (
        data[3::4], data[2::4], data[1::4], data[0::4])
    for b in swapped:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[(crc >> 24) ^ b]
    return crc


def pad(data, to):
    return data + b"\xff" * (-len(data) % to)


def slot_image(slot, code, esp, version, built):
    """Header and body of one slot, signed."""
    base = SLOT_ADDRESS[slot] + HEADER_BYTES
    stack, reset = struct.unpack_from("<2I", code)
    if not (base < reset < base + len(code) and stack >> 24 == 0x20):
        die("the firmware for slot %s is not linked for it" % "AB"[slot])
    code = pad(code, 16)
    body = pad(code + esp, 4)
    if len(body) > SLOT_BYTES - HEADER_BYTES:
        die("%d bytes do not fit a slot" % len(body))
    esp_build, = struct.unpack_from("<I", esp, 0x1014)
    text = version.encode()
    if len(text) > 23:
        die("the version is too long: " + version)
    head = FIELDS.pack(MAGIC, FORMAT, slot, HARDWARE, len(body), crc_words(body), len(code),
                       len(code), len(esp), esp_build, 0, built, text,
                       hashlib.blake2b(body, digest_size=32).digest())
    signature = sign(head)
    assert len(head) == SIGNED_BYTES and len(signature) == 64
    return head + signature + body


def read_update(data):
    """The two slot images in an .update file."""
    images = []
    for slot in range(2):
        if len(data) < HEADER_BYTES:
            die("not an update file")
        f = FIELDS.unpack_from(data)
        if f[0] != MAGIC or f[1] != FORMAT or f[2] != slot or len(data) < HEADER_BYTES + f[4]:
            die("not an update file")
        images.append((data[:HEADER_BYTES + f[4]], f[12].rstrip(b"\0").decode()))
        data = data[HEADER_BYTES + f[4]:]
    return images


def git_version():
    base = re.search(r'g_version = "([^"]+)"',
                     (REPO / "lib/netdmd_core/src/version.cpp").read_text()).group(1)
    commit = run(["git", "rev-parse", "--short=7", "HEAD"]).decode().strip()
    changed = run(["git", "status", "--porcelain", "--", "src", "lib", "platformio.ini"])
    return "%s+g%s%s" % (base, commit, ".dirty" if changed.strip() else "")


def build(args):
    if not KEY.exists() or not KEY_HEADER.exists():
        die("no signing key yet; run: tools/netdmd_update.py keygen")
    if ", ".join("0x%02x" % b for b in public_key()[:8]) not in KEY_HEADER.read_text():
        die("%s is not the key in %s" % (KEY, KEY_HEADER))
    version = args.version or git_version()
    envs = ENVS + ("esp12", "boot")
    print("building %s" % version, flush=True)
    run(["pio", "run"] + [a for e in envs for a in ("-e", e)])
    binary = {e: (REPO / ".pio/build" / e / "firmware.bin").read_bytes() for e in envs}
    if len(binary["boot"]) > BOOT_BYTES:
        die("the bootloader does not fit its sector")
    built = int(time.time())
    a, b = (slot_image(i, binary[e], binary["esp12"], version, built) for i, e in enumerate(ENVS))
    OUT.mkdir(exist_ok=True)
    name = OUT / ("netdmd-" + version)
    update = pathlib.Path(str(name) + ".update")
    usb = pathlib.Path(str(name) + ".usb.bin")
    update.write_bytes(a + b)
    usb.write_bytes(binary["boot"].ljust(SLOT_ADDRESS[0] - FLASH, b"\xff") + a)
    print("board %d + WiFi module %d bytes, %d%% of a slot, module build %08x" % (
        len(binary[ENVS[0]]), len(binary["esp12"]), len(a) * 100 // SLOT_BYTES,
        struct.unpack_from("<I", binary["esp12"], 0x1014)[0]))
    print("%s\n%s" % (update, usb))


# ---- the display -----------------------------------------------------------

class Display:
    """One connection to the display."""

    def __init__(self, host, timeout=5):
        self.s = socket.create_connection((host, PORT), timeout)
        self.s.settimeout(30)
        self.pending = b""
        hello = self.line()
        if not hello.startswith("netdmd-update 1 "):
            die("that is not a netdmd: " + hello)
        self.info = dict(p.split("=", 1) for p in hello.split()[2:])

    def line(self):
        while b"\n" not in self.pending:
            more = self.s.recv(4096)
            if not more:
                raise ConnectionError("the display closed the connection")
            self.pending += more
        text, self.pending = self.pending.split(b"\n", 1)
        return text.decode("ascii", "replace")

    def expect(self, want):
        got = self.line()
        if got != want:
            die("the display says: " + got)

    def close(self):
        self.s.close()


def describe(i):
    return "%s from slot %s, %s, WiFi module %s%s, up %s s" % (
        i["version"], i["running"], i["state"], i["module"],
        ", WENT BACK from an update" if i["went_back"] == "1" else "", i["up"])


def details(i):
    known = ("running", "version", "state", "module", "went_back", "pinball", "up")
    return ", ".join("%s %s" % (k.replace("_", " "), v) for k, v in i.items() if k not in known)


def status(args):
    d = Display(args.host)
    d.close()
    print(describe(d.info))
    if details(d.info):
        print(details(d.info))


def newest():
    files = sorted(OUT.glob("netdmd-*.update"), key=lambda p: p.stat().st_mtime)
    if not files:
        die("nothing in %s: run build first" % OUT)
    return files[-1]


def send(d, image):
    """One slot image; returns when the display is about to restart."""
    d.s.sendall(image[:HEADER_BYTES])
    d.expect("ok header")
    print("signature good, erasing", flush=True)
    d.expect("ok erased")
    body = memoryview(image)[HEADER_BYTES:]
    started = time.monotonic()
    step = 65536
    for at in range(0, len(body), step):
        # Not more than one step ahead, so that a refusal is seen in time.
        try:
            d.s.sendall(body[at:at + step])
        except OSError:
            pass  # the display's reason is still to be read
        if at + step <= len(body):
            d.expect("ok %d" % (at + step))
            print("\r%3d%%" % ((at + step) * 100 // len(body)), end="", flush=True)
    d.s.settimeout(10)
    try:
        d.expect("ok written")
        print("\r100%%, %d bytes in %.1f s" % (len(body), time.monotonic() - started), flush=True)
        d.expect("ok restarting")
    except OSError:
        # All of it was sent, so the display may have gone ahead with it.
        print("\nno last word from the display; looking at what comes up", flush=True)


def push(args):
    path = args.file or newest()
    images = read_update(pathlib.Path(path).read_bytes())
    d = Display(args.host)
    print("now:  " + describe(d.info))
    slot = 1 - "AB".index(d.info["running"])
    image, version = images[slot]
    print("next: %s to slot %s, from %s" % (version, "AB"[slot], path))
    send(d, image)
    d.close()
    print("restarting; the new version has five minutes to prove itself", flush=True)
    time.sleep(5)
    seen = None
    deadline = time.monotonic() + 420
    while time.monotonic() < deadline:
        try:
            d = Display(args.host)
            d.close()
        except OSError:
            time.sleep(1)
            continue
        i = d.info
        now = (i["running"], i["state"], i["module"])
        if now != seen:
            seen = now
            print(describe(i), flush=True)
        if i["running"] != "AB"[slot]:
            die("the new version did not hold, the display is back on " + i["version"])
        if i["state"] == "confirmed":
            return print("done")
        time.sleep(2)
    die("no answer that says it is confirmed; it may be at another address: try status")


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="what", required=True)
    b = sub.add_parser("build")
    b.add_argument("--version", help="instead of the one from git")
    b.set_defaults(go=build)
    u = sub.add_parser("push")
    u.add_argument("host")
    u.add_argument("file", nargs="?", help="default: the newest in out/")
    u.set_defaults(go=push)
    s = sub.add_parser("status")
    s.add_argument("host")
    s.set_defaults(go=status)
    sub.add_parser("keygen").set_defaults(go=keygen)
    args = p.parse_args()
    try:
        args.go(args)
    except (OSError, ConnectionError) as e:
        die(str(e))


if __name__ == "__main__":
    main()
