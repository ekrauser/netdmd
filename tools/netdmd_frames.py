"""Shared by the netdmd test senders (send_raw.py, ddp_send.py,
dmdstream_send.py): test patterns, image files, PPM output, pacing, and the
options every sender has. Python 3 standard library only.

A frame here is `bytes`: width * height pixels, three bytes each (R, G, B),
row by row from the top left. That is the layout of netdmd's Frame.
"""

import os
import random
import re
import struct
import sys
import time
import zlib

WIDTH = 128
HEIGHT = 32
FRAME_BYTES = WIDTH * HEIGHT * 3
RAW_PORT = 12288  # the simulator's raw test port: kRawPort in src/sim/raw_sink.h


class ToolError(Exception):
    """Something the user can fix. Printed without a traceback."""


# ------------------------------------------------------------------ patterns

_BARS = (
    (255, 255, 255),  # white
    (255, 255, 0),    # yellow
    (0, 255, 255),    # cyan
    (0, 255, 0),      # green
    (255, 0, 255),    # magenta
    (255, 0, 0),      # red
    (0, 0, 255),      # blue
    (0, 0, 0),        # black
)


def bars(width, height):
    """Eight vertical colour bars: white, yellow, cyan, green, magenta, red,
    blue, black, left to right."""
    row = b"".join(bytes(_BARS[x * 8 // width]) for x in range(width))
    return row * height


def solid(width, height, rgb):
    return bytes(rgb) * (width * height)


_RAINBOW_STEPS = 96


def _rainbow(i):
    """Colour i of a fully saturated colour wheel of _RAINBOW_STEPS steps."""
    sixth, pos = divmod(i * 6, _RAINBOW_STEPS)
    up = pos * 255 // (_RAINBOW_STEPS - 1)
    down = 255 - up
    return ((255, up, 0), (down, 255, 0), (0, 255, up),
            (0, down, 255), (up, 0, 255), (255, 0, down))[sixth]


_RAINBOW = b"".join(bytes(_rainbow(i)) for i in range(_RAINBOW_STEPS))


def moving(width, height, index):
    """Frame `index` of an animation: diagonal rainbow stripes that shift one
    pixel a frame, and a white bar four pixels wide that moves two pixels a
    frame. At 128 pixels wide it repeats after 192 frames."""
    strip = _RAINBOW * (width // _RAINBOW_STEPS + 2)
    bar = [(index * 2 + k) % width for k in range(4)]
    rows = []
    for y in range(height):
        start = ((y + index) % _RAINBOW_STEPS) * 3
        row = bytearray(strip[start:start + width * 3])
        for x in bar:
            row[x * 3:x * 3 + 3] = b"\xff\xff\xff"
        rows.append(bytes(row))
    return b"".join(rows)


def noise(width, height, seed, index):
    """Random pixels, the same for the same seed and index. Every byte is
    arbitrary, so a frame that arrives shifted, swapped or cut is noticed."""
    n = width * height * 3
    rng = random.Random(seed * 1000003 + index)
    return rng.getrandbits(n * 8).to_bytes(n, "little")


# -------------------------------------------------------------- image files

def write_ppm(path, width, height, rgb):
    """Binary PPM (P6), the format the simulator's --dump writes."""
    if len(rgb) != width * height * 3:
        raise ValueError("pixel data does not match %dx%d" % (width, height))
    with open(path, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (width, height))
        f.write(rgb)


def read_ppm(path):
    """Returns (width, height, rgb) of a binary PPM with 8 bits a channel."""
    with open(path, "rb") as f:
        data = f.read()
    return _parse_ppm(data, path)


def _parse_ppm(data, path):
    # Header: magic, width, height, maxval, separated by whitespace, with
    # '#' comments allowed; one whitespace byte, then the pixels.
    fields = []
    pos = 0
    while len(fields) < 4:
        m = re.compile(rb"\s*(?:#[^\n]*\n\s*)*(\S+)").match(data, pos)
        if not m:
            raise ToolError("%s: not a PPM file" % path)
        fields.append(m.group(1))
        pos = m.end()
    if fields[0] != b"P6":
        raise ToolError("%s: only binary PPM (P6) is read" % path)
    try:
        width, height, maxval = (int(v) for v in fields[1:])
    except ValueError:
        raise ToolError("%s: bad PPM header" % path)
    if maxval != 255:
        raise ToolError("%s: only 8 bits a channel is read (maxval 255)" % path)
    pixels = data[pos + 1:pos + 1 + width * height * 3]
    if len(pixels) != width * height * 3:
        raise ToolError("%s: PPM pixel data is cut short" % path)
    return width, height, pixels


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def _parse_png(data, path):
    """A PNG reader for the common cases: up to 8 bits a sample, not
    interlaced. Transparency is blended onto black."""
    pos = 8
    header = None
    palette = None
    transparency = None
    packed = []
    while pos + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            transparency = body
        elif kind == b"IDAT":
            packed.append(body)
        elif kind == b"IEND":
            break
    if header is None:
        raise ToolError("%s: not a PNG file" % path)
    width, height, depth, colour, _, _, interlace = header
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(colour)
    # Fewer than 8 bits a sample exists for grey and palette images only.
    depth_ok = depth == 8 or (depth in (1, 2, 4) and colour in (0, 3))
    if not depth_ok or interlace != 0 or channels is None:
        raise ToolError(
            "%s: only PNG with up to 8 bits a channel and no interlacing is "
            "read. Convert it, for example with: "
            "convert IN -depth 8 -interlace none OUT.ppm" % path)
    if colour == 3 and palette is None:
        raise ToolError("%s: PNG palette is missing" % path)
    try:
        raw = zlib.decompress(b"".join(packed))
    except zlib.error as e:
        raise ToolError("%s: bad PNG data (%s)" % (path, e))
    stride = (width * channels * depth + 7) // 8  # bytes in a row
    step = max(1, channels * depth // 8)          # bytes in a pixel, for filters
    if len(raw) < (stride + 1) * height:
        raise ToolError("%s: PNG pixel data is cut short" % path)

    # Undo the per-row filters.
    rows = bytearray()
    prev = bytearray(stride)
    for y in range(height):
        at = y * (stride + 1)
        kind = raw[at]
        line = bytearray(raw[at + 1:at + 1 + stride])
        if kind == 1:
            for i in range(step, stride):
                line[i] = (line[i] + line[i - step]) & 255
        elif kind == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif kind == 3:
            for i in range(stride):
                left = line[i - step] if i >= step else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 255
        elif kind == 4:
            for i in range(stride):
                left = line[i - step] if i >= step else 0
                up_left = prev[i - step] if i >= step else 0
                line[i] = (line[i] + _paeth(left, prev[i], up_left)) & 255
        elif kind != 0:
            raise ToolError("%s: bad PNG filter" % path)
        if depth == 8:
            rows += line
        else:
            # Unpack to one byte a sample. Grey is scaled up to 0..255; a
            # palette entry number stays as it is.
            top = (1 << depth) - 1
            for x in range(width):
                shift = 8 - depth - (x * depth) % 8
                value = (line[x * depth // 8] >> shift) & top
                rows.append(value * 255 // top if colour == 0 else value)
        prev = line

    # To RGB.
    out = bytearray(width * height * 3)
    for p in range(width * height):
        at = p * channels
        alpha = 255
        if colour == 0:
            r = g = b = rows[at]
        elif colour == 2:
            r, g, b = rows[at:at + 3]
        elif colour == 3:
            entry = rows[at]
            r, g, b = (palette[entry * 3:entry * 3 + 3] + b"\0\0\0")[:3]
            if transparency is not None and entry < len(transparency):
                alpha = transparency[entry]
        elif colour == 4:
            r = g = b = rows[at]
            alpha = rows[at + 1]
        else:
            r, g, b, alpha = rows[at:at + 4]
        if alpha != 255:
            r = (r * alpha + 127) // 255
            g = (g * alpha + 127) // 255
            b = (b * alpha + 127) // 255
        out[p * 3:p * 3 + 3] = bytes((r, g, b))
    return width, height, bytes(out)


def read_image(path):
    """Returns (width, height, rgb) of a PPM or PNG file."""
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as e:
        raise ToolError("%s: %s" % (path, e.strerror))
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return _parse_png(data, path)
    if data[:2] == b"P6":
        return _parse_ppm(data, path)
    raise ToolError("%s: not a PNG or a binary PPM (P6) file" % path)


def fit(rgb, src_w, src_h, width, height):
    """Scales to fit inside width x height (nearest pixel, proportions kept)
    and centres the result on black."""
    scale = min(width / src_w, height / src_h)
    new_w = max(1, min(width, round(src_w * scale)))
    new_h = max(1, min(height, round(src_h * scale)))
    x0 = (width - new_w) // 2
    y0 = (height - new_h) // 2
    out = bytearray(width * height * 3)
    for y in range(new_h):
        sy = min(src_h - 1, int((y + 0.5) * src_h / new_h))
        for x in range(new_w):
            sx = min(src_w - 1, int((x + 0.5) * src_w / new_w))
            src = (sy * src_w + sx) * 3
            dst = ((y0 + y) * width + x0 + x) * 3
            out[dst:dst + 3] = rgb[src:src + 3]
    return bytes(out)


def load_image(path, width, height, scale_to_fit):
    src_w, src_h, rgb = read_image(path)
    if (src_w, src_h) == (width, height):
        return rgb
    if not scale_to_fit:
        raise ToolError(
            "%s is %dx%d and the frame is %dx%d. Give --fit to scale it."
            % (path, src_w, src_h, width, height))
    return fit(rgb, src_w, src_h, width, height)


# ------------------------------------------------------------------ options

def add_common_arguments(parser, default_port):
    """The options every sender has: where to send, what and how fast."""
    to = parser.add_argument_group("where")
    to.add_argument("--host", default="127.0.0.1",
                    help="where the display is (default 127.0.0.1)")
    to.add_argument("--port", type=int, default=None,
                    help="default %d" % default_port)
    to.add_argument("--port-offset", type=int, default=0, metavar="N",
                    help="added to the default port; give the simulator's "
                         "--port-offset")
    what = parser.add_argument_group(
        "what (one of these, default --pattern bars)")
    source = what.add_mutually_exclusive_group()
    source.add_argument("--pattern", choices=("bars", "moving", "noise"),
                        help="bars: eight colour bars. moving: an animation. "
                             "noise: random pixels from --seed")
    source.add_argument("--image", metavar="FILE",
                        help="a PNG or binary PPM file of the frame's size")
    source.add_argument("--color", metavar="RRGGBB",
                        help="one colour, in hex")
    what.add_argument("--fit", action="store_true",
                      help="scale an --image of another size to fit, "
                           "proportions kept, centred on black")
    what.add_argument("--seed", type=int, default=1,
                      help="for --pattern noise (default 1)")
    how = parser.add_argument_group("how many, how fast")
    how.add_argument("--count", type=int, default=None, metavar="N",
                     help="frames to send; 0 is until Ctrl-C. Default 1, or 0 "
                          "for --pattern moving. A still picture is sent N "
                          "times over")
    how.add_argument("--fps", type=float, default=30.0,
                     help="frames a second (default 30); 0 is no pause")
    how.add_argument("--record", metavar="DIR",
                     help="also write every frame sent to DIR as "
                          "sent-NNNNNN.ppm, numbered on from what is there")


def port_of(args, default_port):
    port = args.port if args.port is not None else default_port + args.port_offset
    if not 1 <= port <= 65535:
        raise ToolError("port %d is outside 1 to 65535" % port)
    return port


def _source(args, width, height):
    """Returns (function from frame index to frame, whether it animates)."""
    if args.image:
        still = load_image(args.image, width, height, args.fit)
        return (lambda i: still), False
    if args.color:
        if not re.fullmatch(r"[0-9a-fA-F]{6}", args.color):
            raise ToolError("--color needs six hex digits, for example ff8000")
        still = solid(width, height, bytes.fromhex(args.color))
        return (lambda i: still), False
    if args.pattern == "moving":
        return (lambda i: moving(width, height, i)), True
    if args.pattern == "noise":
        return (lambda i: noise(width, height, args.seed, i)), False
    still = bars(width, height)
    return (lambda i: still), False


def frames(args, width=WIDTH, height=HEIGHT):
    """Yields (index, frame) at the rate and for the count the options ask."""
    if args.fps < 0:
        raise ToolError("--fps cannot be negative")
    make, animated = _source(args, width, height)
    count = args.count
    if count is None:
        count = 0 if animated else 1
    if count < 0:
        raise ToolError("--count cannot be negative")
    period = 1.0 / args.fps if args.fps > 0 else 0.0
    due = time.monotonic()
    index = 0
    while count == 0 or index < count:
        if period:
            now = time.monotonic()
            if due > now:
                time.sleep(due - now)
            elif now - due > period:
                due = now  # fell behind: do not try to catch up in a burst
            due += period
        yield index, make(index)
        index += 1


class Recorder:
    """--record: writes each frame sent as sent-NNNNNN.ppm. tools/sim_check.py
    compares such a directory with what the simulator dumped."""

    def __init__(self, directory):
        self.directory = directory
        self.number = 0
        if directory:
            os.makedirs(directory, exist_ok=True)
            for name in os.listdir(directory):
                m = re.fullmatch(r"sent-(\d+)\.ppm", name)
                if m:
                    self.number = max(self.number, int(m.group(1)))

    def write(self, width, height, rgb):
        if not self.directory:
            return
        self.number += 1
        write_ppm(os.path.join(self.directory, "sent-%06d.ppm" % self.number),
                  width, height, rgb)


def run(main):
    """Runs a sender's main(): errors the user can fix are one line on stderr
    and exit status 1; Ctrl-C ends quietly."""
    try:
        main()
    except ToolError as e:
        sys.exit("%s: error: %s" % (os.path.basename(sys.argv[0]), e))
    except OSError as e:
        sys.exit("%s: error: %s" % (os.path.basename(sys.argv[0]),
                                    e.strerror or e))
    except KeyboardInterrupt:
        sys.exit(130)
