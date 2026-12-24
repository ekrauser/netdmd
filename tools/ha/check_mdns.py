"""Checks netdmd's discovery responder against python-zeroconf.

python-zeroconf is the mDNS library Home Assistant's zeroconf integration is
built on. This starts tools/ha/host.cpp with its responder on a real UDP
socket, browses for the service the way Home Assistant does, reads the
records back, applies the same rules Home Assistant's ESPHome config flow
applies to a discovery, and finally connects to what was discovered.

It must run where its multicast cannot reach a real network: tools/ha/run.sh
runs it in a network namespace that has only a loopback interface.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import importlib.metadata
import socket
import sys

from aioesphomeapi import APIClient
from zeroconf import AddressResolverIPv4, IPVersion, ServiceStateChange
from zeroconf.asyncio import AsyncServiceBrowser, AsyncServiceInfo, AsyncZeroconf

from check_esphome import Host, Report

SERVICE = "_esphomelib._tcp.local."
NAME = "netdmd-test"
INSTANCE = f"{NAME}.{SERVICE}"
MAC = "02:00:00:D0:0D:01"
TIMEOUT = 8.0


def refuse_real_networks() -> None:
    """Stop unless loopback is the only interface: see the module docstring."""
    names = [name for _, name in socket.if_nameindex()]
    if names != ["lo"]:
        sys.exit(f"check_mdns: refusing to send mDNS with interfaces {names}; "
                 "run it through tools/ha/run.sh")


async def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host-binary", required=True)
    args = parser.parse_args()
    refuse_real_networks()

    print(f"zeroconf {importlib.metadata.version('zeroconf')}, "
          f"aioesphomeapi {importlib.metadata.version('aioesphomeapi')}")
    r = Report()
    print("\n== discovery ==")

    aiozc = AsyncZeroconf(interfaces=["127.0.0.1"], ip_version=IPVersion.V4Only)
    seen: dict[str, ServiceStateChange] = {}
    found = asyncio.Event()

    def on_change(zeroconf, service_type, name, state_change) -> None:
        seen[name] = state_change
        if name == INSTANCE:
            found.set()

    browser = AsyncServiceBrowser(aiozc.zeroconf, [SERVICE], handlers=[on_change])
    # The browser is already asking before the device exists, as Home
    # Assistant is when the display is plugged in.
    await asyncio.sleep(0.5)
    host = await Host.start(args.host_binary, "--mdns", "--ip", "127.0.0.1", "--bind", "127.0.0.1",
                            "--mdns-alias", "zedmd-wifi")
    cli = None
    try:
        with contextlib.suppress(asyncio.TimeoutError):
            await asyncio.wait_for(found.wait(), TIMEOUT)
        if not r.check("browser found the instance", INSTANCE in seen, sorted(seen)):
            return 1
        r.equal("exactly one instance", sorted(seen), [INSTANCE])

        info = AsyncServiceInfo(SERVICE, INSTANCE)
        r.check("service resolves", await info.async_request(aiozc.zeroconf, 3000))
        r.equal("SRV: port is the API port", info.port, host.port)
        r.equal("SRV: host name", info.server, f"{NAME}.local.")
        r.equal("A: address", info.parsed_addresses(IPVersion.V4Only), ["127.0.0.1"])
        props = info.decoded_properties
        r.equal("TXT: mac", props.get("mac"), MAC.replace(":", "").lower())
        r.equal("TXT: friendly_name", props.get("friendly_name"), "netdmd test")
        r.equal("TXT: version", props.get("version"), "2026.12.2")
        r.equal("TXT: project_name", props.get("project_name"), "netdmd.128x32 DMD")
        r.check("TXT: project_version", bool(props.get("project_version")), props)
        r.check("TXT: no api_encryption", "api_encryption" not in props, props)

        # What Home Assistant's ESPHome config flow does with a discovery
        # (homeassistant/components/esphome/config_flow.py, async_step_zeroconf,
        # 2026.12.3): no "mac" aborts with mdns_missing_mac; the device name is
        # the host name without ".local."; "api_encryption" decides whether it
        # asks for a key.
        device_name = info.server.removesuffix(".local.")
        r.equal("config flow: device name from the host name", device_name, NAME)
        r.check("config flow: has the mac it requires", props.get("mac") is not None)
        r.equal("config flow: will not ask for a key", bool(props.get("api_encryption")), False)

        # A second browser, started after both start-up announcements are
        # over, can only get its answer by asking.
        await asyncio.sleep(2.0)
        late = asyncio.Event()

        def on_late(zeroconf, service_type, name, state_change) -> None:
            if name == INSTANCE:
                late.set()

        aiozc2 = AsyncZeroconf(interfaces=["127.0.0.1"], ip_version=IPVersion.V4Only)
        browser2 = AsyncServiceBrowser(aiozc2.zeroconf, [SERVICE], handlers=[on_late])
        with contextlib.suppress(asyncio.TimeoutError):
            await asyncio.wait_for(late.wait(), TIMEOUT)
        r.check("a later browser finds it by asking", late.is_set())
        info2 = AsyncServiceInfo(SERVICE, INSTANCE)
        r.check("a later browser resolves it", await info2.async_request(aiozc2.zeroconf, 3000))

        # The second host name, the one the pinball hosts look for. Asked on
        # the instance that never heard the announcements.
        alias = AddressResolverIPv4("zedmd-wifi.local.")
        r.check("alias zedmd-wifi.local resolves", await alias.async_request(aiozc2.zeroconf, 3000))
        r.equal("alias: same address", alias.parsed_addresses(IPVersion.V4Only), ["127.0.0.1"])
        nobody = AddressResolverIPv4("somebody-else.local.")
        r.check("a name that is not ours gets no answer", not await nobody.async_request(aiozc2.zeroconf, 1500))
        await browser2.async_cancel()
        await aiozc2.async_close()

        # Discovery to connection: by address, then by mDNS name, the way
        # Home Assistant reconnects to "<name>.local".
        cli = APIClient(info.parsed_addresses()[0], info.port, None)
        await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
        dev = await asyncio.wait_for(cli.device_info(), TIMEOUT)
        r.equal("connect to the discovered address: same MAC as announced",
                dev.mac_address.replace(":", "").lower(), props.get("mac"))
        r.equal("connect: same name as announced", dev.name, device_name)
        await cli.disconnect()

        cli = APIClient(f"{NAME}.local", host.port, None, zeroconf_instance=aiozc.zeroconf)
        await asyncio.wait_for(cli.connect(login=True), TIMEOUT)
        dev = await asyncio.wait_for(cli.device_info(), TIMEOUT)
        r.equal("connect by mDNS name", dev.mac_address, MAC)
        await cli.disconnect()

        # The address changes (a new DHCP lease): announced without being asked.
        host.tell("ip 127.0.0.2")
        changed = False
        for _ in range(40):
            await asyncio.sleep(0.25)
            fresh = AsyncServiceInfo(SERVICE, INSTANCE)
            fresh.load_from_cache(aiozc.zeroconf)
            if fresh.parsed_addresses(IPVersion.V4Only) == ["127.0.0.2"]:
                changed = True
                break
        r.check("address change reaches the browser's cache", changed)
    finally:
        if cli is not None:
            with contextlib.suppress(Exception):
                await cli.disconnect(force=True)
        await browser.async_cancel()
        await aiozc.async_close()
        await host.stop()

    print(f"\n{r.passed} checks passed, {len(r.failed)} failed")
    for what in r.failed:
        print(f"  failed: {what}")
    return 1 if r.failed else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
