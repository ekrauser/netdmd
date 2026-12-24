"""The alert icons: picks a 16x16 animation for a message and serves its frames
by elapsed time.

Each icon_<x>.py exports ANIMS = {name: frames(color)}. frames returns a loop,
[(canvas, seconds), ...]; a canvas is 16 rows of 16 cells, "rrggbb" or None for
an LED that is off. color is the message's, (r, g, b).

A new icon: a new icon_<x>.py, its name in _MODULES, and a rule below if it
should be picked by the text.
"""
import importlib
import re

_MODULES = ("icon_alarm", "icon_leak", "icon_doorbell", "icon_laundry",
            "icon_mail", "icon_door", "icon_infra", "icon_status", "icon_info")

REGISTRY = {}
FAILED = {}

# A broken icon file costs its icons, never the message.
for _name in _MODULES:
    try:
        REGISTRY.update(importlib.import_module("." + _name, __package__).ANIMS)
    except Exception as e:                        # noqa: BLE001 - never fatal
        FAILED[_name] = repr(e)

# (pattern, icon): the FIRST match wins, and the order matters. "SMOKE - LAUNDRY"
# is an alarm and not laundry, "SOMEONE AT THE FRONT DOOR" the doorbell and not
# a door left open, "GAS LEAK" an alarm and not water.
_RULES = [
    (r"^\s*OK\b\s*:", "ok"),
    (r"^\s*CRIT\w*\b\s*:", "crit"),
    (r"^\s*WARN\w*\b\s*:", "warn"),
    (r"\bSMOKE\b|\bFIRE\b", "alarm"),
    (r"\bCO\b|\bCARBON\b", "alarm"),
    (r"\bGAS\b", "alarm"),
    (r"\bLEAK\b|\bWATER\b|\bFLOOD\b", "leak"),
    (r"FRONT DOOR|\bDOORBELL\b|SOMEONE AT", "doorbell"),
    (r"\bWASHER\b|\bDRYER\b|\bLAUNDRY\b", "laundry"),
    (r"\bMAIL\b|\bPACKAGE\b|\bPARCEL\b|\bUSPS\b", "mail"),
    (r"\bDOOR\b|\bGARAGE\b|\bWINDOW\b", "door"),
    (r"\bUPS\b|POWER OUT|\bNETWORK\b|\bUNIFI\b|\bSWITCH\b|\bRACK\b|\bCLUSTER\b"
     r"|\bMONITORING\b|\bHEARTBEAT\b|\bOFFLINE\b|\bNODE\b|\bSERVER\b"
     r"|\bDISK\b|\bCPU\b|\bMEM\w*\b", "infra"),
]
_RULES = [(re.compile(p, re.I), n) for p, n in _RULES]

DEFAULT = "info"


def pick(text, explicit=None):
    """Animation name for this message. `explicit` (the event's optional
    anim field) wins when it names a registered animation; otherwise match
    the text; otherwise DEFAULT. Returns None if nothing is available at
    all, which the caller treats as 'plain scrolling message'."""
    if explicit:
        key = str(explicit).strip().lower()
        if key in REGISTRY:
            return key
        if key in ("none", "off", "plain"):
            return None
    for pat, name in _RULES:
        if pat.search(text or "") and name in REGISTRY:
            return name
    return DEFAULT if DEFAULT in REGISTRY else None


class Animation:
    """Realised schedule for one (name, color): frame lookup by elapsed s."""

    def __init__(self, name, color):
        self.name = name
        sched = REGISTRY[name](tuple(color))
        self.canvases = [c for c, _ in sched]
        self.durations = [float(d) for _, d in sched]
        self.total = sum(self.durations) or 1.0
        self._ends = []
        acc = 0.0
        for d in self.durations:
            acc += d
            self._ends.append(acc)

    def at(self, elapsed):
        t = elapsed % self.total
        for i, end in enumerate(self._ends):
            if t < end:
                return self.canvases[i]
        return self.canvases[-1]


def animation(name, color):
    """Animation instance, or None if the name is unknown/broken."""
    if name not in REGISTRY:
        return None
    try:
        return Animation(name, color)
    except Exception:                             # noqa: BLE001
        return None
