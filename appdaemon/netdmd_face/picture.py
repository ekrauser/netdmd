"""The pictures: the weather face and the alerts, 128x32.

  x 0..31    sun, moon, fog and wind: the condition's animated 32x32 art
  0..127     everything with clouds: they roll across behind the text (clouds.py)
  x 33..106  the time, 22 rows high, in the theme's three colours
  x 110..127 the temperature
  row 23     a bar that fills with the seconds
  rows 25..  weekday and date on the left, the condition on the right
  behind it  the weather itself, over the whole width

face() and message() return 12288 bytes, R G B, row by row, WITHOUT gamma: the
display applies its own. Both are pure functions of their arguments, so any
moment can be drawn again.
"""
import math
import unicodedata

from . import art, clouds as banks, colours, fonts

W, H = 128, 32
SCROLL_PX_S = 38.0          # alert text speed
MSG_X0 = 36                 # the text window starts here; the icon is left of it

COND_TEXT = {0: "SUNNY", 1: "CLEAR", 2: "PARTLY", 3: "CLOUDY", 4: "RAIN",
             5: "STORM", 6: "SNOW", 7: "FOG", 8: "WINDY", 9: "PARTLY"}
# top, middle and bottom of the clock digits
ACCENT = {"cyberpunk": ((0, 229, 255), (160, 60, 255), (255, 47, 160)),
          "synthwave": ((255, 226, 120), (255, 140, 60), (255, 62, 90)),
          "terminal": ((210, 255, 120), (57, 255, 20), (0, 140, 40))}
GLOW = {"cyberpunk": (0, 12, 30), "synthwave": (6, 18, 32), "terminal": (2, 20, 4)}
# In synthwave each weather has its own light along the bottom edge.
GLOW_WEATHER = {0: (38, 14, 0), 1: (0, 14, 38), 2: (34, 16, 2), 4: (0, 24, 32), 5: (4, 8, 34),
                6: (10, 24, 44), 7: (20, 24, 20), 8: (0, 28, 28), 9: (0, 14, 36)}
# the condition's word in synthwave
WORD = {0: (255, 214, 96), 1: (170, 214, 255), 4: (90, 205, 255), 5: (190, 206, 255), 6: (228, 244, 255),
        8: (140, 240, 222), 9: (170, 214, 255)}

# the temperature's digits: 4 wide, 9 high
TALL = {ch: rows.split() for ch, rows in {
    "0": ".##. #..# #..# #..# #..# #..# #..# #..# .##.",
    "1": "..#. .##. #.#. ..#. ..#. ..#. ..#. ..#. .###",
    "2": ".##. #..# ...# ...# ..#. .#.. #... #... ####",
    "3": ".##. #..# ...# ...# .##. ...# ...# #..# .##.",
    "4": "#..# #..# #..# #..# #### ...# ...# ...# ...#",
    "5": "#### #... #... ###. ...# ...# ...# #..# .##.",
    "6": ".##. #..# #... #... ###. #..# #..# #..# .##.",
    "7": "#### ...# ...# ..#. ..#. ..#. .#.. .#.. .#..",
    "8": ".##. #..# #..# #..# .##. #..# #..# #..# .##.",
    "9": ".##. #..# #..# #..# .### ...# ...# #..# .##.",
    "-": ".... .... .... .... ###. .... .... .... ....",
}.items()}
DIGIT = {ch: [int.from_bytes(fonts.DIGITS[(i * 22 + r) * 2:(i * 22 + r) * 2 + 2], "big")
              for r in range(22)] for i, ch in enumerate("0123456789:")}


# ---------------------------------------------------------------- helpers ---
def mix(a, b, k):
    return (a[0] + (b[0] - a[0]) * k, a[1] + (b[1] - a[1]) * k, a[2] + (b[2] - a[2]) * k)


def scale(c, k):
    return (c[0] * k, c[1] * k, c[2] * k)


def lift(c):
    """Deep blue is nearly black to the eye: move dark colours towards white."""
    lum = (0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2]) / 255
    return mix(c, (255, 255, 255), max(0.0, 0.38 - lum) * 1.3)


def rnd(n):
    """Repeatable noise in 0..1."""
    n = (n * 374761393 + 668265263) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFF) / 65535.0


def theme(name):
    for t in art.THEMES:
        if t["key"] == name:
            return t
    raise KeyError(f"unknown theme {name!r}")


class Buf:
    """A frame being drawn: one colour of floats per pixel."""

    def __init__(self, rows=None):
        self.p = [c for c in (rows or [(0.0, 0.0, 0.0)] * H) for _ in range(W)]

    def put(self, x, y, c):
        if 0 <= x < W and 0 <= y < H:
            self.p[y * W + x] = c

    def add(self, x, y, c, k):
        if 0 <= x < W and 0 <= y < H:
            o = self.p[y * W + x]
            self.p[y * W + x] = (o[0] + c[0] * k, o[1] + c[1] * k, o[2] + c[2] * k)

    def halo(self, pts, k):
        """Darken the picture around some pixels, so that they stand out."""
        near = set()
        for (x, y) in pts:
            for dy in (-1, 0, 1):
                near.update(((x - 1, y + dy), (x, y + dy), (x + 1, y + dy)))
        p = self.p
        for (x, y) in near:
            if 0 <= x < W and 0 <= y < H:
                p[y * W + x] = scale(p[y * W + x], k)

    def out(self):
        return bytes([255 if v > 255 else int(v) if v > 0 else 0 for c in self.p for v in c])


# -------------------------------------------------------------- backdrops ---
def _rain(b, t, th, n, speed):
    c = art.hx(th["rain"]["drop"])
    for i in range(n):
        sp = speed * (0.75 + 0.5 * rnd(i * 7 + 1))
        ln = 3 + int(rnd(i * 7 + 2) * 3)
        far = 0.62 * (0.45 + 0.55 * rnd(i * 7 + 3))
        d = t * sp + rnd(i * 7 + 4) * (H + 10)
        lap, y = int(d // (H + 10)), d % (H + 10) - 5
        x0 = rnd(i * 7 + 5 + lap * 131) * (W + 12)
        for s in range(ln):
            b.add(int(x0 - (y - s) * 0.3), int(y - s), c, far * (1 - s / ln))
        if y > H - 2:                     # it hits the bottom edge
            sx, a = int(x0 - (H - 1) * 0.3), max(0.0, 1 - (y - H + 2) / 5)
            for dx in (-2, -1, 1, 2):
                b.add(sx + dx, H - 1 - (abs(dx) == 1), c, 0.5 * a)


def _stars(b, t, th):
    pal = [art.hx(c) for c in th["moon"]["twinkle"]]
    for i in range(44):
        tw = 0.5 + 0.5 * math.sin(t * (0.6 + 1.8 * rnd(i * 5 + 1)) + 6.28 * rnd(i * 5 + 2))
        b.add(int(rnd(i * 5 + 3) * W), int(rnd(i * 5 + 4) * H), pal[i % 3],
              0.6 * (0.15 + 0.85 * tw * tw))
    m = t % 9.0                           # a shooting star, now and then
    if m < 0.7:
        lap = int(t // 9)
        x, y = 40 + rnd(lap * 3 + 1) * 80 - m * 70, 1 + rnd(lap * 3 + 2) * 6 + m * 22
        for s in range(9):
            b.add(int(x + s), int(y - s * 0.32), (255, 255, 255), 0.7 * (1 - s / 9))


def _snow(b, t, th):
    c, g = art.hx(th["snow"]["flake"]), art.hx(th["snow"]["ground"])
    for i in range(48):
        d = t * (3.5 + 5 * rnd(i * 6 + 1)) + rnd(i * 6 + 2) * (H + 2)
        x = rnd(i * 6 + 3 + int(d // (H + 2)) * 97) * W + 2.2 * math.sin(t * 0.9 + i)
        b.add(int(x) % W, int(d % (H + 2)), c, 0.25 + 0.5 * rnd(i * 6 + 4))
    for x in range(W):
        b.put(x, H - 1, scale(g, 0.8))
        if math.sin(x * 0.13) + math.sin(x * 0.31 + 2) > 0.5:
            b.put(x, H - 2, scale(g, 0.55))


def _drift(b, t, col, k, speed, bands):
    """Slow banks of cloud or fog."""
    for (cy, wd, ph) in bands:
        for x in range(W):
            mid = cy + 2.5 * math.sin(x * 0.045 + ph + t * speed)
            a = k * (0.55 + 0.45 * math.sin(x * 0.09 - t * speed * 2.3 + ph * 3))
            for y in range(max(0, int(mid - wd) + 1), min(H, int(mid + wd) + 1)):
                b.add(x, y, col, a * (1 - abs(y - mid) / wd))


def _wind(b, t, th):
    cols = [art.hx(th["wind"][q]) for q in ("l1", "l2", "l3")]
    for i in range(15):
        d = t * (45 + 50 * rnd(i * 4 + 1)) + rnd(i * 4 + 2) * (W + 50)
        y = rnd(i * 4 + 3 + int(d // (W + 50)) * 53) * H
        ln = 10 + int(16 * rnd(i * 4 + 4))
        for s in range(ln):
            x = d % (W + 50) - s
            b.add(int(x), int(y + 1.3 * math.sin(x * 0.09 + i)), cols[i % 3], 0.4 * (1 - s / ln))


def _beam_table(cx, cy, beam, glow):
    """Per pixel around the sun's centre: which of 256 directions, how strong
    the beam and the glow are there, how far towards the second colour it is."""
    out = []
    for y in range(H):
        for x in range(W):
            r = math.hypot(x - cx, y - cy)
            out.append((int((math.atan2(y - cy, x - cx) / (2 * math.pi) % 1.0) * 256) & 255,
                        beam * max(0.0, 1 - r / 120), glow * max(0.0, 1 - r / 34), min(1.0, r / 90)))
    return out


BALL = (11, 10, 7.6)        # sun or moon behind clouds: x, y, radius
_BEAM = _beam_table(15.5, 15.5, 0.20, 0.16)
_BEAM_BALL = _beam_table(BALL[0], BALL[1], 0.24, 0.30)


def _sunbeams(b, t, th, table):
    c1, c2 = art.hx(th["sun"]["disc"]), art.hx(th["sun"]["rays"])
    ray = [max(0.0, math.sin(a / 256 * 2 * math.pi * 9 + t * 0.5)) ** 2 for a in range(256)]
    p = b.p
    for i, (a, beam, glow, far) in enumerate(table):
        k = beam * ray[a] + glow
        if k > 0.004:
            c, o = mix(c1, c2, far), p[i]
            p[i] = (o[0] + c[0] * k, o[1] + c[1] * k, o[2] + c[2] * k)


def _ball(b, hi, mid, lo):
    """The sun or the moon, shaded, with a smooth edge."""
    cx, cy, r = BALL
    for y in range(int(cy - r) - 1, int(cy + r) + 2):
        for x in range(int(cx - r) - 1, int(cx + r) + 2):
            a = min(1.0, r + 0.5 - math.hypot(x - cx, y - cy))
            if a > 0 and x >= 0 and y >= 0:
                k = min(1.0, math.hypot(x - cx + r * .35, y - cy + r * .4) / (r * 1.5))
                c = mix(hi, mid, k * 2) if k < .5 else mix(mid, lo, k * 2 - 1)
                b.p[y * W + x] = mix(b.p[y * W + x], c, a)


def _moon(b, th):
    disc, crater = art.hx(th["moon"]["disc"]), art.hx(th["moon"]["crater"])
    for y in range(H):
        for x in range(36):
            b.add(x, y, disc, 0.13 * max(0.0, 1 - math.hypot(x - BALL[0], y - BALL[1]) / 24))
    _ball(b, mix(disc, (255, 255, 255), .4), disc, mix(disc, crater, .8))
    for (x, y) in ((8, 8), (9, 8), (8, 9), (13, 6), (14, 11), (13, 12), (14, 12), (9, 13)):
        b.put(x, y, mix(b.p[y * W + x], crater, .55))


# ------------------------------------------------------- clouds and weather ---
STRIKE_S = 6.0              # from one lightning strike to the next
# Behind the text a cloud is darker, or the time gets hard to read.
FADE = tuple(1.0 if x < 26 else max(0.42, 1 - (x - 26) / 22) for x in range(W))
# offset: kind, brightness of the far and the mid bank, speed, the near bank,
# its speed in pixels a second, how far down it sits
SKY = {2: ("day", 0.0, 0.34, 1.0, "low", 4.0, 0),
       3: ("day", 0.30, 0.46, 1.0, "near", 5.0, -1),
       4: ("rain", 0.26, 0.40, 1.5, "near", 5.0, -7),
       5: ("storm", 0.26, 0.38, 2.2, "near", 7.0, -8),
       6: ("snow", 0.22, 0.34, 1.0, "near", 5.0, -6),
       9: ("night", 0.0, 0.34, 1.0, "low", 4.0, 0)}


def _flicker(t):
    """How bright lightning is just now: two quick strokes, then an ember."""
    q = t % STRIKE_S
    return 1.0 if q < .10 else .15 if q < .18 else .8 if q < .27 else max(0.0, .5 - (q - .27) * 1.6)


def _bolt(b, t, col):
    """From the cloud to the ground, another shape at every strike."""
    q = t % STRIKE_S
    if q > .45:
        return
    k, seed = 1.0 if q < .27 else 1 - (q - .27) / .18, int(t // STRIKE_S)
    x, slope, turn, y0 = 17.0, 0.0, 0, 15
    for y in range(y0, H):
        if turn <= 0:
            turn = 2 + int(rnd(seed * 31 + y) * 3)
            slope = (rnd(seed * 17 + y * 5) - .62) * 2.6
        turn -= 1
        x += slope
        b.add(int(x), y, mix(col, (255, 255, 255), .75), k)
        for dx, a in ((-1, .35), (1, .55), (2, .15)):
            b.add(int(x) + dx, y, col, a * k)
        if y == y0 + 6:
            for s in range(1, 7):             # a side branch
                b.add(int(x + s * 1.5), y + s, col, .65 * k * (1 - s / 8))


def _shower(b, t, th, n, speed):
    """Rain out of the big cloud, left of the text: brighter than the rest."""
    c = mix(art.hx(th["rain"]["drop"]), (255, 255, 255), .15)
    y0, span = 22, H - 22 + 6
    for i in range(n):
        d = t * speed * (0.8 + 0.4 * rnd(i * 5 + 1)) + rnd(i * 5 + 2) * span
        lap, y = int(d // span), d % span + y0 - 2
        x = (i + rnd(i * 5 + 3 + lap * 77)) / n * 40
        for s in range(4):
            if y - s >= y0 - 1:
                b.add(int(x - (y - s - y0) * .3), int(y - s), c, .80 * (1 - s / 4))
        if y > H - 1.5:                       # it hits the bottom edge
            for dx in (-1, 1):
                b.add(int(x - (H - y0) * .3) + dx, H - 1, c, .4)


def _flakes(b, t, th, n):
    """Big flakes out of the big cloud, swinging as they fall."""
    big, small = art.hx(th["snow"]["flake"]), art.hx(th["snow"]["small"])
    y0, span = 20, H - 1 - 20
    for i in range(n):
        d = t * (3.0 + 2.2 * rnd(i * 9 + 1)) + rnd(i * 9 + 2) * span
        lap, y = int(d // span), int(y0 + d % span)
        x = int((i + rnd(i * 9 + 3 + lap * 53)) / n * 34 + 1.6 * math.sin(t * 1.1 + i * 2))
        a = min(1.0, (d % span) / 2)
        b.add(x, y, big, a)
        if i % 2 == 0 and y < H - 2:
            for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                b.add(x + dx, y + dy, small, .55 * a)


def _clouds(b, off, t, th, ramp):
    kind, far, mid, wind, near, near_speed, dy = SKY[off]
    lit = _flicker(t) if kind == "storm" else 0.0
    if far:
        banks.lay_bank(b.p, "far", banks.bank_ramp(ramp, kind, far), t * 1.1 * wind)
    banks.lay_bank(b.p, "mid", banks.bank_ramp(ramp, kind, mid), t * 2.4 * wind)
    if lit > .3:                              # the sky behind the time lights up too
        c, cx = art.hx(th["storm"]["lit"]), 40 + 80 * rnd(int(t // STRIKE_S) * 7 + 3)
        for y in range(H):
            for x in range(W):
                b.add(x, y, c, .30 * lit * max(.15, 1 - math.hypot(x - cx, (y - 8) * 2) / 60))
    if kind == "rain":
        _rain(b, t, th, 70, 26.0)
        _shower(b, t, th, 14, 24.0)
    elif kind == "storm":
        _rain(b, t, th, 90, 36.0)
        _shower(b, t, th, 18, 32.0)
        _bolt(b, t, art.hx(th["storm"]["flash"]))
    elif kind == "snow":
        _snow(b, t, th)
        _flakes(b, t, th, 10)
    banks.lay_bank(b.p, near, banks.bank_ramp(ramp, "flash" if lit > .6 else kind, 0.92),
                       t * near_speed, FADE, dy)


def _backdrop(off, t, th, ramp):
    glow = GLOW_WEATHER.get(off, GLOW["synthwave"]) if th["key"] == "synthwave" else GLOW[th["key"]]
    b = Buf([scale(glow, (y / (H - 1)) ** 2) for y in range(H)])
    if off == 0:
        _sunbeams(b, t, th, _BEAM)
    elif off == 1:
        _stars(b, t, th)
    elif off == 2:
        _sunbeams(b, t, th, _BEAM_BALL)
        disc, rays, hi = (art.hx(th["sun"][q]) for q in ("disc", "rays", "hi"))
        _ball(b, hi, disc, mix(disc, rays, .5))
    elif off == 7:
        _drift(b, t, art.hx(th["fog"]["mid"]), 0.42, 0.35,
               [(5, 4, 0), (13, 5, 1.7), (22, 5, 3.6), (29, 4, 5.1)])
    elif off == 8:
        _wind(b, t, th)
    elif off == 9:
        _stars(b, t, th)
        _moon(b, th)
    if off in SKY:
        _clouds(b, off, t, th, ramp)
    return b


_ART = {}


def _art(b, off, t, th):
    key = (th["key"], off)
    if key not in _ART:
        draw, order, sec = art.CONDITIONS[off]
        made = draw(th)
        poses = [made[k] for k in order]
        _ART[key] = ([[(y * W + x, art.hx(g[y][x])) for y in range(32) for x in range(32)
                       if g[y][x]] for g in poses], sec)
    poses, sec = _ART[key]
    for (i, c) in poses[int(t / sec) % len(poses)]:
        b.p[i] = c


# ------------------------------------------------------------------- text ---
def small_width(s):
    return sum(fonts.SMALL_WIDTHS[ord(c) - 32] + 1 for c in s) - 1


def _small(b, s, x, y, col):
    pts = []
    for c in s:
        i = ord(c) - 32
        wd = fonts.SMALL_WIDTHS[i]
        pts += [(x + k, y + r) for r in range(8) for k in range(wd)
                if fonts.SMALL[i * 8 + r] & (0x80 >> k)]
        x += wd + 1
    b.halo(pts, 0.12)
    for (px, py) in pts:
        b.put(px, py, col)


def _digit(ch, x, y):
    wd = 4 if ch == ":" else 16
    return [(x + c, y + r) for r, bits in enumerate(DIGIT[ch]) for c in range(wd)
            if bits & (0x8000 >> c)]


def _clock(b, text, before, sec, x, cols, t):
    """The time. A digit that changed rolls in from below in the first 0.8 s
    of the minute; the colon breathes once a second; a glint runs across."""
    roll = 0 if sec > 0.8 else int(round((1 - sec / 0.8) ** 2 * 24))
    pts = []
    for ch, old in zip(text, before):
        if ch == ":":
            a = 0.675 + 0.325 * math.cos(sec * 2 * math.pi)
            pts += [(q, a) for q in _digit(ch, x, 0)]
        elif roll and old != ch:
            pts += [(q, 1.0) for q in _digit(ch, x, roll) + _digit(old, x, roll - 24)
                    if 0 <= q[1] < 22]
        else:
            pts += [(q, 1.0) for q in _digit(ch, x, 0)]
        x += (4 if ch == ":" else 16) + 2
    b.halo([q for q, _ in pts], 0.10)
    glint = (t % 7.0) * 100 - 20
    for (px, py), a in pts:
        k = py / 21.0
        c = mix(cols[0], cols[1], k * 2) if k < 0.5 else mix(cols[1], cols[2], k * 2 - 1)
        g = 1 - abs(px - 30 + py * 0.6 - glint) / 5.0
        if g > 0:
            c = mix(c, (255, 255, 255), 0.75 * g)
        b.put(px, py, scale(c, a) if a < 1 else c)


# --------------------------------------------------------------- pictures ---
def face(t, clock, before, sec, date, temp, temp_f, condition, offset, sun_elev, theme_name,
         clouds=None):
    """The weather face.

    t         seconds on any steady clock: drives the animation
    clock     "14:05"; before = the minute before it; sec = 0.0 .. 59.99
    date      ("WED", "DEC", "23")
    clouds    a name in clouds.py's PALETTES; anything else: the theme's own colours
    temp      the number to show; temp_f = the same in Fahrenheit, for its colour
    condition Home Assistant's word for the weather, for the text colours
    offset    which picture: a key of COND_TEXT
    sun_elev  degrees above the horizon"""
    th, cols = theme(theme_name), ACCENT[theme_name]
    if theme_name == "synthwave":
        c_temp, c_word = colours.heat(temp_f), WORD.get(offset, (255, 222, 180))
    else:
        c_temp, c_word = (lift(c) for c in colours.gradient(temp_f, condition, sun_elev, theme_name)[:2])
    b = _backdrop(offset, t, th, banks.ramp_for(theme_name, clouds, offset))
    if offset not in SKY:
        _art(b, offset, t, th)
    _clock(b, clock, before, sec, 33, cols, t)

    txt, c = "%d" % round(temp), c_temp
    x0 = 125 - len(txt) * 5
    pts = [(x0 + i * 5 + k, r) for i, ch in enumerate(txt)
           for r, row in enumerate(TALL[ch], 1) for k, dot in enumerate(row) if dot == "#"]
    pts += [(125, 2), (126, 2), (125, 3), (126, 3)]       # the degree sign
    b.halo(pts, 0.12)
    for (px, py) in pts:
        b.put(px, py, c)

    head = sec / 60.0 * 94
    for i in range(94):
        k = 0.35 + 0.65 * max(0.0, 1 - (head - i) / 14) if i < head else 0.10
        b.put(33 + i, 23, scale(mix(cols[2], cols[0], i / 94), k))

    word = COND_TEXT[offset]
    x1 = W - small_width(word)
    day = " ".join(date)
    if 34 + small_width(day) + 6 > x1:
        day = f"{date[0]} {date[2]}"
    _small(b, day, 34, 25, scale(mix(cols[1], (255, 255, 255), 0.45), 0.95))
    _small(b, word, x1, 25, c_word)
    return b.out()


def plain(text):
    """What the font can show: accents are taken off, anything else is left out."""
    return "".join(c for c in unicodedata.normalize("NFKD", text) if 32 <= ord(c) < 127)


def _span(text):
    return sum(fonts.SMALL_WIDTHS[ord(c) - 32] + 1 for c in text) * 2 + W - MSG_X0


def message_pass(text):
    """Seconds one pass of the text takes: in at the right edge, out at the
    icon."""
    return _span(plain(text)) / SCROLL_PX_S


def message(t, text, color, icon=None):
    """An alert, t seconds after it began: the icon (an icons.Animation) at
    double size on the left, the text at double size running past it."""
    text = plain(text)
    pulse = 0.5 + 0.5 * math.sin(t * 5)
    b = Buf([scale(color, 0.05 + 0.10 * pulse * (abs(y - 15.5) / 15.5) ** 3) for y in range(H)])
    x_min = MSG_X0 if icon else 0
    gx = W - int((t * SCROLL_PX_S) % _span(text))
    white = mix(color, (255, 255, 255), 0.55)
    rows = [mix(white, color, r / 15.0) for r in range(16)]
    for ch in text:
        i = ord(ch) - 32
        wd = fonts.SMALL_WIDTHS[i]
        if gx + wd * 2 > x_min and gx < W:
            for r in range(16):
                bits = fonts.SMALL[i * 8 + r // 2]
                for k in range(wd * 2):
                    if bits & (0x80 >> k // 2) and gx + k >= x_min:
                        b.put(gx + k, 8 + r, rows[r])
        gx += (wd + 1) * 2
    if icon:
        for y in range(H):
            b.p[y * W:y * W + MSG_X0 - 1] = [(0, 0, 0)] * (MSG_X0 - 1)
        for y, row in enumerate(icon.at(t)):
            for x, cell in enumerate(row):
                if cell:
                    c = art.hx(cell)
                    for (dx, dy) in ((0, 0), (1, 0), (0, 1), (1, 1)):
                        b.put(1 + x * 2 + dx, y * 2 + dy, c)
    return b.out()
