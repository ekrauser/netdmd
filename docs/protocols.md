# Protocols

What netdmd accepts: DDP and DMDStream. The pinball protocol has its own pages:
[Pinball compatibility](pinball.md) and [ZeDMD protocol notes](zedmd.md).

| Protocol | Transport | Source | Code | For |
|---|---|---|---|---|
| DDP | UDP 4048 | Stream | `lib/sink_ddp` | WLED-style senders |
| DMDStream | TCP 6789 | Stream | `lib/sink_dmdstream` | Anything written against libdmdutil's `dmdserver` |
| Pinball | see [Pinball compatibility](pinball.md) | Pinball | | Stock virtual-pinball software |

Both sinks are in the board firmware and in the simulator. DDP works
on the display. DMDStream has not been tried on the board with a real sender.
[Checks](#checks) lists what was run.

## DDP

Spec: <https://www.3waylabs.com/ddp/> (read 2026-12-23, "Last update
2022-09-05").

- 10-byte header, then data. Multi-byte fields are big-endian.
- Byte 0, flags: version in bits 6 to 7 (version 1 is `0x40`), timecode
  `0x10`, storage `0x08`, reply `0x04`, query `0x02`, push `0x01`.
- Byte 1: sequence number in the low nibble, 1 to 15, 0 means unused.
- Byte 2: data type, bits `C R TTT SSS`: customer-defined, reserved, type
  (`000` undefined, `001` RGB, `010` HSL, `011` RGBW, `100` greyscale), bits
  per element (`3` is 8 bits). RGB with 8 bits is `0x0B`.
- Byte 3: destination ID. 1 is the default output, 255 is all devices, 246,
  250 and 251 are JSON control, config and status, 254 is DMX.
- Bytes 4 to 7: data offset in bytes. Bytes 8 to 9: data length in bytes.
- With the timecode flag, 4 more header bytes follow and data starts at
  byte 14.
- At most 1440 data bytes per packet. Push on a packet means "show the buffer
  now". The buffer is not cleared between packets, and packets may arrive in
  any order. A push packet may carry no data.

**The reference sender** of these pages is a renderer for a 64x32 panel, which
is not public. `tools/ddp_send.py` sends the same packets, compared byte for
byte on 2026-12-23, and so does the [weather face](weather-face.md), whole
frames only. What it does:

- Header `struct.pack('!BBBBIH', flags, seq, 0x01, 0x01, offset, length)`:
  data type byte `0x01`, destination `0x01`. Sequence rolls 1 to 15.
- Splits a frame into 1440-byte packets and sets push on the last.
- Also sends bands of rows alone (`send_rows`), addressed by byte offset, with
  push on the last packet of the band. Pixels outside the band keep their
  value.
- Frames are 128x32, or 64x32 (6144 bytes: four packets of 1440 and one of
  384).

### The DDP sink

`netdmd::DdpSink` (`lib/sink_ddp/include/netdmd/sink_ddp.h`) is a
`DatagramSink`. It keeps a working frame, starting black. Each accepted
packet's data is written into it at the packet's byte offset. A packet with
the push flag submits the working frame as `Source::Stream`. A zero-length
push submits it unchanged.

It accepts the reference sender unchanged. The unit tests build that sender's
packets (`referenceSend` in `test/test_sink_ddp/test_sink_ddp.cpp`) for a
whole frame and for a row band.

A packet is checked in this order. The first check that fails drops the whole
packet: nothing is written and its push is not honoured.

| Check | Dropped when | Counter |
|---|---|---|
| Size | shorter than 10 bytes, or shorter than 14 with the timecode flag | `dropped_short` |
| Version | the version bits are not 1 | `dropped_version` |
| Reply flag | set (a packet from another display) | `dropped_reply` |
| Query flag | set (a read request, including the discovery broadcast) | `dropped_query` |
| Storage flag | set (the data names a file, it is not pixels) | `dropped_storage` |
| Destination | not 1 and not 255 | `dropped_destination` |
| Data type | customer bit set, or type bits not `000` or `001` | `dropped_type` |

The data type rule accepts `0x01` (the reference sender, and the value in the
specification's own sample code), `0x0B` (RGB 8-bit by the letter of the
specification, and what WLED sends), `0x00` (undefined) and any other value
whose type bits say RGB or nothing. It drops RGBW (`0x1B`, what WLED sends for
RGBW), HSL and greyscale. The size bits are not looked at, because `0x01` has
them wrong. Every accepted packet is treated as 3 bytes per pixel, R G B.
WLED's values: `wled00/src/dependencies/e131/ESPAsyncE131.h` lines 65 to 68
at commit `640e56db55` (2026-12-22), which also calls `0x01` "legacy RGB 8bit
definition".

Then, for an accepted packet:

- **Length.** The data used is the length field or the bytes that came after
  the header, whichever is smaller. A length field larger than the datagram
  counts in `truncated`. Bytes beyond the length field are ignored.
- **Clipping.** Data is written only inside the sender's canvas. A packet that
  starts inside and runs past the end is cut there. A packet that starts at
  or after the end writes nothing. Either way it counts in `clipped`, with the
  discarded bytes in `clipped_bytes`. The offset is compared before it is
  added to anything, so no offset or length can wrap or write out of bounds.
- **Push.** Honoured after the data is written, also on a truncated or clipped
  packet.

### Canvas width and placement

The sender cannot signal its frame size, so it is a setting,
`DdpSink::Config`:

| Field | Default | Meaning |
|---|---|---|
| `canvas_width` | 128 | Width in pixels of the image the sender addresses, 1 to 128. A value outside that range is taken as 128. |
| `align` | `Centre` | Where a canvas narrower than 128 sits: `Left` (column 0), `Centre`, `Right`. With an odd number of spare columns, `Centre` puts the extra one on the right. |

Offsets are byte offsets into a `canvas_width` x 32 RGB image, which is how
the reference sender computes them (`y0 * width * 3`). The canvas is always
32 rows. Columns outside the canvas stay black. Nothing is scaled.

**For a sender of 64x32 frames, set `canvas_width = 64`.** Centred, its picture is
on columns 32 to 95. With the default of 128 its 6144 bytes land as 16 rows of
128: two of its rows side by side on each display row. That default is the
one this page gave before the setting existed ("offsets address the 128-wide
buffer as sent, nothing is scaled") and it is correct for a sender that
renders 128x32.

`setConfig()` changes the geometry at run time and blanks the working frame.

The board uses the default. Doubling a 64-wide canvas is not implemented.

### DDP limits and deviations

- **No push, no picture.** A sender that never sets the push flag shows
  nothing: `packets` rises and `frames` stays 0. WLED shows data as it arrives
  until it has seen a first push (`wled00/e131.cpp` lines 92 and 93 at the
  commit above); netdmd hands over complete frames only
  ([Architecture](architecture.md)).
- **A push packet that arrives before the data of its frame** shows the frame
  without that data. The data appears with the next push. This is the
  protocol: UDP can reorder, and push is the only frame boundary.
- **The timecode is skipped, not used.** Push shows the frame at once. The
  specification makes timecode support optional.
- **Nothing is ever sent.** Queries get no reply, so netdmd does not appear
  in DDP discovery (xLights and others find displays by a status query). The
  specification asks a display that cannot be read to reply with an empty
  packet; netdmd stays silent instead. Senders are pointed at its address.
- **Storage, JSON control, config, status and DMX packets are dropped.**
- **The 1440-byte packet limit is not enforced.** Any datagram size is taken.
- **The working frame is never cleared by time.** After a pause of any length
  a row band still lands on the last picture. On the board that is the last
  picture of any stream, DMDStream's included: the sink draws into the
  compositor's frame. A sender covers it itself: blank once before relying on
  bands.
- **A half-drawn frame can be seen once**, on the board, when a pinball host
  leaves while a frame is arriving. The next push replaces it.
- **One working frame for all senders.** The sink is not told who sent a
  datagram. Two senders at once draw over each other.
- **The sink never calls `release`.** When the sender stops, the display falls
  back after the compositor's stream timeout (10 s).
- **Sequence numbers are counted, not acted on.** A repeated packet is written
  again, which changes nothing, and a repeated push shows the same frame
  again.

### DDP counters

`DdpSink::stats()` returns them. They count since construction or
`resetStats()` and wrap at 2^32.

| Counter | Counts |
|---|---|
| `packets` | Datagrams handed in, good or bad |
| `frames` | Frames submitted |
| `dropped_short`, `dropped_version`, `dropped_reply`, `dropped_query`, `dropped_storage`, `dropped_destination`, `dropped_type` | Whole packets dropped, by the table above |
| `truncated` | Packets with fewer data bytes than their length field |
| `clipped`, `clipped_bytes` | Packets with data outside the canvas, and how many bytes |
| `sequence_jumps` | Accepted packets whose sequence number was not the previous one plus one (15 is followed by 1, 0 is not looked at): packets lost, reordered or repeated on the way, or two senders at once |

With whole frames from the reference sender, `packets` rises by five for each
one of `frames`, and every other counter stays where it is.

## DMDStream

Spec: the `dmdserver` section of the libdmdutil README,
<https://github.com/vpinball/libdmdutil> (read 2026-12-23), and the server's
source at tag v0.15.0 (commit `120d0ca`). libdmdutil is GPL-3.0-or-later: the
source was read, nothing was copied, and the lines that settle a point are
cited below.

- Raw TCP. Each frame is a header, then a payload. The server sends nothing.
- Header, 25 bytes, packed: `"DMDStream"` and a zero byte (10 bytes), version
  `1` (1 byte), mode (int32), width (uint16), height (uint16), buffered
  (1 byte), disconnectOthers (1 byte), payload length (uint32).
- Mode 2 is RGB24: three bytes per pixel, R G B, row by row. Mode 3 is RGB565,
  one uint16 per pixel. Mode 1 is libdmdutil's internal update structure and is
  not for general clients. Its header has width, height and length zero and is
  followed by a paths header and the structure.
- The payload length is redundant: width x height x 3 for mode 2, x 2 for
  mode 3.
- `buffered = 1`: the frame is also kept, and shown instead of black when a
  client disconnects.
- `disconnectOthers = 1`: the most recent client disconnects all others.
- "`dmdserver` accepts muliple connections in parallel, but the last
  connection 'wins'." Paused connections are still read; their frames are
  dropped. When the last one disconnects, the newest of the others is shown
  again.

### Byte order: two versions on the wire

The multi-byte header fields and the RGB565 pixels have had two byte orders.

| libdmdutil | Header fields and RGB565 pixels | Evidence |
|---|---|---|
| up to 0.9.1 | the sender's own order, little-endian on x86 and ARM | The header struct and the RGB565 buffer are used as they come off the socket, with the comment that the server only listens on localhost: `src/dmdServer.cpp` lines 91 to 100 and 164 to 172 at v0.9.1. |
| 0.10.0 and later | network order, big-endian | Commit `1d7c00d` (2025-08-25, PR #83). `StreamHeader::convertToHostByteOrder` uses `ntohl` and `ntohs` (`src/DMD.cpp` lines 174 to 181 at v0.15.0), the server calls it on every header (`src/DMDServer.cpp` line 165) and swaps every RGB565 pixel with `ntohs` (lines 238 to 243). libdmdutil's own client converts before sending (`src/DMD.cpp` lines 696 to 699). |

The README still shows the old order: its 4x2 example sends mode 2 as
`02 00 00 00`, and its text says to swap "if your system is big endian". By
the source, a 0.15.0 server reads that example's mode as `0x02000000` and
takes the "other modes aren't supported" branch (`src/DMDServer.cpp` lines 284
to 286).

This page said before: "Checked on 2026-12-23 against `dmdserver.exe` 0.15.0:
a client sending this header with mode 2 was accepted and its frame queued",
with the header described as little-endian. That does not agree with the
v0.15.0 source. It is unresolved: `dmdserver` was not run,
because it looks for displays on USB and a PIN2DMD board is one. To settle
it, send the README example and its big-endian twin to `dmdserver -v` with the
board unplugged and read which one logs a frame.

netdmd does not depend on the answer. It accepts both orders
([next section](#the-dmdstream-sink)).

### The DMDStream sink

`netdmd::DmdStreamServer` (`lib/sink_dmdstream/include/netdmd/sink_dmdstream.h`)
is the `StreamSinkFactory` for the port. `accept()` hands out one connection
object per peer from a pool of 4. A fifth peer is refused (`accept()` returns
null) until one of the four is closed.

**Byte order is detected per header.** Modes are small numbers, so three of
the four mode bytes are zero, and which three says where the low byte is:
`0m 00 00 00` is little-endian, `00 00 00 0m` is big-endian. Width, height,
length and RGB565 pixels are then read in that order. The README example and
its big-endian twin both parse; the length check below catches a header that
mixes the two.

**Header checks.** Any failure closes the connection (`feed()` returns false
and keeps returning false until the transport calls `closed()`).

| Check | Closed when | Counter |
|---|---|---|
| Magic | a byte of `"DMDStream\0"` is wrong. Checked as each byte arrives, so an HTTP or TLS client is closed at its first byte. | `closed_bad_magic` |
| Version | byte 10 is not 1. Checked when it arrives. | `closed_bad_version` |
| Mode 1 | in either byte order. Its payload cannot be skipped: the length field is zero and other structures follow. | `closed_mode_data` |
| Mode | anything but 1, 2, 3 | `closed_bad_mode` |
| Length | not width x height x 3 (mode 2) or x 2 (mode 3), computed in 64 bits | `closed_bad_length` |

**Sizes.**

| Size | Shown as |
|---|---|
| 128x32 | As sent. |
| 256x64 | Halved with a box filter: each pixel is the mean of a 2x2 block, per channel, rounded to nearest with halves up: `(a + b + c + d + 2) / 4`. |
| 128x16 | Centred vertically on rows 8 to 23. Rows 0 to 7 and 24 to 31 are black. |
| anything else | The payload is read and dropped, the connection stays open and in sync. Counted in `frames_dropped_size`. This includes the README's 4x2 example, 0x0, and a size such as 32x128 that has the byte count of 128x32. |

**RGB565** is widened by repeating the top bits: `r = r5 << 3 | r5 >> 2`,
`g = g6 << 2 | g6 >> 4`, `b = b5 << 3 | b5 >> 2`, so `0xFFFF` is 255, 255,
255.

**Chunking.** Bytes may arrive in any pieces. The tests feed whole streams one
byte at a time, in pieces of 1 to 97 bytes, and several frames in one buffer.

**Which connection is shown.** The most recently accepted connection that has
sent a valid header. The others are paused: their headers are still checked
and their payloads read, and their complete frames count in
`frames_dropped_paused`. When the shown connection closes, the newest of the
others is shown from its next whole frame. A connection that loses the display
part-way through a frame, or gets it back part-way through one, does not show
that frame.

**`disconnectOthers`.** When the shown connection sends a header with it set,
every connection accepted before it is closed (`closed_by_other`). Set by a
paused connection it does nothing at that moment, as in `dmdserver`
(`src/DMDServer.cpp` lines 173 to 181). It acts on the header alone, also when
that frame's size is one that is dropped.

**Release.** `FrameTarget::release(Source::Stream)` is called when a
connection ends and no connection that has sent a header is left, if DMDStream
has shown a frame since its last release and the last frame shown did not have
`buffered` set. It is not called while another connection remains, and not for
a peer that connected and never showed a frame. A connection ends when the
transport calls `closed()`, or at the moment netdmd asks for it to be closed.

**`buffered`: decided 2026-12-23.** A frame with `buffered` set outlives its
connection by at most the compositor's stream timeout. When the last
connection closes and the last frame shown was buffered, the sink does not
release, so the frame stays until the stream timeout (10 s,
`config::kStreamTimeoutMs`), counted from when that frame was shown. Then the
idle content returns. Any non-zero value counts as set.

- This serves the client `buffered` exists for: connect, send one picture,
  disconnect. Without it that picture would be released in the same
  millisecond.
- No copy is kept. `dmdserver` shows its buffered frame again, forever,
  whenever a later client leaves (`src/DMDServer.cpp` lines 299 to 308). netdmd
  has idle content for that and holds no second frame.

### DMDStream limits and deviations

| Topic | `dmdserver` 0.15.0 | netdmd |
|---|---|---|
| Byte order | Network order only | Either, detected per header |
| Mode 1 | Its main input | Refused: connection closed |
| Bad magic or version | Logged, connection kept, next 25 bytes read as a header (`src/DMDServer.cpp` lines 166 and 289 to 292) | Connection closed |
| Length that does not fit size and mode | Not compared with the size | Connection closed |
| Sizes | Any up to 256x64 (`include/DMDUtil/DMDServer.h` lines 11 and 12) | 128x32, 256x64, 128x16. Others read and dropped. |
| Who is shown | The most recently accepted connection, from the moment it connects (line 115) | The most recently accepted connection that has sent a valid header. A port probe or a peer speaking another protocol never pauses the stream. |
| Shown client disconnects, others remain | Black, or the buffered frame, until another client sends | The last frame stays until the resumed connection's next frame, or the stream timeout |
| Last client disconnects | Black, or the buffered frame, with no time limit | Released to the idle content at once. A buffered last frame stays up to the stream timeout. |
| A frame with nothing after it | Shown until replaced | Shown until the stream timeout (10 s), connected or not. A client holds the display by sending at least one frame per timeout. This is the compositor's rule ([Architecture](architecture.md)). |
| `disconnectOthers` | Other clients are closed at once, whether or not they send (each has its own thread, lines 132 to 155) | An older connection is marked and closed the next time it sends. See below. |
| Connections | No fixed limit | 4 |

- **A silent connection that was told to close keeps its slot.** A sink can
  ask for its connection to be closed only by returning false from `feed()`
  (`io.h`). A connection closed by `disconnectOthers` that never sends again is
  shown nothing and counts as gone for every rule above, but its pool slot is
  free only when the peer or the transport closes it. Four such peers fill the
  pool. A transport-side idle timeout would bound this.
- **DDP and DMDStream share `Source::Stream`.** The compositor keeps one frame
  per source. If both send, the display alternates between them, and a
  DMDStream release also drops the DDP frame until DDP's next push.
- **One working frame for the whole server.** Only the shown connection
  decodes; that is why a paused connection has nothing to show the moment it
  resumes.
- **Not thread-safe.** `accept()`, `feed()` and `closed()` are called from one
  loop.
- A payload length up to 2^32 - 1 is skipped without a cap when its size is
  not shown. It costs no memory.

### DMDStream counters

`DmdStreamServer::stats()` returns them. They count since construction or
`resetStats()` and wrap at 2^32. `connections()` gives the slots in use now.

| Counter | Counts |
|---|---|
| `accepted` | Connections given a slot |
| `refused_full` | Connections refused because all 4 slots were taken |
| `frames_shown` | Frames submitted |
| `frames_dropped_size` | Whole frames read and dropped: size not one of the three |
| `frames_dropped_paused` | Whole frames of an accepted size not shown: the connection was paused for all or part of the frame |
| `frames_cut` | Connections that ended inside a payload |
| `closed_bad_magic`, `closed_bad_version`, `closed_mode_data`, `closed_bad_mode`, `closed_bad_length` | Connections closed by netdmd, by the header checks above |
| `closed_by_other` | Connections closed by a newer connection's `disconnectOthers` |

`closed_mode_data` rising means a libdmdutil program (Visual Pinball
standalone, PPUC) is pointed at this port. That is the pinball path, not this
one.

## Using the sinks

For whoever wires them into the board firmware and the simulator.

```cpp
#include "netdmd/sink_ddp.h"
#include "netdmd/sink_dmdstream.h"

static netdmd::Compositor compositor;

static netdmd::DdpSink::Config ddpConfig() {
  netdmd::DdpSink::Config c;
  c.canvas_width = 64;  // a 64x32 sender
  c.align = netdmd::DdpSink::Align::Centre;
  return c;
}
static netdmd::DdpSink ddp(compositor, ddpConfig());
static netdmd::DmdStreamServer dmdstream(compositor);

// UDP 4048: one call per datagram.
ddp.datagram(buf, len, nullptr, now_ms);

// TCP 6789: one sink per connection.
netdmd::StreamSink* s = dmdstream.accept(writer, now_ms);  // null: refuse
if (s && !s->feed(buf, len, now_ms)) { /* close the socket */ }
s->closed(now_ms);  // exactly once, when the socket is gone
```

- Both objects hold a `Frame` and must be static or members of a long-lived
  object, never on the stack. Measured for the board (arm-none-eabi-g++
  12.3.1, 2026-12-23): `sizeof(DdpSink)` is 12372 bytes,
  `sizeof(DmdStreamServer)` is 13380 bytes. Code: about 0.6 KB and 1.8 KB of
  flash.
- No heap, no Arduino or STM32 headers, no clock: time comes in as `now_ms`.
- `closed()` must be called once for every connection `accept()` returned,
  also after `feed()` returned false. The slot is not free until then.
- The UDP receive buffer must hold a whole datagram: 1450 bytes for the
  reference sender (10-byte header and 1440 data), 1454 for a sender that
  adds the timecode. A datagram cut short by the transport is used as far as
  it goes and counted in `truncated`.

## Checks

Run on 2026-12-23 on the host (Linux, g++ 11.4.0) unless marked.

| Check | Command | Result |
|---|---|---|
| Unit tests | `pio test -e native` | 96 test cases pass: 33 DDP, 54 DMDStream, 9 that were there before |
| Board compile and link of both sinks | `pio test -e nucleo_f439zi --without-uploading --without-testing -f "test_sink_*"` | Both suites build for the board |
| Firmware still builds | `pio run -e nucleo_f439zi` | Builds |
| Memory errors and undefined behaviour | Both suites compiled with `-fsanitize=address,undefined` | Clean |
| Do the tests notice bugs | 68 small faults put into copies of the two sources, one at a time | Each makes at least one test fail |

The board compile check builds the test suites for `nucleo_f439zi` and stops
there. **Keep `--without-uploading`.** Without it PlatformIO flashes the test
program to the board ([Backup, restore and flashing](flashing.md)).

Not tested:

- DMDStream on the board with a real sender.
- A real `dmdserver` client, and `dmdserver` itself for the byte-order
  question above.
