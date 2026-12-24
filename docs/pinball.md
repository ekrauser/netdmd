# Pinball compatibility

Researched and tested on 2026-12-23.

## The requirement

On the cabinet PC, stock virtual-pinball software shows its dot-matrix output
on netdmd with configuration only, as well as it does on a PIN2DMD. No patched
builds, no helper process to keep running by hand, and no per-game setup
beyond what a PIN2DMD needs. A network display needs no driver either.

## Result

**netdmd answers as a ZeDMD that is reached by address.** Every program on
the list reaches a real display through one of two components, dmdext's
`DmdDevice64.dll` or libdmdutil, and both drive a network ZeDMD through the
same library (libzedmd 0.12.0). One device identity covers all of it.

The sink is `lib/sink_zedmd`. The protocol is in
[ZeDMD protocol notes](zedmd.md).

| What | State on 2026-12-23 |
|---|---|
| libdmdutil 0.15.0 with libzedmd 0.12.0, official Linux binaries | Drives the sink over real sockets. Frames arrive identical to the frames sent. `tools/pinball/run.sh`, 10 scenarios pass. |
| dmdext 3.0.0, official Windows binary | `dmdext.exe test -d zedmdwifi` finds the device and its test image arrives identical in all 4096 pixels. `tools/pinball/run_dmdext.sh` passes. |
| Visual Pinball with a ROM, PinballY, PinballX, Pinball FX | Not run. They use the two components above. Bench, with the board. |
| The board | The sink is in the firmware and its ports are open. **No pinball host has been run against the display yet.** |

## The software chain

Versions and behaviour as found on 2026-12-23. "DmdDevice.ini applies" means
the program loads dmdext's DLL, so one ini file configures it.

| Program | Current version | What talks to the display | Configured in | Source |
|---|---|---|---|---|
| Visual Pinball X 10.8.0 (latest stable, 2025-01-29) with VPinMAME 3.6 | 10.8.0, VPinMAME 3.6 (3.7 RC1 2026-12-07) | VPinMAME loads `DmdDevice64.dll` (64-bit) or `DmdDevice.dll` from its own folder, when "Use external DMD (dll)" is ticked for the ROM | `DmdDevice.ini` | pinmame `src/win32com/ControllerDmdDevice.cpp:126-143`, `VPinMAME.rc:130` at `v3.7.0-1262-22e78fd`; dmdext `README.md:780-789` |
| Visual Pinball X 10.9.0 (RC2, 2026-12-22), all platforms including Windows | 10.9.0 RC2 | Its own bundled plugins: PinMAME and FlexDMD plugins feed a **DMDUtil plugin** (libdmdutil). `DmdDevice.dll` is not used. The DMDUtil plugin is off by default. | `VPinballX.ini`, `[Plugin.DMDUtil]` | vpinball `plugins/dmdutil/DMDUtilPlugin.cpp:44-69`, `plugins/dmdutil/plugin.cfg:4`, `src/core/Settings_properties.inl:1495-1497`, `plugins/pinmame/Controller.h:91-92` at `v10.9.0-7468-24fe1d6c7` |
| Visual Pinball X 10.8.0 standalone (Linux, macOS, mobile) | 10.8.0 | libdmdutil 0.8.0 built in, with libzedmd 0.9.0 | `VPinballX.ini`, `[Standalone]` | vpinball `standalone/Standalone.cpp:63-75`, `standalone/linux-x64/external.sh:11` at `5a81d4e` |
| FlexDMD tables | FlexDMD 1.9.1 (2024-03-10) | `FlexDMD.dll` loads `dmddevice64.dll` from its own folder. In VPX 10.9 the FlexDMD plugin replaces it and output goes through DMDUtil. | `DmdDevice.ini` | flexdmd `FlexDMD/DMDDevice.cs:97-133`, `docs/README.md` lines 20, 56 at `1.9.1`; vpinball `plugins/flexdmd/FlexDMDPlugin.cpp:414` |
| UltraDMD tables | UltraDMD is unmaintained | FlexDMD's `FlexUDMD.dll` stands in for it, then as FlexDMD. VPX 10.9's FlexDMD plugin also takes `UltraDMD.DMDObject`. | `DmdDevice.ini` | flexdmd `docs/README.md` lines 23, 35, 42; vpinball `plugins/flexdmd/FlexDMDPlugin.cpp:415` |
| PinballY | 1.1.0-Beta10 (2024-11-03); last commit 2026-02-24 | Loads `DmdDevice64.dll` or `DmdDevice.dll`, from its own folder first, then VPinMAME's. Lets go of the display while a game runs. | `DmdDevice.ini`; `RealDMD` in PinballY's `Settings.txt` | PinballY `PinballY/RealDMD.cpp:25-34`, `159-184`; `PinballY/PlayfieldView.cpp:513-518` |
| PinballX | 7.46 (2026-12-21) | Per dmdext: `DmdDevice64.dll` copied into the PinballX folder, `PinDMD.dll` removed, DMD output enabled in its settings. PinballX's own XDMD layer still exists, and its news pages list zeDMD support from 6.13 (2024-10-25). Whether that can use an address is **not verified**. | `DmdDevice.ini` | dmdext `README.md:322-326`; <https://www.pinballx.com/news/> |
| Pinball FX (2023 and later) | | The game loads `DmdDevice64.dll` itself: Settings, Cabinet Support, Dotmatrix Window, External DMD Device. No `dmdext mirror`. | `DmdDevice.ini`, found through the `DMDDEVICE_CONFIG` environment variable when VPinMAME is not installed | dmdext `README.md:212-235` |
| Pinball FX3 (now "Pinball FX Classic"), FX2 | | `dmdext.exe mirror --source=pinballfx3` (memory grabber) or `--source=pinballfx2` (screen grab) | Command line, or `--use-ini` | dmdext `README.md:181-210`, `Console/Mirror/MirrorOptions.cs:9` |
| DOF2DMD | 2.4.3 (2025-02-26) | Shows marquees and scores for arcade front-ends (not a pinball table path). Bundles FlexDMD and its own `DmdDevice64.dll`, dated 2025-02-26. | `DmdDevice.ini` (not bundled) | <https://github.com/DMDTools/DOF2DMD> README lines 27-65 |
| Future Pinball | | `dmdext.exe mirror -s futurepinball` with FP Intercept's `OpenGL32.dll` | Command line | dmdext `README.md:281-296` |
| Batocera, PPUC, VPX mobile | | libdmdutil, with a ZeDMD address setting | their own config | vpinball `docs/Mobile.md:220-223`; PPUC `examples/ppuc-pinmame.ini:400-406` |

Component versions: dmdext 3.0.0 (2026-12-20) carries libzedmd 0.12.0.
libdmdutil 0.15.0 (2026-12-12) carries libzedmd 0.12.0 (libdmdutil
`platforms/config.sh:5`). VPX 10.9 RC2 pins libdmdutil three commits after
0.15.0 (vpinball `platforms/config.sh:15`).

What older guides have differently: XDMD is no longer how a real DMD
is reached from PinballX in dmdext's instructions; Pinball FX talks to
dmdext directly; UltraDMD is replaced by FlexDMD; and Visual Pinball 10.9
brings its own display output that bypasses dmdext.

## Which device netdmd answers as

| Criterion | A ZeDMD reached by address | A `dmdext server` (WebSocket) |
|---|---|---|
| dmdext, stock | `[zedmdwifi]` in `DmdDevice.ini` | `[networkstream]` in `DmdDevice.ini` |
| libdmdutil, stock | `[ZeDMD-WiFi]`, `ZeDMDWiFiEnabled` in VPX 10.9 | `[DMDExtStream]`; not in VPX 10.8.0 standalone |
| Colour | Full colour from every source, RGB565 on the wire | **dmdext sends no RGB**: its client is declared for 2-bit and 4-bit frames and palettes only (dmdext `LibDmd/Output/Network/NetworkStream.cs:11`), so RGB sources are reduced to 16 shades (`LibDmd/RenderGraph.cs:736-738`) and 64-colour frames to 4 bits (`:706-715`) |
| Frame size | Always 128x32: the host scales | dmdext sends the game's own size, up to 256x64; the display would have to scale and to buffer a 49 KB message |
| Host configuration | One address | One URL. Retry is off by default in both hosts. |
| Display restarts mid-game | TCP: no. UDP: yes. | With `retry` on: yes |
| Work on the board | HTTP handshake, a stream parser, an inflater | HTTP upgrade with SHA-1, WebSocket framing, eight message types, scaling |

The ZeDMD is the primary and only one implemented. The WebSocket server is
not cheap to add and gives a worse picture with dmdext, the host most
Windows cabinets use. Its one advantage is reconnection.

## How to set up each program

`192.0.2.10` stands for netdmd's address. A name works where the PC can
resolve it: the host library resolves names itself
([ZeDMD protocol notes](zedmd.md), "Handshake"). Give netdmd a fixed address
or a DHCP reservation.

**dmdext 2.3.1 or later is required; 3.0.0 is what was tested.** 2.3.1 is
the first release with the current network protocol
([ZeDMD protocol notes](zedmd.md), "Host library versions compared"). An
install from 2024 is likely too old. Use the 64-bit DLL
(`DmdDevice64.dll`), which is what dmdext recommends and what 64-bit Visual
Pinball, PinballY and Pinball FX load.

### `DmdDevice.ini` (VPinMAME, FlexDMD, UltraDMD tables, PinballY, PinballX, Pinball FX)

In the VPinMAME folder, next to `DmdDevice64.dll`:

```ini
[zedmdwifi]
enabled = true
wifi.address = 192.0.2.10

[virtualdmd]
enabled = false
```

Leave `[pin2dmd]`, `[zedmd]` and the other hardware sections at
`enabled = false`. `[virtualdmd] enabled = false` is what makes PinballY
load the DLL at all in its default `RealDMD = auto` mode (PinballY
`PinballY/RealDMD.cpp:418-470`); setting `RealDMD = on` in PinballY's
`Settings.txt` does the same.

Then, per program:

- **VPinMAME**: in the VPinMAME setup, Default Options, tick "Use external
  DMD (dll)". Games already configured keep their own setting.
- **PinballY**: nothing more. It finds the DLL in the VPinMAME folder.
- **PinballX**: copy `DmdDevice64.dll` into the PinballX folder, delete or
  rename `PinDMD.dll` there, enable the DMD output in its settings. Where it
  looks for `DmdDevice.ini` is not verified: set the environment variable
  `DMDDEVICE_CONFIG` to the full path of the ini above to be sure.
- **Pinball FX**: in the game, Settings, Cabinet Support, Dotmatrix Window,
  External DMD Device.
- **FlexDMD**: installed in the VPinMAME folder it uses the same files.
  Installed elsewhere it needs its own copy of `DmdDevice64.dll`.

Test without any game:

```
dmdext.exe test -d zedmdwifi --zedmd-wifi-address=192.0.2.10
```

### `dmdext.exe` (Pinball FX3 or FX Classic, FX2, Future Pinball)

```
dmdext.exe mirror --source=pinballfx3 -d zedmdwifi --zedmd-wifi-address=192.0.2.10
```

On a [USB](usb.md) cable the address is 192.168.128.32. The output is called
`zedmdwifi` whatever the link.

Name the output with `-d zedmdwifi`. The default, `-d auto`, also looks for
USB displays.

### Visual Pinball X 10.9

In the in-game settings, or in `VPinballX.ini`. Since 10.9 that file is in
a folder per minor version (`10.9`) under the user's settings directory, on
Windows below `%AppData%` (vpinball `docs/FileLayout.md:17`, `37`):

```ini
[Plugin.DMDUtil]
Enable = 1
ZeDMD = 0
ZeDMDWiFiEnabled = 1
ZeDMDWiFiAddr = 192.0.2.10
```

`ZeDMD = 0` keeps it from probing serial ports for a USB ZeDMD first.

### Visual Pinball X 10.8.0 standalone

In `$HOME/.vpinball/VPinballX.ini`:

```ini
[Standalone]
ZeDMD = 0
ZeDMDWiFi = 1
ZeDMDWiFiAddr = 192.0.2.10
Pixelcade = 0
```

Not tested: this build carries libzedmd 0.9.0, whose network protocol reads
the same in source ([ZeDMD protocol notes](zedmd.md), "Host library versions
compared").

### libdmdutil's `dmdserver` and tools

```ini
[ZeDMD]
Enabled = 0

[ZeDMD-WiFi]
Enabled = 1
WiFiAddr = 192.0.2.10

[Pixelcade]
Enabled = 0

[PIN2DMD]
Enabled = 0

[PinDMD3]
Enabled = 0
```

The `Enabled = 0` sections stop it from probing USB and serial ports, which
it does by default (libdmdutil `src/Config.cpp:65-88`).

## What the platform has to provide

`netdmd::zedmd::Device` (`lib/sink_zedmd/include/netdmd/sink_zedmd.h`) does
no I/O. The platform, and the simulator, give it sockets.

### Ports

| Port | Interface | When |
|---|---|---|
| **TCP 80** | `Device::http()`, a `StreamSinkFactory` | Always. The host fetches `/handshake` here before anything else, and the port cannot be changed in the host. |
| **TCP 3333** | `Device::stream()`, a `StreamSinkFactory` | When `Settings::transport` is `Tcp` (the default) |
| **UDP 3333** | `Device::datagrams()`, a `DatagramSink` | When `Settings::transport` is `Udp` |

3333 is `config::kZeDmdPort` and can be changed in `Settings::stream_port`:
the handshake tells the host. Port 80 is taken by this handshake. If netdmd
ever gets a web page of its own, it has to be served by the same listener,
with `/handshake` and `/get_*` passed to the sink.

### Rules

1. **Send what the sink writes in one piece.** The HTTP response arrives in
   one `ByteWriter::write` call of under 400 bytes. It must leave as one TCP
   segment. The host reads once and takes that as the whole response; with
   the headers alone it silently assumes UDP on port 3333
   ([ZeDMD protocol notes](zedmd.md), "Handshake"). Reproduced in the
   harness (`split-response`). The sign of it is "ZeDMD 0.0.0 found: WiFi
   UDP" in the host's log.
2. **When `feed()` returns false, send first, then close.** Queue what was
   written, close the sending side, and let the peer finish. Resetting the
   connection loses the handshake response. `tools/pinball/zedmd_harness.cpp`
   shows the order.
3. **Call `Device::poll(now_ms)` every few milliseconds.** It gives the
   display back when the host has gone silent for 5 s.
4. **Read the stream as fast as it arrives.** The worst a host sends is
   about 500 KB/s (60 frames per second of a picture that changes
   everywhere and does not compress). A display that reads slower shows
   every frame, late: 1.6 s behind at 285 KB/s in the harness.
5. **Close connections that are dead.** The sink cannot close a connection
   that sends nothing. A PC that vanishes without closing leaves its
   connection open, and the sink holds 8 stream and 4 HTTP connections
   before it refuses new ones. Enable TCP keep-alive on accepted
   connections, or close any that has been silent for a minute.
6. **Accept a connection that opens and closes without data.** The host
   does that before every HTTP request.
7. **One `Device`, static.** It holds one frame per session and is 38 KB
   with two sessions, 25 KB built with `-DNETDMD_ZEDMD_SESSIONS=1`. Call it
   from one context only.
8. **Keep the compositor's Pinball timeout above 3 s.** The sink re-submits
   a still picture every 2 s on TCP and every 3 s on UDP.

Optional: answer mDNS for `zedmd-wifi.local`. Both hosts use that name when
no address is configured, and the address line in every ini above could
then be left out.

### TCP or UDP

The device announces one. The default is TCP.

| | TCP | UDP |
|---|---|---|
| Every frame arrives, in order | Yes | A lost datagram leaves zones wrong until they change again |
| Host leaves | Known at once: display released when the connection closes | Known after 5 s of silence |
| Display restarts mid-game | **The host never reconnects.** No picture until the game is restarted. | Frames resume by themselves. Zones unchanged since the restart stay black until they change. |
| Display unreachable mid-game | The host's sender blocks once its send buffer is full. What that does to a game is not tested. | The host notices nothing |
| Pacing | None | The host sleeps the announced delay after every 1400 bytes |
| Two hosts | Kept apart, each with its picture | Mixed together |

Measured in the harness with the Linux host library, 120 frames of noise at
60 per second: TCP shows all 120. UDP with a delay of 0 or 1 ms shows all
120. UDP with 5 ms, the ZeDMD default, shows 55, and
`dmdutil-play-dump` 0.15.0 crashed with a segmentation fault in 3 of 4
runs. On Windows a 1 ms sleep can last far longer; not measured.

## How netdmd behaves as a ZeDMD

- It takes the display when a host draws: on ClearScreen and on every
  RenderFrame, as `Source::Pinball`. Connecting takes nothing.
- dmdext clears the display when it opens the device, so with dmdext the
  display goes black at the start of a game, before the first frame.
- A still picture stays up for as long as the host sends keep-alives.
- It releases the display (`FrameTarget::release`) when the owning host's
  connection closes, or 5 s after the host was last heard.
- Two hosts can be connected at once (a front-end and a game). The one that
  connected last and has drawn owns the display. When it leaves, the other
  one's current picture comes back at once. A real ZeDMD refuses the second
  host instead, and that host never finds out.
- It ignores settings a host sends (RGB order, panel driver, WiFi
  credentials, reset, LED test). Brightness is stored and reported, and left
  to the platform to apply.
- Colour depth is what the host sends: RGB565, 5, 6 and 5 bits.

## Proof against the real client

Unit tests (`test/test_sink_zedmd`, 31 cases) show the sink agrees with the
reading of the protocol. The harness shows the reading agrees with the real
host.

`tools/pinball/zedmd_harness.cpp` wraps the sink in real sockets and records
every frame it submits.

```bash
tools/pinball/run.sh          # libdmdutil and libzedmd, Linux
tools/pinball/run_dmdext.sh   # dmdext, from WSL 2 on a Windows machine
```

`run.sh` builds the harness, fetches the official Linux releases of
libdmdutil 0.15.0 and libzedmd 0.12.0 (pinned by SHA-256), and runs their
unmodified programs against the harness at `127.0.0.1` inside a private
network namespace, where port 80 can be bound without root. The releases
need a newer C library than Ubuntu 22.04 has; there the script fetches
Ubuntu 24.04's runtime into its work directory and starts them through it.
Nothing is installed. Work directory: `.pio/pinball-harness`.

Result on 2026-12-23, Ubuntu 22.04 under WSL 2, all pass:

| Scenario | Client | Result |
|---|---|---|
| `tcp-rgb` | `dmdutil-play-dump`, 34 RGB frames: gradients, small changes, black, noise | Device found as "ZeDMD 6.1.4 … WiFi TCP, width=128, height=32". 34 frames shown, each identical to the frame sent. 128 compressed chunks decoded, none damaged. Display released when the client left. |
| `tcp-rom` | `dmdutil-play-dump -d 4`, 30 4-bit frames as a ROM produces them | 29 frames shown (the last is black), in order, every dot of a level in one colour, 16 levels in 15 colours from black to `ff4500` |
| `udp-rgb` | as `tcp-rgb`, device announcing UDP | 34 frames identical, no datagram lost, display released after 5 s |
| `dmdserver` | `dmdserver_test` to `dmdserver` to the device | 76 frames. Upstream's RGB24 test image arrived identical. |
| `client-info` | `zedmd-client --ip-address 127.0.0.1 --info` | Reads the device: "firmware version: 6.1.4" |
| `two-hosts` | two `dmdutil-play-dump` at once | First host shown, second takes over while connected, first host's picture back afterwards; every frame intact; nobody disconnected |
| `slow-display` | 120 frames of noise at 60 per second, then 40 quiet ones, harness reading 285 KB/s | All 160 frames shown intact and in order, 1.6 s behind the host at the end |
| `split-response` | as `tcp-rgb`, with the harness sending the handshake's headers and body 100 ms apart, on purpose | Host logs "ZeDMD 0.0.0 found: WiFi UDP", reports no error, and the display gets nothing: why the response must be one segment |
| `restart-tcp` | harness killed and restarted under a running sender | The host does not connect again |
| `restart-udp` | the same, UDP | Frames arrive again; 32 of 4096 pixels (one zone that never changed) stay black |

`run_dmdext.sh` fetches the official `dmdext-v3.0.0-x64.zip` (pinned by
SHA-256), unpacks `dmdext.exe` into a new folder under the Windows `%TEMP%`,
runs it against the harness and deletes the folder. No installer, nothing
registered. The host wants port 80, which the harness cannot bind in WSL, so
a loopback-only relay (`tools/pinball/windows/relay.ps1`) listens on
`127.0.0.1:80` on the Windows side for the length of the test.

```
dmdext.exe test -d zedmdwifi --zedmd-wifi-address=127.0.0.1 --format rgb24 --skip-analytics --quit-after 6000
```

Result on 2026-12-23, Windows 11 (10.0.26100), pass:

- dmdext log: "Using libzedmd version 0.12.0", "ZeDMD 6.1.4 found: WiFi TCP,
  width=128, height=32", "ZeDMD WiFi 6.1.4 device found".
- One ClearScreen, then the test image in 8 compressed zone commands
  (128 zones). The frame shown equals dmdext's `Console/Test/TestImage.png`
  after RGB565 in all 4096 pixels.
- 47 keep-alives in 6 s; the picture was re-submitted twice; the display was
  released when dmdext quit.
- The same with `--format gray4`: device found, frame shown, released.

Not covered by either script: a ROM running in VPinMAME, a front-end, Pinball
FX, a real network between two machines, the board.

## Open risks

What could still break "seamless", most serious first.

1. **No pinball host has driven the board.** Everything above is the sink on a PC. The
   rules under "What the platform has to provide" are untested until the
   platform implements them: one-segment response, send-then-close, read
   rate.
2. **The display restarts or loses power during a game (TCP).** The host
   never reconnects. The DMD stays on netdmd's own content until the game is
   restarted. A PIN2DMD on USB is no better, but this is the limit
   acceptance test 5 asks about. UDP avoids it at the price in the table
   above. Which of the two is one setting.
3. **The display is unreachable during a game (TCP).** libzedmd writes with
   a blocking socket while holding its frame queue (libzedmd
   `src/ZeDMDComm.cpp:134-137`, `src/ZeDMDWiFi.cpp:626-633`). With the
   display gone and no reset arriving, that write can block until Windows
   gives the connection up. Whether dmdext then holds up the game is not
   known. Bench: pull netdmd's network cable during a game.
4. **The display is off when a game starts.** The host waits about 6 s
   (measured with the Linux library: two 3 s timeouts), then runs that game
   without a DMD. dmdext and libdmdutil try once per game. netdmd has to be
   up before the game starts.
5. **Latency if the board reads slowly.** See rule 4. Nothing is dropped on
   TCP; the picture runs late instead. Measured: 1.6 s late at 285 KB/s,
   13.9 s late at 71 KB/s, for content no game produces for long. The board
   has to keep its socket drained while it drives the panel.
6. **Front-end and game.** PinballY lets go of the display while a game
   runs, by its source. PinballX's behaviour is not known. netdmd's
   two-session rule covers a front-end that keeps its connection, but which
   of the two a front-end really does was not tested. An info tool run
   during a game (`zedmd-client --info`) does not disturb it; a second
   program that draws does take the display until it leaves.
7. **Version checks.** None exist today
   ([ZeDMD protocol notes](zedmd.md), "Handshake"). A later host could
   refuse a firmware version or use a command netdmd does not know. The
   reported version is `Settings::firmware_version`. Run both scripts again
   after any dmdext or libdmdutil update.
8. **Old copies of the host library.** DOF2DMD 2.4.3 bundles its own
   `DmdDevice64.dll` from February 2025, and a front-end folder can hold a
   stale one. Anything before dmdext 2.3.1 cannot reach a ZeDMD by TCP.
   VPX 10.8.0 standalone carries libzedmd 0.9.0, compared in source, not
   run.
9. **Only a still image was sent by dmdext itself.** Moving pictures were
   tested with the same library (libzedmd 0.12.0) built for Linux, through
   libdmdutil. dmdext's own frame pipeline, at a game's frame rate, on
   Windows, is the first acceptance test.
10. **UDP mode.** A lost datagram leaves wrong zones, a slow pace can crash
    the upstream client (see "TCP or UDP"), and senders cannot be told
    apart. Use it only if risk 2 matters more.
11. **Brightness.** A host's brightness setting (dmdext `brightness =`) is
    not applied to the panel unless the platform reads
    `Device::brightness()`.
12. **RGB888 zones** (command `0x04`) are implemented from the firmware
    source and unit-tested only. No released host sends them.

## Interfaces it had to work around

In `lib/netdmd_core`. Not changed.

- `DatagramSink::datagram` has no sender address. On UDP the sink cannot
  tell two hosts apart or keep a session per host.
- A `StreamSink` can ask for a close only from inside `feed()`. It cannot
  close a connection that has gone quiet, and it has no clock of its own.
  `Device::poll(now_ms)` is the sink's own addition for the timeout.
- `config.h` has `kZeDmdPort` but not the HTTP port. `zedmd::kHttpPort`
  (80) is defined in the sink's header.
- `io.h` does not say whether a connection closed after `feed()` returns
  false is closed gracefully. The handshake needs it to be (rule 2).

## Acceptance test

On the bench with the real display, last step of the build:

1. A Windows PC, current stock Visual Pinball X,
   VPinMAME and dmdext. One table with a ROM. The DMD shows on netdmd in
   colour, at full frame rate, from attract mode through a game.
2. The same through a front-end (PinballY or PinballX):
   front-end content on the DMD, the game's during the game, the
   front-end's again afterwards.
3. `dmdext mirror` of a Pinball FX3 table, and Pinball FX through its
   External DMD Device setting.
4. Close the game: netdmd falls back to its everyday content at once (TCP)
   or within 5 s (UDP). Start the game again: it takes the display back.
5. Power-cycle netdmd while a game runs. Expected on TCP: the game keeps
   running and the DMD stays on netdmd's own content until the game is
   restarted (risk 2). Record what the game does while netdmd is off
   (risk 3).
6. Start a game with netdmd switched off: the game starts after a wait of
   about 6 s, without a DMD (risk 4).
7. Leave a game on a still picture for a minute: it stays on the DMD.
