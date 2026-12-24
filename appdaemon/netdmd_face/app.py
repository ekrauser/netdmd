"""AppDaemon app: draws the weather face and the alerts and sends them to a
netdmd display. Settings and set-up: docs/weather-face.md.

Three states:

  SILENT   nothing is sent, and the display shows its own clock. Entered when
           the face is turned off, when an input it needs is missing, and on
           any error in the stream. A timer looks again every 30 s.
  FACE     a new picture fps_face times a second: it moves all the time.
  MESSAGE  the queued messages, one after the other. A queued message goes
           before the face and plays even when the face cannot: an alert must
           not be lost because the weather is missing. Only entity_enable
           throws the queue away.

A pinball game outranks this stream on the display; nothing has to be stopped.
"""
import asyncio
import datetime
import ipaddress
import math
import time
from collections import deque

import appdaemon.plugins.hass.hassapi as hass

from . import ddp, icons, picture

SILENT, FACE, MESSAGE = "SILENT", "FACE", "MESSAGE"

# The pictures by name, for the condition dropdown, and Home Assistant's
# conditions that have one picture day and night. Partly cloudy has two.
PICTURES = {"sun": 0, "moon": 1, "sun + cloud": 2, "cloudy": 3, "rain": 4, "storm": 5,
            "snow": 6, "fog": 7, "wind": 8, "moon + cloud": 9}
CONDITIONS = {"sunny": 0, "clear-night": 1, "cloudy": 3, "rainy": 4, "pouring": 4,
              "lightning": 5, "lightning-rainy": 5, "hail": 5, "exceptional": 5,
              "snowy": 6, "snowy-rainy": 6, "fog": 7, "windy": 8, "windy-variant": 8}


def number(v):
    """float, or None."""
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def address(v):
    """A usable IPv4 address as text, or None."""
    try:
        ip = ipaddress.IPv4Address(str(v))
    except ValueError:
        return None
    return None if ip.is_unspecified else str(ip)


def colour(v):
    """[r, g, b] or "#rrggbb" as a tuple; white for anything else."""
    try:
        if isinstance(v, str) and len(v.lstrip("#")) == 6:
            return tuple(bytes.fromhex(v.lstrip("#")))
        r, g, b = (min(255, max(0, int(c))) for c in v)
        return (r, g, b)
    except (TypeError, ValueError):
        return (255, 255, 255)


def picture_for(condition, chosen, sun_elev):
    """Which picture: the chosen one, or the one for the weather."""
    pick = PICTURES.get(str(chosen or "").strip().lower())
    if pick is not None:
        return pick
    if condition == "partlycloudy":
        return 2 if sun_elev > 0 else 9
    return CONDITIONS.get(condition, 3)


class NetdmdFace(hass.Hass):

    # --------------------------------------------------------- lifecycle ---
    def initialize(self):
        a = self.args
        self.ip = address(a.get("display_ip"))
        self.port = int(a.get("ddp_port", 4048))
        self.fps_face = float(a.get("fps_face", 20))
        self.fps_message = float(a.get("fps_message", 30))
        self.theme = str(a.get("theme", "synthwave")).lower()
        # Only the weather is needed. The others are switches and dropdowns
        # that may be left out.
        self.ent = {k: a.get("entity_" + k) for k in
                    ("weather", "ip", "theme", "condition", "clouds", "face", "mute", "enable")}
        self.ent["sun"] = a.get("entity_sun", "sun.sun")

        self._state = SILENT
        self._task = None
        self._sender = None               # the running stream's
        self._playing = None              # that sender, while a message plays
        self._timer = None
        self._queue = deque(maxlen=10)    # (text, colour, seconds, icon)
        self._snap = {}
        self._drawn, self._draw_s = 0, 0.0

        if icons.FAILED:
            self.log(f"icons that do not load: {icons.FAILED}", level="WARNING")
        if not self.ent["weather"]:
            self.error("entity_weather is not set: not starting")
            return
        if self.ent["ip"]:                # the display reports its own address
            self.ip = address(self._get(self.ent["ip"])) or self.ip
        if not self.ip:
            self.log("no address for the display yet", level="WARNING")

        for name, ent in self.ent.items():
            if ent:
                self.listen_state(self._on_ip if name == "ip" else self._on_state, ent)
        self.listen_event(self._on_message, a.get("message_event", "netdmd_message"))
        self.run_minutely(self._on_minute, datetime.time(0, 0, 0))
        self._refresh()
        self._evaluate()
        self.log(f"up: display {self.ip}:{self.port}, state {self._state}")

    def terminate(self):
        self._stop()
        self._cancel_timer()

    def _stop(self):
        if self._task is not None:
            self._task.cancel()
            self._task = None

    def _cancel_timer(self):
        if self._timer is not None:
            try:
                self.cancel_timer(self._timer)
            except Exception:             # noqa: BLE001 - it has fired
                pass
            self._timer = None

    # ------------------------------------------------------------ inputs ---
    def _get(self, entity, attribute=None):
        """A state or an attribute; None when missing, unavailable or unknown."""
        try:
            v = self.get_state(entity, attribute=attribute) if attribute else self.get_state(entity)
        except Exception:                 # noqa: BLE001
            return None
        return None if v is None or str(v).lower() in ("unavailable", "unknown", "none", "") else v

    def _refresh(self):
        """Read every input once, for the stream to use."""
        ent = self.ent

        def switch(name, default):
            return self._get(ent[name]) == "on" if ent[name] else default

        def choice(name):
            return self._get(ent[name]) if ent[name] else None

        condition = self._get(ent["weather"])
        temp = number(self._get(ent["weather"], "temperature"))
        unit = str(self._get(ent["weather"], "temperature_unit") or "")
        sun = number(self._get(ent["sun"], "elevation"))
        theme = str(choice("theme") or self.theme).lower()
        ok = None not in (condition, temp, sun)
        self._snap = dict(
            ok=ok, condition=condition, temp=temp, sun=sun, clouds=choice("clouds"),
            temp_f=temp * 9 / 5 + 32 if ok and unit.endswith("C") else temp,
            theme=theme if theme in picture.ACCENT else "synthwave",
            picture=picture_for(condition, choice("condition"), sun) if ok else None,
            face=switch("face", True), muted=switch("mute", False), enabled=switch("enable", True))

    # ------------------------------------------------------------ states ---
    def _evaluate(self):
        """Go to the state the inputs ask for; start the stream if it needs one."""
        s = self._snap
        if not s["enabled"]:
            return self._silence("turned off", drop=True)
        if not self.ip:
            return self._silence("no address for the display")
        # The message on the display has left the queue: without _playing, a
        # change of the weather would cut it short.
        if self._queue or self._playing is not None:
            want = MESSAGE
        elif s["ok"] and s["face"]:
            want = FACE
        else:
            return self._silence("no weather" if not s["ok"] else "face turned off")
        self._cancel_timer()
        self._state = want
        if self._task is None or self._task.done():
            self._task = self.create_task(self._stream())

    def _silence(self, why, drop=False):
        """Send nothing more, and look again in 30 s. Messages wait, unless
        drop."""
        if self._state != SILENT:
            self.log(f"silent: {why}", level="WARNING")
        self._state = SILENT
        if drop and self._queue:
            self.log(f"dropping {len(self._queue)} message(s)", level="WARNING")
            self._queue.clear()
        self._stop()
        self._cancel_timer()
        self._timer = self.run_in(self._on_timer, 30)

    # --------------------------------------------------------- callbacks ---
    def _on_state(self, entity, attribute, old, new, kwargs):
        self._refresh()
        self._evaluate()

    def _on_ip(self, entity, attribute, old, new, kwargs):
        """Another address, for example WiFi in place of the cable. The stream
        goes on there, a message in progress included."""
        ip = address(new)
        if ip is None or ip == self.ip:
            return
        self.log(f"display moved from {self.ip} to {ip}")
        self.ip = ip
        if self._sender is not None:
            self._sender.retarget(ip)
        self._refresh()
        self._evaluate()

    def _on_minute(self, kwargs):
        self._refresh()                   # the sun moves, and so does the temperature

    def _on_timer(self, kwargs):
        self._timer = None
        self._refresh()
        self._evaluate()

    def _on_message(self, event, data, kwargs):
        text = str(data.get("text") or "").strip()
        if not text:
            return
        self._refresh()
        if self._snap["muted"] and not data.get("force"):
            self.log(f"muted: {text!r}")
            return
        self._queue.append((text, colour(data.get("color")), number(data.get("duration")) or 0.0,
                            data.get("anim")))
        self._evaluate()

    # ------------------------------------------------------------ stream ---
    # Never read Home Assistant from here down. On the event loop get_state
    # returns a Task and not a value, and every switch would read as off. Use
    # self._snap, which the callbacks keep current.
    async def _stream(self):
        sender = None
        try:
            sender = self._sender = ddp.Sender(self.ip, self.port)
            while self._state != SILENT:
                if self._state == MESSAGE:
                    self._playing = sender
                    await self._run_messages(sender)
                    self._playing = None
                    self._evaluate()
                else:
                    await self._run_face(sender)
        except asyncio.CancelledError:
            pass
        except Exception as e:            # noqa: BLE001
            self.error(f"the stream stopped: {e!r}")
            self._silence("error", drop=True)
        finally:
            if self._sender is sender:    # a newer stream may own them by now
                self._sender = None
            if self._playing is sender:
                self._playing = None
            if sender is not None:
                sender.close()

    async def _draw(self, fn, *args):
        """Draw in a thread: the event loop belongs to all apps."""
        t0 = time.perf_counter()
        frame = await asyncio.get_running_loop().run_in_executor(None, fn, *args)
        self._drawn += 1
        self._draw_s += time.perf_counter() - t0
        if self._drawn == 200:
            self.log(f"drawing takes {self._draw_s / self._drawn * 1000:.1f} ms a picture")
        return frame

    @staticmethod
    async def _pace(next_t, period):
        """Sleep until next_t. After a stall go on from now, never catch up."""
        now = time.monotonic()
        if now < next_t:
            await asyncio.sleep(next_t - now)
            return next_t + period
        await asyncio.sleep(0)
        return now + period

    async def _run_face(self, sender):
        period = 1.0 / self.fps_face
        next_t = time.monotonic() + period
        while self._state == FACE:
            s = self._snap
            now = datetime.datetime.now()     # AppDaemon's container has local time
            before = now - datetime.timedelta(minutes=1)
            if s["ok"]:
                sender.send(await self._draw(
                    picture.face, time.monotonic(), now.strftime("%H:%M"), before.strftime("%H:%M"),
                    now.second + now.microsecond / 1e6,
                    (now.strftime("%a").upper(), now.strftime("%b").upper(), str(now.day)),
                    s["temp"], s["temp_f"], s["condition"], s["picture"], s["sun"], s["theme"],
                    s["clouds"]))
            next_t = await self._pace(next_t, period)

    async def _run_messages(self, sender):
        """Icon and text together. The text always finishes its pass, and runs
        as many whole passes as the asked duration needs."""
        period = 1.0 / self.fps_message
        while self._queue and self._state == MESSAGE:
            text, rgb, seconds, wanted = self._queue.popleft()
            name = icons.pick(text, wanted)
            icon = icons.animation(name, rgb) if name else None
            one = picture.message_pass(text)
            hold = one * max(1, math.ceil(seconds / one))
            self.log(f"message {text!r} icon={icon.name if icon else None} for {hold:.0f} s")
            t0 = time.monotonic()
            next_t = t0 + period
            while time.monotonic() - t0 < hold and self._state == MESSAGE:
                sender.send(await self._draw(picture.message, time.monotonic() - t0, text, rgb, icon))
                next_t = await self._pace(next_t, period)
