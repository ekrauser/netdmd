"""A door left open: it swings in its frame, and light in the message's colour
floods what it uncovers.

How icons work: icons.py.
"""
SIZE = 16

# ------------------------------------------------------------- geometry ---
JAMB_L, JAMB_R = 1, 14      # frame uprights
LINTEL_Y = 1                # frame head
SILL_Y = 14                 # threshold - the under-door light leak
FLOOR_Y = 15                # floorboards + the spill pool
OPEN_X0, OPEN_X1 = 2, 13    # doorway interior: 12 columns
OPEN_Y0, OPEN_Y1 = 2, 13    # doorway interior: 12 rows
HINGE_X = OPEN_X0           # the panel is pinned here and never leaves

# ---------------------------------------------------------- wood palette ---
# Three separable VALUE bands, because the alert color can be any hue and a
# warm-on-warm icon (orange glow behind orange wood) turns to mush:
#   pale cream  -> the frame, the brightest structure, outlines the whole icon
#   mid tan     -> the door slab, clearly below the frame and the glow
#   dark brown  -> stile / free edge / outlines, a near-off shadow line that
#                  keeps the slab's boundary crisp against the flood behind it
FRAME_LIT = "ffdca8"        # jambs + lintel, catching room light
PANEL = "cf8b3c"            # door slab
PANEL_LT = "edb96a"         # raised centre panel
PANEL_DK = "8a4e1c"         # hinge stile / free edge / panel outline
HINGE_PIN = "ffe9c0"        # the two hinge plates on the stile
KNOB = "fff4d0"             # brass knob on the lock stile
FLOOR = "b87c34"            # floorboards

# How much of the alert color each rim-lit surface picks up. Single source of
# truth: _build paints from these and palette_roles() labels from them, so the
# legend can never drift out of step with the art.
JAMB_TINT = 0.50            # the far jamb faces into the opening
STILE_TINT = 0.25           # the door's lock stile only glazes it

_DEFAULT_GLOW = (255.0, 168.0, 48.0)   # amber, if `color` is unusable/black


# ------------------------------------------------------------ color math ---
def _norm(color):
    """Alert color scaled so its brightest channel is 255 (hue preserved)."""
    try:
        r, g, b = (float(v) for v in tuple(color)[:3])
    except (TypeError, ValueError):
        return _DEFAULT_GLOW
    r, g, b = (max(0.0, v) for v in (r, g, b))
    m = max(r, g, b)
    if m < 1.0:
        return _DEFAULT_GLOW
    k = 255.0 / m
    return (r * k, g * k, b * k)


def _mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def _scale(c, f):
    return tuple(v * f for v in c)


def _hex(c):
    return "%02x%02x%02x" % tuple(max(0, min(255, int(round(v)))) for v in c)


def _rgb(h):
    return tuple(float(int(h[i:i + 2], 16)) for i in (0, 2, 4))


def _tint(wood, glow, t):
    """A wood tone with `t` of the alert color rubbed into it - used for the
    rim light on the door's free edge and on the right-hand jamb."""
    return _hex(_mix(_rgb(wood), _rgb(glow), t))


def _palette(color):
    """Glow ramp for one alert color, brightest first.

    Nothing dips below 0.58 of full: gamma 2.8 turns 0.58 into ~0.23 on the
    panel, which is the dimmest tone that still reads as lit rather than as
    a smear of mud.

    "peak" only takes 0.35 of the way to white. Pushed further it lands on
    the same pale cream as the frame - and gamma, which crushes the low
    channels hardest, then makes the two indistinguishable on the panel.
    """
    base = _norm(color)
    return {
        "peak": _hex(_mix(base, (255.0, 255.0, 255.0), 0.35)),
        "hi": _hex(base),
        "mid": _hex(_scale(base, 0.76)),
        "lo": _hex(_scale(base, 0.58)),
    }


# ---------------------------------------------------------------- canvas ---
def _canvas():
    return [[None] * SIZE for _ in range(SIZE)]


def _px(g, x, y, c):
    x, y = int(x), int(y)
    if 0 <= x < SIZE and 0 <= y < SIZE:
        g[y][x] = c


def _hspan(g, x0, x1, y, c):
    for x in range(int(x0), int(x1) + 1):
        _px(g, x, y, c)


def _vspan(g, x, y0, y1, c):
    for y in range(int(y0), int(y1) + 1):
        _px(g, x, y, c)


# --------------------------------------------------------------- drawing ---
def _opening(g, w, core, soft, hot):
    """The lit room behind the door.

    The whole interior is flooded FIRST and the panel painted over it, so
    the wedge the foreshortened panel no longer covers (above its top edge
    and below its bottom edge) shows light rather than a hole. Filling only
    the exposed columns instead punches black notches into the middle of a
    lit doorway, which reads as damage rather than as perspective.

    The column immediately outboard of the free edge is the HOT slot: once
    the door is off the stop it goes brighter than the rest of the opening,
    giving the swing a hard bright bar to carry it.

    The sill strip is lit in every frame, at full `core` even when the door
    is nearly shut - that under-door leak is what says "left open", and it
    guarantees the alert color appears somewhere in every single frame.
    """
    for y in range(OPEN_Y0, OPEN_Y1 + 1):
        _hspan(g, OPEN_X0, OPEN_X1, y, core)
    _hspan(g, OPEN_X0, OPEN_X1, OPEN_Y0, soft)      # ceiling shadow
    slot = OPEN_X0 + w
    if slot <= OPEN_X1:
        _vspan(g, slot, OPEN_Y0, OPEN_Y1, hot)
    _hspan(g, OPEN_X0, OPEN_X1, SILL_Y, core)       # under-door leak


def _doorframe(g, jamb_r):
    """Tan lintel and two uprights. The right jamb takes a rim light from
    the spill (it faces into the opening), which is what stops the frame
    reading as a flat rectangle."""
    _hspan(g, JAMB_L, JAMB_R, LINTEL_Y, FRAME_LIT)
    _vspan(g, JAMB_L, LINTEL_Y, SILL_Y, FRAME_LIT)
    _vspan(g, JAMB_R, LINTEL_Y, SILL_Y, jamb_r)


def _panel(g, w, inset, rim):
    """The door itself, hinged at HINGE_X and swinging away from the viewer.

    Column i sits at depth t = i/(w-1) and its top and bottom edges converge
    by round(inset * t) rows, so the free edge is short and the hinge edge
    is full height. That convergence IS the swing.

    Edge treatment, left to right: dark hinge stile, tan slab, a RIM-LIT lock
    stile, then a DARK free edge butted against the brightest glow in the
    frame. Bright-dark-bright at the boundary is what keeps the slab from
    dissolving into the flood behind it - a rim light laid directly against
    the hot slot would merge with it and lose the silhouette."""
    span = {}
    for i in range(w):
        x = HINGE_X + i
        t = (i / float(w - 1)) if w > 1 else 1.0
        ins = int(inset * t + 0.5)
        top, bot = OPEN_Y0 + ins, OPEN_Y1 - ins
        span[i] = (top, bot)
        if i == 0 or i == w - 1:
            _vspan(g, x, top, bot, PANEL_DK)        # stile / shadowed edge
        elif i == w - 2:
            _vspan(g, x, top, bot, rim)             # rim-lit lock stile
        else:
            _vspan(g, x, top, bot, PANEL)
    if w >= 7:                                      # recessed centre panel
        for i in range(2, w - 3):
            top, bot = span[i]
            top, bot = top + 2, bot - 2
            edge = (i == 2 or i == w - 4)
            for y in range(top, bot + 1):
                _px(g, HINGE_X + i, y,
                    PANEL_DK if (edge or y == top or y == bot) else PANEL_LT)
    for y in (4, 5, 10, 11):                        # hinge plates
        _px(g, HINGE_X, y, HINGE_PIN)
    kx = HINGE_X + max(1, w - 3)                    # knob, inboard of the stile
    _px(g, kx, 8, KNOB)
    _px(g, kx, 9, PANEL_DK)


# reach -> (halo half-width over the lintel, floor-spill half-width). The
# lift never reaches the tile edge: the top corners stay dark so the frame
# keeps a silhouette instead of bleeding into a full-width bar.
_BLOOM = {0: (0, 0), 1: (2, 0), 2: (3, 1), 3: (4, 1), 4: (5, 2)}


def _bloom(g, w, reach, hot, hal):
    """Light escaping the frame: a bar over the lintel, and a shaft on the
    floor cast by the part of the doorway the door has UNCOVERED.

    The pool starts at the door's free edge and runs to the far jamb, so it
    grows leftward across the floorboards in lockstep with the swing - the
    floor reports the motion a second time, low in the tile where the eye is
    already tracking the widening opening. The floorboards stop at the jambs
    so the bottom corners stay dark until the spill reaches them; that
    reserved darkness is what gives the tile a silhouette."""
    lift, spill = _BLOOM[reach]
    if lift:
        _hspan(g, 8 - lift, 7 + lift, LINTEL_Y - 1, hal)
    _hspan(g, JAMB_L, JAMB_R, FLOOR_Y, FLOOR)
    pool = max(OPEN_X0, OPEN_X0 + w - 1)
    _hspan(g, pool, OPEN_X1, FLOOR_Y, hot)
    for d in range(1, spill + 1):                   # soft edges of the shaft
        _px(g, pool - d, FLOOR_Y, hal)
        _px(g, OPEN_X1 + d, FLOOR_Y, hal)


# -------------------------------------------------------------- schedule ---
# level -> (core, soft, hot, halo) keys into the glow ramp.
#
# `core` is pinned at full strength in every level. Dropping it to "mid"
# for the nearly-shut frames looked right on paper but lands the opening
# on the same post-gamma tone as the door slab itself - the icon collapses
# into one warm blob. The opening is therefore ALWAYS the saturated alert
# color; the sense of "brighter when wider" comes from area (2 columns of
# glow vs 9) plus the bloom, not from dimming the light.
_LEVELS = [
    ("hi", "mid", "hi", "lo"),       # 0 barely ajar - no distinct hot slot
    ("hi", "mid", "peak", "lo"),     # 1 opening - the slot lights up
    ("hi", "mid", "peak", "mid"),    # 2 open - bloom warms up
]

# (panel width, perspective inset, glow level, bloom reach). A ping-pong
# swing: the widths run 10, 8, 6, 4, 3, 4, 6, 8 so the wrap back to 10 is
# just one more closing step of the same size as every other step.
_STATES = [
    (10, 0, 0, 0),
    (8, 1, 1, 1),
    (6, 2, 2, 2),
    (4, 3, 2, 3),
    (3, 3, 2, 4),
    (4, 3, 2, 3),
    (6, 2, 2, 2),
    (8, 1, 1, 1),
]
_DURS = [0.20, 0.12, 0.12, 0.12, 0.24, 0.12, 0.12, 0.12]   # 1.16 s loop


def _build(pal, w, inset, level, reach):
    core, soft, hot, hal = (pal[k] for k in _LEVELS[level])
    g = _canvas()
    _bloom(g, w, reach, hot, hal)
    _opening(g, w, core, soft, hot)
    # At a 0.60 stile tint the door's lock stile came out the same tone as
    # the hot slot two pixels away, and for a cyan or green alert it turned
    # the woodwork cyan outright - hence the much lighter STILE_TINT.
    _doorframe(g, _tint(FRAME_LIT, hot, JAMB_TINT))
    _panel(g, w, inset, _tint(PANEL_LT, hot, STILE_TINT))
    return g


def frames_door(color):
    """Door left open: the panel swings wide, alert-colored light floods the
    opening and spills onto the floor. 8 frames, 1.16 s."""
    pal = _palette(color)
    return [(_build(pal, *st), d) for st, d in zip(_STATES, _DURS)]


ANIMS = {"door": frames_door}
