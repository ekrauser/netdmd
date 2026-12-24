#!/usr/bin/env python3
"""Writes the frames run.sh plays through the upstream clients.

Output, in the directory given as the first argument:

  frames.888.txt     RGB888 frames in libdmdutil's dump format
  frames.expected    what the display should show for them: raw RGB888,
                     12288 bytes per frame, after the host's RGB565 conversion
  rom.txt            4-bit frames as PinMAME dumps them (hex digit per dot)
  host_a.888.txt, host_a.expected, host_b.888.txt, host_b.expected
                     two senders that can be told apart (red or blue marker
                     in the top left zone), for the two-hosts scenario
  gradient.expected  the RGB24 test image of libdmdutil's own test program
  noise.888.txt, noise.expected
                     120 frames of noise: every zone changes in every frame
                     and nothing compresses, the most a host can send (about
                     500 KB per second at 60 frames per second). Then 40
                     frames that are cheap to send, so a host that fell behind
                     can catch up before it closes.

The dump format: a line "0x" + time in ms as 8 hex digits, then one line per
row (6 hex digits per pixel, or 1 per dot), then an empty line.
"""
import random
import sys
from pathlib import Path

W, H = 128, 32


def through565(rgb):
    """What a host's RGB565 conversion and the display's expansion leave."""
    out = bytearray(len(rgb))
    for i in range(0, len(rgb), 3):
        r, g, b = rgb[i] >> 3, rgb[i + 1] >> 2, rgb[i + 2] >> 3
        out[i] = (r << 3) | (r >> 2)
        out[i + 1] = (g << 2) | (g >> 4)
        out[i + 2] = (b << 3) | (b >> 2)
    return bytes(out)


def frame(fn):
    buf = bytearray(W * H * 3)
    for y in range(H):
        for x in range(W):
            r, g, b = fn(x, y)
            i = (y * W + x) * 3
            buf[i], buf[i + 1], buf[i + 2] = r & 255, g & 255, b & 255
    return bytes(buf)


def gradient(seed):
    return frame(lambda x, y: (x * 2 + seed, y * 8 + seed * 3, (x ^ y) * 5 + seed * 7))


def bar(pos, colour, marker=None):
    def px(x, y):
        if marker is not None and x < 8 and y < 4:
            return marker
        return colour if pos <= x < pos + 6 else (0, 0, 0)
    return frame(px)


def dots(seed):
    return frame(lambda x, y: (255, 140, 0) if (x * 7 + y * 13 + seed * 5) % 11 < 3 else (0, 0, 0))


def halves(a, b):
    return frame(lambda x, y: a if x < 64 else b)


def checker():
    return frame(lambda x, y: (255, 255, 255) if (x // 8 + y // 4) % 2 else (0, 0, 248))


def noise(rng):
    return bytes(rng.getrandbits(8) for _ in range(W * H * 3))


def write_888(path, frames, step_ms):
    with open(path, "w", newline="\n") as f:
        for n, rgb in enumerate(frames):
            f.write("0x%08x\n" % (n * step_ms))
            for y in range(H):
                f.write(rgb[y * W * 3:(y + 1) * W * 3].hex() + "\n")
            f.write("\n")


def write_expected(path, frames):
    with open(path, "wb") as f:
        for rgb in frames:
            f.write(through565(rgb))


def check_distinct(frames, name):
    """Hosts send nothing for a frame equal to the one before, and the test
    counts frames: neighbours must differ after the RGB565 conversion."""
    shown = [through565(f) for f in frames]
    for a, b in zip(shown, shown[1:]):
        if a == b:
            raise SystemExit(f"{name}: two neighbouring frames are equal on the display")
    black = bytes(W * H * 3)
    if shown[0] == black or shown[-1] == black:
        raise SystemExit(f"{name}: must not start or end with a black frame")


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(20261223)

    # Everything the zone stream can do: a full picture, small changes, zones
    # going black, an all-black frame (the host sends ClearScreen), noise that
    # does not compress (the host sends those chunks raw), sparse dots.
    frames = [gradient(0)]
    frames += [bar(p, (255, 140, 0)) for p in range(0, 128, 8)]
    frames += [bytes(W * H * 3), noise(rng), noise(rng)]
    frames += [dots(s) for s in range(6)]
    frames += [gradient(40), bytes(W * H * 3)]
    frames += [halves((255, 0, 0), (0, 255, 0)), halves((0, 0, 255), (255, 255, 255))]
    frames += [gradient(s) for s in (80, 81, 82)]
    frames += [checker()]
    check_distinct(frames, "frames")
    write_888(out / "frames.888.txt", frames, 50)
    write_expected(out / "frames.expected", frames)

    # Two hosts. A runs long, B short.
    red, blue = (248, 0, 0), (0, 0, 248)
    host_a = [bar((n * 3) % 120 + 8, (0, 252, 0), red) for n in range(120)]
    host_b = [bar((n * 5) % 120 + 8, (248, 252, 248), blue) for n in range(16)]
    check_distinct(host_a, "host_a")
    check_distinct(host_b, "host_b")
    write_888(out / "host_a.888.txt", host_a, 50)
    write_expected(out / "host_a.expected", host_a)
    write_888(out / "host_b.888.txt", host_b, 50)
    write_expected(out / "host_b.expected", host_b)

    # 4-bit frames, the form a ROM's display takes on its way out of PinMAME.
    with open(out / "rom.txt", "w", newline="\n") as f:
        for n in range(30):
            f.write("0x%08x\n" % (n * 50))
            for y in range(H):
                if n % 10 == 9:
                    row = [0] * W
                elif n % 2 == 0:
                    row = [((x + n * 5) // 8 + y // 4) % 16 for x in range(W)]
                else:
                    row = [15 if (x * 3 + y * 7 + n) % 9 < 2 else 0 for x in range(W)]
                f.write("".join("%x" % v for v in row) + "\n")
            f.write("\n")

    worst = [noise(rng) for _ in range(120)]
    worst += [bar(n * 3, (255, 255, 255)) for n in range(40)]
    check_distinct(worst, "noise")
    write_888(out / "noise.888.txt", worst, 16)
    write_expected(out / "noise.expected", worst)

    # CreateImageRGB24() in libdmdutil's src/tools/test.h.
    grad = frame(lambda x, y: (255 * x // W, 255 * y // H, 128))
    write_expected(out / "gradient.expected", [grad])


if __name__ == "__main__":
    main()
