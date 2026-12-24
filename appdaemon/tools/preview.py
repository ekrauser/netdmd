#!/usr/bin/env python3
"""Draws the weather face and the alerts as a PNG, one dot per LED.

    python3 appdaemon/tools/preview.py [docs/img/weather-face.png]
"""
import os
import struct
import sys
import zlib

sys.dont_write_bytecode = True
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, ".."))
from netdmd_face import clouds, icons, picture  # noqa: E402

S, GAP, COLS = 5, 8, 2          # pixels per LED, between pictures, pictures side by side
W, H = picture.W, picture.H
WEATHER = ["sunny", "clear-night", "partlycloudy", "cloudy", "rainy", "lightning-rainy", "snowy",
           "fog", "windy", "partlycloudy"]


def face(off, temp, elev, theme, colour=None, t=12.05):
    return picture.face(t, "12:36", "12:35", 41.3, ("WED", "DEC", "23"), temp, temp, WEATHER[off], off, elev,
                        theme, colour)


def alert(text, rgb, t):
    return picture.message(t, text, rgb, icons.animation(icons.pick(text), rgb))


frames = [face(off, temp, elev, theme)
          for off, temp, elev in ((0, 84, 40), (1, 61, -30), (2, 71, 35), (9, 61, -30), (3, 58, 20),
                                  (4, 55, 24), (5, 66, 10), (6, 24, 12), (7, 49, 5), (8, 47, 20))
          for theme in ("synthwave", "cyberpunk")]
frames += [face(4, 55, 24, "terminal"), face(0, 84, 40, "terminal"),
           *(face(3, 58, 20, "synthwave", c) for c in clouds.PALETTES),
           alert("WASHER DONE", (255, 0, 255), 3.4), alert("WATER LEAK", (255, 0, 0), 3.4)]

rows = (len(frames) + COLS - 1) // COLS
pw, ph = COLS * (W * S + GAP) + GAP, rows * (H * S + GAP) + GAP
img = bytearray(b"\x18\x18\x1c" * (pw * ph))
dot = [(i, j) for i in range(S) for j in range(S)
       if (i - S / 2 + .5) ** 2 + (j - S / 2 + .5) ** 2 <= (S * .46) ** 2]
for n, f in enumerate(frames):
    ox, oy = GAP + n % COLS * (W * S + GAP), GAP + n // COLS * (H * S + GAP)
    for y in range(H * S):
        o = ((oy + y) * pw + ox) * 3
        img[o:o + W * S * 3] = b"\x05\x05\x06" * (W * S)
    for i in range(W * H):
        c = f[i * 3:i * 3 + 3]
        if max(c) > 5:
            for (a, b) in dot:
                o = ((oy + i // W * S + b) * pw + ox + i % W * S + a) * 3
                img[o:o + 3] = c


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "..", "docs", "img", "weather-face.png")
raw = b"".join(b"\0" + bytes(img[y * pw * 3:(y + 1) * pw * 3]) for y in range(ph))
with open(out, "wb") as fh:
    fh.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", pw, ph, 8, 2, 0, 0, 0))
             + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
print("wrote", os.path.normpath(out))
