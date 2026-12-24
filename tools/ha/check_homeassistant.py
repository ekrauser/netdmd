"""Checks that a real Home Assistant adopts the netdmd device.

Starts a stock Home Assistant (installed from PyPI, a throwaway configuration
directory, nothing custom in it) next to tools/ha/host.cpp, and then does
what a user would do, through the same HTTP and WebSocket API the
Home Assistant frontend uses:

  wait for "Discovered: ESPHome" -> confirm it -> look at the device and its
  entities -> use them -> unplug the device and plug it back in.

It must run where neither process can reach a real network: tools/ha/run.sh
runs it in a network namespace that has only a loopback interface. This is a
local test peer. It has nothing to do with your own Home Assistant.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import json
import os
import secrets
import shutil
import signal
import socket
import sys
import tempfile

import aiohttp

from check_esphome import Host, Report, parse_message_event
from check_mdns import refuse_real_networks

MAC = "02:00:00:d0:0d:01"
NAME = "netdmd-test"
START_TIMEOUT = 240.0

# Shared with ha_requirements.py, which installs what this configuration loads.
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "ha_configuration.yaml"), encoding="utf-8") as _f:
    CONFIGURATION = _f.read()

# entity name -> (domain, expected state right after the device is added)
ENTITIES = {
    "Display": ("light", "on"),
    "Idle screen": ("select", "Clock"),
    "Message": ("text", ""),
    "Source": ("sensor", "idle"),
    "Pinball active": ("binary_sensor", "off"),
    "Frame rate": ("sensor", None),
    "Uptime": ("sensor", None),
    "IP address": ("sensor", "127.0.0.1"),
    "Firmware version": ("sensor", None),
    "Restart": ("button", None),
}


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class HomeAssistant:
    def __init__(self, session: aiohttp.ClientSession, port: int) -> None:
        self.session = session
        self.base = f"http://127.0.0.1:{port}"
        self.headers: dict[str, str] = {}
        self.ws: aiohttp.ClientWebSocketResponse | None = None
        self._id = 0

    async def wait_until_up(self, proc: asyncio.subprocess.Process) -> bool:
        loop = asyncio.get_running_loop()
        deadline = loop.time() + START_TIMEOUT
        while loop.time() < deadline:
            if proc.returncode is not None:
                return False
            with contextlib.suppress(aiohttp.ClientError, asyncio.TimeoutError):
                async with self.session.get(f"{self.base}/api/onboarding", timeout=aiohttp.ClientTimeout(total=2)) as resp:
                    if resp.status == 200:
                        return True
            await asyncio.sleep(0.5)
        return False

    async def onboard(self) -> None:
        """Create the first user, as the onboarding page does, and log in."""
        client_id = f"{self.base}/"
        async with self.session.post(f"{self.base}/api/onboarding/users", json={
            "client_id": client_id, "name": "check", "username": "check",
            "password": secrets.token_urlsafe(16), "language": "en",
        }) as resp:
            resp.raise_for_status()
            code = (await resp.json())["auth_code"]
        async with self.session.post(f"{self.base}/auth/token", data={
            "client_id": client_id, "grant_type": "authorization_code", "code": code,
        }) as resp:
            resp.raise_for_status()
            token = (await resp.json())["access_token"]
        self.headers = {"Authorization": f"Bearer {token}"}
        self.ws = await self.session.ws_connect(f"{self.base}/api/websocket")
        await self.ws.receive_json()  # auth_required
        await self.ws.send_json({"type": "auth", "access_token": token})
        if (await self.ws.receive_json())["type"] != "auth_ok":
            raise RuntimeError("websocket login failed")

    async def get(self, path: str):
        async with self.session.get(self.base + path, headers=self.headers) as resp:
            resp.raise_for_status()
            return await resp.json()

    async def post(self, path: str, body: dict):
        async with self.session.post(self.base + path, headers=self.headers, json=body) as resp:
            text = await resp.text()
            if resp.status >= 400:
                raise RuntimeError(f"POST {path} -> {resp.status} {text}")
            return json.loads(text) if text else None

    async def command(self, type_: str, **fields):
        assert self.ws is not None
        self._id += 1
        await self.ws.send_json({"id": self._id, "type": type_, **fields})
        while True:
            msg = await self.ws.receive_json()
            if msg.get("id") == self._id and msg.get("type") == "result":
                if not msg["success"]:
                    raise RuntimeError(f"{type_}: {msg['error']}")
                return msg["result"]

    async def state(self, entity_id: str) -> dict | None:
        async with self.session.get(f"{self.base}/api/states/{entity_id}", headers=self.headers) as resp:
            return await resp.json() if resp.status == 200 else None

    async def until(self, entity_id: str, predicate, timeout: float = 10.0) -> dict | None:
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        while True:
            st = await self.state(entity_id)
            if st is not None and predicate(st):
                return st
            if loop.time() >= deadline:
                return None
            await asyncio.sleep(0.1)

    async def call(self, domain: str, service: str, **data) -> None:
        await self.post(f"/api/services/{domain}/{service}", data)


async def run(r: Report, args: argparse.Namespace, config_dir: str) -> None:
    ha_port, api_port = free_port(), free_port()
    with open(os.path.join(config_dir, "configuration.yaml"), "w", encoding="utf-8") as f:
        f.write(CONFIGURATION.format(port=ha_port))
    log_path = os.path.join(config_dir, "hass-output.log")

    # Encryption as on the board. The key file stands for the board's flash.
    key_file = os.path.join(config_dir, "device-flash.bin")
    host_args = ("--mdns", "--ip", "127.0.0.1", "--bind", "127.0.0.1", "--key-file", key_file)
    host = None
    with open(log_path, "wb") as log:
        hass = await asyncio.create_subprocess_exec(
            args.hass, "--config", config_dir, "--skip-pip",
            stdout=log, stderr=asyncio.subprocess.STDOUT,
        )
    try:
        async with aiohttp.ClientSession() as session:
            ha = HomeAssistant(session, ha_port)
            print("starting Home Assistant ...")
            if not r.check("Home Assistant starts", await ha.wait_until_up(hass)):
                return
            await ha.onboard()
            config = await ha.get("/api/config")
            r.equal("Home Assistant version", config["version"], args.expect_version)
            r.check("its ESPHome integration is not set up yet", "esphome" not in config["components"])

            # --- the device is plugged in; Home Assistant finds it ---
            print("\n== discovery and adoption ==")
            host = await Host.start(args.host_binary, *host_args, port=api_port)
            flow = None
            for _ in range(300):
                flows = await ha.command("config_entries/flow/progress")
                flow = next((f for f in flows if f["handler"] == "esphome"), None)
                if flow is not None:
                    break
                await asyncio.sleep(0.2)
            if r.check("Home Assistant discovers the device by itself", flow is not None):
                r.equal("discovery: found through zeroconf", flow["context"]["source"], "zeroconf")
                r.equal("discovery: unique id is the MAC", flow["context"].get("unique_id"), MAC)
                r.equal("discovery: shown under the friendly name",
                        flow["context"].get("title_placeholders", {}).get("name"), f"netdmd test ({NAME})")
                r.equal("discovery: waits for the user to confirm", flow["step_id"], "discovery_confirm")
                # The user presses Add, then Submit.
                result = await ha.post(f"/api/config/config_entries/flow/{flow['flow_id']}", {})
            else:
                # Without discovery: Add integration, ESPHome, host and port.
                form = await ha.post("/api/config/config_entries/flow", {"handler": "esphome"})
                result = await ha.post(f"/api/config/config_entries/flow/{form['flow_id']}",
                                       {"host": "127.0.0.1", "port": api_port})
            if not r.equal("adding it needs no key, password or other input", result.get("type"), "create_entry"):
                print("    flow result:", result)
                return
            r.equal("config entry title", result["title"], "netdmd test")
            entry_id = result["result"]["entry_id"]

            # --- the encryption key: Home Assistant's doing, nobody is asked ---
            print("\n== encryption ==")
            r.equal("Home Assistant sets a key by itself", await host.event("key", 30.0), "key set")
            # The unencrypted session is ended; Home Assistant finds the key
            # it stored and comes back with it.
            psk = None
            for _ in range(150):
                stored = os.path.join(config_dir, ".storage", "core.config_entries")
                with contextlib.suppress(OSError, ValueError, StopIteration):
                    with open(stored, encoding="utf-8") as f:
                        entries_on_disk = json.load(f)["data"]["entries"]
                    psk = next(e for e in entries_on_disk if e["entry_id"] == entry_id)["data"].get("noise_psk")
                entry = next(e for e in await ha.command("config_entries/get") if e["entry_id"] == entry_id)
                flows = [f for f in await ha.command("config_entries/flow/progress") if f["handler"] == "esphome"]
                if psk and entry["state"] == "loaded" and not flows and host.handshakes >= 2:
                    break
                await asyncio.sleep(0.2)
            r.check("Home Assistant keeps the key in the config entry", bool(psk))
            r.equal("it asks the user nothing", [f["step_id"] for f in flows], [])
            r.equal("the config entry is loaded", entry["state"], "loaded")
            # One with the all-zero key to bring the key, then with the key.
            r.check("it is connected with encryption", host.handshakes >= 2, host.handshakes)

            # --- what Home Assistant made of it ---
            entries = []
            for _ in range(100):
                entries = [e for e in await ha.command("config/entity_registry/list")
                           if e["platform"] == "esphome" and e["config_entry_id"] == entry_id]
                if len(entries) >= len(ENTITIES):
                    break
                await asyncio.sleep(0.2)
            by_name = {(e["original_name"] or e["name"]): e for e in entries}
            r.equal("entities: the set", sorted(by_name), sorted(ENTITIES))

            devices = [d for d in await ha.command("config/device_registry/list") if entry_id in d["config_entries"]]
            r.equal("one device", len(devices), 1)
            device = devices[0]
            r.equal("device: name", device["name"], "netdmd test")
            r.equal("device: manufacturer", device["manufacturer"], "netdmd")
            r.equal("device: model", device["model"], "128x32 DMD")
            r.check("device: firmware version shown", device["sw_version"].endswith("(ESPHome 2026.12.2)"), device["sw_version"])
            r.equal("device: identified by MAC", device["connections"], [["mac", MAC]])

            ids: dict[str, str] = {}
            print("    entity ids:")
            for name, (domain, initial) in ENTITIES.items():
                e = by_name.get(name)
                if e is None:
                    continue
                ids[name] = e["entity_id"]
                print(f"      {e['entity_id']}")
                ok = e["entity_id"].startswith(domain + ".") and e["device_id"] == device["id"] and e["disabled_by"] is None
                r.check(f"entity {name}: a {domain} of the device, enabled", ok, e)
                if initial is not None:
                    st = await ha.until(e["entity_id"], lambda s, want=initial: s["state"] == want)
                    r.check(f"entity {name}: state {initial!r}", st is not None, await ha.state(e["entity_id"]))
            r.equal("categories: diagnostic",
                    sorted(n for n, e in by_name.items() if e["entity_category"] == "diagnostic"),
                    ["Firmware version", "Frame rate", "IP address", "Uptime"])
            r.equal("categories: config", [n for n, e in by_name.items() if e["entity_category"] == "config"], ["Restart"])

            light = await ha.state(ids["Display"])
            r.equal("light: brightness is its only mode", light["attributes"].get("supported_color_modes"), ["brightness"])
            r.equal("light: full brightness", light["attributes"].get("brightness"), 255)
            select = await ha.state(ids["Idle screen"])
            r.equal("select: options", select["attributes"].get("options"), ["Clock", "Status", "Blank"])
            text = await ha.state(ids["Message"])
            r.equal("text: up to 120 characters", (text["attributes"].get("min"), text["attributes"].get("max")), (0, 120))
            uptime = await ha.state(ids["Uptime"])
            r.equal("uptime: a duration in seconds",
                    (uptime["attributes"].get("device_class"), uptime["attributes"].get("unit_of_measurement")), ("duration", "s"))
            version = await ha.state(ids["Firmware version"])
            r.check("firmware version: has a value", version["state"] not in ("", "unknown", "unavailable"), version)

            services = await ha.get("/api/services")
            esphome = next((s["services"] for s in services if s["domain"] == "esphome"), {})
            action = f"{NAME.replace('-', '_')}_show_message"
            r.check(f"action esphome.{action} exists", action in esphome, sorted(esphome))
            r.equal("action: fields", sorted(esphome.get(action, {}).get("fields", {})),
                    ["blue", "green", "red", "seconds", "text"])

            # --- using it ---
            print("\n== control ==")
            await host.event("setPower", 0.2)  # nothing pending
            await ha.call("light", "turn_on", entity_id=ids["Display"], brightness=128)
            r.equal("light.turn_on brightness 128: display told", await host.event("setBrightness"), "setBrightness 128")
            st = await ha.until(ids["Display"], lambda s: s["attributes"].get("brightness") == 128)
            r.check("light: Home Assistant shows 128", st is not None, await ha.state(ids["Display"]))
            await ha.call("light", "turn_off", entity_id=ids["Display"])
            r.equal("light.turn_off: display told", await host.event("setPower 0"), "setPower 0")
            r.check("light: Home Assistant shows off", await ha.until(ids["Display"], lambda s: s["state"] == "off") is not None)
            await ha.call("light", "turn_on", entity_id=ids["Display"])
            r.equal("light.turn_on: display told", await host.event("setPower 1"), "setPower 1")
            st = await ha.until(ids["Display"], lambda s: s["state"] == "on")
            r.check("light: on again at the kept level", st is not None and st["attributes"].get("brightness") == 128, st)

            await ha.call("select", "select_option", entity_id=ids["Idle screen"], option="Status")
            r.equal("select.select_option: display told", await host.event("setIdleScreen"), "setIdleScreen 1 Status")
            r.check("select: Home Assistant shows it", await ha.until(ids["Idle screen"], lambda s: s["state"] == "Status") is not None)

            await ha.call("text", "set_value", entity_id=ids["Message"], value="Kaffee ist fertig ☕")
            m = parse_message_event(await host.event("showMessage") or "showMessage")
            r.equal("text.set_value: display got the text", m.get("hex"), "Kaffee ist fertig ☕".encode().hex())
            r.check("text: Home Assistant shows it", await ha.until(ids["Message"], lambda s: s["state"] == "Kaffee ist fertig ☕") is not None)

            await ha.call("esphome", action, text="Laundry done", red=0, green=255, blue=64, seconds=20)
            m = parse_message_event(await host.event("showMessage") or "showMessage")
            r.equal("action: text, colour, duration reach the display",
                    (m.get("hex"), m.get("rgb"), m.get("seconds")), (b"Laundry done".hex(), "0,255,64", "20"))
            r.check("action: the text entity follows", await ha.until(ids["Message"], lambda s: s["state"] == "Laundry done") is not None)

            await ha.call("button", "press", entity_id=ids["Restart"])
            r.equal("button.press: display told to restart", await host.event("restart"), "restart")

            # --- changes that start at the display ---
            host.tell("source pinball")
            r.check("pinball starts: binary sensor on", await ha.until(ids["Pinball active"], lambda s: s["state"] == "on") is not None)
            r.check("pinball starts: source sensor", await ha.until(ids["Source"], lambda s: s["state"] == "pinball") is not None)
            host.tell("source idle")
            r.check("pinball ends: binary sensor off", await ha.until(ids["Pinball active"], lambda s: s["state"] == "off") is not None)

            # Whatever Home Assistant opened to look at the device and to set
            # the key is gone: the one it keeps is the only connection left.
            await asyncio.sleep(0.3)
            links = [e.split()[0] for e in host.events if e.startswith(("connected", "disconnected", "refused"))]
            r.equal("one connection is left", links.count("connected") - links.count("disconnected"), 1)
            r.equal("none was refused", links.count("refused"), 0)

            # --- power cut and return ---
            print("\n== the display loses power and comes back ==")
            await host.stop()
            host = None
            r.check("entities become unavailable",
                    await ha.until(ids["Display"], lambda s: s["state"] == "unavailable", 30.0) is not None)
            host = await Host.start(args.host_binary, *host_args, port=api_port)
            st = await ha.until(ids["Display"], lambda s: s["state"] == "on", 90.0)
            r.check("Home Assistant reconnects by itself", st is not None, await ha.state(ids["Display"]))
            r.check("no second device or entry was created",
                    len([d for d in await ha.command("config/device_registry/list") if entry_id in d["config_entries"]]) == 1)
            await ha.call("select", "select_option", entity_id=ids["Idle screen"], option="Blank")
            r.equal("control works after the reconnect", await host.event("setIdleScreen"), "setIdleScreen 2 Blank")
            r.equal("and is encrypted: the key survived", host.handshakes, 1)

            # --- nothing for the user to clean up ---
            issues = (await ha.command("repairs/list_issues"))["issues"]
            r.equal("no repair issues from the ESPHome integration",
                    [i["issue_id"] for i in issues if i["domain"] == "esphome"], [])
            flows = await ha.command("config_entries/flow/progress")
            r.equal("no flow left waiting (no re-authentication, no second discovery)",
                    [f["step_id"] for f in flows if f["handler"] == "esphome"], [])
            entry = next(e for e in await ha.command("config_entries/get") if e["entry_id"] == entry_id)
            r.equal("config entry state", entry["state"], "loaded")

            # --- removed from Home Assistant: free for the next one ---
            print("\n== the device is removed ==")
            async with session.delete(f"{ha.base}/api/config/config_entries/entry/{entry_id}", headers=ha.headers) as resp:
                r.equal("the entry can be removed", resp.status, 200)
            r.equal("Home Assistant clears the key on the display", await host.event("key", 15.0), "key cleared")
            if ha.ws is not None:
                await ha.ws.close()
    finally:
        if host is not None:
            await host.stop()
        with contextlib.suppress(ProcessLookupError):
            hass.send_signal(signal.SIGTERM)
        with contextlib.suppress(asyncio.TimeoutError):
            await asyncio.wait_for(hass.wait(), 30)
        if hass.returncode is None:
            hass.kill()
            await hass.wait()
        # Errors Home Assistant logged about the device or the integration.
        with open(log_path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
        bad = [ln for ln in lines if " ERROR " in ln and ("esphome" in ln.lower() or NAME in ln)]
        r.check("Home Assistant logged no error about the device", not bad, "\n" + "\n".join(bad[:10]))
        if r.failed:
            print("    last lines of Home Assistant's log:")
            for ln in lines[-15:]:
                print("      " + ln[:240])
        if args.keep_log:
            shutil.copy(log_path, args.keep_log)



async def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host-binary", required=True)
    parser.add_argument("--hass", required=True, help="the hass executable of a Home Assistant install")
    parser.add_argument("--expect-version", required=True)
    parser.add_argument("--keep-log", help="copy Home Assistant's log here")
    args = parser.parse_args()
    refuse_real_networks()

    r = Report()
    config_dir = tempfile.mkdtemp(prefix="netdmd-ha-check-")
    try:
        await run(r, args, config_dir)
    finally:
        shutil.rmtree(config_dir, ignore_errors=True)

    print(f"\n{r.passed} checks passed, {len(r.failed)} failed")
    for what in r.failed:
        print(f"  failed: {what}")
    return 1 if r.failed else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
