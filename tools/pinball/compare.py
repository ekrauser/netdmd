#!/usr/bin/env python3
"""Compares what the harness recorded with what was sent. Used by run.sh.

  compare.py exact    RECORD EXPECTED       the display showed exactly these frames, in order
  compare.py dump     RECORD DUMP.888.txt   ... the frames libdmdutil itself dumped while playing
  compare.py indexed  RECORD ROM.txt        ... 4-bit frames, in whatever colours the host gave the levels
  compare.py dropped  RECORD EXPECTED       some frames may be missing; those shown are intact, in order, and the last one arrived
  compare.py contains RECORD EXPECTED       every expected frame was shown at some point
  compare.py png      RECORD IMAGE.png      a 128x32 image was shown, as RGB565 leaves it
  compare.py owners   RECORD A B            frames of host A, then B, then A again, each intact
  compare.py final    RECORD EXPECTED       report how the last frame differs (never fails)

RECORD is the harness's file: per frame 4 bytes time in ms, then 12288 bytes
RGB888. EXPECTED is raw RGB888, 12288 bytes per frame.

Frames repeated back to back are counted once: the sink submits a still
picture again every two seconds. Black frames at the very start and end of a
record are ignored: a host clears the display when it opens and closes it.
"""
import sys

W, H = 128, 32
SIZE = W * H * 3
BLACK = bytes(SIZE)


def read_record(path):
    data = open(path, "rb").read()
    step = 4 + SIZE
    if len(data) % step:
        raise SystemExit(f"FAIL {path}: {len(data)} bytes is not a whole number of frames")
    return [data[i + 4:i + step] for i in range(0, len(data), step)]


def read_raw(path):
    data = open(path, "rb").read()
    if len(data) % SIZE:
        raise SystemExit(f"FAIL {path}: not a whole number of frames")
    return [data[i:i + SIZE] for i in range(0, len(data), SIZE)]


def through565(rgb):
    out = bytearray(len(rgb))
    for i in range(0, len(rgb), 3):
        r, g, b = rgb[i] >> 3, rgb[i + 1] >> 2, rgb[i + 2] >> 3
        out[i] = (r << 3) | (r >> 2)
        out[i + 1] = (g << 2) | (g >> 4)
        out[i + 2] = (b << 3) | (b >> 2)
    return bytes(out)


def read_dump_888(path):
    """libdmdutil's .888.txt dump: '0x' time line, rows of 6 hex digits per pixel."""
    frames, rows = [], []
    for line in open(path):
        line = line.strip()
        if not line or line.lower().startswith("0x"):
            if rows:
                frames.append(bytes.fromhex("".join(rows)))
                rows = []
            continue
        rows.append(line)
    if rows:
        frames.append(bytes.fromhex("".join(rows)))
    for f in frames:
        if len(f) != SIZE:
            raise SystemExit(f"FAIL {path}: a frame of {len(f)} bytes, want {SIZE} (128x32)")
    return frames


def read_dump_txt(path):
    """A PinMAME-style dump: '0x' time line, rows of one hex digit per dot."""
    frames, rows = [], []
    for line in open(path):
        line = line.strip()
        if not line or line.lower().startswith("0x"):
            if rows:
                frames.append(bytes(int(c, 16) for c in "".join(rows)))
                rows = []
            continue
        rows.append(line)
    if rows:
        frames.append(bytes(int(c, 16) for c in "".join(rows)))
    return frames


def indexed(got, levels):
    """Each shown frame must be the sent frame with one colour per level."""
    got = trim_black(collapse(got))
    levels = collapse(levels)
    blank = bytes(W * H)
    while levels and levels[0] == blank:
        levels = levels[1:]
    while levels and levels[-1] == blank:
        levels = levels[:-1]
    palette = {}
    for n, (g, lv) in enumerate(zip(got, levels)):
        for i, level in enumerate(lv):
            colour = g[i * 3:i * 3 + 3]
            if palette.setdefault(level, colour) != colour:
                raise SystemExit(f"FAIL frame {n}: dot {i % W},{i // W} of level {level} is "
                                 f"{colour.hex()}, other dots of that level are {palette[level].hex()}")
    if len(got) != len(levels):
        raise SystemExit(f"FAIL {len(got)} frames shown, {len(levels)} sent")
    if palette.get(0, BLACK[:3]) != BLACK[:3]:
        raise SystemExit(f"FAIL level 0 is shown as {palette[0].hex()}, not black")
    ordered = [sum(palette[k]) for k in sorted(palette)]
    if ordered != sorted(ordered):
        raise SystemExit("FAIL a higher level is shown darker than a lower one")
    distinct = len(set(palette.values()))
    if distinct < 12:
        raise SystemExit(f"FAIL only {distinct} distinct colours for {len(palette)} levels")
    print(f"ok   {len(got)} frames shown, each the frame sent: {len(palette)} levels in "
          f"{distinct} colours, {palette[0].hex()} to {palette[max(palette)].hex()}")


def read_png(path):
    """A 128x32, 8-bit RGB or RGBA, non-interlaced PNG as raw RGB888."""
    import struct
    import zlib
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit(f"FAIL {path}: not a PNG")
    pos, idat, head = 8, b"", None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            head = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    width, height, depth, colour, _, _, interlace = head
    if (width, height, depth, interlace) != (W, H, 8, 0) or colour not in (2, 6):
        raise SystemExit(f"FAIL {path}: want 128x32, 8 bits, RGB or RGBA, not interlaced")
    bpp = 3 if colour == 2 else 4
    raw = zlib.decompress(idat)
    stride = width * bpp
    prev = bytearray(stride)
    out = bytearray()
    for y in range(height):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        for x in range(width):
            out += line[x * bpp:x * bpp + 3]
        prev = line
    return bytes(out)


def collapse(frames):
    out = []
    for f in frames:
        if not out or out[-1] != f:
            out.append(f)
    return out


def trim_black(frames):
    while frames and frames[0] == BLACK:
        frames = frames[1:]
    while frames and frames[-1] == BLACK:
        frames = frames[:-1]
    return frames


def differing_pixels(a, b):
    return sum(1 for i in range(0, SIZE, 3) if a[i:i + 3] != b[i:i + 3])


def exact(got, want, what):
    got = trim_black(collapse(got))
    want = trim_black(collapse(want))
    for n, (g, w) in enumerate(zip(got, want)):
        if g != w:
            raise SystemExit(f"FAIL {what}: frame {n} differs in {differing_pixels(g, w)} of {W * H} pixels")
    if len(got) != len(want):
        raise SystemExit(f"FAIL {what}: {len(got)} frames shown, {len(want)} sent")
    print(f"ok   {what}: {len(got)} frames shown, each identical to the frame sent")


def main():
    mode, record = sys.argv[1], read_record(sys.argv[2])
    if mode == "exact":
        exact(record, read_raw(sys.argv[3]), "frames")
    elif mode == "dump":
        exact(record, [through565(f) for f in read_dump_888(sys.argv[3])],
              "frames against libdmdutil's own dump")
    elif mode == "indexed":
        indexed(record, read_dump_txt(sys.argv[3]))
    elif mode == "dropped":
        got = trim_black(collapse(record))
        want = read_raw(sys.argv[3])
        at = 0
        for n, f in enumerate(got):
            try:
                at = want.index(f, at) + 1
            except ValueError:
                raise SystemExit(f"FAIL shown frame {n} is not one of the frames sent after the one before it")
        if not got or got[-1] != want[-1]:
            raise SystemExit("FAIL the last frame sent is not the last frame shown")
        print(f"ok   {len(got)} of {len(want)} frames shown, each intact and in order, ending on the last frame sent")
    elif mode == "contains":
        shown = set(record)
        want = read_raw(sys.argv[3])
        missing = [n for n, f in enumerate(want) if f not in shown]
        if missing:
            raise SystemExit(f"FAIL expected frame(s) {missing} never shown ({len(shown)} distinct frames recorded)")
        print(f"ok   {len(want)} expected frame(s) found among {len(shown)} distinct frames shown")
    elif mode == "png":
        want = through565(read_png(sys.argv[3]))
        if want not in record:
            best = min((differing_pixels(f, want) for f in record), default=W * H)
            raise SystemExit(f"FAIL the image was never shown; the closest of {len(record)} "
                             f"frames differs in {best} of {W * H} pixels")
        print(f"ok   the image was shown, identical in all {W * H} pixels")
    elif mode == "owners":
        a, b = set(read_raw(sys.argv[3])), set(read_raw(sys.argv[4]))
        runs = ""
        for n, f in enumerate(collapse(record)):
            if f == BLACK:
                continue
            who = "A" if f in a else "B" if f in b else "?"
            if who == "?":
                raise SystemExit(f"FAIL shown frame {n} is neither a frame of host A nor of host B")
            if not runs or runs[-1] != who:
                runs += who
        if runs != "ABA":
            raise SystemExit(f"FAIL display owners in order were '{runs}', want 'ABA'")
        print("ok   host A shown, then host B while it was connected, then host A again; every frame intact")
    elif mode == "final":
        want = read_raw(sys.argv[3])[-1]
        if not record:
            print("note no frames recorded")
        else:
            d = differing_pixels(record[-1], want)
            print(f"note last frame shown differs from the last frame sent in {d} of {W * H} pixels")
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
