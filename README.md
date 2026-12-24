# netdmd

Open firmware that turns a PIN2DMD-style 128x32 LED dot-matrix display into a
network display: for everyday use, for Home Assistant, and for virtual
pinball.

![Test picture on the panel](docs/img/2026-12-23-outline.jpg)

- **Takes pictures over the network.** DDP (what WLED-style senders speak) and
  DMDStream (libdmdutil's `dmdserver`), over the board's wired Ethernet port.
- **WiFi without a cable**, through the ESP-12 module on the shield. The
  module works as a plain network card, so everything works the same way.
- **Or on a USB cable**: to the PC it is a network adapter with the display
  behind it. Windows 11 sets it up by itself.
- **Home Assistant finds it by itself**, as an ESPHome device: brightness,
  on and off, the clock's style, frame rate and more. Encrypted. Nothing to
  install.
- **A weather clock with alerts**, if you run AppDaemon with Home Assistant:
  [Weather face](docs/weather-face.md).
- **Virtual pinball.** It answers as a ZeDMD on the network, which dmdext,
  libdmdutil and so Visual Pinball already know.
- **Stands alone.** 5 V is enough: no PC, no USB cable. When nobody sends, it
  shows an animated clock.
- **Updates over the network**, signed, for the board and its WiFi module
  together, with an automatic way back when a version does not work.

![The clock](docs/img/idle-clock-animated.png)

This project is not affiliated with PIN2DMD, ZeDMD or ESPHome, and contains no
code from them. It replaces the PIN2DMD firmware on the board. **Read
[Backup, restore and flashing](docs/flashing.md) first**: without a backup, a
PIN2DMD licence on that board can be lost.

## Hardware

It has been built for, and run on, exactly one set of hardware:

| Part | |
|---|---|
| Board | ST NUCLEO-F439ZI |
| Shield | PIN2DMD V4 for Nucleo-144 (silkscreen 2020), with the ESP-12 for WiFi |
| Panels | Two 64x32 P2.5 HUB75 panels, 1/16 scan, side by side |

Another board, shield or panel size needs changes in the code.
[Hardware](docs/hardware.md) has the pins. Panels that show green and blue
swapped, or mirrored, are a setting in `lib/hub75/include/hub75/tunables.h`.

## State

Very young: written in December 2026, and running on one display.

| | |
|---|---|
| Panel, Ethernet, WiFi, USB, Home Assistant, DDP, network updates | Work on the real display. USB with Windows 11 only so far |
| Pinball | dmdext 3.0.0 and libdmdutil 0.15.0 drive the same code on a PC, picture for picture. **Not tried yet with a real game on the real display** |
| Restoring PIN2DMD from the backup | Not tried yet |
| DMDStream on the board | Not tried yet with a real sender |
| Time zones | The clock knows daylight saving time for the United States only. Elsewhere, set a fixed offset |

Pages under `docs/` say what was tested, how, and what was not.

## Build and install

You need Linux or WSL, Python 3, OpenSSL and
[PlatformIO](https://platformio.org/).

```bash
git clone https://github.com/ekrauser/netdmd && cd netdmd
tools/netdmd_update.py keygen     # once: your own key, which signs your updates
tools/netdmd_update.py build      # out/netdmd-VERSION.update and .usb.bin
```

Set your time zone and time server before you build: copy what you want to
change from `src/target/settings.h` into a new file
`src/target/settings_local.h`.

The first installation goes over the Nucleo's ST-Link USB port, after the
backup: [Backup, restore and flashing](docs/flashing.md). From then on:

```bash
tools/netdmd_update.py push ADDRESS
tools/netdmd_update.py status ADDRESS
```

**Keep a copy of the key** (`~/.config/netdmd/update-signing.pem`). The display
accepts only updates signed with it.

For WiFi, start the display without a network cable, join the open network
`netdmd-setup-XXXX` with a phone and enter your network on the page it shows
([WiFi](docs/wifi.md)).

## Try it without the hardware

```bash
pio run -e sim && .pio/build/sim/program   # the display in a terminal
tools/ddp_send.py --pattern moving         # in another terminal
pio test -e native                         # the unit tests
```

## Documentation

Start at [docs/index.md](docs/index.md). [docs/architecture.md](docs/architecture.md)
is the page to read before changing code.

## Licence

[MIT](LICENSE). Three libraries are included with licences of their own:
miniz (MIT, `lib/sink_zedmd/third_party/miniz`), Monocypher (BSD-2-Clause or
CC0, `lib/monocypher`) and TinyUSB (MIT, `lib/tinyusb`). PlatformIO downloads the Arduino cores and the LwIP and
Ethernet libraries when it builds; their licences apply to a firmware file you
pass on.
