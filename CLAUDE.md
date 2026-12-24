# netdmd

Open firmware for a 128x32 LED dot-matrix display (NUCLEO-F439ZI on the
PIN2DMD V4 shield). Read `README.md`, then `docs/index.md` and
`docs/architecture.md`. These rules are for coding agents and people alike.

## Working rules

- **Do not flash a board unless its owner said so**, and never before the
  backup in `docs/flashing.md` exists. `pio run -t upload` and `pio test`
  without `--without-uploading` on a board environment flash.
- **Portable code stays portable.** Nothing under `lib/` includes Arduino or
  STM32 headers, except `lib/hub75_stm32` and the `src/stm32/` directories of
  `lib/netif_esp` and `lib/slots`. Time comes in as `now_ms`. No heap in core
  and sinks. A `Frame` (12 KB) never goes on the stack on the board.
- **Nothing writes to the flash except through `lib/slots`**
  (`docs/updates.md`, "The data cache").
- **Verify before claiming.** A change is done when `pio test -e native`
  passes and every environment it touches builds. Say what was run, and what
  could not be tested without the board.
- **No code copied from GPL projects** (ZeDMD, libzedmd, dmd-extensions,
  libdmdutil, ESPHome's C++). Read them to learn a protocol, implement it
  yourself, and cite the file and line in the doc. MIT, BSD and public-domain
  code may be included with its licence file.
- **Never in git:** PIN2DMD activation keys (`*.key`), dumps of a board's
  flash, the update signing key, `settings_local.h`, pinball ROMs or tables,
  other projects' firmware images.
- **Pinball compatibility is a hard requirement.** Nothing may trade it away.
  `docs/pinball.md`.
- The firmware does not present itself as a PIN2DMD on USB.
- A change to how something works changes its page in `docs/` too.

## Docs map

- `docs/index.md` — start here: why this exists, the requirements, layout.
- `docs/architecture.md` — read before writing any code: data flow, the
  shared interfaces, modules, build environments, decisions.
- `docs/hardware.md` — read before any work that depends on a pin, the clock
  or the panels.
- `docs/protocols.md` — read when working on DDP or DMDStream.
- `docs/pinball.md` — read when working on pinball compatibility: the
  software chain, how each program is set up, the acceptance test.
- `docs/zedmd.md` — read with `pinball.md`: the ZeDMD network protocol.
- `docs/hub75.md` — read when working on the panel driver.
- `docs/platform.md` — read when working on the board firmware: clock,
  Ethernet, sockets, main loop.
- `docs/idle.md` — read when working on the built-in content.
- `docs/home-assistant.md` — read when working on the Home Assistant
  connection: entities, encryption, finding the display on the network.
- `docs/weather-face.md` — read when working on the weather clock and alerts
  that AppDaemon draws (`appdaemon/`): install, settings, tests.
- `docs/wifi.md` — read when working on the ESP-12 module, its firmware or the
  link to it.
- `docs/usb.md` — read when working on the USB network port, TinyUSB or the
  clock it needs.
- `docs/updates.md` — read before installing a new version, before anything
  that writes to the flash, and when changing the bootloader or the slots.
- `docs/simulator.md` — read to run netdmd on the host or to test a sender
  against it.
- `docs/flashing.md` — read before anything touches the board.

`catalog-info.yaml` describes this project to a Backstage catalog.
