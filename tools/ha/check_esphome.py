"""Checks the netdmd Home Assistant module against the real ESPHome client.

Starts tools/ha/host.cpp (the module on real sockets, in front of a simulated
display) and drives it with aioesphomeapi, the library Home Assistant's
ESPHome integration is built on. Every step asserts both ends: what the
client decoded, and what the simulated display was told to do.

Run through tools/ha/run.sh, which builds the host and fetches the client.
Exit status 0 only if every check passed.
"""

from __future__ import annotations

import argparse
import asyncio
import base64
import contextlib
import importlib.metadata
import logging
import os
import sys
import tempfile

import aioesphomeapi
from aioesphomeapi import (
    ZERO_NOISE_PSK,
    APIClient,
    BinarySensorInfo,
    ButtonInfo,
    LightInfo,
    SelectInfo,
    SensorInfo,
    TextInfo,
    TextSensorInfo,
)
from aioesphomeapi.core import APIConnectionError

MAC = "02:00:00:D0:0D:01"
NAME = "netdmd-test"
FRIENDLY = "netdmd test"
PROTOCOL_RELEASE = "2026.12.2"
TIMEOUT = 5.0

# object_id -> (entity type, name, entity category, device class, unit)
EXPECTED = {
    "display": (LightInfo, "Display", 0, "", ""),
    "idle_screen": (SelectInfo, "Idle screen", 0, "", ""),
    "message": (TextInfo, "Message", 0, "", ""),
    "source": (TextSensorInfo, "Source", 0, "", ""),
    "pinball_active": (BinarySensorInfo, "Pinball active", 0, "running", ""),
    "frame_rate": (SensorInfo, "Frame rate", 2, "", "fps"),
    "uptime": (SensorInfo, "Uptime", 2, "duration", "s"),
    "ip_address": (TextSensorInfo, "IP address", 2, "", ""),
    "firmware_version": (TextSensorInfo, "Firmware version", 2, "", ""),
    "restart": (ButtonInfo, "Restart", 1, "restart", ""),
}


class Report:
    def __init__(self) -> None:
        self.passed = 0
        self.failed: list[str] = []

    def check(self, what: str, ok: bool, detail: object = "") -> bool:
        if ok:
            self.passed += 1
            print(f"  ok    {what}")
        else:
            self.failed.append(what)
            print(f"  FAIL  {what}  {detail}")
        return ok

    def equal(self, what: str, got: object, want: object) -> bool:
        return self.check(what, got == want, f"got {got!r}, want {want!r}")


class Host:
    """The module under test, as a child process."""

    def __init__(self, proc: asyncio.subprocess.Process, port: int) -> None:
        self.proc = proc
        self.port = port
        self.events: list[str] = []
        self.handshakes = 0  # encrypted sessions set up so far
        self._new = asyncio.Event()
        self._reader = asyncio.create_task(self._read())

    @classmethod
    async def start(cls, binary: str, *args: str, port: int = 0) -> "Host":
        proc = await asyncio.create_subprocess_exec(
            binary, "--port", str(port), *args,
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
        )
        assert proc.stdout is not None
        line = (await asyncio.wait_for(proc.stdout.readline(), TIMEOUT)).decode().strip()
        if not line.startswith("READY port="):
            raise RuntimeError(f"host did not start: {line!r}")
        return cls(proc, int(line.split("port=")[1].split()[0]))

    async def _read(self) -> None:
        assert self.proc.stdout is not None
        while line := await self.proc.stdout.readline():
            text = line.decode().strip()
            if text.startswith("EVENT "):
                self.handshakes += text == "EVENT handshake"
                self.events.append(text[6:])
                self._new.set()

    def tell(self, line: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write((line + "\n").encode())

    async def event(self, prefix: str, timeout: float = TIMEOUT) -> str | None:
        """Wait for, and consume, the next event that starts with prefix."""
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        while True:
            for i, ev in enumerate(self.events):
                if ev.startswith(prefix):
                    del self.events[i]
                    return ev
            self._new.clear()
            left = deadline - loop.time()
            if left <= 0:
                return None
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(self._new.wait(), left)

    async def stop(self) -> None:
        with contextlib.suppress(ProcessLookupError):
            self.proc.kill()
        await self.proc.wait()
        self._reader.cancel()


class States:
    """State updates as the client decodes them."""

    def __init__(self) -> None:
        self.by_key: dict[int, object] = {}
        self.count = 0
        self._new = asyncio.Event()

    def on_state(self, state: object) -> None:
        self.by_key[state.key] = state  # type: ignore[attr-defined]
        self.count += 1
        self._new.set()

    async def until(self, key: int, predicate, timeout: float = TIMEOUT):
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        while True:
            state = self.by_key.get(key)
            if state is not None and predicate(state):
                return state
            self._new.clear()
            left = deadline - loop.time()
            if left <= 0:
                return None
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(self._new.wait(), left)


def parse_message_event(ev: str) -> dict[str, str]:
    return dict(part.split("=", 1) for part in ev.split()[1:])


async def main_session(r: Report, binary: str, api_minor: int) -> None:
    print(f"\n== session, device reports API 1.{api_minor} ==")
    host = await Host.start(
        binary, "--api-minor", str(api_minor),
        "--fps-window-ms", "1000", "--uptime-interval-ms", "1000", "--ip", "127.0.0.1",
    )
    cli = APIClient("127.0.0.1", host.port, None, client_info="netdmd-check")
    try:
        # --- connect, the way Home Assistant does: hello plus login ---
        await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
        r.equal("hello: API version", (cli.api_version.major, cli.api_version.minor), (1, api_minor))

        info = await asyncio.wait_for(cli.device_info(), TIMEOUT)
        r.equal("device info: name", info.name, NAME)
        r.equal("device info: friendly name", info.friendly_name, FRIENDLY)
        r.equal("device info: MAC address", info.mac_address, MAC)
        r.equal("device info: protocol release", info.esphome_version, PROTOCOL_RELEASE)
        r.equal("device info: project name", info.project_name, "netdmd.128x32 DMD")
        r.check("device info: project version set", bool(info.project_version), info.project_version)
        r.equal("device info: manufacturer", info.manufacturer, "netdmd")
        r.equal("device info: model", info.model, "128x32 DMD")
        r.equal("device info: no password", info.uses_password, False)
        r.equal("device info: no encryption offered", info.api_encryption_supported, False)
        r.equal("device info: no bluetooth proxy", info.bluetooth_proxy_feature_flags, 0)
        r.equal("device info: no voice assistant", info.voice_assistant_feature_flags, 0)
        firmware = info.project_version

        # What Home Assistant asks for on every connect.
        caps = await asyncio.wait_for(cli.device_capabilities_compat(info), TIMEOUT)
        r.equal("capabilities: no wizard", caps.wizard.configured, False)
        r.equal("capabilities: no bluetooth proxy", caps.bluetooth_proxy.feature_flags, 0)
        if api_minor < 15:
            # The explicit request is answered too, whatever version was reported.
            caps = await asyncio.wait_for(cli.device_capabilities(), TIMEOUT)
            r.equal("capabilities: explicit request answered", caps.wizard.configured, False)

        # --- entities and the action ---
        entities, services = await asyncio.wait_for(cli.list_entities_services(), TIMEOUT)
        by_id = {e.object_id: e for e in entities}
        r.equal("entities: the set", sorted(by_id), sorted(EXPECTED))
        r.equal("entities: keys are distinct", len({e.key for e in entities}), len(entities))
        for object_id, (cls, name, category, device_class, unit) in EXPECTED.items():
            e = by_id.get(object_id)
            if e is None:
                continue
            ok = (
                type(e) is cls and e.name == name and int(e.entity_category) == category
                and getattr(e, "device_class", "") == device_class
                and getattr(e, "unit_of_measurement", "") == unit
            )
            r.check(f"entity {object_id}: type, name, category, class, unit", ok, e)
        key = {object_id: e.key for object_id, e in by_id.items()}

        light = by_id["display"]
        r.equal("light: brightness only", [int(m) for m in light.supported_color_modes], [3])
        r.equal("select: options", list(by_id["idle_screen"].options), ["Clock", "Status", "Blank"])
        r.equal("text: length limits", (by_id["message"].min_length, by_id["message"].max_length), (0, 120))
        r.equal("sensor frame_rate: one decimal, measurement",
                (by_id["frame_rate"].accuracy_decimals, int(by_id["frame_rate"].state_class)), (1, 1))
        r.equal("sensor uptime: total increasing", int(by_id["uptime"].state_class), 2)

        r.equal("actions: one", [s.name for s in services], ["show_message"])
        action = services[0]
        r.equal("action show_message: arguments",
                [(a.name, int(a.type)) for a in action.args],
                [("text", 3), ("red", 1), ("green", 1), ("blue", 1), ("seconds", 1)])

        # --- states ---
        states = States()
        cli.subscribe_states(states.on_state)
        for object_id in EXPECTED:
            if object_id == "restart":
                continue
            got = await states.until(key[object_id], lambda s: True)
            r.check(f"initial state: {object_id}", got is not None)
        s = states.by_key
        r.equal("initial: light on at full", (s[key["display"]].state, round(s[key["display"]].brightness, 3)), (True, 1.0))
        r.equal("initial: light colour mode", int(s[key["display"]].color_mode), 3)
        r.equal("initial: idle screen", s[key["idle_screen"]].state, "Clock")
        r.equal("initial: message empty", s[key["message"]].state, "")
        r.equal("initial: source", s[key["source"]].state, "idle")
        r.equal("initial: pinball not active", s[key["pinball_active"]].state, False)
        r.equal("initial: frame rate not known yet", s[key["frame_rate"]].missing_state, True)
        r.equal("initial: IP address", s[key["ip_address"]].state, "127.0.0.1")
        r.equal("initial: firmware version", s[key["firmware_version"]].state, firmware)

        # --- light ---
        cli.light_command(key["display"], state=True, brightness=0.5)
        r.equal("light 50 %: display told level 128", await host.event("setBrightness"), "setBrightness 128")
        r.equal("light 50 %: display told on", await host.event("setPower"), "setPower 1")
        st = await states.until(key["display"], lambda x: abs(x.brightness - 128 / 255) < 0.002)
        r.check("light 50 %: state reported back", st is not None and st.state is True, st)

        cli.light_command(key["display"], state=False)
        r.equal("light off: display told", await host.event("setPower"), "setPower 0")
        st = await states.until(key["display"], lambda x: x.state is False)
        r.check("light off: state reported, level kept",
                st is not None and abs(st.brightness - 128 / 255) < 0.002, st)

        # Brightness and transition together, as light.turn_on sends them.
        cli.light_command(key["display"], state=True, brightness=1 / 255, transition_length=2.0, color_mode=3)
        r.equal("light 1/255: lowest level is 1", await host.event("setBrightness"), "setBrightness 1")
        await host.event("setPower")
        cli.light_command(key["display"], state=True, brightness=1.0)
        r.equal("light 100 %: level 255", await host.event("setBrightness"), "setBrightness 255")
        await host.event("setPower")

        # --- select ---
        cli.select_command(key["idle_screen"], "Status")
        r.equal("select Status: display told", await host.event("setIdleScreen"), "setIdleScreen 1 Status")
        st = await states.until(key["idle_screen"], lambda x: x.state == "Status")
        r.check("select Status: state reported", st is not None)
        cli.select_command(key["idle_screen"], "No such screen")
        r.check("select unknown option: ignored", await host.event("setIdleScreen", 0.4) is None)

        # --- text entity: default colour and duration ---
        text = "Grüße vom Flipper 🎳"
        cli.text_command(key["message"], text)
        ev = await host.event("showMessage")
        m = parse_message_event(ev or "showMessage")
        r.equal("text: display got the bytes", m.get("hex"), text.encode().hex())
        r.equal("text: default colour and duration", (m.get("rgb"), m.get("seconds")), ("255,96,0", "0"))
        st = await states.until(key["message"], lambda x: x.state == text)
        r.check("text: state reported", st is not None)

        # --- the action: text, colour, duration ---
        await cli.execute_service(action, {"text": "Laundry done", "red": 0, "green": 255, "blue": 64, "seconds": 20})
        ev = await host.event("showMessage")
        m = parse_message_event(ev or "showMessage")
        r.equal("action: text", m.get("hex"), b"Laundry done".hex())
        r.equal("action: colour with a zero in it", m.get("rgb"), "0,255,64")
        r.equal("action: duration", m.get("seconds"), "20")
        st = await states.until(key["message"], lambda x: x.state == "Laundry done")
        r.check("action: text entity follows", st is not None)

        await cli.execute_service(action, {"text": "x", "red": 999, "green": -5, "blue": 0, "seconds": 0})
        m = parse_message_event(await host.event("showMessage") or "showMessage")
        r.equal("action: out-of-range colour is clamped", m.get("rgb"), "255,0,0")

        await cli.execute_service(action, {"text": "", "red": 0, "green": 0, "blue": 0, "seconds": 0})
        m = parse_message_event(await host.event("showMessage") or "showMessage")
        r.equal("action: empty text clears", (m.get("bytes"), m.get("hex")), ("0", ""))

        # 130 four-byte characters: cut to 120 characters, on a boundary.
        await cli.execute_service(action, {"text": "🎳" * 130, "red": 1, "green": 2, "blue": 3, "seconds": 4})
        m = parse_message_event(await host.event("showMessage") or "showMessage")
        r.equal("action: long text cut on a character boundary", m.get("hex"), ("🎳" * 120).encode().hex())

        # Far too long for the device: skipped, and the connection carries on.
        await cli.execute_service(action, {"text": "y" * 5000, "red": 1, "green": 2, "blue": 3, "seconds": 4})
        r.check("action: oversized call is skipped", await host.event("showMessage", 0.4) is None)

        # The display refuses a message: Home Assistant is put back to the truth.
        host.tell("refuse 1")
        await asyncio.sleep(0.05)
        cli.text_command(key["message"], "refused")
        m = parse_message_event(await host.event("showMessage") or "showMessage")
        r.equal("refused message: display said no", m.get("accepted"), "0")
        await asyncio.sleep(0.3)
        r.equal("refused message: state still the shown one", states.by_key[key["message"]].state, "🎳" * 120)
        host.tell("refuse 0")

        # --- changes that start at the display ---
        host.tell("source pinball")
        st = await states.until(key["source"], lambda x: x.state == "pinball")
        r.check("pinball starts: source sensor", st is not None)
        st = await states.until(key["pinball_active"], lambda x: x.state is True)
        r.check("pinball starts: binary sensor on", st is not None)
        host.tell("source stream")
        st = await states.until(key["source"], lambda x: x.state == "stream")
        r.check("stream takes over: source sensor", st is not None)
        st = await states.until(key["pinball_active"], lambda x: x.state is False)
        r.check("stream takes over: binary sensor off", st is not None)
        host.tell("source none")
        st = await states.until(key["source"], lambda x: x.state == "none")
        r.check("nothing live: source none", st is not None)
        host.tell("source idle")

        host.tell("brightness 77")
        st = await states.until(key["display"], lambda x: abs(x.brightness - 77 / 255) < 0.002)
        r.check("brightness changed at the display: reported", st is not None)

        host.tell("ip 10.20.30.40")
        st = await states.until(key["ip_address"], lambda x: x.state == "10.20.30.40")
        r.check("address changed: reported", st is not None)

        # Frame rate: 30 frames in each 100 ms for two seconds is 300 fps.
        async def frames() -> None:
            for _ in range(25):
                host.tell("frames 30")
                await asyncio.sleep(0.1)

        feeder = asyncio.create_task(frames())
        st = await states.until(key["frame_rate"], lambda x: not x.missing_state and 240 <= x.state <= 360, 4.0)
        r.check("frame rate: measured from the frame counter", st is not None, states.by_key.get(key["frame_rate"]))
        await feeder
        st = await states.until(key["frame_rate"], lambda x: not x.missing_state and x.state == 0.0, 4.0)
        r.check("frame rate: back to zero", st is not None, states.by_key.get(key["frame_rate"]))

        first = states.by_key[key["uptime"]].state
        st = await states.until(key["uptime"], lambda x: x.state >= first + 1, 4.0)
        r.check("uptime: counts", st is not None)

        # --- a second client while the first stays, as during "add device" ---
        probe = APIClient("127.0.0.1", host.port, None, client_info="netdmd-check-2")
        await asyncio.wait_for(probe.connect(login=True), TIMEOUT)
        info2, entities2, services2 = await asyncio.wait_for(probe.device_info_and_list_entities(), TIMEOUT)
        r.equal("second client: same device", (info2.mac_address, len(entities2), len(services2)), (MAC, len(EXPECTED), 1))
        await probe.disconnect()
        r.check("second client: disconnect seen", await host.event("disconnected") is not None)
        cli.select_command(key["idle_screen"], "Blank")
        r.equal("first client still works", await host.event("setIdleScreen"), "setIdleScreen 2 Blank")

        # --- a client that expects encryption is told the device has none ---
        # Any key will do, the device has none: a random one, made here.
        psk = base64.b64encode(os.urandom(32)).decode()
        secure = APIClient("127.0.0.1", host.port, None, noise_psk=psk)
        try:
            await asyncio.wait_for(secure.connect(login=True), TIMEOUT)
            r.check("encrypted client: refused", False, "it connected")
        except APIConnectionError as err:
            r.equal("encrypted client: told the device is plaintext", type(err).__name__, "EncryptionPlaintextAPIError")
        finally:
            await secure.disconnect(force=True)

        # --- restart button, then a clean disconnect ---
        cli.button_command(key["restart"])
        r.equal("restart button: display told", await host.event("restart"), "restart")

        await cli.disconnect()
        r.check("disconnect: answered and closed", await host.event("disconnected") is not None)
        r.check("host still running", host.proc.returncode is None, host.proc.returncode)
    finally:
        with contextlib.suppress(Exception):
            await cli.disconnect(force=True)
        await host.stop()


async def small_buffer_session(r: Report, binary: str) -> None:
    """A transport that takes little at a time: nothing may be lost."""
    print("\n== session, 600-byte send buffer ==")
    host = await Host.start(binary, "--sndbuf", "600")
    cli = APIClient("127.0.0.1", host.port, None, client_info="netdmd-check")
    try:
        await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
        info, entities, services = await asyncio.wait_for(cli.device_info_and_list_entities(), TIMEOUT)
        r.equal("small buffer: whole list arrives", (len(entities), len(services)), (len(EXPECTED), 1))
        states = States()
        cli.subscribe_states(states.on_state)
        for e in entities:
            if e.object_id == "restart":
                continue
            r.check(f"small buffer: state of {e.object_id}", await states.until(e.key, lambda s: True) is not None)
        await cli.disconnect()
        # Proof that the small buffer was hit: the transport turned writes
        # away, and the list and the states above still arrived complete.
        ev = await host.event("disconnected") or ""
        refused = int(ev.split("refused_writes=")[1]) if "refused_writes=" in ev else 0
        r.check("small buffer: the transport did refuse writes", refused > 0, ev)
    finally:
        with contextlib.suppress(Exception):
            await cli.disconnect(force=True)
        await host.stop()


async def minimal_display_session(r: Report, binary: str) -> None:
    """A firmware that cannot show messages and has no idle screen to choose."""
    print("\n== session, a display without messages or idle screens ==")
    host = await Host.start(binary, "--no-messages", "--idle-screens", "0")
    cli = APIClient("127.0.0.1", host.port, None, client_info="netdmd-check")
    try:
        await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
        entities, services = await asyncio.wait_for(cli.list_entities_services(), TIMEOUT)
        r.equal("minimal: only the entities that work are listed",
                sorted(e.object_id for e in entities),
                sorted(set(EXPECTED) - {"message", "idle_screen"}))
        r.equal("minimal: no action", services, [])
        states = States()
        cli.subscribe_states(states.on_state)
        for e in entities:
            if e.object_id != "restart":
                r.check(f"minimal: state of {e.object_id}", await states.until(e.key, lambda s: True) is not None)
        await asyncio.sleep(0.3)
        r.equal("minimal: no state for anything else", len(states.by_key), len(entities) - 1)
        await cli.disconnect()
    finally:
        with contextlib.suppress(Exception):
            await cli.disconnect(force=True)
        await host.stop()


async def connection_limit_session(r: Report, binary: str) -> None:
    print("\n== session, more clients than slots ==")
    host = await Host.start(binary)
    clients = [APIClient("127.0.0.1", host.port, None) for _ in range(5)]
    try:
        for i, c in enumerate(clients[:4]):
            await asyncio.wait_for(c.connect(login=True), TIMEOUT)
            await host.event("connected")
        r.check("four clients connected", True)
        try:
            await asyncio.wait_for(clients[4].connect(login=True), TIMEOUT)
            r.check("fifth client refused", False, "it connected")
        except (APIConnectionError, asyncio.TimeoutError):
            r.check("fifth client refused", await host.event("refused") is not None)
        await clients[0].disconnect()
        await host.event("disconnected")
        await asyncio.wait_for(clients[4].connect(login=True), TIMEOUT)
        info = await asyncio.wait_for(clients[4].device_info(), TIMEOUT)
        r.equal("slot is reused after a disconnect", info.name, NAME)
    finally:
        for c in clients:
            with contextlib.suppress(Exception):
                await c.disconnect(force=True)
        await host.stop()


async def refused(cli: APIClient) -> str:
    """The name of the error a connection attempt ends with."""
    try:
        await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
        return "it connected"
    except (APIConnectionError, asyncio.TimeoutError) as err:
        return type(err).__name__
    finally:
        await cli.disconnect(force=True)


async def encrypted_session(r: Report, binary: str) -> None:
    """The first key, life with it, changing it, and clearing it."""
    print("\n== session, encryption ==")
    with tempfile.TemporaryDirectory(prefix="netdmd-ha-key-") as tmp:
        args = ("--key-file", os.path.join(tmp, "key"), "--sndbuf", "700")
        host = await Host.start(binary, *args)
        port = host.port

        def client(psk: str | None) -> APIClient:
            return APIClient("127.0.0.1", port, None, noise_psk=psk, client_info="netdmd-check")

        key = base64.b64encode(os.urandom(32))
        key2 = base64.b64encode(os.urandom(32))
        clear = client(None)
        try:
            # --- no key yet: open, and says that it would take one ---
            await asyncio.wait_for(clear.connect(login=True), TIMEOUT)
            info = await asyncio.wait_for(clear.device_info(), TIMEOUT)
            r.equal("no key: encryption offered", (info.api_encryption_supported, info.api_encryption_provisionable), (True, True))
            r.equal("no key: another key is refused", await refused(client(key.decode())), "InvalidEncryptionKeyAPIError")
            r.equal("no key: a key sent in clear is not taken", await asyncio.wait_for(clear.noise_encryption_set_key(key), TIMEOUT), False)

            # --- Home Assistant's way: over the all-zero key ---
            setter = client(ZERO_NOISE_PSK)
            await asyncio.wait_for(setter.connect(login=True), TIMEOUT)
            r.equal("the first key is taken over the all-zero key", await asyncio.wait_for(setter.noise_encryption_set_key(key), TIMEOUT), True)
            r.equal("display: key set", await host.event("key"), "key set")
            r.equal("with a key: plaintext refused", await refused(client(None)), "RequiresEncryptionAPIError")
            r.equal("with a key: the all-zero key refused", await refused(client(ZERO_NOISE_PSK)), "InvalidEncryptionKeyAPIError")
            r.equal("with a key: another key refused", await refused(client(key2.decode())), "InvalidEncryptionKeyAPIError")
            await asyncio.sleep(1.3)
            r.equal("the sessions from before are ended", (clear.api_version, setter.api_version), (None, None))

            # --- a power cut: the key is still there ---
            await host.stop()
            host = await Host.start(binary, *args, port=port)
            cli = client(key.decode())
            await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
            info, entities, services = await asyncio.wait_for(cli.device_info_and_list_entities(), TIMEOUT)
            r.equal("encrypted: whole description through a small buffer", (info.mac_address, len(entities), len(services)), (MAC, len(EXPECTED), 1))
            r.equal("encrypted: key reported as set", (info.api_encryption_supported, info.api_encryption_provisionable), (True, False))
            states = States()
            cli.subscribe_states(states.on_state)
            ids = {e.object_id: e.key for e in entities}
            for name, k in ids.items():
                if name != "restart":
                    r.check(f"encrypted: state of {name}", await states.until(k, lambda s: True) is not None)
            cli.light_command(ids["display"], state=True, brightness=0.5)
            r.equal("encrypted: command reaches the display", await host.event("setBrightness"), "setBrightness 128")
            text = "x" * 120
            cli.text_command(ids["message"], text)
            st = await states.until(ids["message"], lambda s: s.state == text)
            r.check("encrypted: the longest message, there and back", st is not None)

            # --- another key, then none ---
            r.equal("the key can be changed by a client that has it", await asyncio.wait_for(cli.noise_encryption_set_key(key2), TIMEOUT), True)
            await cli.disconnect(force=True)
            r.equal("the old key no longer works", await refused(client(key.decode())), "InvalidEncryptionKeyAPIError")
            cli = client(key2.decode())
            await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
            r.equal("the new one does, and clears the key", await asyncio.wait_for(cli.noise_encryption_set_key(b""), TIMEOUT), True)
            await cli.disconnect(force=True)
            again = client(None)
            await asyncio.wait_for(again.connect(login=True), TIMEOUT)
            info = await asyncio.wait_for(again.device_info(), TIMEOUT)
            r.equal("cleared: open and ready for a key again", info.api_encryption_provisionable, True)
            await again.disconnect()
            r.check("host still running", host.proc.returncode is None, host.proc.returncode)
        finally:
            with contextlib.suppress(Exception):
                await clear.disconnect(force=True)
            await host.stop()


async def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host-binary", required=True)
    args = parser.parse_args()

    # The refused and reset connections below are provoked on purpose; the
    # library's own log lines about them would read like failures.
    logging.getLogger("aioesphomeapi").setLevel(logging.CRITICAL)
    print(f"aioesphomeapi {importlib.metadata.version('aioesphomeapi')}, "
          f"python {sys.version.split()[0]}, module {aioesphomeapi.__name__}")
    r = Report()
    await main_session(r, args.host_binary, 14)
    # The same again with the device reporting the client's own revision, so
    # the capabilities exchange of API 1.15 and later is exercised for real.
    await main_session(r, args.host_binary, 21)
    await small_buffer_session(r, args.host_binary)
    await minimal_display_session(r, args.host_binary)
    await connection_limit_session(r, args.host_binary)
    await encrypted_session(r, args.host_binary)

    print(f"\n{r.passed} checks passed, {len(r.failed)} failed")
    for what in r.failed:
        print(f"  failed: {what}")
    return 1 if r.failed else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
