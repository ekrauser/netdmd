"""The 32x32 weather art and the colours of the three themes.

Sun, moon, fog and wind are hand-drawn frames. Everything with clouds is drawn
by clouds.py and picture.py, from the same theme colours. A canvas is 32 rows
of 32 cells: "RRGGBB", or None for an LED that is off.
"""
W = H = 32


def canvas():
    return [[None] * W for _ in range(H)]


def px(g, x, y, c):
    x, y = int(x), int(y)
    if 0 <= x < W and 0 <= y < H:
        g[y][x] = c


def disc(g, cx, cy, r, c):
    rr = r * r
    for y in range(max(0, int(cy - r) - 1), min(H, int(cy + r) + 2)):
        for x in range(max(0, int(cx - r) - 1), min(W, int(cx + r) + 2)):
            if (x - cx) ** 2 + (y - cy) ** 2 <= rr:
                g[y][x] = c


def hspan(g, x0, x1, y, c):
    for x in range(int(x0), int(x1) + 1):
        px(g, x, y, c)


def vspan(g, x, y0, y1, c):
    for y in range(int(y0), int(y1) + 1):
        px(g, x, y, c)


def sun_rays(g, cx, cy, gap, ln, c):
    """4 cardinal rays 2px thick + 4 diagonal strokes, length-parameterized
    so frames can pulse them (ln long / ln short poses)."""
    if ln <= 0:
        return
    for o in (0, 1):
        vspan(g, cx + o, cy - gap - ln, cy - gap - 1, c)
        vspan(g, cx + o, cy + gap + 1, cy + gap + ln, c)
        hspan(g, cx - gap - ln, cx - gap - 1, cy + o, c)
        hspan(g, cx + gap + 1, cx + gap + ln, cy + o, c)
    for t in range(min(ln, 3)):
        for (sx_, sy_) in ((1, -1), (-1, -1), (1, 1), (-1, 1)):
            x = cx + sx_ * (gap + t) + (1 if sx_ > 0 else 0)
            y = cy + sy_ * (gap + t) + (1 if sy_ > 0 else 0)
            px(g, x, y, c)
            px(g, x - sx_, y, c)


# Drop, flake, flash and so on, per theme.
THEMES = [
    dict(
        key="cyberpunk",
        sun=dict(disc="FF2FA0", rays="9D2BFF", hi="FF8DD8"),
        moon=dict(disc="8FF6FF", crater="35B6D9", star="FF3FD8",
                  twinkle=["F0FCFF", "FF3FD8", "35B6D9"]),
        rain=dict(drop="00E5FF", cloud="5A31D8", shade="3A1F96"),
        storm=dict(cloud="45209E", shade="2E1568", flash="F6FF3D",
                   spawn="00E5FF", trail="14285A", lit="9E86F0"),
        snow=dict(flake="DFFBFF", trail="12182D", cloud="5A31D8",
                  shade="3A1F96", ground="B8D4E8", small="7DE6FF"),
        fog=dict(lo="474095", mid="6A62B8", hi="9C93E4"),
        wind=dict(l1="00E5FF", l2="4DA6FF", l3="2E5BD8"),
    ),
    dict(
        key="synthwave",
        sun=dict(disc="FF6A00", rays="FF2E88", hi="FFC46B"),
        moon=dict(disc="EBD3FF", crater="A66BFF", star="FF71CE",
                  twinkle=["FFE3F6", "FF71CE", "A66BFF"]),
        rain=dict(drop="D06BFF", cloud="6B2FD0", shade="471F8E"),
        storm=dict(cloud="4A1E8C", shade="2E1258", flash="FFD23D",
                   spawn="D06BFF", trail="320F46", lit="A878E8"),
        snow=dict(flake="FFE3F6", trail="281232", cloud="7A2FD0",
                  shade="511F92", ground="ECD0E4", small="FF9BDC"),
        fog=dict(lo="6E4FA8", mid="9C78CC", hi="CFA8EE"),
        wind=dict(l1="FF71CE", l2="D95BE8", l3="9A4DFF"),
    ),
    dict(
        key="terminal",
        sun=dict(disc="FFB000", rays="FFD866", hi="FFF0B8"),
        moon=dict(disc="B6FF8C", crater="4FC91E", star="EAFFDC",
                  twinkle=["EAFFDC", "B6FF8C", "4FC91E"]),
        rain=dict(drop="39FF14", cloud="157800", shade="0D4E00"),
        storm=dict(cloud="115E00", shade="0A3A00", flash="FFB000",
                   spawn="39FF14", trail="083008", lit="CC9418"),
        snow=dict(flake="DCFFC8", trail="0F280C", cloud="157800",
                  shade="0D4E00", ground="C4ECB0", small="7CFF4E"),
        fog=dict(lo="2A7418", mid="47A032", hi="70CC55"),
        wind=dict(l1="39FF14", l2="2FBF0F", l3="157800"),
    ),
]


def art_sun(t, long_rays):
    g = canvas()
    sun_rays(g, 15, 15, 10, 4 if long_rays else 2, t["sun"]["rays"])
    disc(g, 15.5, 15.5, 7.3, t["sun"]["disc"])
    disc(g, 13.0, 13.0, 3.4, t["sun"]["hi"])
    return g


def tw_star(g, x, y, lvl, m, big=False):
    """Twinkle star: lvl 0 = peak, 1 = mid, 2 = faint (indexes m["twinkle"]).
    Big stars sprout a mid-tone cross at peak so the sparkle carries."""
    px(g, x, y, m["twinkle"][lvl])
    if big and lvl == 0:
        d = m["twinkle"][1]
        px(g, x - 1, y, d); px(g, x + 1, y, d)
        px(g, x, y - 1, d); px(g, x, y + 1, d)


def moon_disc(g, cx, cy, r, m, craters):
    """Full moon: bright disc, thin terminator shade on the lower-right limb
    (disc minus the same disc nudged up-left), hand-placed crater pixels."""
    disc(g, cx, cy, r, m["disc"])
    rr = r * r
    for y in range(H):
        for x in range(W):
            if g[y][x] == m["disc"] and \
                    (x - cx + 1.3) ** 2 + (y - cy + 1.3) ** 2 > rr:
                g[y][x] = m["crater"]
    for (x, y) in craters:
        px(g, x, y, m["crater"])


MOON_CRATERS = [(9, 12), (10, 12), (9, 13), (10, 13),
                (15, 18), (16, 18), (8, 17), (14, 10), (12, 20), (13, 20)]


MOON_STARS = [  # (x, y, twinkle phase, big?)
    (25, 4, 0, True), (29, 12, 2, False), (23, 20, 1, False),
    (17, 2, 3, False), (3, 4, 2, False), (5, 26, 1, False),
    (27, 27, 3, True),
]


def poses_moon(t):
    """4 seamless frames: a still full moon, and 7 fixed stars that twinkle
    at staggered phases."""
    m = t["moon"]
    lvl = [0, 1, 2, 1]
    out = []
    for k in range(4):
        g = canvas()
        moon_disc(g, 13, 15, 8.2, m, MOON_CRATERS)
        for (x, y, ph, big) in MOON_STARS:
            tw_star(g, x, y, lvl[(k + ph) % 4], m, big)
        out.append(g)
    return out


FOG_BANKS = [
    # (osc phase, drift dir, rows); row = (y, [(x0, x1, tone 0=hi/1=mid/2=lo)])
    # Lens-shaped banks: bright long core row, dimmer ragged rows above and
    # below, broken undersides, detached wisp runs past the ends.
    (0, +1, [   # top bank leans LEFT
        (3,  [(8, 9, 2), (12, 14, 2), (17, 17, 2)]),
        (4,  [(5, 16, 1), (19, 22, 2)]),
        (5,  [(3, 20, 0), (22, 24, 1)]),
        (6,  [(6, 11, 1), (13, 17, 2)]),
    ]),
    (2, -1, [   # big central bank
        (10, [(16, 18, 2), (21, 22, 2)]),
        (11, [(12, 23, 1), (25, 27, 2)]),
        (12, [(8, 26, 0)]),
        (13, [(5, 28, 0)]),
        (14, [(7, 15, 1), (18, 26, 1)]),
        (15, [(10, 13, 2), (20, 23, 2)]),
    ]),
    (1, +1, [   # third bank leans RIGHT
        (19, [(21, 23, 2)]),
        (20, [(11, 24, 1), (26, 28, 2)]),
        (21, [(8, 29, 0)]),
        (22, [(10, 17, 1), (19, 27, 1)]),
        (23, [(13, 15, 2), (21, 24, 2)]),
    ]),
    (3, -1, [   # low thin wisp
        (26, [(12, 14, 2), (17, 18, 2)]),
        (27, [(8, 22, 1)]),
        (28, [(5, 11, 2), (14, 19, 2)]),
    ]),
]


def poses_fog(t):
    """4 seamless frames: four ragged fog banks ping-pong 2 px horizontally
    (osc [0,1,2,1]), phase- and direction-staggered per bank so neighboring
    banks drift apart - slow opposing parallax, no hard bars."""
    tones = [t["fog"]["hi"], t["fog"]["mid"], t["fog"]["lo"]]
    osc = [0, 1, 2, 1]
    out = []
    for k in range(4):
        g = canvas()
        for (ph, dr, rows) in FOG_BANKS:
            s = osc[(k + ph) % 4] * dr
            for (y, runs) in rows:
                for (x0, x1, ti) in runs:
                    hspan(g, x0 + s, x1 + s, y, tones[ti])
        out.append(g)
    return out


def _gust(body, curl):
    """Ordered gust path: body cells drawn 2 px tall, curl tip cells 1 px."""
    return [(x, y, 2) for (x, y) in body] + [(x, y, 1) for (x, y) in curl]


WIND_GUSTS = [  # (lifecycle phase, fleck phase, fleck dy, path)
    (0, 3, -2, _gust(   # top gust: long sweep rising right, curls over
        [(2, 9), (3, 9), (4, 8), (5, 8), (6, 8), (7, 7), (8, 7), (9, 7),
         (10, 7), (11, 6), (12, 6), (13, 6), (14, 6), (15, 6), (16, 5),
         (17, 5), (18, 5)],
        [(19, 4), (20, 3), (21, 3), (22, 4), (22, 5), (21, 6), (20, 6),
         (20, 5)])),
    (4, 1, 2, _gust(    # middle gust: shallow S, curls under at the tip
        [(4, 16), (5, 16), (6, 17), (7, 17), (8, 17), (9, 18), (10, 18),
         (11, 18), (12, 18), (13, 17), (14, 17), (15, 17), (16, 16),
         (17, 16), (18, 16), (19, 15), (20, 15)],
        [(21, 16), (22, 16), (23, 17), (23, 18), (22, 19), (21, 19),
         (20, 18), (20, 17)])),
    (2, 6, -2, _gust(   # bottom gust: short puff, tight upward curl
        [(3, 27), (4, 27), (5, 26), (6, 26), (7, 26), (8, 25), (9, 25),
         (10, 25), (11, 25), (12, 24), (13, 24)],
        [(14, 23), (15, 22), (16, 22), (17, 23), (17, 24), (16, 25),
         (15, 25), (15, 24)])),
    (6, 2, 2, _gust(    # 4th short dash: fills the right-middle band
        [(16, 13), (17, 13), (18, 12), (19, 12), (20, 12), (21, 12),
         (22, 11), (23, 11), (24, 11)],
        [(25, 10), (26, 9), (27, 9), (27, 10), (26, 11)])),
]


def poses_wind(t):
    """8 seamless frames, anime gust lifecycle: each stroke sweeps in from
    the left (2 px thick), holds full length with a curled tip for TWO
    frames while creeping forward, then dissolves tail-first dimming
    l1 -> l2 -> l3 down to two specks. Four gusts run the cycle offset by
    2, so every frame shows a growing, a full and a decaying stroke; one
    carried fleck per gust rides the streamline every frame (tumbling 1 px)
    so the air visibly keeps moving between strokes."""
    cols = (t["wind"]["l1"], t["wind"]["l2"], t["wind"]["l3"])
    #      (tail frac, head frac, color idx) per lifecycle step; specks at
    #      p=6, rest at p=7 - flecks alone carry those beats
    WIN = [(0.0, .30, 0), (0.0, .60, 0), (.08, 1.0, 0), (.20, 1.0, 0),
           (.45, 1.0, 1), (.72, 1.0, 2)]
    out = []
    for k in range(8):
        g = canvas()
        for (ph, fph, fdy, path) in WIND_GUSTS:
            p = (k + ph) % 8
            L = len(path)
            if p == 6:       # dissolve specks
                for i in (int(L * .60), L - 2):
                    x, y, _ = path[i]
                    px(g, x, y, cols[2])
            elif p < 6:
                lo, hi, ci = WIN[p]
                for (x, y, th) in path[int(L * lo):int(L * hi)]:
                    px(g, x, y, cols[ci])
                    if th == 2:
                        px(g, x, y + 1, cols[ci])
            fi = int(L * ((k + fph) % 8) / 8)
            x, y, _ = path[fi]
            fy = y + fdy + (k + fph) % 2
            px(g, x, fy, cols[1])       # 2 px streak: mote + trailing pixel,
            px(g, x - 1, fy, cols[1])   # so debris reads directional
        out.append(g)
    return out


def hx(c):
    return [int(c[i:i + 2], 16) for i in (0, 2, 4)]


# offset -> frames for a theme, the order they play in, seconds for each
CONDITIONS = {
    0: (lambda t: [art_sun(t, True), art_sun(t, False)], (0, 1), 0.8),
    1: (poses_moon, (0, 1, 2, 3), 0.6),
    7: (poses_fog, (0, 1, 2, 3), 0.6),
    8: (poses_wind, (0, 1, 2, 3, 4, 5, 6, 7), 0.3),
}
