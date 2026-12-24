"""Any other message: a speech bubble in the message's colour, with three dots
that hop.

How icons work: icons.py.
"""
W = H = 16

NFRAMES = 8
FRAME_SEC = 0.15          # 8 x 0.15 = 1.20 s loop

# ---------------------------------------------------------------- geometry ---
BX0, BX1 = 1, 14          # bubble outline: left / right columns
BY0, BY1 = 2, 9           # bubble outline: top / bottom rows
                          # corners are omitted -> rounded silhouette
# Deliberately squat (14 x 8): a wide, shallow bubble leaves just enough
# interior for the dots to fill, so they read as the subject instead of
# floating in a void. Bubble + tail span y[2,12], centered-ish in 16 rows.
TAIL = ((3, 10), (4, 10), (5, 10),
        (3, 11), (4, 11),
        (3, 12))          # solid wedge tapering down-left, off the bottom edge

DOT_X = (3, 7, 11)        # left column of each 2x2 dot (dots span x, x+1)
DOT_Y = 6                 # resting top row of each dot (spans y, y+1)

# Per-dot vertical offset over the 8-step cycle: a single 2 px hop, then a
# 4-frame rest. Dot i reads this table at (k - 2*i), so the bump walks
# left -> right with a one-frame overlap between neighbours (organic, not
# metronomic) and everything is back at rest by the time the loop wraps.
DOT_RISE = (0, -1, -2, -1, 0, 0, 0, 0)

# Outline breath. THREE discrete levels only, not a smooth ramp's
# worth of near-identical tones. The floor is deliberately high: the
# display's gamma takes 0.72 down much further.
OUTLINE_LEVEL = (1.00, 0.86, 0.72)

# Which level each frame uses: a symmetric triangle held 2 frames per step,
# so exactly ONE breath per 1.20 s loop and every step (including 7 -> 0)
# moves at most one level. Calm, never strobing.
PULSE_IX = (0, 0, 1, 1, 2, 2, 1, 1)

SHADE = 0.70              # bottom / right / tail, relative to the lit edges

DOT_HOT = "ffffff"        # airborne dot
DOT_REST = "cfd3e0"       # dot sitting on the baseline

MIN_PEAK = 180            # normalize dark alert colors up to this peak
FALLBACK = (0, 170, 255)  # used only if the caller passes pure black

# ------------------------------------------------------------------ canvas ---
def canvas():
    return [[None] * W for _ in range(H)]

def px(g, x, y, c):
    x, y = int(x), int(y)
    if 0 <= x < W and 0 <= y < H:
        g[y][x] = c

# ----------------------------------------------------------------- palette ---
def _clamp8(v):
    v = int(v + 0.5) if v > 0 else 0
    return 255 if v > 255 else v

def norm_color(color):
    """Alert color -> a panel-safe (r, g, b): clamped, and scaled UP (hue
    preserved) if it is too dark to read as a lit outline. Bright colors
    pass through untouched."""
    try:
        r, g, b = (_clamp8(v) for v in tuple(color)[:3])
    except (TypeError, ValueError):
        return FALLBACK
    m = max(r, g, b)
    if m == 0:
        return FALLBACK
    if m < MIN_PEAK:
        k = MIN_PEAK / float(m)
        r, g, b = (_clamp8(v * k) for v in (r, g, b))
    return (r, g, b)

def shade(rgb, k):
    """rgb scaled by k -> 'rrggbb'."""
    return "%02x%02x%02x" % tuple(_clamp8(v * k) for v in rgb)

def palette(rgb):
    """[(hex, role), ...] - every color the loop can paint, brightest first.
    Also the legend source for the ASCII dump, so the debug output can never
    drift from the art."""
    out = []
    for i, lv in enumerate(OUTLINE_LEVEL):
        tag = "pulse %d/%d" % (i + 1, len(OUTLINE_LEVEL))
        out.append((shade(rgb, lv), "bubble top+left     (%s)" % tag))
        out.append((shade(rgb, lv * SHADE), "bubble bot+right+tail (%s)" % tag))
    out.append((DOT_HOT, "dot - airborne"))
    out.append((DOT_REST, "dot - resting"))
    return out

# ------------------------------------------------------------------ frames ---
def build_frame(k, rgb):
    """One canvas of the loop. k is taken mod NFRAMES, so callers may probe
    k = NFRAMES to prove the wrap is seamless."""
    k %= NFRAMES
    g = canvas()
    lvl = OUTLINE_LEVEL[PULSE_IX[k]]
    lit = shade(rgb, lvl)                   # key-lit edges
    dim = shade(rgb, lvl * SHADE)           # shaded edges

    for x in range(BX0 + 1, BX1):        # top / bottom, corners left open
        px(g, x, BY0, lit)
        px(g, x, BY1, dim)
    for y in range(BY0 + 1, BY1):        # left / right
        px(g, BX0, y, lit)
        px(g, BX1, y, dim)
    for (x, y) in TAIL:
        px(g, x, y, dim)

    for i, dx in enumerate(DOT_X):
        rise = DOT_RISE[(k - 2 * i) % NFRAMES]
        c = DOT_HOT if rise else DOT_REST
        y0 = DOT_Y + rise
        for yy in (y0, y0 + 1):
            for xx in (dx, dx + 1):
                px(g, xx, yy, c)
    return g

def frames_info(color):
    """Speech bubble in `color` + white typing dots. 8 frames, 1.20 s."""
    rgb = norm_color(color)
    return [(build_frame(k, rgb), FRAME_SEC) for k in range(NFRAMES)]

ANIMS = {"info": frames_info}
