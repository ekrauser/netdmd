# netdmd

Open firmware for a 128x32 RGB LED dot-matrix display: an ST NUCLEO-F439ZI on
the PIN2DMD V4 shield with two 64x32 P2.5 panels. It replaces the PIN2DMD
firmware on that board.

- [Architecture](architecture.md): modules, interfaces, decisions.
- [Hardware](hardware.md): board, shield wiring, clock, panels.
- [Protocols](protocols.md): the frame protocols it accepts.
- [Pinball compatibility](pinball.md): the requirement and how it is met.
- [Home Assistant](home-assistant.md), [WiFi](wifi.md), [USB](usb.md).
- [Weather face](weather-face.md): an optional weather clock with alerts, drawn
  by Home Assistant's AppDaemon.
- [ZeDMD protocol notes](zedmd.md), [Panel driver](hub75.md),
  [Board platform](platform.md), [Idle content](idle.md),
  [Simulator](simulator.md): one page per module.
- [Updates over the network](updates.md): how a new version gets onto the
  display, and what happens when it does not work.
- [Backup, restore and flashing](flashing.md): read before touching the board.

## Why

A pinball display is dark most of the time. This one was to be useful every
day, and still be a pinball display when a game starts. Observed on this
board with the PIN2DMD firmware V4.53:

- It takes frames over USB only.
- It does not start on 5 V alone. It starts only when a USB host enumerates
  the Nucleo's ST-Link port, so it needs two USB cables to a running PC.
- It has no content of its own.

## Requirements

1. **Same hardware.** The Nucleo, the shield and the panels, unmodified.
2. **Useful every day.** It takes frames over the network.
3. **Pinball is critical.** Stock virtual-pinball software drives it without
   patches. Nothing may trade this away.
   [Pinball compatibility](pinball.md) defines the test.
4. **Stands alone.** It starts on power, and shows its own content when nobody
   is sending.
5. **Reversible.** The PIN2DMD firmware, its settings and its activation are
   backed up before the first flash and can be restored.

Two more are wanted, and may cost nothing from the five above: WiFi through
the ESP-12 on the shield, and Home Assistant through an integration it already
has, with no Home Assistant user or token on the display.

## State

What runs and what has not been tried is in the
[README](https://github.com/ekrauser/netdmd#state). The pages here carry dates:
most of the work and its tests are from 2026-12-23.

## Layout

| Path | Holds |
|---|---|
| `lib/netdmd_core` | The frame format and the interfaces every module shares |
| `lib/compositor` | Which source owns the display |
| `lib/sink_*` | One protocol receiver each, free of any I/O |
| `lib/idle` | Built-in content: clock, status screens |
| `lib/hub75`, `lib/hub75_stm32` | The panel driver: portable packing, STM32 scan engine |
| `lib/ha_*` | Home Assistant: ESPHome's native API and mDNS |
| `lib/netif_esp` | WiFi: the link to the ESP-12 |
| `lib/slots`, `lib/update` | The two firmware slots and the update receiver |
| `src/target` | Board firmware: clock, Ethernet, sockets, main loop |
| `src/boot` | Bootloader |
| `src/esp` | The WiFi module's firmware |
| `src/bringup` | Panel driver test firmware |
| `src/sim` | Host simulator |
| `test/` | Unit tests, run on the host |
| `tools/` | Host scripts: updates, test senders, checks against real peers |
| `appdaemon/` | The weather face for Home Assistant's AppDaemon, with its tests |
