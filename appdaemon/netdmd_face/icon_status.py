"""Three states told apart by shape first: ok (a check that draws itself), warn
(a round badge with an exclamation mark), crit (a red X that slams in).

How icons work: icons.py.
"""
N = 16

# ---------------------------------------------------------------- canvas ---
def _canvas():
    return [[None] * N for _ in range(N)]

def _px(g, x, y, c):
    x, y = int(x), int(y)
    if 0 <= x < N and 0 <= y < N:
        g[y][x] = c

def _hx(r, g, b):
    def q(v):
        v = int(v + 0.5)
        return 0 if v < 0 else (255 if v > 255 else v)
    return "%02x%02x%02x" % (q(r), q(g), q(b))

def _dim(h, f):
    """Scale a palette hex by f. Never called with an f low enough to zero
    every channel - a "000000" cell would be a lit-but-invisible pixel, and
    the test rejects those outright."""
    return _hx(int(h[0:2], 16) * f, int(h[2:4], 16) * f, int(h[4:6], 16) * f)

def _accent(color, f, fallback):
    """Glow tint from the alert colour at intensity f. The colour is
    NORMALISED (brightest channel -> 255) before scaling, so a dark alert
    colour still produces a visible halo; a black or garbage colour falls
    back to the icon's own accent so the glow never silently vanishes."""
    try:
        r, g, b = (int(v) for v in tuple(color)[:3])
    except (TypeError, ValueError):
        return _dim(fallback, f)
    r = 0 if r < 0 else (255 if r > 255 else r)
    g = 0 if g < 0 else (255 if g > 255 else g)
    b = 0 if b < 0 else (255 if b > 255 else b)
    m = max(r, g, b)
    if m < 12:
        return _dim(fallback, f)
    s = 255.0 / m
    return _hx(r * s * f, g * s * f, b * s * f)

def _spans(spans):
    """[(y, x0, x1), ...] -> set of (x, y)."""
    return {(x, y) for (y, x0, x1) in spans for x in range(x0, x1 + 1)}

def _edge(mask):
    """4-neighbour perimeter of a filled mask (the shape's rim)."""
    return {(x, y) for (x, y) in mask
            if not all((x + dx, y + dy) in mask
                       for (dx, dy) in ((1, 0), (-1, 0), (0, 1), (0, -1)))}

def _ring(mask):
    """8-neighbour halo shell just outside `mask`, clipped to the canvas."""
    out = set()
    for (x, y) in mask:
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                p = (x + dx, y + dy)
                if 0 <= p[0] < N and 0 <= p[1] < N and p not in mask:
                    out.add(p)
    return out

# ================================================================= "ok" ====
# A 45-degree check drawn as 12 ordered COLUMNS (short arm 5, long arm 7),
# each column 3 px tall -> ~2.1 px measured perpendicular to the stroke,
# chunky enough to survive at 16x16. Listed as (x, y-of-top-pixel) in STROKE
# ORDER, so "how much is drawn" is just a prefix length. The elbow is index
# 4, i.e. the end of the short arm, which is why the draw-on beats below
# stop exactly there on beat 2 and "short arm, then long arm" reads.
CHECK_COLS = [(2, 6), (3, 7), (4, 8), (5, 9), (6, 10),           # short arm
              (7, 9), (8, 8), (9, 7), (10, 6), (11, 5),          # long arm
              (12, 4), (13, 3)]

OK_NIB = "d6ffdd"      # the pen tip: leading column of the live stroke
OK_CORE = "4dff6a"     # bright stroke (top 2 px of each drawn column)
OK_SHADE = "18c437"    # stroke underside, so the diagonal reads bevelled
OK_GHOST = "0b4a18"    # dim trace of the finished check, always present
OK_SETTLE = "1e8a33"   # mid tone the completed check fades through on wrap

CHECK_MASK = {(x, yt + d) for (x, yt) in CHECK_COLS for d in (0, 1, 2)}
CHECK_RING1 = _ring(CHECK_MASK)
CHECK_RING2 = _ring(CHECK_MASK | CHECK_RING1)

def _draw_check(g, n_hot, base, nib=False):
    """Paint all 12 columns. The first n_hot are the live stroke, the rest
    are `base` (the ghost trace, or the settle tone). The ghost is why the
    draw-on phase is never near-blank AND why the wrap keeps a constant
    silhouette. `nib` brightens the leading column so the eye has a pen tip
    to follow instead of just watching an edge creep."""
    for i, (x, yt) in enumerate(CHECK_COLS):
        for d in (0, 1, 2):
            if i < n_hot:
                if nib and i == n_hot - 1 and d < 2:
                    c = OK_NIB
                else:
                    c = OK_SHADE if d == 2 else OK_CORE
            else:
                c = base
            _px(g, x, yt + d, c)

#           columns drawn, seconds
OK_DRAW = ((2, 0.10), (5, 0.10), (8, 0.10), (12, 0.12))
# Glow level per bloom beat, and how much of it the outer shell keeps. Levels
# are deliberately high: gamma 2.8 turns 0.40 in into 0.08 out, so anything
# below ~0.35 is simply not on the panel and the bloom would be a no-op.
# The ceiling is set by the check's own SHADE tone (#18c437, luminance 128):
# push the halo past that and the stroke stops being the brightest thing in
# the tile, which is the one thing a confirmation icon may not do.
OK_GLOW = ((0.34, 0.16), (0.55, 0.20), (0.34, 0.16))
OK_GLOW_OUTER = 0.45

def frames_ok(color):
    """8 frames / 1.10 s. Four snappy draw-on beats (2, 5, 8, 12 of the 12
    columns - beat 2 lands the elbow), then a three-beat glow bloom around
    the finished check (inner shell, inner+outer at the peak, inner shell)
    tinted with the alert colour, then one settle beat that steps the whole
    check down to a mid tone so the wrap back to the ghost is a fade rather
    than a blackout."""
    out = []
    for n, s in OK_DRAW:
        g = _canvas()
        _draw_check(g, n, OK_GHOST, nib=(n < 12))
        out.append((g, s))
    for lvl, s in OK_GLOW:
        g = _canvas()
        c1 = _accent(color, lvl, OK_CORE)
        for (x, y) in CHECK_RING1:
            _px(g, x, y, c1)
        if lvl > 0.5:                            # outer shell only at the peak
            c2 = _accent(color, lvl * OK_GLOW_OUTER, OK_CORE)
            for (x, y) in CHECK_RING2:
                _px(g, x, y, c2)
        _draw_check(g, 12, OK_GHOST)             # halo is painted UNDER the check
        out.append((g, s))
    g = _canvas()
    _draw_check(g, 0, OK_SETTLE)                 # wrap: same cells, mid tone
    out.append((g, 0.16))
    return out

# =============================================================== "warn" ====
# A ROUND badge - a 12 px disc in rows 2..13 - NOT a triangle. icon_alarm
# owns the warning triangle for life-safety alerts; a webhook "WARN" must
# never be mistaken for smoke or gas, so this one is unmistakably circular
# and its mass (about 100 lit px) sets it apart from the check and the X,
# which are thin strokes. Rows 2..13 leave a clear margin for the 1 px bob
# and the halo ring to live in without clipping.
DISC_SPANS = [(2, 6, 9), (3, 4, 11), (4, 3, 12), (5, 3, 12),
              (6, 2, 13), (7, 2, 13), (8, 2, 13), (9, 2, 13),
              (10, 3, 12), (11, 3, 12), (12, 4, 11), (13, 6, 9)]

# Exclamation: 2 px bar over a 2 px dot, carved OUT of the disc. Rows 4..11,
# which leaves two badge rows above and two below - centred by eye, not by
# arithmetic, because the disc's chamfered top and bottom read as smaller
# than they measure.
BANG_SPANS = [(y, 7, 8) for y in range(4, 9)] + [(10, 7, 8), (11, 7, 8)]

WARN_RIM = "ffe14d"    # bright yellow perimeter - the badge's raised edge
WARN_FILL = "ffa50c"   # amber body
WARN_DEEP = "e06a00"   # shaded lower body, gives the disc some volume

def _disc_masks():
    """(body, rim, cut-out). The rim is computed on the FULL disc and the
    exclamation removed afterwards, so the glyph stays a clean hole instead
    of growing its own bright outline around the inside."""
    disc = _spans(DISC_SPANS)
    bang = _spans(BANG_SPANS)
    rim = _edge(disc) - bang
    return (disc - rim) - bang, rim, bang

DISC_BODY, DISC_RIM, DISC_BANG = _disc_masks()
DISC = DISC_BODY | DISC_RIM | DISC_BANG
DISC_RING = _ring(DISC)

# Key light from the upper left: the shaded tone starts past a DIAGONAL
# terminator, not a horizontal line. A flat horizontal split reads as a seam
# painted across the badge; a diagonal one reads as a sphere.
DISC_DEEP = {(x, y) for (x, y) in DISC_BODY if (x - 7.5) + (y - 7.5) > 3.0}

# One breath per loop. Everything is a closed cycle: the last entry steps
# back into the first without a jump, which is what "seamless" means here.
WARN_BRI = (0.60, 0.76, 0.92, 1.00, 0.86, 0.72)   # brightness of the badge
WARN_BOB = (0, 0, -1, -1, 0, 0)                   # 1 px lift at the top
WARN_GLOW = (0.00, 0.18, 0.34, 0.44, 0.20, 0.00)  # halo, 0 at both ends
WARN_SEC = (0.20, 0.16, 0.16, 0.22, 0.16, 0.18)   # -> 1.08 s

def frames_warn(color):
    """6 frames / 1.08 s. The whole badge breathes 0.60 -> 1.00 -> 0.72 and
    lifts 1 px on the two brightest beats, with a colour-tinted halo that
    swells and dies with the breath. Frame 5 and frame 0 share bob 0 and no
    halo, so the wrap keeps an identical silhouette and only the tone steps
    0.72 -> 0.60 - the breath never restarts with a visible hitch."""
    out = []
    for k in range(len(WARN_BRI)):
        g = _canvas()
        f, dy = WARN_BRI[k], WARN_BOB[k]
        if WARN_GLOW[k] > 0:
            c = _accent(color, WARN_GLOW[k], WARN_RIM)
            for (x, y) in DISC_RING:
                _px(g, x, y + dy, c)
        fill, deep = _dim(WARN_FILL, f), _dim(WARN_DEEP, f)
        for (x, y) in DISC_BODY:
            _px(g, x, y + dy, deep if (x, y) in DISC_DEEP else fill)
        rim = _dim(WARN_RIM, f)
        for (x, y) in DISC_RIM:
            _px(g, x, y + dy, rim)
        for (x, y) in DISC_BANG:                 # carve the glyph back out
            _px(g, x, y + dy, None)
        out.append((g, WARN_SEC[k]))
    return out

# =============================================================== "crit" ====
# Two 2 px diagonals, arm B the exact mirror of arm A about x = 8, so the
# cross meets on (8,7)/(8,8) and the X is symmetric. Each arm has an outer
# "core" pixel and an inner "shade" pixel -> bevelled strokes, not flat bars.
def _x_split():
    ac, ash, bc, bsh = set(), set(), set(), set()
    for i in range(10):
        ac.add((3 + i, 3 + i)); ash.add((4 + i, 3 + i))
        bc.add((13 - i, 3 + i)); bsh.add((12 - i, 3 + i))
    return ac, ash, bc, bsh

XA_CORE, XA_SH, XB_CORE, XB_SH = _x_split()
X_MASK = XA_CORE | XA_SH | XB_CORE | XB_SH
X_HEART = {(7, 7), (8, 7), (7, 8), (8, 8)}      # where the arms cross

# Shrapnel: four 2 px dashes continuing the diagonals past the arm tips,
# always lit so the X's outer extent is stable, plus four extreme-corner
# pixels that only appear on an IMPACT frame - the burst is the loudest
# single cue that something just landed.
X_SPARK = [(2, 2), (1, 1), (13, 2), (14, 1),
           (2, 13), (1, 14), (13, 13), (14, 14)]
X_BURST = [(0, 0), (15, 0), (0, 15), (15, 15)]

CRIT = dict(                       # (core, shade) per intensity step
    flash=("ffffff", "ffc0c0"),    # the moment a stroke lands
    hot=("ff7a5a", "ff2626"),      # angry pulse peak
    brt=("ff2f2f", "b01010"),
    mid=("d01c1c", "7a0a0a"),
    emb=("7a0c0c", "3e0606"),      # ember the loop resets through
)

#     arm A,  arm B,   paint A last?, burst, spark, heart, seconds
CRIT_SEQ = [("flash", "emb", True, True, 0.85, False, 0.09),   # A slams in
            ("brt", "emb", True, False, 0.35, False, 0.12),
            ("brt", "flash", False, True, 0.85, False, 0.09),  # B slams in
            ("brt", "brt", True, False, 0.35, False, 0.14),    # cross complete
            ("hot", "hot", True, True, 0.75, True, 0.13),      # angry peak
            ("brt", "brt", True, False, 0.35, False, 0.13),
            ("mid", "mid", True, False, 0.28, False, 0.14),
            ("emb", "emb", True, False, 0.25, False, 0.16)]    # -> wraps to slam

def _paint_arm(g, core, shade, pal):
    for (x, y) in shade:
        _px(g, x, y, pal[1])
    for (x, y) in core:
        _px(g, x, y, pal[0])

def frames_crit(color):
    """8 frames / 1.00 s. Both arms exist on every frame - the un-struck one
    sits at ember, which gamma 2.8 crushes to almost nothing on the panel -
    so the X silhouette is stable in the data while the eye only sees the
    struck arm. The dimmer arm is painted FIRST so the brighter one owns the
    two shared centre pixels, otherwise the cross looks chipped. Impact
    frames add the corner burst and flash the heart white."""
    out = []
    for (ta, tb, a_last, burst, spark, heart, s) in CRIT_SEQ:
        g = _canvas()
        c = _accent(color, spark, CRIT["brt"][0])
        for (x, y) in X_SPARK:
            _px(g, x, y, c)
        if burst:
            for (x, y) in X_BURST:
                _px(g, x, y, c)
        if a_last:
            _paint_arm(g, XB_CORE, XB_SH, CRIT[tb])
            _paint_arm(g, XA_CORE, XA_SH, CRIT[ta])
        else:
            _paint_arm(g, XA_CORE, XA_SH, CRIT[ta])
            _paint_arm(g, XB_CORE, XB_SH, CRIT[tb])
        if heart:
            for (x, y) in X_HEART:
                _px(g, x, y, "ffffff")
        out.append((g, s))
    return out

# ------------------------------------------------------------------ export ---
ANIMS = {"ok": frames_ok, "warn": frames_warn, "crit": frames_crit}
