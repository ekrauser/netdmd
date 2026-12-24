# ZeDMD protocol notes

ZeDMD is an open DIY DMD for ESP32 and Pico boards (firmware GPL-2.0-or-later,
host library libzedmd GPL-3.0). Its firmware has no STM32 target. netdmd uses
none of its code. netdmd answers to its network protocol, because that is the
network display both pinball host stacks already drive
([Pinball compatibility](pinball.md)).

This page is the protocol as read from the sources on 2026-12-23, with file
and line for each rule, and what netdmd does in each place. The
implementation is `lib/sink_zedmd`.

## Sources

Line numbers on this page refer to these versions.

| Short name | Project | Version read | Commit |
|---|---|---|---|
| LZ | [libzedmd](https://github.com/PPUC/libzedmd), the host library | v0.12.0 (released 2026-12-12) | `3d726f9` |
| FW | [ZeDMD](https://github.com/PPUC/ZeDMD), the firmware | `main` of 2026-12-06, which reports version 6.1.4 | `a791303` |
| FW 5.1.8 | the same, latest tagged release (2025-11-01) | v5.1.8 | `a98008f` |
| DMDEXT | [dmd-extensions](https://github.com/freezy/dmd-extensions) | v3.0.0 (2026-12-20) | `ee10a3e` |
| LDU | [libdmdutil](https://github.com/vpinball/libdmdutil) | v0.15.0 (2026-12-12) | `120d0ca` |
| LZ 0.9.0 | libzedmd as VPX 10.8.0 standalone pins it | v0.9.0 (2025-01-28) | `d9ef6f7` |

dmdext 3.0.0 and libdmdutil 0.15.0 both carry libzedmd 0.12.0 (DMDEXT
`build-nuget/README.md:30`; LDU `platforms/config.sh:5`). dmdext calls it
through `zedmd64.dll` and adds no protocol of its own (DMDEXT
`LibDmd/Output/ZeDMD/ZeDMDBase.cs:115-210`). What libzedmd does is what both
hosts do.

## The conversation

```
host (libzedmd)                               device
  TCP 80   connect, close without sending     (reachability probe)
  TCP 80   GET /handshake HTTP/1.1      ->
                                        <-    200, "128|32|6.1.4|0|TCP|3333|..."
  TCP 3333 connect                      ->    (or: UDP datagrams to 3333)
           FRAME ZeDMD 0x0a             ->    ClearScreen
           FRAME ZeDMD 0x05 .. ZeDMD 0x05 .. ZeDMD 0x06
                                        ->    zones, then RenderFrame
           FRAME ZeDMD 0x0b             ->    KeepAlive, while nothing changes
  TCP 3333 close
```

The device sends nothing on the stream port, ever. Acknowledgements exist
only on USB (LZ `src/ZeDMDComm.cpp:1165-1213`; the network send path, LZ
`src/ZeDMDWiFi.cpp:624-659`, reads nothing back).

## Transports

| Transport | Carries | netdmd |
|---|---|---|
| USB serial | 921600 baud UART bridge or CDC, 64-byte handshake, acknowledged chunks | Not offered. On a USB cable the display is a network adapter, and the network transport below is used over it ([USB](usb.md)). |
| Network, TCP | HTTP handshake on port 80, then one TCP connection | Offered. The default. |
| Network, UDP | HTTP handshake on port 80, then datagrams | Offered, as a setting. |
| SPI | Raw RGB565 frames for one Pico variant | Not offered. |

A real ZeDMD defaults to UDP (FW `wifi_transport.cpp:145`) and
its owner picks UDP or TCP in the device menu. The host does not choose: it
uses what the handshake announces.

## Handshake

The host is given a name or an IPv4 address. A name is resolved with
`getaddrinfo` (LZ `src/ZeDMDWiFi.cpp:29-54`). With no address configured,
both hosts use `zedmd-wifi.local` (LZ `src/ZeDMD.cpp:768`; LDU
`src/DMD.cpp:894`), which a real ZeDMD answers by mDNS (FW
`src/transports/wifi_transport.cpp:292`; shortened to `wifi_transport.cpp`
below). netdmd does not answer that name: the address has
to be configured.

Then, on **TCP port 80, which is fixed** (LZ `src/ZeDMDWiFi.cpp:63`):

1. For each request the host first connects without blocking, waits up to
   3 s for the connection, and closes it again without sending anything. Then
   it connects a second time, with 3 s send and receive timeouts (LZ
   `src/ZeDMDWiFi.cpp:388-510`). The device sees two connections per request,
   the first one empty.
2. It sends `GET /handshake HTTP/1.1`, a `Host` header and
   `Connection: close` (LZ `src/ZeDMDWiFi.cpp:512-522`).
3. It reads the response with `recv` into a 1024-byte buffer and **stops
   after the first read that returns fewer than 1024 bytes** (LZ
   `src/ZeDMDWiFi.cpp:539-571`). The body is whatever follows the first empty
   line in that data (LZ `src/ZeDMDWiFi.cpp:605-618`).
4. The body is split at `|` (LZ `src/ZeDMDWiFi.cpp:74-201`).

If the request could not be sent, the host falls back to `/get_version`,
`/get_width`, `/get_height`, `/get_s3`, `/get_protocol`, `/get_port` and
`/get_udp_delay`, one request each (LZ `src/ZeDMDWiFi.cpp:204-283`). netdmd
answers those too.

The trap in step 3: if the device sends headers and body in separate TCP
segments, the host can read the headers alone. An empty body is not an error
to it. It keeps its defaults, **UDP, port 3333, 128x32** (LZ
`src/ZeDMDWiFi.cpp:66-67`, `src/ZeDMDComm.h:287-288`), reports the device as
found, and streams datagrams that a device in TCP mode never reads. Observed
in the harness on 2026-12-23, with headers and body sent 100 ms apart: the
host logged "ZeDMD 0.0.0 found: WiFi UDP, width=128, height=32", reported no
error, and the device received no connection. netdmd writes the whole
response in one `ByteWriter::write` call, and the platform has to send it as
one segment ([Pinball compatibility](pinball.md), "What the platform has to
provide").

### Handshake fields

Field numbers as libzedmd counts them. A real ZeDMD builds the line at FW
`wifi_transport.cpp:812-863`.

| # | Field | A real ZeDMD sends | netdmd sends | Host use |
|---|---|---|---|---|
| 0 | width | 128 or 256 | `128` | Must be 128x32 or 256x64, else the device is refused (LZ `src/ZeDMDWiFi.cpp:285-289`). Sets the zone size. |
| 1 | height | 32 or 64 | `32` | |
| 2 | firmware version | `major.minor.patch` | `6.1.4` (setting) | Logged and shown. Not compared with anything. |
| 3 | S3 flag | 0 or 1 | `0` | Shown. |
| 4 | protocol | `UDP` or `TCP` | `TCP` (setting) | `TCP` selects TCP. Anything else is UDP. |
| 5 | port | 3333 by default | `3333` (setting) | Where the stream goes. |
| 6 | UDP delay, ms | 5 by default (FW `src/transports/transport.h:60`) | `1` (setting) | The pause after each datagram. |
| 7 | USB package size | 32 to 1920 | `512` | Shown. |
| 8 | brightness | 0 to 15 | what the host last set, else `15` | Shown. |
| 9 to 15 | RGB order, panel clock phase, driver, I2S speed, latch blanking, minimum refresh rate, Y offset | panel settings | `0`, `0`, `0`, `8`, `2`, `60`, `0` | Shown. |
| 16 | WiFi network name | the SSID | `ethernet` | Shown. |
| 17 | half-height flag | 0 or 1 | `0` | Shown. |
| 18 | device ID | 16-bit number | `20036` (`0x4E44`, setting) | Shown as four hex digits. |
| 19 | WiFi power | 0 to 84 | `0` | Shown. |
| 20, 21 | device type, panel line decoder | | `0`, `0` | Never read: the loop stops at field 19 (LZ `src/ZeDMDWiFi.cpp:80`). |

libzedmd 0.9.0 reads fields 0 to 6 only (LZ 0.9.0 `src/ZeDMDWiFi.cpp:69`).
FW 5.1.8 sends fields 0 to 18. Every numeric field goes through
`std::stoi`, so a field that is not a number makes the host give up (LZ
`src/ZeDMDWiFi.cpp:343-347`).

**Version checks.** There are none in code. libzedmd stores the version
string and never compares it. dmdext's notes say "ZeDMD firmware versions
before 5.1.4 aren't supported anymore" (DMDEXT `README.md:642`), which
describes the protocol change of early 2025, not a check. netdmd reports
6.1.4, the version of the firmware source this page was read from.

After a good handshake the host opens the stream. On TCP it connects to the
announced port and sets `TCP_NODELAY` and `IP_TOS` 0x10 (LZ
`src/ZeDMDWiFi.cpp:297-318`). On UDP it only creates a socket (LZ
`src/ZeDMDWiFi.cpp:321-326`).

## Framing

Everything the host sends at one time is one **message**: the five
characters `FRAME`, then one or more **commands** (LZ
`src/ZeDMDComm.cpp:1016-1086`). A command is:

| Bytes | Content |
|---|---|
| 5 | `ZeDMD` |
| 1 | command |
| 2 | payload size, high byte first |
| 1 | compression flag: 1 if the payload is a zlib stream |
| size | payload |

`FRAME` appears once per message, not once per command. A device on the
network ignores it and looks for `ZeDMD` (FW `src/main.cpp:990-996`).

- **TCP**: the message is written to the connection in one piece (LZ
  `src/ZeDMDWiFi.cpp:626-633`).
- **UDP**: the message is cut into datagrams of at most 1400 bytes, and the
  host sleeps the announced UDP delay after each (LZ
  `src/ZeDMDWiFi.cpp:635-655`, `src/ZeDMDWiFi.h:17`). A datagram boundary
  falls anywhere, also inside a command. The first datagram of a message
  starts with `FRAME`.

A payload is never larger than 1152 bytes. The host limits a zone command to
1040 bytes of RGB565 or 1152 bytes of RGB888 (LZ `src/ZeDMDComm.h:47-49`), a
compressed payload is used only when it is not larger than the raw one (LZ
`src/ZeDMDComm.cpp:1049`), and the firmware refuses anything above 1152 (FW
`src/main.h:35`, `src/main.cpp:1022-1034`).

netdmd reads the stream in any chunking. A payload above 1152 bytes for a
command that needs its payload is not trusted: netdmd goes back to looking
for `ZeDMD`. On UDP, a datagram that starts with `FRAME` while a command is
incomplete means a datagram was lost, and netdmd drops the partial command
instead of filling it with the next message. A real ZeDMD has no such rule.

## Commands

Values from LZ `src/ZeDMDComm.h:60-104`. What a real ZeDMD does is at FW
`src/main.cpp:1049-1547`.

| Value | Name | Payload | A real ZeDMD | netdmd |
|---|---|---|---|---|
| `0x04` | RGB888ZonesStream | zones, 3 bytes per pixel | Draws the zones | Same. Unit-tested only: no released host turns it on (`EnableTrueRgb888` is called by neither DMDEXT nor LDU). Not in FW 5.1.8. |
| `0x05` | RGB565ZonesStream | zones, 2 bytes per pixel | Draws the zones | Same. This is what hosts send. |
| `0x06` | RenderFrame | none | Shows what was drawn | Submits the frame. |
| `0x0a` | ClearScreen | none | Black, at once | Black frame, submitted at once. |
| `0x0b` | KeepAlive | none | Restarts its 5 s timer | Marks the host alive, and re-submits a still picture every 2 s. |
| `0x16` | Brightness | 1 byte, 0 to 15 | Sets and reports it | Stores it, reports it in the handshake and `Device::brightness()`. Not applied to the panel by the sink. |
| `0x0c` | Handshake | none | USB only: ignored on the network (FW `src/main.cpp:1054`) | Ignored. |
| `0x07`, `0x08` | RGB888Stream, RGB565Stream | a whole frame | Not handled by the network parser. libzedmd sends them only over SPI, without headers (LZ `src/ZeDMDSpi.h:34-36`, `src/ZeDMDComm.cpp:976-1011`) | Skipped. |
| `0x10` | LEDTest | none | Test pattern, then restart | Ignored. |
| `0x17` | RGBOrder | 1 byte | Panel setting | Ignored. |
| `0x1a` to `0x1d` | WiFi power, SSID, password, port | 1 to 32 bytes | Settings | Ignored. |
| `0x1e`, `0x1f`, `0x20` | SaveSettings, Reset, RebootToBootloader | none | Saves, restarts | Ignored. |
| `0x28` to `0x31` | Panel and transport settings | 1 byte | Settings | Ignored. |
| `0x62`, `0x63` | DisableDebug, EnableDebug | none | Debug overlay | Ignored. |
| `0x02`, `0x14`, `0x15` | FrameSize, DisableUpscaling, EnableUpscaling | | In the enum, never sent: scaling happens in the host | Ignored. |

"Ignored" and "skipped" mean the command is read to its end, using its size
field, and nothing else happens.

## Zones

The picture is cut into 16 columns and 8 rows of zones: 8x4 pixels each at
128x32 (LZ `src/ZeDMDWiFi.cpp:291-292`; FW `src/panel.h:54-59`). Zones are
numbered row by row from the top left, 0 to 127.

A zone command's payload is a list of entries (LZ
`src/ZeDMDComm.cpp:337-381`; FW `src/main.cpp:2320-2383`):

- a byte below 128: the zone's number, followed by its pixels, row by row.
  RGB565 is two bytes per pixel, low byte first (64 bytes per zone). RGB888
  is three bytes, R G B (96 bytes).
- a byte of 128 or more: zone number plus 128. The zone is black. No pixels
  follow.

The host keeps a hash per zone and sends only zones that changed since the
last frame it sent (LZ `src/ZeDMDComm.cpp:347-352`). A frame that is all
black is not sent as zones: the host sends ClearScreen alone (LZ
`src/ZeDMDComm.cpp:294-315`). A frame in which no zone changed is sent as a
zone command with an empty payload followed by RenderFrame (LZ
`src/ZeDMDComm.cpp:139-143`, `1049-1064`).

A frame's zones are split over several zone commands when they do not fit in
one, and the commands of one frame are sent **last one first** (LZ
`src/ZeDMDComm.cpp:1023`). RenderFrame closes the message (LZ
`src/ZeDMDComm.cpp:1075-1084`). Order among zone commands does not matter:
each zone appears once per frame.

RGB565 to 8 bits per channel: netdmd repeats the top bits into the low ones
(`(v << 3) | (v >> 2)` for 5 bits, `(v << 2) | (v >> 4)` for 6), so white is
255, 255, 255. The firmware does the same (FW `src/main.cpp:194-201`).

## Compression

Each zone command's payload is compressed by itself with miniz's
`mz_compress`: one complete zlib stream (RFC 1950) with its Adler-32 (LZ
`src/ZeDMDComm.cpp:1044-1071`). If the result is larger than the raw
payload, the raw payload is sent with the flag at 0. Only zone commands are
ever compressed (LZ `src/ZeDMDComm.cpp:1027-1028`). Compression is always on
over the network (LZ `src/ZeDMDComm.h:313`).

The firmware inflates into a 2048-byte buffer (FW `src/main.cpp:90`,
`2288-2313`). netdmd does the same with the same library: miniz 3.1.2 (MIT),
vendored in `lib/sink_zedmd/third_party/miniz`, built with only its inflater.
A stream that is damaged, cut short or fails its checksum is dropped whole.

## Keep-alive and timeouts

| Rule | Value | Source |
|---|---|---|
| Host sends KeepAlive when it has nothing else to send, TCP | every 100 ms | LZ `src/ZeDMDWiFi.h:15`, `src/ZeDMDComm.cpp:1222-1246` |
| The same, UDP | every 3000 ms | LZ `src/ZeDMDWiFi.h:16` |
| The host's sender thread wakes at least | every 50 ms | LZ `src/ZeDMDComm.cpp:118` |
| Device treats the host as gone after no KeepAlive or RenderFrame for | 5000 ms | FW `src/main.h:64`, `src/main.cpp:2258-2263` |
| Host's handshake connect, send and receive timeouts | 3 s each | LZ `src/ZeDMDWiFi.cpp:446-448`, `476-492` |

Observed with dmdext 3.0.0 on Windows (2026-12-23): 47 keep-alives in 6 s of
a still picture, about one per 130 ms.

netdmd uses the same 5000 ms (`Settings::host_timeout_ms`), counted from the
last complete command of any kind.

A host sends nothing but keep-alives while the picture does not change (LZ
`src/ZeDMD.cpp:871-875`, `922-936`). The compositor ends a source that has
submitted nothing for its timeout (10 s). So that a game showing a still
picture keeps the display, netdmd submits the unchanged frame again every
2 s (`Settings::refresh_ms`) when a keep-alive arrives.

## More than one host

A real ZeDMD on TCP serves one host. While it has heard from a host in the
last 5 s it closes every new connection at once (FW
`wifi_transport.cpp:595-600`). The refused host does not notice: libzedmd
checks neither the connect nor the close, reports the device as found, and
every write fails from then on (LZ `src/ZeDMDWiFi.cpp:299-304`, `626-633`).
On UDP a real ZeDMD accepts datagrams from anyone and interleaves them (FW
`wifi_transport.cpp:539-567`).

netdmd on TCP keeps up to two hosts connected (`NETDMD_ZEDMD_SESSIONS`),
each with its own picture:

- The display belongs to the host that connected last and has drawn
  something. Connecting alone, or sending keep-alives, takes nothing.
- A host that connected earlier keeps drawing into its own picture, unseen.
- When the owner closes, or goes silent for 5 s, the display goes to the
  other host if it has a picture and is still talking, and its current
  picture is shown at once. Otherwise the display is given back
  (`FrameTarget::release`).
- A third host takes the place of the one that is not showing, whose
  connection is then closed.

With one session, a new host replaces the old one, whose connection is
closed and never comes back (see "Closing and reconnecting").

On UDP netdmd has one session and cannot tell senders apart: `DatagramSink`
carries no sender address.

## What the host does before it sends

- **Scaling.** The host fits the game's frame to the device's size:
  128x16 is centred, 192x64 and 256x64 are scaled down (LZ
  `src/ZeDMD.cpp:954-1048`). dmdext declares the device as fixed 128x32 and
  resizes before it calls libzedmd (DMDEXT
  `LibDmd/Output/ZeDMD/ZeDMDWiFi.cs:10-13`). netdmd always receives 128x32.
- **Colour.** dmdext hands over RGB24 or RGB565 (DMDEXT `ZeDMDBase.cs:86-94`).
  libdmdutil colours 2-bit and 4-bit frames itself and hands over RGB24
  (LDU `src/devices/DeviceThreads.cpp:16-93`). libzedmd turns RGB24 into
  RGB565 by cutting the low bits (LZ `src/ZeDMD.cpp:883-893`).
- **Unchanged frames** are not sent (LZ `src/ZeDMD.cpp:922-936`).
- **Falling behind.** At 8 queued frames the host keeps only the newest
  frame as a "delayed" one and sends it complete when the queue is empty
  (LZ `src/ZeDMDComm.cpp:329-334`, `386-392`, `402-412`). Observed in the
  harness on 2026-12-23: on TCP this did not engage even with a slow
  display, because the operating system buffers the stream instead
  ([Pinball compatibility](pinball.md), "Open risks").
- **On open**, dmdext sends Brightness if one is configured, then
  ClearScreen (DMDEXT `ZeDMDWiFi.cs:33-41`, `ZeDMDBase.cs:54-62`).
  libdmdutil sends nothing until the first frame.

## Closing and reconnecting

Closing: the host queues ClearScreen, waits until it is sent, and closes the
connection (LZ `src/ZeDMD.cpp:103-108`). netdmd shows the black frame, then
releases the display when the connection closes. On UDP there is no close:
the display is released 5 s after the last datagram.

Reconnecting: **libzedmd never reconnects.** A failed TCP write is logged
and the connection object is kept (LZ `src/ZeDMDWiFi.cpp:626-633`). A new
handshake happens only when the host program opens the device again:
dmdext at the start of each game (DMDEXT `ZeDMDWiFi.cs:22-31`), libdmdutil
once per `FindDisplays` (LDU `src/DMD.cpp:892-908`). Observed in the harness
on 2026-12-23: after the device was restarted under a running sender, no
connection arrived on TCP; on UDP frames arrived again by themselves, with
zones that had not changed since the restart left black.

## Host library versions compared

| | libzedmd 0.9.0 (VPX 10.8.0 standalone) | libzedmd 0.12.0 (dmdext 3.0.0, libdmdutil 0.15.0, VPX 10.9) |
|---|---|---|
| Handshake | `GET /handshake` on port 80, fields 0 to 6 (`src/ZeDMDWiFi.cpp:53-69`) | the same, fields 0 to 19 |
| Transports | UDP and TCP, same keep-alive intervals (`src/ZeDMDWiFi.h:15-17`) | the same |
| Framing | `FRAME`, then `ZeDMD` commands (`src/ZeDMDComm.cpp:609-675`) | the same |
| Zones | RGB565 only, `0x05`, limit 1040 bytes | RGB565 by default; RGB888 `0x04` exists |
| Tested against netdmd | No. Source compared. | Yes (harness, 2026-12-23) |

The `/handshake` request and TCP arrived together in libzedmd 0.9.0
(commits `ce83aac`, 2025-01-24, and `f2ea137`, 2025-01-28). Hosts older than
that speak an earlier protocol netdmd does not implement. dmdext 2.3.1
(2025-02-14) is the first dmdext release with it: it bundles libzedmd 0.9.4
(DMDEXT commit `8729fd2`), and its release notes say "ZeDMD 5.1.4 or higher
is required … WiFi TCP as an alternative to UDP". dmdext 2.3.0 (2024-11-07)
predates it.

## Where the READMEs mislead

Against the source:

- The network transport does not use the 64-byte handshake of command
  `0x0c`. That is USB only. The network handshake is HTTP on port 80.
- The header is not 14 bytes per packet. `FRAME` (5 bytes) starts a message,
  and each command in it has a 9-byte header.
- The keep-alive interval is 3000 ms on USB and UDP, and 100 ms on TCP.
- Full-frame commands `0x07` and `0x08` are not part of the network
  protocol.
- "The device also serves a settings page": the page and the handshake are
  the same HTTP server on port 80.

## Not covered

- The USB and SPI transports beyond what is said above.
- ZeDMD HD (256x64). netdmd is 128x32 and says so in its handshake.
- libzedmd between 0.9.1 and 0.11.0, and the builds Batocera ships, were not
  read or run.
