#!/usr/bin/env python3
"""Tests of the weather face, without AppDaemon or a display:

    python3 appdaemon/test_netdmd_face.py

Standard library only. The app runs against a stand-in for AppDaemon's base
class and sends to a socket on this machine.
"""
import asyncio
import os
import socket
import struct
import sys
import time
import types
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


class FakeHass:
    """What the app uses of AppDaemon. get_state returns something useless on
    the stream's own task, as the real one does."""

    def __init__(self):
        self.args, self.states, self.logs = {}, {}, []

    def log(self, msg, level="INFO"):
        self.logs.append(msg)

    error = log

    def get_state(self, entity, attribute=None):
        try:
            if self._task is not None and asyncio.current_task() is self._task:
                return object()
        except RuntimeError:
            pass
        e = self.states.get(entity)
        return None if e is None else e[1].get(attribute) if attribute else e[0]

    def _handle(self, *a, **k):
        return object()

    listen_state = listen_event = run_minutely = run_in = _handle

    def cancel_timer(self, handle):
        pass

    def create_task(self, coro):
        return asyncio.get_running_loop().create_task(coro)


for name in ("appdaemon", "appdaemon.plugins", "appdaemon.plugins.hass"):
    sys.modules.setdefault(name, types.ModuleType(name))
sys.modules["appdaemon.plugins.hass.hassapi"] = types.ModuleType("hassapi")
sys.modules["appdaemon.plugins.hass.hassapi"].Hass = FakeHass
sys.modules["appdaemon.plugins.hass"].hassapi = sys.modules["appdaemon.plugins.hass.hassapi"]

from netdmd_face import app as face_app, clouds, icons, picture  # noqa: E402

W, H = picture.W, picture.H
WEATHER = {0: "sunny", 1: "clear-night", 2: "partlycloudy", 3: "cloudy", 4: "rainy",
           5: "lightning-rainy", 6: "snowy", 7: "fog", 8: "windy", 9: "partlycloudy"}


def lit(f, x0, y0, x1, y1):
    return sum(max(f[(y * W + x) * 3:(y * W + x) * 3 + 3]) > 60 for y in range(y0, y1) for x in range(x0, x1))


def face(t, off=4, temp=55, theme="synthwave", colour=None, clock="20:00", before="19:59", sec=30.0):
    return picture.face(t, clock, before, sec, ("WED", "DEC", "23"), temp, temp, WEATHER[off], off, 10.0,
                        theme, colour)


class Pictures(unittest.TestCase):
    def test_everything_is_readable(self):
        for theme in picture.ACCENT:
            for off in range(10):
                for temp, t in ((-12, 0.0), (7, 3.21), (55, 12345.6), (104, 86400 * 40.0)):
                    f, at = face(t, off, temp, theme), (theme, off, temp)
                    self.assertEqual(len(f), W * H * 3)
                    self.assertGreater(lit(f, 33, 0, 107, 22), 400, at)      # time
                    self.assertGreater(lit(f, 34, 25, 60, 32), 30, at)       # date
                    self.assertGreater(lit(f, 105, 25, 128, 32), 25, at)     # condition
                    self.assertGreater(lit(f, 108, 0, 128, 12), 12, at)      # temperature

    def test_same_moment_same_picture(self):
        self.assertEqual(face(5.0), face(5.0))
        self.assertNotEqual(face(5.0), face(5.2))

    def test_time_stands_out_from_the_clouds(self):
        digits = set()
        for x, ch in ((33, "2"), (51, "0"), (69, ":"), (75, "0"), (93, "0")):
            digits.update(y * W + px for (px, y) in picture._digit(ch, x, 0))
        behind = [y * W + x for y in range(22) for x in range(44, 106) if y * W + x not in digits]
        for name in (None, *clouds.PALETTES):
            seen = set()
            for off in picture.SKY:
                for t in (0.0, 6.05, 13.0, 27.5, 41.0):       # 6.05: lightning
                    f = face(t, off, theme="cyberpunk", colour=name)
                    seen.add(f)
                    top = sum(sorted(sum(f[i * 3:i * 3 + 3]) for i in behind)[-60:]) / 60
                    self.assertLess(top, 440, (name, off))    # of 765; a digit has 400 to 510
            self.assertEqual(len(seen), len(picture.SKY) * 5)

    def test_rolling_digits_stay_in_their_rows(self):
        a, b = face(5.0, sec=0.2), face(5.0, sec=0.2, before="20:00")
        self.assertNotEqual(a, b)
        self.assertEqual(a[23 * W * 3:], b[23 * W * 3:])

    def test_messages(self):
        red = (255, 0, 0)
        for text in ("!! WATER LEAK - SINK", "HELLO", "Caf\u00e9 \U0001F600", "gjpqy"):
            icon, n = icons.animation(icons.pick(text), red), picture.message_pass(text)
            frames = [picture.message(i / 10, text, red, icon) for i in range(int(n * 10))]
            self.assertTrue(all(len(f) == W * H * 3 for f in frames))
            self.assertTrue(all(lit(f, 0, 0, picture.MSG_X0, H) > 20 for f in frames), "icon always there")
            self.assertEqual(lit(frames[0], picture.MSG_X0, 0, W, H), 0, "starts off the right edge")
            self.assertGreater(max(lit(f, picture.MSG_X0, 8, W, 24) for f in frames), 100)
            self.assertEqual(lit(picture.message(n - 0.03, text, red, icon), picture.MSG_X0 + 8, 8, W, 24), 0)
        self.assertGreater(lit(picture.message(1.5, "PLAIN", (255, 160, 0)), 0, 8, W, 24), 100)
        self.assertEqual(picture.plain("Caf\u00e9 \U0001F600!"), "Cafe !")


class Clouds(unittest.TestCase):
    @staticmethod
    def light(c):
        return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2]

    def bank(self, name, pos, **kw):
        p = [(0.0, 0.0, 0.0)] * (W * H)
        clouds.lay_bank(p, name, clouds.bank_ramp(clouds.PALETTES["natural"], "day", 0.9), pos, **kw)
        return p

    def test_every_ramp_gets_lighter(self):
        for name, r in {**clouds.THEME_RAMP, **clouds.PALETTES}.items():
            for kind in ("day", "rain", "storm", "snow", "night", "flash"):
                q = [self.light(c) for c in clouds.weather_ramp(r, kind)]
                self.assertEqual(q, sorted(q), (name, kind))

    def test_names(self):
        for junk in (None, "", "Match theme", "unknown", 7):
            self.assertEqual(clouds.ramp_for("cyberpunk", junk), clouds.THEME_RAMP["cyberpunk"])
        self.assertEqual(clouds.ramp_for("terminal", " Sunset "), clouds.PALETTES["sunset"])

    def test_banks_roll_and_wrap(self):
        for name, (w, _) in clouds.BANKS.items():
            a, b = self.bank(name, 3.0), self.bank(name, 4.0)
            self.assertEqual(a, self.bank(name, 3.0 + w * 50000))
            self.assertNotEqual(a, self.bank(name, 3.25))
            self.assertTrue(all(a[y * W + x] == b[y * W + x + 1] for y in range(H) for x in range(W - 1)))
        self.assertEqual(self.bank("near", 5, dy=-8)[0:W], self.bank("near", 5)[8 * W:9 * W])

    def test_the_near_bank_has_no_holes(self):
        for pos in range(0, 216, 3):
            p = self.bank("near", pos)
            for x0 in range(0, W, 32):
                n = sum(self.light(p[y * W + x]) > 8 for y in range(H) for x in range(x0, x0 + 32))
                self.assertGreater(n, 200, (pos, x0))

    def test_old_strips_are_dropped(self):
        for i in range(12):
            clouds._strip("low", clouds.bank_ramp(clouds.PALETTES["fire"], "day", 0.5 + i / 100))
        self.assertEqual(len(clouds._strips), clouds._KEEP)


class Icons(unittest.TestCase):
    def test_which_icon(self):
        for text, want in (("!! WATER LEAK - SINK", "leak"), ("!! GAS LEAK", "alarm"),
                           ("!! SMOKE - LAUNDRY", "alarm"), ("CO - BEDROOM", "alarm"),
                           ("WASHER DONE - MOVE TO DRYER", "laundry"), ("BACK DOOR OPEN 10 MIN", "door"),
                           (">> SOMEONE AT THE FRONT DOOR", "doorbell"), ("3 PIECES OF MAIL", "mail"),
                           ("POWER OUT - UPS ON BATTERY", "infra"), ("OK: DiskPressure", "ok"),
                           ("CRIT: NodeDown", "crit"), ("WARN: HighMemory", "warn"), ("HELLO", "info"), ("", "info")):
            self.assertEqual(icons.pick(text), want, text)
        self.assertEqual(icons.pick("anything", "crit"), "crit")
        self.assertIsNone(icons.pick("anything", "none"))
        self.assertEqual(icons.pick("anything", "bogus"), "info")

    def test_every_icon_loads_and_loops(self):
        self.assertEqual(icons.FAILED, {})
        self.assertEqual(len(icons.REGISTRY), 11)
        for name in icons.REGISTRY:
            for rgb in ((255, 160, 0), (0, 0, 0), (255, 255, 255)):
                a = icons.animation(name, rgb)
                self.assertTrue(0.8 <= a.total <= 2.0, name)
                for c in a.canvases:
                    self.assertTrue(len(c) == 16 and all(len(row) == 16 for row in c), name)
                    cells = [q for row in c for q in row if q]
                    self.assertGreater(len(cells), 15, name)
                    self.assertTrue(all(len(q) == 6 and int(q, 16) for q in cells), name)


class Inputs(unittest.TestCase):
    def test_which_picture(self):
        for condition, chosen, sun, want in (
                ("sunny", None, 20, 0), ("partlycloudy", None, 20, 2), ("partlycloudy", None, -5, 9),
                ("pouring", "Auto (live weather)", 20, 4), ("sunny", "Storm", 20, 5),
                ("sunny", "Moon + Cloud", 20, 9), ("something new", None, 20, 3)):
            self.assertEqual(face_app.picture_for(condition, chosen, sun), want, condition)

    def test_colour(self):
        self.assertEqual(face_app.colour("#ff8000"), (255, 128, 0))
        self.assertEqual(face_app.colour([300, "7", -1]), (255, 7, 0))
        for junk in (None, "red", [1, 2], {}, "#gggggg"):
            self.assertEqual(face_app.colour(junk), (255, 255, 255))


class App(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.rx = []
        for host in ("127.0.0.1", "127.0.0.2"):
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 21)
            s.bind((host, self.rx[0].getsockname()[1] if self.rx else 0))
            s.setblocking(False)
            self.addCleanup(s.close)
            self.rx.append(s)
        self.app = face_app.NetdmdFace()
        self.st = self.app.states
        self.st.update({"w": ["rainy", {"temperature": 12.5, "temperature_unit": "\u00b0C"}],
                        "sun.sun": ["above_horizon", {"elevation": 20.0}], "ip": ["127.0.0.1", {}],
                        "face": ["on", {}], "mute": ["off", {}], "enable": ["on", {}],
                        "theme": ["Terminal", {}], "clouds": ["Sunset", {}], "condition": ["Auto", {}]})
        # the address in the settings is an old one; the sensor has the right one
        self.app.args = dict(display_ip="127.0.0.9", ddp_port=self.rx[0].getsockname()[1],
                             entity_weather="w", **{f"entity_{k}": k for k in
                                                    ("ip", "theme", "condition", "clouds", "face", "mute", "enable")})

    async def asyncTearDown(self):
        self.app.terminate()
        await asyncio.sleep(0.05)

    def frames(self, n=0):
        """Whole pictures that arrived at address n; every packet must fit."""
        count = 0
        while True:
            try:
                p = self.rx[n].recvfrom(2048)[0]
            except BlockingIOError:
                return count
            flags, seq, typ, dest, off, ln = struct.unpack("!BBBBIH", p[:10])
            assert flags & 0xFE == 0x40 and 1 <= seq <= 15 and (typ, dest) == (1, 1)
            assert len(p) == 10 + ln and off % 1440 == 0 and off + ln <= 12288
            assert (flags & 1) == (off + ln == 12288)
            count += flags & 1

    def set(self, entity, value):
        self.st[entity][0] = value
        (self.app._on_ip if entity == "ip" else self.app._on_state)(entity, None, None, value, {})

    def say(self, text, **data):
        self.app._on_message("netdmd_message", {"text": text, **data}, {})

    async def settle(self, seconds=0.3):
        await asyncio.sleep(seconds)
        self.frames(), self.frames(1)

    async def test_face(self):
        self.app.initialize()
        s = self.app._snap
        self.assertEqual((self.app._state, self.app.ip), ("FACE", "127.0.0.1"))
        self.assertEqual((s["temp"], s["temp_f"], s["theme"], s["picture"], s["clouds"]),
                         (12.5, 54.5, "terminal", 4, "Sunset"))
        await self.settle(0.6)
        await asyncio.sleep(1.5)
        self.assertTrue(24 <= self.frames() <= 32)
        self.set("condition", "Snow")
        self.assertEqual(self.app._snap["picture"], 6)

    async def test_moves_with_the_display(self):
        self.app.initialize()
        for junk in ("unavailable", None, "0.0.0.0", "127.0.0.1"):
            self.app._on_ip("ip", None, None, junk, {})
            self.assertEqual(self.app.ip, "127.0.0.1")
        self.say("MOVING")
        task = self.app._task
        await self.settle()
        self.set("ip", "127.0.0.2")
        await self.settle()
        await asyncio.sleep(0.5)
        self.assertEqual(self.frames(0), 0)
        self.assertGreater(self.frames(1), 8)
        self.assertTrue(self.app._task is task and self.app._state == "MESSAGE")

    async def test_message_is_not_cut_short_and_the_face_comes_back(self):
        self.app.initialize()
        self.say("HI", color=[255, 0, 0], duration=1)
        t0 = time.monotonic()
        await self.settle(0.5)
        self.set("w", "cloudy")
        self.set("face", "off")
        self.assertEqual(self.app._state, "MESSAGE")
        self.set("face", "on")
        while self.app._state == "MESSAGE":
            await asyncio.sleep(0.05)
        self.assertGreaterEqual(time.monotonic() - t0, picture.message_pass("HI") * 0.98)
        self.assertEqual(self.app._state, "FACE", "straight back to the face")
        await self.settle()
        await asyncio.sleep(0.4)
        self.assertGreater(self.frames(), 4)

    async def test_mute(self):
        self.app.initialize()
        self.set("mute", "on")
        self.say("MUTED")
        self.assertEqual(self.app._state, "FACE")
        self.say("!! SMOKE", force=True)
        self.assertEqual(self.app._state, "MESSAGE")

    async def test_enable_silences_everything(self):
        self.app.initialize()
        self.say("ONE", force=True)
        self.say("TWO", force=True)
        await self.settle()
        self.set("enable", "off")
        await self.settle()
        self.say("THREE", force=True)
        await asyncio.sleep(0.4)
        self.assertEqual((self.app._state, len(self.app._queue), self.frames()), ("SILENT", 0, 0))
        self.set("enable", "on")
        self.assertEqual(self.app._state, "FACE")

    async def test_no_weather_is_silent_but_an_alert_plays(self):
        self.app.initialize()
        self.set("w", "unavailable")
        await self.settle()
        await asyncio.sleep(0.4)
        self.assertEqual((self.app._state, self.frames()), ("SILENT", 0))
        self.say("!! LEAK", force=True)
        await asyncio.sleep(0.6)
        self.assertGreater(self.frames(), 8)

    async def test_an_error_ends_in_silence(self):
        self.app.initialize()
        self.app._snap["theme"] = "no such theme"
        await self.settle()
        self.assertEqual((self.app._state, self.frames()), ("SILENT", 0))
        self.app._on_timer({})
        self.assertEqual(self.app._state, "FACE", "and the timer starts it again")

    async def test_only_the_weather_is_needed(self):
        self.app.args = dict(display_ip="127.0.0.1", ddp_port=self.app.args["ddp_port"], entity_weather="w")
        self.app.initialize()
        self.assertEqual((self.app._state, self.app._snap["theme"]), ("FACE", "synthwave"))
        await asyncio.sleep(0.6)
        self.assertGreater(self.frames(), 4)

    async def test_waits_for_an_address(self):
        del self.app.args["display_ip"]
        self.st["ip"][0] = "unavailable"
        self.app.initialize()
        self.assertEqual(self.app._state, "SILENT")
        self.set("ip", "127.0.0.1")
        self.assertEqual(self.app._state, "FACE")


if __name__ == "__main__":
    unittest.main()
