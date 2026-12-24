"""Installs what the Home Assistant under test needs, ahead of time.

Home Assistant installs an integration's Python requirements the first time
the integration is set up. tools/ha/check_homeassistant.py runs Home
Assistant where there is no network at all, so that step is done here, with
Home Assistant's own code and its own version pins, before the network is
taken away. Runs with the Python of the virtual environment Home Assistant
was installed into. Starts no integration and opens no connection of its own.
"""

from __future__ import annotations

import asyncio
import os
import sys
import tempfile

import yaml

from homeassistant import bootstrap, core, loader, requirements
from homeassistant.const import __version__

HERE = os.path.dirname(os.path.abspath(__file__))


async def main() -> int:
    with open(os.path.join(HERE, "ha_configuration.yaml"), encoding="utf-8") as f:
        config = yaml.safe_load(f.read().format(port=8123))

    with tempfile.TemporaryDirectory(prefix="netdmd-ha-req-") as config_dir:
        hass = core.HomeAssistant(config_dir)
        loader.async_setup(hass)
        # Everything Home Assistant sets up for that configuration: what the
        # file names, what it always loads (bootstrap.py), and the integration
        # under test, which is added later through the API. Dependencies are
        # followed by Home Assistant's own code.
        domains = sorted(
            set(config) | bootstrap.CORE_INTEGRATIONS | bootstrap.DEFAULT_INTEGRATIONS | {"esphome"}
        )
        with_requirements = 0
        for domain in domains:
            try:
                integration = await requirements.async_get_integration_with_requirements(hass, domain)
            except loader.IntegrationNotFound:
                continue
            if integration.requirements:
                with_requirements += 1
                print(f"  {domain}: {', '.join(integration.requirements)}")
        await hass.async_stop(force=True)
    print(f"Home Assistant {__version__}: {len(domains)} integrations checked, "
          f"{with_requirements} of them have requirements, all installed")
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
