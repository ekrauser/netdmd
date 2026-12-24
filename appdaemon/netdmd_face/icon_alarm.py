"""Smoke, fire, CO, gas: a warning triangle that strobes, with rays on the hot
beats. About 2 flashes a second: urgent, and below what can trigger a seizure.

How icons work: icons.py.
"""
W = H = 16
FRAME_SEC = 0.12          # 8 x 0.12 = 0.96 s

# strobe level per frame, and how far the rays reach (0 = no rays)
LEVELS = ("hot", "hot", "mid", "dim", "hot", "hot", "mid", "dim")
RAY_R = (1, 2, 0, 0, 1, 2, 0, 0)

SHADES = {                # (body, border)
    "hot": ("ff3000", "ffe080"),
    "mid": ("c22400", "d8b060"),
    "dim": ("6e1400", "8a6a34"),
}
RAY_Y = (5, 8, 11)        # the three ray heights on each flank


def _tri():
    """(y, x0, x1) spans: apex at row 2 (2 px wide) -> base at row 13 (14)."""
    out = []
    for y in range(2, 14):
        k = y - 2
        half = (k * 6 + 5) // 11
        out.append((y, 7 - half, 8 + half))
    return out


TRI = _tri()
BANG = [(7, y) for y in range(6, 11)] + [(8, y) for y in range(6, 11)] \
    + [(7, 12), (8, 12)]          # cut-out exclamation: bar + dot


def _norm(color, floor=200):
    """Scale the alert color up (never down) so a dark color still lights."""
    r, g, b = (int(v) & 0xFF for v in color)
    peak = max(r, g, b)
    if peak == 0:
        return (255, 255, 255)
    if peak >= floor:
        return (r, g, b)
    k = floor / peak
    return tuple(min(255, int(v * k + 0.5)) for v in (r, g, b))


def frames_alarm(color):
    ray_hex = "%02x%02x%02x" % _norm(color)
    out = []
    for f in range(8):
        body, border = SHADES[LEVELS[f]]
        cv = [[None] * W for _ in range(H)]
        for (y, x0, x1) in TRI:
            for x in range(x0, x1 + 1):
                edge = x in (x0, x1) or y == 13
                cv[y][x] = border if edge else body
        for (x, y) in BANG:                 # punch the exclamation back out
            cv[y][x] = None
        r = RAY_R[f]
        if r:
            for y in RAY_Y:
                span = next(s for s in TRI if s[0] == y)
                for d in range(r):
                    lx, rx = span[1] - 2 - d, span[2] + 2 + d
                    if 0 <= lx:
                        cv[y][lx] = ray_hex
                    if rx < W:
                        cv[y][rx] = ray_hex
        out.append((cv, FRAME_SEC))
    return out


ANIMS = {"alarm": frames_alarm}
