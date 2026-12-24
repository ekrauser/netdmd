"""A water leak: a drop swells at a pipe, falls, and bursts in the puddle.

How icons work: icons.py.
"""
W = H = 16
FRAME_SEC = 0.13          # 8 x 0.13 = 1.04 s

PIPE = "5a626e"
PIPE_HI = "858e9c"
DEEP = "0b64c8"           # puddle body / drop edge
MID = "1e96ff"            # drop core
FOAM = "b4e6ff"           # highlight + ripple

# drop tip row per frame; None = the drop is gone (impact frames)
DROP_Y = (3, 5, 7, 9, 11, None, None, 2)
# puddle half-width per frame (centered on x 7/8): the impact flash
PUD_HALF = (4, 4, 4, 4, 4, 6, 5, 4)


def _norm(color, floor=200):
    r, g, b = (int(v) & 0xFF for v in color)
    peak = max(r, g, b)
    if peak == 0:
        return (255, 255, 255)
    if peak >= floor:
        return (r, g, b)
    k = floor / peak
    return tuple(min(255, int(v * k + 0.5)) for v in (r, g, b))


def _spout(cv):
    for x in range(5, 11):
        cv[0][x] = PIPE_HI if x < 8 else PIPE
        cv[1][x] = PIPE
    cv[2][7] = PIPE
    cv[2][8] = PIPE


def _drop(cv, ty):
    """Teardrop with its tip at row ty, body on the two rows below."""
    if 0 <= ty < H:
        cv[ty][7] = MID
        cv[ty][8] = MID
    for dy in (1, 2):
        y = ty + dy
        if 0 <= y < H:
            cv[y][7] = FOAM if dy == 1 else MID
            cv[y][8] = MID if dy == 1 else DEEP


def frames_leak(color):
    bead = "%02x%02x%02x" % _norm(color)
    out = []
    for f in range(8):
        cv = [[None] * W for _ in range(H)]
        _spout(cv)
        half = PUD_HALF[f]
        for x in range(8 - half, 8 + half):      # puddle floor
            if 0 <= x < W:
                cv[15][x] = DEEP
                cv[14][x] = MID if half > 4 else DEEP
        if half > 4:                              # crown of the splash
            for x in (8 - half, 7 + half):
                if 0 <= x < W:
                    cv[13][x] = FOAM
        if f == 5:                                # beads arcing up
            cv[12][4] = bead
            cv[12][11] = bead
            cv[13][6] = FOAM
            cv[13][9] = FOAM
        elif f == 6:                              # beads higher, ripple wings
            cv[10][3] = bead
            cv[10][12] = bead
            cv[12][5] = FOAM
            cv[12][10] = FOAM
        ty = DROP_Y[f]
        if ty is not None:
            _drop(cv, ty)
        out.append((cv, FRAME_SEC))
    return out


ANIMS = {"leak": frames_leak}
