# Architecture

## Data flow

```
network                       portable core                         panel
-------                       -------------                         -----
UDP 4048  DDP        -> sink_ddp       -+
TCP 6789  DMDStream  -> sink_dmdstream -+-> Compositor -> Panel -> HUB75 LEDs
pinball host         -> sink_zedmd     -+        ^
                                         idle ---+
```

- A **sink** turns one protocol's bytes into complete frames. It does no I/O:
  it is fed bytes and calls `FrameTarget::submit`. The same sink code runs on
  the board, in the simulator and in unit tests.
- The **compositor** decides which source owns the display: Pinball over
  Stream over Idle. Stream and Pinball stop being live when they disconnect or
  send nothing for their timeout, and the display falls back by itself.
- The **panel** shows one `Frame`. On the board it is the HUB75 driver; in the
  simulator it draws in the terminal.
- The **platform** (board) and the **simulator** (host) own the sockets and
  the main loop. They are the only code that differs between the two.

## Shared interfaces

In `lib/netdmd_core/include/netdmd/`. Every module depends on them, so they
change rarely.

| Header | Defines |
|---|---|
| `frame.h` | `Frame`: 128x32, RGB888, row-major, 12288 bytes. No gamma applied. |
| `frame_target.h` | `Source` (Idle, Stream, Pinball), `FrameTarget::submit` and `release` |
| `io.h` | `StreamSink` and `StreamSinkFactory` (TCP), `DatagramSink` (UDP), `ByteWriter` (replies), `Panel` |
| `config.h` | Hostname, ports, timeouts |

Rules that keep the modules independent:

- Time is passed in. Core code takes `now_ms`, a monotonic millisecond count
  that may wrap, and never reads a clock.
- No heap in the core and the sinks. A `Frame` is 12 KB and never goes on the
  stack on the board: frames are static or members of long-lived objects.
- A sink must accept its input in any chunking: one byte at a time, or many
  messages in one buffer.
- Nothing under `lib/` includes Arduino or STM32 headers, except
  `lib/hub75_stm32` and the `src/stm32/` directories of `lib/netif_esp` and
  `lib/slots`.
- A sink hands over only complete frames. Protocols with partial updates keep a
  working frame and submit on the protocol's "show" signal. On the board the
  DDP sink's is the compositor's own frame for the stream, which saves 12 KB.

## Modules

| Module | Paths | Doc | Depends on |
|---|---|---|---|
| core | `lib/netdmd_core` | this page | |
| hub75 | `lib/hub75`, `lib/hub75_stm32`, `src/bringup`, `test/test_hub75*`, `[env:hub75_bringup]` | `hub75.md` | core |
| platform | `src/target`, `[env:nucleo_f439zi]` | `platform.md` | core, compositor |
| sinks | `lib/sink_ddp`, `lib/sink_dmdstream`, `test/test_sink_ddp*`, `test/test_sink_dmdstream*` | `protocols.md` | core |
| pinball | `lib/sink_zedmd`, `test/test_sink_zedmd*`, `tools/pinball/` | `pinball.md`, `zedmd.md` | core |
| idle | `lib/idle`, `lib/compositor`, `test/test_idle*`, `test/test_compositor` | `idle.md` | core |
| sim | `src/sim`, `tools/` (except `tools/pinball/` and `tools/ha/`), `[env:sim]` | `simulator.md` | core, compositor |
| ha | `lib/ha_*`, `test/test_ha*`, `tools/ha/` | `home-assistant.md` | core |
| updates | `lib/slots`, `lib/update`, `src/boot`, `test/test_update`, `tools/netdmd_update.py`, `[env:boot]`, `[env:nucleo_f439zi_b]` | `updates.md` | core |
| wifi | `lib/netif_esp`, `src/esp`, `test/test_wifi*`, `[env:esp12]`, `[env:esp_bridge]` | `wifi.md` | core |
| usb | `src/target/usb.*`, `lib/dhcp_server`, `lib/tinyusb`, `test/test_dhcp_server` | `usb.md` | platform |

`src/target/main.cpp` wires the modules together on the board,
`src/sim/wiring.cpp` in the simulator.

## Build environments

| Environment | Builds | Check |
|---|---|---|
| `native` | Unit tests for portable code | `pio test -e native` |
| `sim` | Host simulator | `pio run -e sim && .pio/build/sim/program` |
| `nucleo_f439zi`, `nucleo_f439zi_b` | The firmware, for slot A and slot B | `pio run -e nucleo_f439zi -e nucleo_f439zi_b` |
| `boot` | The bootloader | `pio run -e boot` |
| `esp12` | The WiFi module's firmware | `pio run -e esp12` |
| `hub75_bringup` | Panel test firmware | `pio run -e hub75_bringup` |

`tools/netdmd_update.py build` builds what belongs together and signs it
([Updates over the network](updates.md)).

Toolchain: PlatformIO, `ststm32` platform, Arduino core for STM32 (STM32duino),
C++17. Board RAM as PlatformIO sees it is 192 KB (the chip has a further
64 KB of core-coupled memory), flash 2 MB.

## Decisions

| Date | Decision | Why |
|---|---|---|
| 2026-12-23 | Wired Ethernet is the main transport. | The shield leaves the Nucleo's Ethernet pins free. Ethernet needs no accurate USB clock, so the board can run on its internal oscillator and start without the ST-Link. |
| 2026-12-23 | On USB the display is a network adapter, not a serial ZeDMD. | Everything that listens on the network works over it unchanged, and pinball software finds it by address as it does on the network. [USB](usb.md). |
| 2026-12-23 | Sinks do no I/O. | The same code runs on the board, in the simulator and in the unit tests, so most of it can be tested without a board. |
| 2026-12-23 | PlatformIO with the Arduino STM32 core. | The core supports this board and brings LwIP Ethernet. |
| 2026-12-23 | No code is copied from GPL projects (ZeDMD, libzedmd, dmdext). | Protocols are implemented from an understanding of them, with the source file cited in the doc. That is what lets this repo be MIT. |
| 2026-12-23 | The board's and the WiFi module's firmware are one update, with one version, and go back together. | The two speak a protocol of their own to each other, so only versions built together are known to work. |
| 2026-12-23 | Updates are signed, not password-protected. | The display has no screen to type on and no user accounts, and a key that never leaves the PC cannot be read from the network or from the board. |
| 2026-12-23 | The firmware does not present itself as a PIN2DMD on USB. | It is not one. Pinball compatibility comes from a network device the pinball software already supports. |
