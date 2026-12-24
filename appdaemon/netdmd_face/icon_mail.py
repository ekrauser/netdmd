"""Mail: an envelope opens, a letter slides out, twinkles and sinks back.

How icons work: icons.py.
"""
W = H = 16

# ------------------------------------------------------------------ layout ---
BX0, BX1 = 1, 14          # envelope body, left / right columns
TOP, BOT = 8, 14          # envelope body, top / bottom rows  (14 x 7 = 98 px)
CX0, CX1 = 7, 8           # the two centre columns the flap arms meet at
LX0, LX1 = 5, 10          # letter, left / right columns (6 wide)
LETTER_H = 7              # letter is taller than its 4 px of travel, so the
                          # bottom never lifts clear of the mouth
RISE_MAX = 4

# ----------------------------------------------------------------- palette ---
CREAM_HI = "fff0c4"       # flap arm - the lit fold edge
CREAM = "f0cf87"          # envelope face
CREAM_LO = "b98a33"       # envelope underside, bottom two rows
FOLD = "a85f10"           # shadow under the flap fold / the open mouth
PAPER = "ffffff"          # the letter, and the sparkle cores

MIN_PEAK = 210            # alert colors dimmer than this are scaled up
INK_NEUTRAL = 190         # an alert color this pale reads as "no color"...
INK_FALLBACK = "2f6bff"   # ...so the ruled lines borrow a legible ink instead
COLOR_FALLBACK = (255, 255, 255)

# ---------------------------------------------------------------- schedule ---
# One breath, 9 frames, 1.20 s. RISE is a symmetric ramp with the peak held
# for two frames (long enough for the sparkle to twinkle); FLAP_DY is the
# apex offset from TOP, positive = folded down over the body, negative =
# lifted above it. Frame 8 -> frame 0 is one more step of the same fall.
RISE = (0, 1, 2, 3, 4, 4, 3, 2, 1)
FLAP_DY = (3, 1, -1, -3, -4, -4, -3, -1, 1)
SPARK = (None, None, None, None, 0, 1, None, None, None)
SECS = (0.20, 0.11, 0.11, 0.12, 0.16, 0.16, 0.12, 0.11, 0.11)

# Permanently black air, clear of the body, the letter and the flap wings.
# Deliberately off-axis from each other - a symmetric pair at the same height
# reads as a face, a staggered pair reads as a shimmer.
SPARKS = ((2, 3), (12, 1))


# ------------------------------------------------------------------ canvas ---
def canvas():
    return [[None] * W for _ in range(H)]


def px(g, x, y, c):
    x, y = int(x), int(y)
    if 0 <= x < W and 0 <= y < H:
        g[y][x] = c


def hspan(g, x0, x1, y, c):
    for x in range(x0, x1 + 1):
        px(g, x, y, c)


# ----------------------------------------------------------------- palette ---
def _clamp8(v):
    v = int(v + 0.5) if v > 0 else 0
    return 255 if v > 255 else v


def norm_color(color):
    """Alert color -> a panel-safe (r, g, b): clamped, and scaled UP (hue and
    channel ratios preserved) when it is too dark to survive gamma 2.8."""
    try:
        r, g, b = (_clamp8(v) for v in tuple(color)[:3])
    except (TypeError, ValueError):
        return COLOR_FALLBACK
    m = max(r, g, b)
    if m == 0:
        return COLOR_FALLBACK
    if m < MIN_PEAK:
        k = MIN_PEAK / float(m)
        r, g, b = (_clamp8(v * k) for v in (r, g, b))
    return (r, g, b)


def _hex(rgb):
    return "%02x%02x%02x" % tuple(_clamp8(v) for v in rgb)


def accents(color):
    """(ink, spark) hexes for one alert color.

    `spark` is always the alert color - a white-cored twinkle with tinted
    arms reads at any hue. `ink` is the same color unless it is so pale that
    ruled lines would vanish into the white paper, in which case the letter
    falls back to a legible blue so it still looks written on."""
    rgb = norm_color(color)
    ink = _hex(rgb)
    if min(rgb) > INK_NEUTRAL:
        ink = INK_FALLBACK
    return ink, _hex(rgb)


# ---------------------------------------------------------------- envelope ---
def draw_body(g):
    """The envelope face: flat cream lit from above, the bottom two rows
    dropped to the shade tone so a 14 x 7 slab reads as a paper object with a
    thickness rather than a rectangle."""
    for y in range(TOP, BOT + 1):
        hspan(g, BX0, BX1, y, CREAM_LO if y >= BOT - 1 else CREAM)


def _arm(x0, x1, dy):
    """Pixels of one flap arm, hinged at the body's top corner (column x0)
    and meeting the centre (column x1) at TOP + dy.

    Each column is filled between the ideal line's value at its two edges,
    so the diagonal is connected (no knight's-move gaps) and thickens
    exactly where the slope is steep - which is what a folded paper edge
    catching the light actually looks like."""
    denom = float(x1 - x0)
    step = 1 if x1 >= x0 else -1
    out = []
    for x in range(x0, x1 + step, step):
        ys = []
        for edge in (-0.5, 0.5):
            t = ((x + edge * step) - x0) / denom
            t = 0.0 if t < 0.0 else (1.0 if t > 1.0 else t)
            ys.append(TOP + dy * t)
        for y in range(int(round(min(ys))), int(round(max(ys))) + 1):
            out.append((x, y))
    return out


def flap_pixels(dy):
    return _arm(BX0, CX0, dy) + _arm(BX1, CX1, dy)


def draw_flap(g, dy):
    pts = flap_pixels(dy)
    arm = set(pts)
    for (x, y) in pts:                      # shadow first, arm wins overlaps
        if (x, y + 1) not in arm and TOP <= y + 1 <= BOT:
            px(g, x, y + 1, FOLD)
    for (x, y) in pts:
        px(g, x, y, CREAM_HI)


def draw_letter(g, rise, ink):
    """Letter with its top edge `rise` rows above the envelope mouth, clipped
    to y < TOP so the paper is swallowed by the envelope instead of floating
    in front of it.

    Whenever paper is showing, the mouth row directly under it is darkened:
    that one dark slot is what turns "a white block overlapping a cream block"
    into "paper coming out of an envelope"."""
    if rise <= 0:
        return
    hspan(g, LX0 - 1, LX1 + 1, TOP, FOLD)   # one column proud of the paper, so
                                            # the slot never leaves a stranded
                                            # cream pixel beside the letter
    ty = TOP - rise
    for ly in range(LETTER_H):
        y = ty + ly
        if y < 0 or y >= TOP:
            continue
        hspan(g, LX0, LX1, y, PAPER)
        if ly % 2 == 1:                     # ruled lines, inset by one column
            hspan(g, LX0 + 1, LX1 - 1, y, ink)


def draw_sparks(g, phase, spark):
    """Two twinkles alternating big (5 px plus) / small (3 px bar), so the
    peak of the breath shimmers instead of blinking on and off."""
    for i, (x, y) in enumerate(SPARKS):
        px(g, x, y, PAPER)
        px(g, x - 1, y, spark)
        px(g, x + 1, y, spark)
        if (phase + i) % 2 == 0:
            px(g, x, y - 1, spark)
            px(g, x, y + 1, spark)


# ------------------------------------------------------------------ frames ---
def build_frame(k, ink, spark):
    """One canvas of the loop. k is taken mod len(RISE), so a caller may probe
    k = len(RISE) to prove the wrap is seamless."""
    k %= len(RISE)
    g = canvas()
    draw_body(g)
    draw_flap(g, FLAP_DY[k])
    draw_letter(g, RISE[k], ink)
    if SPARK[k] is not None:
        draw_sparks(g, SPARK[k], spark)
    return g


def frames_mail(color):
    """color = (r, g, b) of the alert's message text; tints the letter's ruled
    lines and the sparkles. Returns [(canvas, seconds), ...] - 9 frames, 1.20 s
    of envelope breathing."""
    ink, spark = accents(color)
    return [(build_frame(k, ink, spark), SECS[k]) for k in range(len(RISE))]


ANIMS = {"mail": frames_mail}
