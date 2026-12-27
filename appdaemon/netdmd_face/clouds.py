"""Shaded clouds that roll across the whole width of the display.

A cloud is a heap of balls, lit from the upper left and flattened below, which
gives it the level base. Clouds stand in three banks: far, mid and near. Each
bank is one wide strip that wraps around, drawn once and then only shifted, so
a frame costs little more than copying it. Every strip is kept at SUB positions
per pixel, or slow drift would be seen to step.

Colour: five steps from shadow to highlight (a ramp). Each theme has its own;
PALETTES are the ones that can be chosen instead. weather_ramp() makes the
rain, storm, snow and night versions of whichever it is.
"""
import math
from collections import OrderedDict

W, H = 128, 32
SUB = 4

# shadow, shade, body, light, highlight
THEME_RAMP = {
    "synthwave": ((14, 26, 58), (44, 76, 122), (100, 142, 186), (255, 190, 140), (255, 240, 212)),
    "cyberpunk": ((12, 12, 60), (44, 34, 150), (104, 78, 245), (84, 190, 255), (216, 250, 255)),
    "terminal": ((3, 30, 0), (10, 74, 0), (42, 170, 14), (130, 236, 84), (226, 255, 190)),
}
# Where a theme has another ramp for one weather (a key of picture.py's SKY).
WEATHER_RAMP = {
    ("synthwave", 4): ((0, 26, 42), (8, 68, 88), (44, 122, 138), (140, 200, 200), (222, 246, 238)),
    ("synthwave", 5): ((8, 14, 40), (30, 50, 98), (80, 106, 160), (170, 190, 232), (236, 242, 255)),
    ("synthwave", 6): ((26, 52, 92), (70, 112, 158), (136, 176, 212), (214, 232, 250), (255, 255, 255)),
}
# The names are the options of the Home Assistant dropdown, in lower case.
PALETTES = {
    "natural": ((22, 28, 46), (62, 74, 104), (128, 144, 176), (204, 216, 236), (255, 255, 255)),
    "sunset": ((44, 8, 48), (132, 24, 74), (236, 70, 52), (255, 150, 40), (255, 232, 150)),
    "ocean": ((0, 18, 52), (0, 62, 122), (0, 132, 190), (50, 214, 214), (206, 255, 240)),
    "candy": ((48, 8, 60), (150, 30, 120), (255, 82, 168), (255, 152, 206), (255, 232, 244)),
    "gold": ((40, 16, 0), (112, 52, 0), (212, 120, 8), (255, 190, 50), (255, 244, 186)),
    "violet": ((22, 6, 64), (68, 26, 160), (132, 68, 255), (184, 140, 255), (238, 224, 255)),
    "emerald": ((0, 28, 22), (0, 80, 58), (0, 164, 108), (80, 232, 160), (214, 255, 232)),
    "fire": ((44, 0, 0), (130, 8, 0), (228, 44, 0), (255, 134, 10), (255, 236, 130)),
}


def mix(a, b, k):
    return (a[0] + (b[0] - a[0]) * k, a[1] + (b[1] - a[1]) * k, a[2] + (b[2] - a[2]) * k)


def scale(c, k):
    return (c[0] * k, c[1] * k, c[2] * k)


def ramp_for(theme, palette=None, offset=None):
    """A palette by its dropdown name; anything else means the theme's own."""
    own = WEATHER_RAMP.get((theme, offset), THEME_RAMP[theme])
    return PALETTES.get(str(palette or "").strip().lower(), own)


def weather_ramp(ramp, kind):
    def toward(c, ks, k=1.0):
        return tuple(scale(mix(q, c, a), k) for q, a in zip(ramp, ks))
    if kind == "rain":
        return toward(ramp[1], (0, 0, .25, .45, .50), 0.92)
    if kind == "storm":
        return toward(ramp[0], (0, .12, .38, .50, .50))
    if kind == "flash":                       # a storm cloud lit from inside
        return toward((255, 255, 255), (.10, .35, .60, .80, .95))
    if kind == "snow":
        return toward((235, 240, 255), (.05, .14, .24, .45, .60))
    if kind == "night":
        return toward(ramp[1], (0, .10, .35, .30, .20), 0.80)
    return ramp


# ------------------------------------------------------------ light and shade ---
_LX, _LY, _LZ = -0.50, -0.74, 0.45            # where the light comes from


def _tones(puffs, w):
    """Light on a heap of balls (x, y, radius, how far in front): per sample
    None, or 0 (shadow) to 1 (highlight). Samples are 1/SUB by 1/2 pixel."""
    ww, hh = w * SUB, H * 2
    out, depth = [None] * (ww * hh), [-1e9] * (ww * hh)
    top = min(cy - r for _, cy, r, _ in puffs)
    base = max(cy + r * 0.5 for _, cy, r, _ in puffs)
    for (cx, cy, r, z) in puffs:
        for iy in range(max(0, int((cy - r) * 2) - 1), min(hh, int((cy + r) * 2) + 2)):
            y = (iy + 0.5) / 2
            dy = (y - cy) / r
            if dy > 0:
                dy *= 1.9                     # the flattened underside
            if dy * dy >= 1:
                continue
            half = math.sqrt(1 - dy * dy) * r
            low = 0.40 * ((y - top) / (base - top)) ** 2
            for ix in range(int((cx - half) * SUB) - 1, int((cx + half) * SUB) + 1):
                dx = ((ix + 0.5) / SUB - cx) / r
                q = 1 - dx * dx - dy * dy
                if q <= 0:
                    continue
                nz = math.sqrt(q)
                i = iy * ww + ix % ww         # the strip wraps around
                if z + nz * r <= depth[i]:
                    continue
                depth[i] = z + nz * r
                lam = dx * _LX + dy * _LY + nz * _LZ
                out[i] = 0.30 - low + (0.66 * lam ** 1.25 if lam > 0 else -0.10)
    return out


def _bake(tn, w, ramp, phase):
    """Samples to pixels, shifted by phase/SUB pixel: rows of (x, r, g, b,
    what shows through), the colour already multiplied by the cover."""
    shades = [mix(ramp[i // 32], ramp[i // 32 + 1], i % 32 / 32) for i in range(128)]
    rows, ww, n = [], w * SUB, SUB * 2
    for y in range(H):
        row, lines = [], (y * 2 * ww, (y * 2 + 1) * ww)
        for x in range(w):
            r = g = b = 0.0
            hit = 0
            for i in range(SUB):
                q = (x * SUB + i + phase) % ww
                for o in lines:
                    v = tn[o + q]
                    if v is not None:
                        c = shades[0 if v < 0 else 127 if v >= 1 else int(v * 128)]
                        r += c[0]
                        g += c[1]
                        b += c[2]
                        hit += 1
            if hit:
                row.append((x, r / n, g / n, b / n, 1 - hit / n))
        rows.append(row)
    return rows


# --------------------------------------------------------------------- banks ---
def _heap(cx, base, size, seed):
    """One cloud: low balls along the base, higher ones in the middle, two in
    front."""
    out, n = [], 5 + seed % 3
    for i in range(n):
        u = (i + 0.5) / n * 2 - 1
        j = math.sin(seed * 12.9 + i * 78.2) * 0.5 + 0.5
        r = size * (0.34 + 0.30 * (1 - u * u) + 0.12 * j)
        out.append((cx + u * size * 1.25,
                    base - r * 0.5 - (1 - u * u) * size * 0.45 * (0.6 + 0.6 * j), r, 2 - abs(u)))
    return out + [(cx - size * 0.35, base - size * 0.24, size * 0.46, 4),
                  (cx + size * 0.50, base - size * 0.22, size * 0.42, 4)]


# strip width, and its clouds as (x, base, size, shape), later ones in front
BANKS = {
    "far": (176, ((10, 9, 5.5, 1), (46, 14, 6.5, 2), (84, 8, 5.0, 3), (118, 15, 7.0, 4),
                  (152, 10, 5.5, 5))),
    "mid": (208, ((24, 21, 9.0, 6), (78, 25, 10.0, 7), (132, 20, 8.5, 8), (182, 26, 9.5, 9))),
    "near": (216, ((20, 25, 12.0, 11), (52, 29, 14.0, 12), (92, 26, 15.0, 13), (128, 29, 12.5, 14),
                   (160, 25, 13.0, 15), (194, 29, 14.5, 16))),
    # low and with gaps: the sun or the moon looks over it
    "low": (208, ((26, 30, 10.0, 11), (62, 31, 7.5, 6), (116, 30, 11.0, 13), (160, 31, 8.0, 9))),
}
_shape = {}                 # name -> samples
_strips = OrderedDict()     # (name, ramp) -> the strip at every phase
_KEEP = 8                   # strips; one scene uses at most four, about 2 MB each


def _strip(name, ramp):
    key = (name, ramp)
    if key in _strips:
        _strips.move_to_end(key)
        return _strips[key]
    w, clouds = BANKS[name]
    if name not in _shape:
        tn = [None] * (w * SUB * H * 2)
        for c in clouds:
            for i, v in enumerate(_tones(_heap(*c), w)):
                if v is not None:
                    tn[i] = v
        _shape[name] = tn
    _strips[key] = [_bake(_shape[name], w, ramp, ph) for ph in range(SUB)]
    while len(_strips) > _KEEP:
        _strips.popitem(last=False)
    return _strips[key]


def bank_ramp(ramp, kind, level):
    """The colours of a bank at a brightness. Far banks lose the warm light:
    dimmed, it turns brown."""
    r = weather_ramp(ramp, kind)
    if level < 0.6 and kind != "snow":
        r = tuple(mix(c, r[2], q) for c, q in zip(r, (0, 0, 0, .62, .55)))
    return tuple(scale(c, level) for c in r)


def lay_bank(p, name, ramp, pos, fade=None, dy=0):
    """Draw a bank over the picture p (W*H colours), moved right by pos pixels
    and down by dy. fade: per column, how bright the cloud is there."""
    w = BANKS[name][0]
    off, ph = divmod(int(-pos * SUB) % (w * SUB), SUB)
    for y, row in enumerate(_strip(name, ramp)[ph]):
        if not 0 <= y + dy < H:
            continue
        o = (y + dy) * W
        for (x, r, g, b, q) in row:
            x -= off
            if x < 0:
                x += w
            if x < W:
                if fade:
                    k = fade[x]
                    r, g, b = r * k, g * k, b * k
                c = p[o + x]
                p[o + x] = (c[0] * q + r, c[1] * q + g, c[2] * q + b)
