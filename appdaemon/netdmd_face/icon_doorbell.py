"""Someone at the door: a brass bell rocks, sound arcs fly off at both ends of
the swing.

How icons work: icons.py.
"""
W = H = 16
FRAME_SEC = 0.13          # 8 x 0.13 = 1.04 s

BODY = "ffa800"
HI = "ffd766"             # left-hand key light
RIM = "fff0c0"
CLAP = "a05f00"

SWING = (0, 1, 1, 0, 0, -1, -1, 0)      # bell body dx; wraps 0 -> 0

# (y, x0, x1) of the bell at rest: handle, dome, flare, rim
BELL = ((3, 7, 8), (4, 7, 8),
        (5, 6, 9), (6, 6, 9),
        (7, 5, 10), (8, 5, 10),
        (9, 4, 11), (10, 4, 11),
        (11, 3, 12))
RIM_ROW = (12, 3, 12)
ARC_Y = (7, 9, 11)


def _norm(color, floor=200):
    r, g, b = (int(v) & 0xFF for v in color)
    peak = max(r, g, b)
    if peak == 0:
        return (255, 255, 255)
    if peak >= floor:
        return (r, g, b)
    k = floor / peak
    return tuple(min(255, int(v * k + 0.5)) for v in (r, g, b))


def frames_doorbell(color):
    arc = "%02x%02x%02x" % _norm(color)
    out = []
    for f in range(8):
        dx = SWING[f]
        cv = [[None] * W for _ in range(H)]
        for (y, x0, x1) in BELL:
            for x in range(x0 + dx, x1 + dx + 1):
                if 0 <= x < W:
                    cv[y][x] = HI if x == x0 + dx else BODY
        y, x0, x1 = RIM_ROW
        for x in range(x0 + dx, x1 + dx + 1):
            if 0 <= x < W:
                cv[y][x] = RIM
        cdx = -dx                              # clapper lags the housing
        for x in (7 + cdx, 8 + cdx):
            if 0 <= x < W:
                cv[13][x] = CLAP
                cv[14][x] = RIM if dx == 0 else CLAP
        if dx:                                 # ring! arcs off both flanks
            for i, y in enumerate(ARC_Y):
                lx, rx = 1 - (i == 1), 14 + (i == 1)
                if 0 <= lx < W:
                    cv[y][lx] = arc
                if 0 <= rx < W:
                    cv[y][rx] = arc
        out.append((cv, FRAME_SEC))
    return out


ANIMS = {"doorbell": frames_doorbell}
