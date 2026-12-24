"""Server, network or UPS trouble: a rack of three units, the middle one red.

How icons work: icons.py.
"""
N = 16

# ------------------------------------------------------------------ canvas ---
def canvas():
    return [[None] * N for _ in range(N)]


def px(g, x, y, c):
    if 0 <= x < N and 0 <= y < N:
        g[y][x] = c


def hspan(g, x0, x1, y, c):
    for x in range(int(x0), int(x1) + 1):
        px(g, x, y, c)


def rect(g, x0, y0, x1, y1, c):
    for y in range(int(y0), int(y1) + 1):
        hspan(g, x0, x1, y, c)


# ---------------------------------------------------------------- geometry ---
X_L, X_R = 1, 14          # side rails (x0 / x15 stay dark: margin + fault halo)
FX0, FX1 = 2, 13          # unit face columns
FW = FX1 - FX0 + 1        # 12 - the bar sweep wraps on exactly this
Y_TOP, Y_BASE = 0, 15     # top rail / base rail
UNIT_Y = (1, 6, 11)       # top row of each 4-row unit; gap rows are 5 and 10
FAULT = 1                 # index of the faulted unit (middle - centred read)

LED_X = ((3, 4), (6, 7), (9, 10))   # three 2x2 activity LEDs per unit
PWR_X = (12, 13)                    # 2x2 power / link LED
UPLINK_X = (12, 13)                 # blinking uplink indicator on the top rail

CHASE_OFF = (0, 0, 2)     # per-unit LED-chase phase (index 1 is the fault)
BAR_OFF = (0, 0, 6)       # per-unit activity-bar phase, half a loop apart

# --------------------------------------------------------------- palette ---
# Dark slate chassis. Values are deliberately well separated, so
# nothing collapses to mud on LEDs.
RAIL_HI = "6a83a3"        # top + base rail: the brightest chassis tone
RAIL = "3c4f66"           # side rails
BEZEL = "4e6480"          # unit bezel row (the "1U divider" line)
BODY = "222d3a"           # unit face behind the LEDs
TRACK = "10161e"          # activity-bar track (bottom row of a unit)

GRN_HI = "3cff66"         # scanning activity LED
GRN_MID = "13b23c"        # one slot behind the scan: the tail
GRN_LO = "0a5a20"         # idle activity LED
AMB_HI = "ffb400"         # power / link LED, steady

# Faulted unit, indexed by pulse level 0 = peak, 1 = mid, 2 = low.
F_LED = ("ff3d26", "d0210e", "6e1206")
F_BEZ = ("a13020", "6b1c10", "3f1209")
F_BODY = ("4d150d", "300d07", "1c0805")
F_BAR = ("d42a16", "8a1a0c", "45100a")
# F_RAIL[2] is deliberately NOT dark: at the trough the glow is gone but the
# rack's side rails must stay as bright as RAIL, or the chassis silhouette
# visibly snaps in half for 4 of the 12 frames.
F_RAIL = ("b04024", "70260f", "5a4048")
F_HALO = ("451209", "220806", None)

FAULT_SEQ = (0, 0, 1, 2, 2, 1)      # length 6 -> two throbs per 12-frame loop
FRAMES = 12
SEC = 0.12                          # 12 * 0.12 = 1.44 s loop


# ------------------------------------------------------------------ accent ---
def _clamp(v):
    return 0 if v < 0 else (255 if v > 255 else int(v))


def _hex(rgb):
    return "%02x%02x%02x" % tuple(_clamp(v) for v in rgb)


def _scale(rgb, f):
    return tuple(_clamp(round(v * f)) for v in rgb)


def _boost(color):
    """Message colour normalised so its brightest channel is 255. The alert
    colour is arbitrary; the sweeping bar must stay legible whatever it is."""
    try:
        r, g, b = (_clamp(v) for v in color)
    except Exception:                                   # noqa: BLE001
        return (255, 255, 255)
    m = max(r, g, b)
    if m == 0:
        return (255, 255, 255)
    s = 255.0 / m
    return (_clamp(r * s), _clamp(g * s), _clamp(b * s))


def _accent(color):
    """(bar_lo, bar_mid, bar_hi, uplink_off) hex strings for one alert colour."""
    a = _boost(color)
    return (_hex(_scale(a, 0.26)), _hex(_scale(a, 0.55)), _hex(a),
            _hex(_scale(a, 0.20)))


# ------------------------------------------------------------------ frames ---
def _healthy_unit(g, y0, u, k, acc):
    """One running unit: bezel, LED row with the chase, sweeping activity bar."""
    lo, mid, hi, _ = acc
    hspan(g, FX0, FX1, y0, BEZEL)
    rect(g, FX0, y0 + 1, FX1, y0 + 2, BODY)

    bright = (k // 2 + CHASE_OFF[u]) % 3          # steps right every 2 frames
    for i, (xa, xb) in enumerate(LED_X):
        d = (bright - i) % 3
        c = GRN_HI if d == 0 else (GRN_MID if d == 1 else GRN_LO)
        rect(g, xa, y0 + 1, xb, y0 + 2, c)
    rect(g, PWR_X[0], y0 + 1, PWR_X[1], y0 + 2, AMB_HI)

    hspan(g, FX0, FX1, y0 + 3, TRACK)
    p = (k + BAR_OFF[u]) % FW
    for i, c in enumerate((lo, mid, hi, hi)):     # head trails to the right
        px(g, FX0 + (p + i) % FW, y0 + 3, c)


def _fault_unit(g, y0, lvl):
    """The faulted node: red face, stalled bar, glowing rails, bleeding halo."""
    hspan(g, FX0, FX1, y0, F_BEZ[lvl])
    rect(g, FX0, y0 + 1, FX1, y0 + 2, F_BODY[lvl])
    for (xa, xb) in LED_X + (PWR_X,):
        rect(g, xa, y0 + 1, xb, y0 + 2, F_LED[lvl])
    hspan(g, FX0, FX1, y0 + 3, F_BAR[lvl])        # activity stalled: solid slab

    halo = F_HALO[lvl]
    if halo is not None:                          # glow onto the gap rows
        hspan(g, 0, N - 1, y0 - 1, halo)
        hspan(g, 0, N - 1, y0 + 4, halo)
    for y in range(y0, y0 + 4):                   # rails beside the fault
        px(g, X_L, y, F_RAIL[lvl])
        px(g, X_R, y, F_RAIL[lvl])
    if halo is not None:                          # margin columns pick it up
        for y in range(y0 - 1, y0 + 5):
            px(g, 0, y, halo)
            px(g, N - 1, y, halo)
        px(g, X_L, y0 - 1, F_RAIL[lvl])
        px(g, X_R, y0 - 1, F_RAIL[lvl])
        px(g, X_L, y0 + 4, F_RAIL[lvl])
        px(g, X_R, y0 + 4, F_RAIL[lvl])


def _frame(k, acc):
    """Frame k of the rack. k is unbounded: every driver wraps on 12."""
    g = canvas()
    for y in range(N):                            # chassis frame first
        px(g, X_L, y, RAIL)
        px(g, X_R, y, RAIL)
    hspan(g, X_L, X_R, Y_TOP, RAIL_HI)
    hspan(g, X_L, X_R, Y_BASE, RAIL_HI)

    up = acc[2] if (k // 3) % 2 == 0 else acc[3]  # uplink blink, period 6
    hspan(g, UPLINK_X[0], UPLINK_X[1], Y_TOP, up)

    for u, y0 in enumerate(UNIT_Y):
        if u != FAULT:
            _healthy_unit(g, y0, u, k, acc)
    _fault_unit(g, UNIT_Y[FAULT], FAULT_SEQ[k % len(FAULT_SEQ)])
    return g


def frames_infra(color):
    """[(canvas, seconds), ...] - a 12-frame, 1.44 s seamless loop.

    color = the alert's message colour (r, g, b); it drives the sweeping
    activity bar and the uplink indicator only. The rack itself keeps its own
    slate/green/amber/red palette so it still looks like a server rack."""
    acc = _accent(color)
    return [(_frame(k, acc), SEC) for k in range(FRAMES)]


ANIMS = {"infra": frames_infra}
