# Simulator

The host build of netdmd. The sinks and the compositor are the code the board
runs; the simulator gives them real sockets on Linux and a panel made of a
terminal picture, PPM files, or nothing. It is where a protocol, the
compositor and a sender are tried end to end without the board.

Source: `src/sim/`. Senders and the smoke test: `tools/`. Environment: `sim`
in `platformio.ini`.

## Run it

```bash
pio run -e sim
.pio/build/sim/program
```

It listens, draws the display in the terminal and runs until Ctrl-C. Log
lines scroll above the picture; one caption line under it names the source
that owns the display and counts the frames shown.

The terminal needs 24-bit colour and UTF-8, and 128 columns by 18 lines. In a
smaller window the picture is cut to fit and the caption says so; in one of
fewer than 3 lines nothing is drawn.

```bash
# Beside a real display or dmdserver on this machine: every port 10000 higher.
.pio/build/sim/program --port-offset 10000

# No picture; every shown frame as a file; stop after 30 seconds.
.pio/build/sim/program --headless --dump out --duration 30

# Only the picture: log lines to a file.
.pio/build/sim/program 2>sim.log
```

## Options

| Option | Does |
|---|---|
| `--headless` | Draws nothing. Also chosen by itself when stdout is not a terminal. |
| `--dump DIR` | Writes each shown frame as a PPM file into `DIR`. Works with and without `--headless`. See [Dump](#dump). |
| `--bind ADDR` | IPv4 address to listen on, in numbers. Default `0.0.0.0`, every interface, as the board does. `127.0.0.1` keeps it to this machine. |
| `--port-offset N` | Adds `N` to every default port. May be negative. |
| `--port NAME=PORT` | Sets one listener's port, as given: the offset is not added. `0` lets the kernel pick a free port. May be repeated. `NAME` is the listener's name in the `listening` lines. A name no listener has is an error. |
| `--duration SECONDS` | Stops after this long with exit status 0. Fractions are accepted. Without it the simulator runs until SIGINT or SIGTERM. |
| `--quiet` | Prints warnings and errors only. |
| `--stream-timeout MS` | Silence after which `Stream` loses the display. Default 10000, from `config.h`. |
| `--pinball-timeout MS` | The same for `Pinball`. |
| `--clock-start MS` | The first value of `now_ms`. Default 0. `4294962296` puts the wrap at 2^32 five seconds into the run, which on the board comes after 49.7 days. |
| `--selftest` | Checks the socket glue against mock sinks and exits. See [Tests](#tests). |
| `--version`, `--help` | |

Options that take a value accept `--name value` and `--name=value`. Numbers
are plain decimals; `--duration` may have a fraction.

## Ports

| Listener | Transport | Default port | What |
|---|---|---|---|
| `raw` | UDP and TCP | 12288 | [The raw test port](#the-raw-test-port). A test aid, not a netdmd protocol. |

The DDP, DMDStream and pinball sinks have their own ports: `ddp` on UDP 4048,
`dmdstream` on TCP 6789, and `zedmd` on 3333. The ZeDMD handshake,
`zedmd-http`, belongs on TCP 80, which an ordinary user cannot open; its
default here is in `src/sim/wiring.cpp`, and a real pinball host needs
`--port zedmd-http=80`.

A listener's port is the one given with `--port NAME=PORT`, else its default
plus `--port-offset`. A port that cannot be bound stops the simulator at start
with exit status 1. A UDP port is never shared with another program.

Sockets are IPv4 only, and unicast only: a listener is not a member of a
multicast group.

### From another machine

The simulator listens on every interface unless `--bind` says otherwise, so a
sender on another machine sends to this machine's address.

Under WSL with `nat` networking (`wslinfo --networking-mode`), WSL has an
address of its own behind Windows. Stated, not tested: in
that mode a sender elsewhere on the LAN does not reach a port inside WSL
unless Windows forwards it, and `netsh interface portproxy` forwards TCP
only, so DDP from the Home Assistant host would not arrive. No sender on
another machine has been run against the simulator.

## Panels

### Terminal

Two pixel rows per text line, drawn with the upper-half-block character: the
top pixel is the foreground colour, the bottom pixel the background. 128
columns, 16 lines, one caption line. The picture is redrawn in place.

At most 30 redraws a second. When frames arrive faster, the newest is always
drawn and frames in between may not be. The dump, if on, still gets every
frame.

When stderr is the same terminal, log lines are printed above the picture and
the picture moves down a line. With stderr sent elsewhere the picture stands
alone.

A terminal that holds its output (Ctrl-S) holds the simulator with it, sockets
included, until it lets go (Ctrl-Q). Asked to stop meanwhile, the simulator
gives the terminal one second and then exits without drawing further.

### Headless

`--headless` draws nothing. The log on stderr still reports which source owns
the display (`display: idle`, `display: stream`, `display: pinball`,
`display: black`) each time that changes.

### Dump

`--dump DIR` writes into `DIR`, creating it if needed:

| File | Holds |
|---|---|
| `frame-NNNNNN-SOURCE.ppm` | One shown frame: `P6\n128 32\n255\n`, then the 12288 bytes of the `Frame` as they are. `NNNNNN` counts from 1. `SOURCE` is `idle`, `stream`, `pinball` or `black`. |
| `index.tsv` | One line per frame, tab-separated, with a header line: `seq`, `now_ms`, `source`, `file`. |

A frame file appears under its name only when it is complete, and its index
line is written after that, so both can be read while the simulator runs.

The simulator refuses to start on a directory that already holds a dump
(exit status 1). There is no limit on what is written: a frame is 12 KB, so a
sender at 30 frames a second fills 22 MB a minute. `*.ppm` and `/out/` are in
`.gitignore`.

Look at a frame with any image viewer, or turn it into a PNG:

```bash
convert out/frame-000002-stream.ppm -scale 600% frame.png
```

## Log and exit status

Everything the simulator prints goes to stderr; stdout carries only the
terminal picture.

```
netdmd sim 0.1.0-frame
listening udp 0.0.0.0:22288 raw
listening tcp 0.0.0.0:22288 raw
dumping frames to out
ready
display: idle
raw: datagrams from 127.0.0.1:44802
display: stream
raw: 127.0.0.1:46114 connected
raw: 127.0.0.1:46114 closed by the peer
frames shown: 6 (idle 2, stream 4, pinball 0, black 0)
raw udp 22288: datagrams 3, bytes 36864
raw tcp 22288: connections 1, refused 0, bytes 12288
```

- `listening PROTO ADDR:PORT NAME` once per listener, then `ready` when all
  of them are bound. `tools/sim_smoke.sh` reads these lines.
- A UDP peer is logged at its first datagram. A TCP connection is logged when
  it opens and when it ends, with who ended it: `closed by the peer`,
  `closed by the sink` (its `feed()` returned false), `refused by the sink`
  (the factory's `accept()` returned null).
- Lines starting `warning:` report something a sender or a sink did wrong.
  The simulator carries on.
- Lines starting `error:` report something the simulator could not do. An
  error stops it.

| Exit status | Means |
|---|---|
| 0 | Stopped by `--duration`, SIGINT or SIGTERM with no error. |
| 1 | A runtime error: a port could not be bound, the dump could not be written, the terminal went away, or a self-test check failed. |
| 2 | The command line was wrong. |

## Sending to it

Three senders in `tools/`, Python 3 standard library only (run on 3.10 and
3.12). Each needs `netdmd_frames.py` beside it. They exit with status 0 when
everything was sent, 1 on an error and 130 on Ctrl-C.

Options all three have:

| Option | Does |
|---|---|
| `--host HOST` | Where the display is. Default `127.0.0.1`. |
| `--port PORT` | Default: the protocol's port. |
| `--port-offset N` | Added to the default port. Give the simulator's `--port-offset`. |
| `--pattern bars` | Eight colour bars: white, yellow, cyan, green, magenta, red, blue, black. The default. |
| `--pattern moving` | An animation: diagonal rainbow stripes that shift a pixel a frame and a white bar that moves two. Repeats after 192 frames. |
| `--pattern noise` | Random pixels, the same for the same `--seed` (default 1). |
| `--image FILE` | A PNG or binary PPM (P6) file. It must have the frame's size unless `--fit` is given, which scales it to fit, proportions kept, centred on black. PNG with 16 bits a channel or interlacing is refused; transparency is blended onto black. |
| `--color RRGGBB` | One colour, in hex. |
| `--count N` | Frames to send. `0` is until Ctrl-C. Default 1, or 0 for `--pattern moving`. A still picture is sent `N` times over. |
| `--fps F` | Frames a second. Default 30. `0` is no pause. |
| `--record DIR` | Also writes every frame sent to `DIR` as `sent-NNNNNN.ppm`, numbered on from what is there. `sim_check.py frames` compares such a directory with a dump. |

A source that stops sending loses the display after its timeout (10 s), and a
TCP sender loses it when it disconnects. To keep a still picture up, send it
again and again: `--count 0 --fps 1`.

### `send_raw.py`

Sends to [the raw test port](#the-raw-test-port). Frames are 128x32.

```bash
tools/send_raw.py                                  # colour bars, once
tools/send_raw.py --pattern moving                 # until Ctrl-C
tools/send_raw.py --image logo.png --fit --count 0 --fps 1
tools/send_raw.py --tcp --pattern noise --count 20 --ack
```

| Option | Does |
|---|---|
| `--tcp` | One TCP connection for the run instead of one UDP datagram a frame. |
| `--chunk BYTES` | With `--tcp`: writes the stream in pieces of this size. |
| `--ack` | Waits for the simulator's `ok` after each frame and fails without it. With it, a frame has been shown by the time the next is sent. |
| `--timeout SECONDS` | How long `--ack` and connecting wait. Default 2. |

### `ddp_send.py`

Sends DDP to UDP 4048 with the packets of the reference sender
([Protocols](protocols.md)): 10-byte header,
flags `0x40`, push (`0x01`) on the last packet of a frame, sequence 1 to 15
running on across frames, data type `0x01`, destination `0x01`, at most 1440
data bytes a packet.

```bash
tools/ddp_send.py                                  # colour bars, 128x32, once
tools/ddp_send.py --pattern moving                 # until Ctrl-C
tools/ddp_send.py --width 64 --image face.png      # a 64x32 frame
tools/ddp_send.py --pattern moving --rows 8:16     # only rows 8 to 15 move
```

| Option | Does |
|---|---|
| `--width W`, `--height H` | The frame's size. Default 128x32. `--width 64` gives 6144-byte frames. Byte offsets in the packets count within a frame of this size. |
| `--rows FIRST:END` | The first frame is sent whole. Every later frame is sent only as rows `FIRST` up to but not including `END`, at their byte offset, push on the last packet. |

`--record` writes the sender's own picture of the receiver's buffer, `W` by
`H`: the last whole frame with the bands sent since laid over it.

### `dmdstream_send.py`

Sends DMDStream to TCP 6789: for each frame the 25-byte little-endian header
of [Protocols](protocols.md) and the payload. One connection for the run.

```bash
tools/dmdstream_send.py --hold 5                   # colour bars for 5 seconds
tools/dmdstream_send.py --pattern moving           # until Ctrl-C
tools/dmdstream_send.py --image logo.png --fit --buffered
```

| Option | Does |
|---|---|
| `--mode rgb24` | Payload of R, G, B bytes (mode 2). The default. |
| `--mode rgb565` | Payload of one little-endian 16-bit word a pixel (mode 3). `--record` then writes what 5-6-5 keeps, widened to 8 bits by repeating the top bits. |
| `--width W`, `--height H` | Default 128x32. |
| `--buffered` | Sets the buffered byte: the frame stays after the connection closes. |
| `--disconnect-others` | Sets the disconnectOthers byte. |
| `--chunk BYTES` | Writes the stream in pieces of this size. |
| `--hold SECONDS` | Keeps the connection open this long after the last frame. Default 0: without `--buffered` the picture goes when the sender exits. |
| `--timeout SECONDS` | How long connecting and sending may take. Default 2. |

## The raw test port

A test aid built into the simulator (`src/sim/raw_sink.h`). It is not a
netdmd protocol and the board does not have it. It exists so that the
sockets, the compositor and the panels can be tested with no protocol sink
involved. 12288 bytes are one 128x32 frame, R, G, B per pixel, row by row,
submitted as `Source::Stream`.

| Transport | Rule |
|---|---|
| UDP 12288 | One datagram of exactly 12288 bytes is one frame, answered `ok\n`. A datagram of any other length is not shown and is answered `bad length N, want 12288\n`. |
| TCP 12288 | The stream is cut every 12288 bytes; each complete frame is answered `ok\n`. An incomplete frame at the end is dropped. When the last raw connection closes and a frame had come over TCP, `Stream` is released and the display falls back at once. Two connections at a time; a third is refused. |

The answer is written after the frame was submitted, so a sender that waits
for it knows the frame has been shown.

## Registering a sink

Everything that connects a sink or the idle renderer to the simulator is in
one function, `wire()` in `src/sim/wiring.cpp`. Nothing else under `src/sim`
and nothing in `platformio.ini` changes: PlatformIO finds a library under
`lib/` from the `#include`.

A sink is one static object (it holds a 12 KB `Frame`) and a line for each
thing it needs. `display` is the `FrameTarget` it submits to:

| Call | Does |
|---|---|
| `w.udp(name, default port, sink)` | Listens on UDP and hands each datagram to the `DatagramSink`. |
| `w.tcp(name, default port, factory)` | Listens on TCP and asks the `StreamSinkFactory` for a sink per connection. |
| `w.poll(function)` | Calls the function from the main loop with `now_ms`, at least every 5 ms: an idle renderer's tick, a sink's `poll()`. |

```cpp
#include <ctime>

#include "netdmd/idle.h"
#include "netdmd/sink_ddp.h"
#include "netdmd/sink_dmdstream.h"
#include "netdmd/sink_zedmd.h"

void wire(Wiring& w, netdmd::FrameTarget& display) {
  static netdmd::DdpSink ddp(display);
  w.udp("ddp", netdmd::config::kDdpPort, ddp);

  static netdmd::DmdStreamServer dmdstream(display);
  w.tcp("dmdstream", netdmd::config::kDmdStreamPort, dmdstream);

  static netdmd::zedmd::Device zedmd(display);
  w.tcp("zedmd-http", 80, zedmd.http());
  w.tcp("zedmd", netdmd::config::kZeDmdPort, zedmd.stream());
  w.udp("zedmd", netdmd::config::kZeDmdPort, zedmd.datagrams());
  w.poll([](std::uint32_t now_ms) { zedmd.poll(now_ms); });

  static netdmd::idle::SyncedClock wall;
  static netdmd::idle::Renderer renderer(wall);
  static netdmd::idle::Feed idle(renderer, display);
  w.poll([](std::uint32_t now_ms) {
    if (!wall.isSet()) wall.set(std::time(nullptr), now_ms);
    idle.tick(now_ms);
  });
}
```

`src/sim/wiring.cpp` is what is really wired; this is its shape.

- The name is what `--port NAME=PORT`, the log lines and the exit summary
  use. `tools/sim_smoke.sh` runs its DDP part when a UDP listener is named
  `ddp` and its DMDStream part when a TCP listener is named `dmdstream`.
- A lambda reaches a static object without capturing it, so a sink's object,
  its listeners and its periodic call stay together.
- `w.udp()` and `w.tcp()` return the port the listener got, or 0. A sink that
  announces its own port needs it: the ZeDMD handshake names the stream port,
  which under `--port-offset` is not 3333.
- A sink that takes settings is constructed with them here. The DDP sink
  shows 64-wide frames in the centre when built
  with `canvas_width = 64` ([Protocols](protocols.md)); the smoke test then
  wants `DDP_WIDTH=64`. The simulator has no command-line option for sink
  settings.
- A listener whose default port is below 1024 stops a plain start for an
  ordinary user: `cannot listen on tcp 0.0.0.0:80 (zedmd-http): Permission
  denied`. Start with `--port-offset`, or move that one listener with
  `--port zedmd-http=8080`. A pinball host fetches the handshake from port
  80 and nowhere else ([Pinball compatibility](pinball.md)), so trying one
  against the simulator needs the real port. Stated, not tested:
  `sudo setcap cap_net_bind_service=+ep .pio/build/sim/program` gives the
  program that right until the next build.
- A port that cannot be bound is reported and stops the simulator; `wire()`
  checks nothing.
- Not possible yet: the Home Assistant module's mDNS responder needs a UDP
  socket that is a member of group 224.0.0.251 and a writer to that group
  ([Home Assistant](home-assistant.md)). `w.udp()` listens on the port's
  own address only. Its ESPHome server is an ordinary `w.tcp()` listener
  with a `w.poll()`, once there is an `ha::Device` for the simulator.

### What a sink is given

The simulator's socket code (`src/sim/event_loop.h`) feeds the interfaces of
`netdmd/io.h`:

| Interface | The simulator |
|---|---|
| `DatagramSink::datagram` | One call per datagram, whole, up to 65507 bytes, an empty datagram included. `reply` is never null. It answers the datagram's sender from the port the datagram came to, and works during the call only: used later it refuses, returns false and logs a warning once. |
| `StreamSinkFactory::accept` | Once per connection. The `ByteWriter` works already inside `accept()` and until `closed()` returns. A null return refuses the connection: it is ended in order, as below, and has no sink. |
| `StreamSink::feed` | The bytes in arrival order, in pieces of up to 64 KB as the kernel hands them over. A false return closes the connection. |
| `StreamSink::closed` | Exactly once per accepted connection: when the peer closes or resets, when `feed()` returned false, or when the simulator stops. Never for a connection `accept()` refused. No `feed()` follows it. |
| `ByteWriter::write` (TCP) | All or nothing. Bytes the kernel does not take at once are queued, up to 1 MiB per connection; beyond that `write()` returns false and queues nothing. After a send has failed (the peer reset) every `write()` returns false, and the sink is still fed whatever arrived before the reset. |
| Closing from this side | After a false from `feed()` or a null from `accept()`, what was written is delivered first, then the simulator's end of the stream is sent, and what the peer still sends is read and dropped until the peer closes too. A peer that closes within 2 s sees an orderly end with every reply; one that is still sending then is reset. |
| `now_ms` | From a monotonic clock, read immediately before each call, starting at `--clock-start` and wrapping at 2^32. |

Everything runs on one thread. Sockets are non-blocking, and one `poll()`
serves them all.

## What the simulator does not model

- **Panel timing.** There is no scan, no refresh rate, no bit planes, so no
  flicker, tearing or ghosting. A frame is on show the moment the compositor
  picks it.
- **Brightness and gamma.** `Panel::setBrightness` is accepted and not
  applied. The picture and the dump are the bytes of the `Frame`.
- **Colour order.** Bytes are shown as R, G, B. A panel whose colour lines
  are wired in another order looks the same here.
- **The HUB75 driver.** `lib/hub75` is not part of the simulator: packing,
  row addressing and panel chaining are not exercised.
- **Dropped frames.** Every frame the compositor picks is shown and dumped,
  in order, because the simulator asks the compositor after every `submit()`
  and `release()`. The board polls from its main loop and shows the newest of
  a burst.
- **The board's network.** Host sockets have large buffers and loopback does
  not lose or reorder: LwIP's memory, window and connection limits, and
  Ethernet link changes, are not modelled. A reply queue of 1 MiB is far more
  than the board has.
- **The board's limits.** No RAM or stack limit, no CPU budget. A `Frame` on
  the stack or a use of the heap goes unnoticed here.
- **Time.** `now_ms` advances with the host's monotonic clock. Nothing can
  slow it, stop it or step it.
- **Idle content.** Until the idle renderer is wired in, idle is a fixed
  pattern.

## Tests

One command:

```bash
tools/sim_smoke.sh
```

It builds the simulator (`pio run -e sim`), then, on loopback at a random
port offset between 10000 and 19999:

1. Runs `program --selftest`: 138 checks of the socket code against mock
   sinks over loopback sockets, covering every row of
   [What a sink is given](#what-a-sink-is-given).
2. Starts the simulator headless with a dump directory, a stream timeout of
   1 s and `now_ms` starting 3 s before its wrap.
3. Sends frames with `send_raw.py --record` over UDP and TCP (moving, bars,
   noise; acknowledged and not; paced and in a burst; whole and in 1000-byte
   pieces) and compares the dump with the record, byte for byte, with
   `sim_check.py frames`: every frame sent was shown, in order, unchanged,
   with nothing between them. The first 80 frames span the wrap of `now_ms`.
4. Checks that the display falls back to idle after the stream timeout, and
   at once when a TCP sender disconnects.
5. Checks that a datagram of the wrong length is refused and not shown, that
   a third raw TCP connection is refused, and that a TCP connection that
   sends no frame leaves a UDP stream on show.
6. If the simulator has a listener named `ddp`: sends 8 whole frames and a
   run of row bands with `ddp_send.py`, as wide as `DDP_WIDTH` says, and
   compares. If it has one named
   `dmdstream`: sends 8 frames in 777-byte pieces with `dmdstream_send.py`
   and compares. Otherwise prints `SKIPPED` for that part.
7. Stops the simulator and checks exit status 0 and that as many stream
   frames were shown as were sent.
8. Checks the exit status for a bad command line (2: an unknown option, an
   unknown listener name, a `--bind` that is not an address, a port offset
   out of range, a number that is not decimal), for a dump directory in use,
   a port in use and a dump that fails mid-run (1), and for `--duration` (0),
   and that a simulator without its ports never says `ready`.
9. Runs the simulator on a pseudo-terminal (140x40 with and without
   `--quiet`, 128x20, 100x12) and replays what it wrote on a model of the
   terminal: after each of four frames the screen holds one picture with
   every cell the right colours, the caption under it and the log lines above
   it. Then on a pseudo-terminal that nobody reads: the simulator must still
   stop on SIGTERM.

It ends with `sim_smoke: PASS` and exit status 0, or `sim_smoke: FAIL in:`
the step, the last lines of the simulator's log, and exit status 1. On
failure the work directory (log, dump, records) is kept and its path printed.
A run takes about 15 seconds.

| Setting | Does |
|---|---|
| `NETDMD_SIM=/path/program` | Tests that program and does not build. |
| `KEEP=1` | Keeps the work directory after a pass. |
| `TMPDIR` | Where the work directory is made. Default `/tmp`. |
| `DDP_WIDTH=64` | The width of the canvas the DDP sink was wired with. Default 128. The DDP part sends frames of that width and expects them on black. |
| `DDP_ALIGN=left` | Where that canvas sits on the display: `left`, `centre` or `right`. Default `centre`, the sink's default. |

`tools/sim_check.py` holds the comparisons and is usable by hand:

```bash
tools/sim_check.py count DUMP                      # frames in a dump so far
tools/sim_check.py frames DUMP --expect RECORDED   # shown as sent?
tools/sim_check.py fallback DUMP --max-ms 500      # left the stream in time?
tools/sim_check.py terminal .pio/build/sim/program --port-offset 15000
```

### Verified on 2026-12-23

Under WSL2 (g++ 11.4.0, PlatformIO 6.1.19), before the sinks were wired in:

- `pio run -e sim -v` from a clean build directory: 10 compilations with
  `-Wall -Wextra`, no warning.
- `tools/sim_smoke.sh`: PASS, 164 frames sent and shown, DDP and DMDStream
  parts skipped. The same with Python 3.10.
- `pio test -e native`: 307 test cases pass (none of them the simulator's:
  its checks are `--selftest` and the smoke test).
- The tests were themselves tested: 37 deliberate faults were put into the
  simulator one at a time (a second `closed()`, a false from `feed()`
  ignored, replies out of order, a datagram cut short, a socket closed with
  bytes unread, cursor movement off by one, a line cleared at the window's
  edge, red and blue swapped, one wrong byte in a frame, `--clock-start`
  ignored, and others). The self-test or the smoke test failed for every
  one of them.
- Trial with the sinks as merged, in a copy of the tree: the DDP sink, the DMDStream server, the ZeDMD device
  and the idle renderer were attached with exactly the `wire()` under
  [Registering a sink](#registering-a-sink). It built with no warning and no
  change to `platformio.ini`, and `tools/sim_smoke.sh` passed with nothing
  skipped: 186 frames, DDP whole frames, DDP row bands and DMDStream
  included. By hand against that build: `curl
  http://127.0.0.1:15080/handshake` (offset 15000) got the ZeDMD handshake
  whole, `128|32|6.1.4|0|TCP|3333|...`, and the log said `closed by the
  sink`; a plain start without an offset stopped on port 80 as described.
  No pinball host was run against it.
- The same with the DDP sink built for 64-wide frames
  (`canvas_width = 64`): `DDP_WIDTH=64 tools/sim_smoke.sh` passed, and
  `ddp_send.py --width 64 --pattern bars` came out as eight bars in the
  middle 64 columns, black on both sides.
- By hand against the same build: `dmdstream_send.py --mode rgb565` frames
  were shown as `--record` wrote them; a `--buffered` frame stayed after the
  sender left, and one without it gave way to idle.
- `ddp_send.py` against the reference sender: 102 datagrams in four cases
  (whole 64x32 frames, whole 128x32 frames, a frame followed by row bands at
  both widths), all identical.
- The PNG reader of the senders against Pillow 9.0.1: 173 files (grey,
  palette, RGB, with and without alpha, 1 to 8 bits), the same pixels.

Not done:

- `dmdstream_send.py` was not run against libdmdutil's `dmdserver`.
- No sender on another machine was run against the simulator.
- The terminal picture was checked by replaying the escape sequences on a
  model of a terminal, not by eye in a terminal window.
- The pause after `accept()` fails for want of file descriptors has no test.
