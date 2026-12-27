"""Text colours from the weather: temperature, condition and time of day.

  gradient(temp_f, condition, sun_elev, theme) -> three [r, g, b]
    [0] for the temperature, [1] for the condition, [2] for the time

Temperature gives the base hue, the condition and the sun's height pull it,
and the theme maps the result onto its own part of the colour wheel.
"""
# temp F -> base hue (scalar degrees, no wraparound below 300)
TEMP_RAMP = [[-10, 275], [10, 250], [32, 215], [50, 180],
             [60, 130], [72, 60], [85, 30], [95, 12], [105, 0]]

# HA condition -> weather bucket
BUCKET = {
    'sunny': 'clear', 'clear-night': 'clear', 'partlycloudy': 'partly',
    'cloudy': 'cloudy', 'rainy': 'rain', 'pouring': 'pour',
    'lightning': 'storm', 'lightning-rainy': 'storm', 'hail': 'storm',
    'exceptional': 'storm', 'snowy': 'snow', 'snowy-rainy': 'snow',
    'fog': 'fog', 'windy': 'wind', 'windy-variant': 'wind'}

# bucket -> [wx_hue, pull_top, pull_mid, s_mul, v_mul]; wx_hue None = time_hue
WX = {
    'clear':  [None, 0.00, 0.30, 1.00, 1.00],
    'partly': [215,  0.05, 0.25, 0.90, 1.00],
    'cloudy': [220,  0.10, 0.40, 0.75, 0.95],
    'rain':   [210,  0.15, 0.55, 1.00, 1.00],
    'pour':   [215,  0.25, 0.65, 1.00, 1.00],
    'storm':  [265,  0.20, 0.60, 1.00, 1.00],
    'snow':   [200,  0.15, 0.50, 0.50, 1.00],
    'fog':    [215,  0.20, 0.45, 0.45, 0.90],
    'wind':   [160,  0.10, 0.45, 0.90, 1.00]}

# theme -> (hue transfer LUT [base hue -> theme hue], s_base, s_gain)
THEMES = {
    'cyberpunk': ([[0, 325], [30, 315], [60, 300], [130, 262],
                   [180, 205], [215, 196], [250, 190], [275, 184]], 0.55, 0.45),
    'synthwave': ([[0, 380], [30, 365], [60, 350], [130, 320],
                   [180, 290], [215, 278], [250, 268], [275, 260]], 0.50, 0.50),
    'terminal':  ([[0, 30],  [30, 40],  [60, 52],  [130, 96],
                   [180, 112], [215, 122], [250, 130], [275, 136]], 0.65, 0.35)}


# degrees F -> the temperature's own colour, blue through green and gold to red
HEAT = [[10, (150, 190, 255)], [32, (70, 200, 255)], [52, (50, 230, 190)], [66, (150, 235, 80)],
        [78, (255, 210, 60)], [90, (255, 120, 30)], [102, (255, 40, 30)]]


def heat(temp_f):
    """The colour of a temperature: [r, g, b]."""
    t = _num(temp_f, 70)
    return [int(round(pw(t, [[f, c[i]] for f, c in HEAT]))) for i in range(3)]


def pw(x, pts):
    """Piecewise-linear interp over [[x, y], ...]; clamps outside the range."""
    y = pts[0][1]
    if x >= pts[-1][0]:
        y = pts[-1][1]
    elif x > pts[0][0]:
        for i in range(len(pts) - 1):
            if pts[i][0] <= x < pts[i + 1][0]:
                y = pts[i][1] + (x - pts[i][0]) / (pts[i + 1][0] - pts[i][0]) \
                    * (pts[i + 1][1] - pts[i][1])
    return float(y)


def emit(h, s, v):
    """HSV -> [r,g,b] with the readability floors."""
    h = ((h % 360) + 360) % 360
    v = max(v, 0.72)                      # always clearly lit at bri 128
    s = min(max(s, 0.30), 1.0)            # never grey text
    if 195 <= h <= 290:
        s = min(s, 0.88)                  # blue-dominant: keep luminous
    c = v * s
    hp = h / 60
    xx = c * (1 - abs((hp % 2) - 1))
    m = v - c
    if hp < 1:
        rgb = [c, xx, 0]
    elif hp < 2:
        rgb = [xx, c, 0]
    elif hp < 3:
        rgb = [0, c, xx]
    elif hp < 4:
        rgb = [0, xx, c]
    elif hp < 5:
        rgb = [xx, 0, c]
    else:
        rgb = [c, 0, xx]
    return [int(round((ch + m) * 255)) for ch in rgb]


def _num(x, default):
    """float, or the default."""
    try:
        return float(x)
    except (TypeError, ValueError):
        return float(default)


def gradient(temp_f, condition, sun_elev, theme):
    """Compute the 3 gradient stops: [[r,g,b] top, mid, bot]."""
    t = _num(temp_f, 70)
    cond = (condition or 'cloudy').lower()
    elev = _num(sun_elev, 0)
    th = (theme or 'cyberpunk').lower()
    # 1) temperature -> base hue
    h_temp = pw(t, TEMP_RAMP)
    # 2) time of day from sun elevation
    if elev >= 6:
        time_hue, v_time = 48, 1.00       # day: sunlight gold
    elif elev >= -6:
        time_hue, v_time = 25, 0.95       # dusk/dawn: sunset amber
    else:
        time_hue, v_time = 235, 0.85      # night: indigo
    # 3) weather bucket -> tint params
    wx_hue, pull_top, pull_mid, s_mul, v_mul = WX[BUCKET.get(cond, 'cloudy')]
    if wx_hue is None:                    # clear: weather tint = time hue
        wx_hue = time_hue
    # 4) three stops in base hue space: top=temp, bottom=time, mid=blend->wx
    h_top = h_temp + pull_top * (wx_hue - h_temp)
    h_bot = h_temp + 0.60 * (time_hue - h_temp)
    h_mid = (h_top + h_bot) / 2
    h_mid = h_mid + pull_mid * (wx_hue - h_mid)
    # 5) theme: hue transfer LUT + saturation policy s' = s_base + s_gain*s
    lut, s_base, s_gain = THEMES.get(th, THEMES['cyberpunk'])
    ts = s_base + s_gain * s_mul
    v = v_time * v_mul
    return [emit(pw(h, lut), ts, v) for h in (h_top, h_mid, h_bot)]
