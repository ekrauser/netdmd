"""Laundry done: a front loader with three pieces of clothing tumbling, and a
blinking lamp in the message's colour.

How icons work: icons.py.
"""
import math

W = H = 16

# ------------------------------------------------------------- palette ---
# Cool grey/white chassis + three cheerful clothing colors. Tones are spaced
# for GAMMA, not for the hex values: the display applies a gamma of its own to
# the whole frame, so a linear-looking grey ramp collapses on the LEDs.
# Chosen so the four greys land roughly a 2x step apart after a gamma of 2.8, which keeps the bezel's shadowed arc clearly
# brighter than the drum cavity (otherwise the ring reads as broken on its
# lower-right side, the exact place the eye uses to close the circle).
GREY_HI = "f2f7fc"   # control panel, bezel, chrome handle
GREY    = "a8bacd"   # body                                
GREY_LO = "76889a"   # seam, plinth, right edge, hinges, bezel shadow
DRUM    = "44576e"   # drum cavity - lit just enough to read as a cavity
CLOTHES = ("ff5566", "ffd23d", "35d8ff")

DONE_GREEN = (60, 255, 120)   # fallback lamp when the alert color is ~black

CX, CY = 7.5, 9.5    # porthole centre
R_OUT = 5.3          # bezel outer radius
R_IN = 4.0           # drum cavity radius
R_ORB = 2.6          # clothing orbit radius

FRAMES = 8
SEC = 0.15
BLINK = (1, 1, 0, 0, 1, 1, 0, 0)          # period 4 -> wraps over 8 frames
LAMP = (11, 1, 12, 2)                     # status lamp rect x0,y0,x1,y1
HALO = ((10, 1), (10, 2), (13, 1), (13, 2),
        (11, 0), (12, 0), (11, 3), (12, 3))

# ------------------------------------------------------------- helpers ---
def canvas():
    return [[None] * W for _ in range(H)]

def px(g, x, y, c):
    x, y = int(x), int(y)
    if 0 <= x < W and 0 <= y < H:
        g[y][x] = c

def hspan(g, x0, x1, y, c):
    for x in range(int(x0), int(x1) + 1):
        px(g, x, y, c)

def vspan(g, x, y0, y1, c):
    for y in range(int(y0), int(y1) + 1):
        px(g, x, y, c)

def rect(g, x0, y0, x1, y1, c):
    for y in range(int(y0), int(y1) + 1):
        hspan(g, x0, x1, y, c)

def inside(x, y, r):
    return (x - CX) ** 2 + (y - CY) ** 2 <= r * r

def _clamp8(v):
    v = int(v)
    return 0 if v < 0 else (255 if v > 255 else v)

def hexc(rgb):
    r, g, b = rgb
    return "%02x%02x%02x" % (_clamp8(r), _clamp8(g), _clamp8(b))

def mix(rgb, f):
    return hexc([v * f for v in rgb])

def accent(color):
    """The alert color, normalised to a lamp: pushed to full brightness so the
    LED always reads as a lit indicator, and replaced by a 'cycle done' green
    if HA sent something too dark to see."""
    if not color:
        return DONE_GREEN
    r, g, b = (_clamp8(v) for v in color)
    peak = max(r, g, b)
    if peak < 70:
        return DONE_GREEN
    s = 255.0 / peak
    return (r * s, g * s, b * s)

# ---------------------------------------------------------------- art ---
def machine(g):
    """The static chassis: everything that does not move between frames."""
    rect(g, 1, 0, 14, 15, GREY)
    for (x, y) in ((1, 0), (14, 0), (1, 15), (14, 15)):
        g[y][x] = None                     # rounded corners
    vspan(g, 14, 1, 14, GREY_LO)           # right edge falls into shadow
    hspan(g, 2, 13, 15, GREY_LO)           # plinth

    rect(g, 1, 0, 13, 2, GREY_HI)          # control panel
    g[0][1] = None                         # keep the top-left round
    hspan(g, 1, 13, 3, GREY_LO)            # seam under the panel
    rect(g, 2, 1, 3, 2, GREY_LO)           # program dial
    g[1][2] = GREY_HI                      # ...with a pointer
    rect(g, 5, 1, 7, 2, GREY_LO)           # display slot

    vspan(g, 2, 7, 8, GREY_LO)             # door hinges
    vspan(g, 2, 11, 12, GREY_LO)
    vspan(g, 13, 8, 11, GREY_HI)           # chrome handle

    for y in range(H):                     # bezel ring, lit from the top-left
        for x in range(W):
            if inside(x, y, R_OUT):
                g[y][x] = GREY_LO if (x - CX) + (y - CY) > 3.0 else GREY_HI
    for y in range(H):                     # drum cavity
        for x in range(W):
            if inside(x, y, R_IN):
                g[y][x] = DRUM
    return g

def pose(color, k):
    """Frame k of the loop: chassis + the three blobs rotated 45*k degrees +
    the status lamp in its blink state."""
    g = machine(canvas())
    a0 = 2.0 * math.pi * (k % FRAMES) / FRAMES
    for j, c in enumerate(CLOTHES):
        a = a0 + 2.0 * math.pi * j / len(CLOTHES)
        bx = int(round(CX + R_ORB * math.cos(a) - 0.5))
        by = int(round(CY + R_ORB * math.sin(a) - 0.5))
        for dy in (0, 1):                  # 2x2 blob, clipped to the cavity
            for dx in (0, 1):
                if inside(bx + dx, by + dy, R_IN):
                    px(g, bx + dx, by + dy, c)

    acc = accent(color)
    if BLINK[k % FRAMES]:
        rect(g, LAMP[0], LAMP[1], LAMP[2], LAMP[3], hexc(acc))
        halo = mix(acc, 0.42)
        for (x, y) in HALO:
            px(g, x, y, halo)
    else:
        rect(g, LAMP[0], LAMP[1], LAMP[2], LAMP[3], mix(acc, 0.22))
    return g

def frames_laundry(color):
    """Looping schedule for the 'laundry' alert icon."""
    return [(pose(color, k), SEC) for k in range(FRAMES)]

ANIMS = {"laundry": frames_laundry}
