# Board platform

The firmware around the portable core: clock start-up, Ethernet, sockets,
time, board services and the main loop. Code in `src/target/`, built by
`pio run -e nucleo_f439zi`.

Status, 2026-12-23: runs on the board
([First run](#first-run-2026-12-23)). The board-independent parts are also
checked on the host ([What is verified](#what-is-verified)). Not everything on
the [bench checklist](#bench-checklist) has been gone through.

Read [Fitting everything in](#fitting-everything-in) before wiring the
modules together: with all of them the image is at the limit of the RAM.

## What it does

- Starts on 5 V with no ST-Link attached, on the internal oscillator.
- Brings up the Nucleo's Ethernet port, gets an address by DHCP under the
  hostname `netdmd`, and follows the cable being pulled and re-plugged
  without a restart.
- Carries UDP datagrams and TCP connections to the sink interfaces of
  `lib/netdmd_core/include/netdmd/io.h`.
- Asks the compositor what should be on the display on every pass of the
  main loop and hands changed frames to the `Panel`.
- Keeps UTC from an SNTP server.
- Console, three LEDs, two buttons for brightness, a watchdog.

The real modules are wired in: the HUB75 panel driver, the idle clock, DDP,
DMDStream, the ZeDMD device for pinball, and Home Assistant with mDNS. It ran
on the board for the first time on 2026-12-23
([First run](#first-run-2026-12-23)).

## Files

| File | Holds |
|---|---|
| `main.cpp` | `setup()`, `loop()`, and the wiring block that connects the modules of `lib/` |
| `ha_board.h` | `ha::Device` for the board: what Home Assistant sees and controls |
| `clock.cpp`, `clock.h` | System clock start-up and the handler for a lost external clock |
| `net.cpp`, `net.h` | LwIP, the interface, DHCP, link state |
| `sockets.cpp`, `sockets.h` | `listenUdp`, `listenUdpGroup`, `listenTcp`: LwIP to the sink interfaces |
| `wifi.cpp`, `wifi.h` | WiFi through the shield's ESP-12 while the cable is out ([WiFi](wifi.md)), and the address the board has right now |
| `sntp.cpp`, `sntp.h` | SNTP client, `timeIsSet()`, `utcSeconds()` |
| `sntp_packet.h`, `wallclock.h`, `buttons.h` | Board-independent logic: the SNTP packet, the UTC clock and its rate correction, debounce and brightness steps. No Arduino or STM32 headers. |
| `board.cpp`, `board.h` | Console, LEDs, buttons, watchdog, reset cause, fault record |
| `ccm.cpp`, `ccm.h` | Start-up allocator for the core-coupled RAM |
| `bench_echo.h` | Bench aid |
| `config/STM32lwipopts.h` | LwIP options |
| `config/hal_conf_custom.h` | Ethernet ring sizes |

## Libraries

Pinned in `[env:nucleo_f439zi]`. Registry names and versions confirmed with
`pio pkg show` on 2026-12-23.

| Registry name | Version | Published | Used for |
|---|---|---|---|
| `stm32duino/STM32duino LwIP` | 2.2.1 | 2026-03-10 | The TCP/IP stack (LwIP 2.2.1 as packaged by ST) |
| `stm32duino/STM32Ethernet` | 1.6.1 | 2026-12-16 | One file: `utility/ethernetif.cpp`, the MAC and PHY driver |

The library usually called "STM32duino STM32Ethernet" is `stm32duino/STM32Ethernet`
in the registry; the longer name is not found.

Pins: the board variant's `PinMap_Ethernet` in the installed core (Arduino
core for STM32 3.1.0, `PeripheralPins_NUCLEO_F4x9ZI.c`) lists exactly PA1,
PA2, PA7, PB13, PC1, PC4, PC5, PG11, PG13, in RMII mode. The driver takes its
pins from that table.

### Why only the driver file

STM32Ethernet's own start-up (`stm32_eth_init` in `utility/stm32_eth.cpp`)
creates a hardware timer on TIM14 and runs all of LwIP from that timer's
interrupt, once per millisecond. Every sink's `feed()` and every 12 KB frame
copy would then run inside an interrupt. Its DHCP wrapper also stops asking
after four tries, so a board that powers up before the DHCP server would stay
without an address until reset.

netdmd calls LwIP itself, from the main loop, and uses LwIP's own DHCP
client, which keeps asking. `docs/hub75.md` expects the Ethernet library to
work from a timer callback; in this firmware it does not.

The library is linked object by object (`"libArchive": false`), so its other
files are in the build whether called or not. What reaches the image, read
from the linked firmware: one function of `stm32_eth.cpp`,
`ethernetif_notify_conn_changed` (48 bytes), with two flag bytes, and the
12-byte static initialiser of the `Ethernet` object. That one function is
called by the driver on every link change and marks the interface down when
the link drops; `net.cpp` puts it back up, for the reason given under
[Ethernet](#ethernet). No scheduler, no timer object, none of the Arduino
classes.

`pio run` prints "Circular dependencies detected" between the two libraries.
That is their own arrangement (LwIP includes `lwipopts.h`, which lives in
STM32Ethernet) and appears in any project that uses them.

## Start-up sequence

| Step | Where | Time |
|---|---|---|
| 1. Reset. The core initialises the HAL and calls `SystemClock_Config()`, before any static constructor. | `clock.cpp` | about 10 ms without an external clock |
| 2. `blankPanelEarly()`: the wiring block's hook for `Hub75Panel::blankEarly()`. | `main.cpp` | |
| 3. Console at 115200. | `consoleBegin()` | |
| 4. Reset cause and fault record read, LEDs and buttons set up, all three LEDs on for a lamp test, random seed taken. | `boardBegin()` | 120 ms |
| 5. Watchdog started with its start-up timeout. | `watchdogBegin()` | |
| 6. Banner: version, clock source, what the clock probe saw, reset cause. | `setup()` | |
| 7. Compositor and frames placed in the core-coupled RAM. | `setup()` | |
| 8. `Panel::begin()`, brightness, first frame shown. | `setup()` | |
| 9. LwIP and the interface started; DHCP begins. | `netBegin()` | about 3 s with a cable, about 5.5 s without |
| 10. Sinks registered, SNTP client started. | `registerSinks()`, `timeBegin()` | |
| 11. Watchdog set to its run timeout, console set to never wait. | `setup()` | |

Step 9 blocks inside the vendor driver: `HAL_ETH_Init` resets the PHY (255 ms)
and waits up to 5 s for a link, then up to 5 s for negotiation. That is why
the panel shows its first frame in step 8, and why the watchdog starts with a
long timeout. The built-in content does not animate during step 9.

Each pass of `loop()`:

1. Reload the watchdog.
2. `netService`: take received frames from the MAC (up to one full ring),
   run LwIP's timers, poll the link every 250 ms. All sink calls happen here.
3. **Read `now_ms`.** After the network, not before: see below.
4. `timeService`: advance the UTC clock, run the SNTP client.
5. Report a lost external clock; buttons; console key; `pollSinks`.
6. Built-in content (`idlePoll`).
7. `Compositor::poll`; if it returns true, `Panel::show` and a flash of the
   blue LED.
8. LEDs.

Sinks get `millis()` as it is when their data arrives, and pass it on to
`FrameTarget::submit`. The compositor compares the time of its `poll` with
those stamps as unsigned differences, so a `poll` time read before
`netService()` would be older than a frame that arrived during it, and the
frame would count as timed out. The loop's own time is therefore read after
the network. Keep that order when editing `loop()`.

## Clock

| | |
|---|---|
| System clock | 168 MHz from the PLL: 2 MHz into the PLL, times 168, divided by 2 |
| Source | The internal 16 MHz oscillator (divided by 8), or the external 8 MHz from the ST-Link (divided by 4) when it is there at reset |
| Bus clocks | HCLK 168 MHz, APB1 42 MHz (its timers 84 MHz), APB2 84 MHz (its timers 168 MHz) |
| 48 MHz output | 48 MHz exactly, for SDIO and the random number generator |

**Why 168 MHz and not 180.** It is the clock tree of the core's stock
configuration for this board, which the bring-up firmware (`hub75_bringup`)
runs on, and which `docs/hub75.md` computes its timing from. The panel
driver sees the same timer clocks in both firmwares, and on either source.
180 MHz would also lose the exact 48 MHz.

**Start-up.** Two checks, both bounded by loop counts and independent of the
millisecond tick:

1. The external input is switched on in bypass mode and its ready flag is
   polled for about 10 ms. A clock that is there is reported ready within a
   microsecond.
2. The ready flag says only that six edges were counted, and with the
   ST-Link unpowered the input may be floating. So the input is then
   measured against the internal oscillator: TIM11's input is switched to
   the external clock divided by 16 and captures every 8th edge, which is
   256 timer counts apart at 8 MHz. Eight intervals within 10 % of that are
   required. TIM11 is reset and switched off afterwards; this takes well
   under a millisecond.

If either fails the input is switched off and the PLL runs from the internal
oscillator. The banner prints what was seen: `clock: nothing on the external
input at reset`, or `clock: external input measured 256 (8 MHz is 256): used`.

The measurement relies on the chip routing the divided external clock to
TIM11 with nothing else enabled (RM0090, `TIM11_OR`). If that turns out
wrong on the board, no capture arrives, the line reads `measured 0 … NOT
used`, and the firmware runs on the internal oscillator: safe, and visible.

**If the external clock stops later** (the ST-Link's USB cable is pulled). The
clock security system is switched on whenever the external clock is in use.
When that clock stops, the hardware moves the processor to the bare internal
oscillator and raises the NMI. The handler re-locks the PLL on the internal
oscillator at the same 168 MHz and returns. Wait states, voltage scale and
prescalers never change, so peripherals see a pause of a few hundred
microseconds at 16 MHz and then the same clocks as before; the panel driver
does not need `begin()` again. The main loop then prints a line and tells
the time keeper that its tick changed rate. If the PLL will not lock, the
handler resets the board, which then starts on the internal oscillator.

**If the external clock appears later**, the firmware moves to it
(`clockService()`, called from the main loop). This is the normal case on 5 V
alone: the board looks for the clock before the ST-Link is up. While it runs
on the internal oscillator it keeps the external input switched on, measures
it as above (2688 counts at 168 MHz), and moves after four good measurements
50 ms apart. It looks again every second while there is nothing, and waits
10 s after the clock was lost. The move is the re-lock described above, in
the other direction. The time keeper and the WiFi link then start their
measurement of the clock again. It does not move while the WiFi module is
being programmed.

**Accuracy.** The internal oscillator is specified to 1 % at 25 °C. This
board's was measured 2.17 % fast against the WiFi module's crystal
(2026-12-23). Ethernet is unaffected (the PHY has its own crystal). The
console tolerates it. The time of day does not: see [Time](#time). WiFi gets
slower: see [wifi.md](wifi.md#baud-rate-and-the-boards-clock).

`tools/netdmd_update.py status` shows which clock is in use and since when
(`clock since ms`, 0 for the start).

The stock configuration, for comparison, does not hang without the external
clock either: its HAL calls time out after 100 ms and it then runs at 16 MHz
with every baud rate and timer off by a factor of 10.5.

## Ethernet

- Driver: `utility/ethernetif.cpp` from STM32Ethernet, on the legacy HAL
  Ethernet driver the core enables for this board. The MAC computes and checks
  IP, UDP, TCP and ICMP checksums.
- The MAC is polled. Its interrupt is never enabled.
- MAC address: `02` (locally administered) and 40 bits hashed from the chip's
  96-bit unique ID, set at the top of `netBegin()`. It is the same after every
  reset and flash. Printed in the `net: MAC` line; use it for a DHCP
  reservation. The driver has a chip-based default of its own that does not
  take effect: the core's `stm32f4xx_hal_conf_default.h` defines `MAC_ADDR0`
  to `MAC_ADDR5` as `02:00:00:00:00:00` (seen on the board, 2026-12-23).
- DHCP: LwIP's client. Hostname `netdmd` (`netdmd::config::kHostname`) is sent
  in the request. It retries without limit. The address-conflict probe is off
  (`LWIP_DHCP_DOES_ACD_CHECK 0`): the address is bound as soon as the server
  acknowledges it, instead of several seconds later.
- Link: the PHY is read every 250 ms (two register reads, about 80 µs). On
  link down the driver stops the MAC. On link up it sets the MAC to the
  negotiated speed and duplex and restarts it, and LwIP asks the DHCP server
  to confirm the address it had.
- The interface stays administratively up while the link is down. LwIP's DHCP
  client restarts itself when a lease runs out or a request goes unanswered,
  and it cannot start on an interface that is down: left to the library's
  hook, a cable out for longer than the lease would leave DHCP off until
  reset. As a second guard the link poll restarts the client whenever it is
  found switched off (`net: DHCP client restarted`).
- TCP connections survive a link loss shorter than the keep-alive time,
  about 10 s. After that, and whenever the address changes, LwIP drops them
  and each sink gets `closed()`.
- Multicast: the HAL sets the MAC to filter multicast frames against its own
  address, which drops all of them. `netBegin()` sets the MAC to pass all
  multicast, and IGMP is on, so LwIP keeps only the groups that were joined
  with `listenUdpGroup()`. That is what `lib/ha_mdns` needs for discovery.
- Ping is answered.
- Not present: IPv6.

## Sockets

```cpp
#include "sockets.h"

bool listenUdp(std::uint16_t port, DatagramSink& sink);
ByteWriter* listenUdpGroup(std::uint16_t port, const std::uint8_t group[4], DatagramSink& sink);
bool listenTcp(std::uint16_t port, StreamSinkFactory& factory);
```

Each logs a line and returns false or null if the port cannot be opened. Call
them after `netBegin()`. They do not depend on the link or an address.

What a sink can rely on:

| | |
|---|---|
| Context | Every call into a sink comes from `netService()`, in the main loop. Never from an interrupt. |
| `DatagramSink::datagram` | One whole datagram per call, in arrival order. `reply` is never null on the board. |
| `reply` on `listenUdp` | Sends to the datagram's sender, from the port it arrived on. Valid only until `datagram()` returns. |
| `reply` on `listenUdpGroup` | Sends to the group address and port, not to the sender. It is the writer `listenUdpGroup` returned: valid for good, and usable from the main loop at any time (`MdnsResponder::poll`). `write()` returns false while there is no link or address. |
| Largest datagram | 1472 bytes: one Ethernet frame. IP fragments are not reassembled; a fragmented datagram is dropped and counted under `lwip: dropped ip`. |
| `StreamSinkFactory::accept` | Once per connection. It may write to the peer already. Returning null resets the connection. |
| `StreamSink::feed` | The connection's bytes in order, in pieces of at most one TCP segment (1460 bytes). |
| `feed` returns false | The connection is closed gracefully: what the sink has written is sent, then the closing segment, and LwIP keeps the connection until the peer has acknowledged both. `closed()` follows before the network pass returns. |
| `ByteWriter::write` on a connection | Queues all of the bytes or none, and never waits. One write of up to 1460 bytes on a connection with nothing queued leaves as one TCP segment. A connection can have 5840 bytes (`TCP_SND_BUF`) and 32 separate writes (`TCP_SND_QUEUELEN`) queued and unacknowledged. Returns false after `closed()`. |
| `StreamSink::closed` | Exactly once for every sink `accept()` returned: when the peer closes, when the sink returned false from `feed()`, when the peer resets or stops answering, when the interface address changes. |
| A vanished peer | TCP keep-alive: probing starts after 5 s of silence, one probe per second, and the connection is dropped after five unanswered probes. About 10 s. |
| No delay | `TCP_NODELAY` is set on every accepted connection. |
| `now_ms` | `millis()` at the moment of the call. |
| Limits | 4 UDP ports, 6 TCP ports, 24 open connections over all ports. The sinks' own pools add up to 20 (ZeDMD 8 and 4, DMDStream 4, ESPHome 4), so a port's limit is always its factory returning null. |

Against the lists the other modules wrote for the platform:

| Asked for | Where | Here |
|---|---|---|
| A response written in one call leaves as one segment | `docs/pinball.md`, rule 1 | Yes, see `write` above |
| Send first, then close, when `feed()` returns false | `pinball.md` rule 2, `home-assistant.md` point 2 | Yes |
| Close connections that are dead | `pinball.md` rule 5 | Keep-alive, about 10 s |
| Accept a connection that opens and closes without data | `pinball.md` rule 6 | Yes: `accept`, then `closed` |
| `write` takes 646 bytes when nothing is queued | `home-assistant.md` point 2 | Yes |
| A UDP socket on 5353 in group 224.0.0.251, with a writer to the group | `home-assistant.md` point 4 | `listenUdpGroup` |
| A `poll(now_ms)` from the main loop | `pinball.md` rule 3, `home-assistant.md` point 3 | The `pollSinks` hook |
| Read the stream as fast as it arrives, 500 KB/s | `pinball.md` rule 4 | The loop takes a ring-full per pass; untested |

## LwIP memory

LwIP runs without an operating system and is called only from the main loop.
A received frame is copied out of the MAC's ring into one pool buffer, goes
through LwIP into the sink, and is freed before the next frame is taken.
TCP segments that arrive out of order are not queued, and IP fragments are
not reassembled. So LwIP holds one received frame at a time, and **the burst
buffer of the receive path is the MAC's receive ring**, not LwIP's pool.

The load to size for: 12288-byte frames, 30 per second, on UDP and on TCP at
once. That is 369 KB/s per stream, about 540 Ethernet frames per second in
all: light. What matters is the burst.

- A DDP frame is 9 datagrams sent back to back: 1.1 ms on the wire at
  100 Mbit/s.
- A TCP sender can have one receive window on the wire: 4 segments.

| Setting | Value | Why |
|---|---|---|
| `ETH_RXBUFNB` (`hal_conf_custom.h`) | 16 buffers of 1524 bytes, 24.4 KB | One UDP frame burst (9), one TCP window (4), 3 spare for ARP and broadcasts. With one UDP and one TCP sender the main loop can be away for most of a frame period (33 ms) without a frame being lost. A second TCP sender in the same instant can overflow it; TCP sends the segment again. |
| `ETH_TXBUFNB` | 4 | netdmd sends acknowledgements and small replies. |
| `PBUF_POOL_SIZE` | 4 of 1524 bytes, 6.2 KB | One is in use at a time; four is the least LwIP's own check accepts for the window. The size matches the MAC's buffers, so a frame is always one buffer and a datagram reaches its sink without being copied together. |
| `TCP_WND` | 4 × 1460 = 5840 | Bounds how much of the ring one connection can fill. Not a throughput limit on a LAN: the window reopens on every loop pass, and one window per millisecond is 5.8 MB/s. |
| `TCP_QUEUE_OOSEQ` | 0 | A segment ahead of a lost one is sent again by the peer (at most 3 with this window). Nothing received waits in the pool. |
| `IP_REASSEMBLY` | 0 | No known sender fragments (DDP: 1440 data bytes per packet). Reassembly of one 12 KB datagram would hold 9 pool buffers and need a 12 KB buffer to hand it over whole. |
| `MEM_SIZE` | 8 KB | LwIP's own heap, a static array. Holds what is sent: DHCP, DNS, SNTP, acknowledgements, and replies written by sinks until the peer acknowledges them. |
| `TCP_SND_BUF`, `TCP_SND_QUEUELEN` | 5840 bytes, 32 pieces | The most one connection can have queued. With no send delay LwIP keeps every `write()` as a piece of its own; its default for this buffer would be 8 pieces, and a sink answering in nine small writes would be refused. |
| `MEMP_NUM_TCP_PCB` / `_LISTEN` | 24 / 6 | `kMaxTcpConnections` and `kMaxTcpListeners` in `sockets.h`. 160 bytes each. |
| `MEMP_NUM_UDP_PCB` | 8 | 4 listening ports, DHCP, DNS, SNTP, the USB link's DHCP server. |
| `LWIP_IGMP`, `MEMP_NUM_IGMP_GROUP` | on, 4 | Group membership for `listenUdpGroup`. |
| `LWIP_STATS` | on, memory and drop counters only | High-water marks for the status report. |

The ring sizes are in `hal_conf_custom.h` because the core's default HAL
configuration defines them without `#ifndef`: a `-D` flag cannot change
them. That file includes the default and redefines the two values. Checked in
the linked image: `Rx_Buff` is 24384 bytes, `Tx_Buff` 6096.

Tuning at the bench: the status report prints `most in one pass N of 16` (how
full the ring got) and `dropped: ring full N` (frames the MAC discarded). If
the second is not zero under the expected load, raise `ETH_RXBUFNB` (1.5 KB
each), or find what keeps the loop away (`longest loop pass`). The ring was
20 in the first draft and came down to 16 for the reason in the next section.

## Memory

Main RAM, 192 KB, as linked on 2026-12-23 (`.data` plus `.bss`): **56.1 KB
used** by this module with the core.

| Use | Bytes |
|---|---|
| Ethernet receive ring, transmit ring, descriptors | 31,120 |
| LwIP: receive pool 6,163, heap 8,211, control blocks and tables 5,900 | 20,300 |
| Console: 2 KB transmit buffer, line buffer | 2,500 |
| Core, HAL, the rest | 2,200 |

Core-coupled RAM, 64 KB at `0x10000000`: **61.5 KB used.** The linker script
declares the region and places nothing in it. The processor reads and writes
it like any RAM; peripherals cannot, so no DMA buffer can live there. Frames
that only the processor touches are placed there at start-up, which leaves
the main RAM to what DMA needs (`docs/hub75.md` asks for the same).

| Use | Bytes |
|---|---|
| Fault record (reserved, survives reset) | 32 |
| `Compositor` (three frames) | 36,904 |
| The composed frame | 12,288 |
| Test pattern and its frame (the idle `Feed` takes this place) | 12,304 |
| Free | 4,008 |

`ccm.h`: `ccmNew<T>(args…)` constructs an object there and returns null when
it does not fit; there is no free. `ccmBegin()` zeroes the region first. A
`static_assert` in `main.cpp` adds up what `setup()` places there.

C heap: one allocation, at start-up, by `srand()` (the C library's random
state). Checked by listing every caller of `malloc` in the linked image: the
others are `rand` (the same state), string formatting paths that
`snprintf` into a fixed buffer does not take, and the core's PWM code, which
is not called. LwIP's allocations come from its own static pools and heap.

### Fitting everything in

With [USB](usb.md) as well, 2026-12-23: **183,808 of 196,608 bytes** of main
RAM, which leaves 12,800 for the stack, and about 65,100 of 65,536 bytes of
core-coupled RAM, which is full. The status report, and
`tools/netdmd_update.py status` as `stack free`, print how much of the stack's
room has never been used: `boardBegin()` fills it with a mark and the report
counts what is left of it. After pinball at full speed over USB with WiFi on: 10.6 KB.

USB takes 9.0 KB of main RAM. What made room there: the DDP sink writes into
the compositor's own frame for the stream (`Compositor::drawInto()`) in place
of a 12 KB frame of its own in the core-coupled RAM, and the DMDStream server
(13.4 KB) moved from main RAM into that space.

The receive ring stays at 16: up to 12 were seen in use (`rx ring max`).

With WiFi, before USB: 188,056 bytes of main RAM.

WiFi takes 17.8 KB: an 8 KB receive ring that DMA writes, so it has to be main
RAM, and 9.6 KB that only the processor touches, in the core-coupled RAM. What
made room there: the idle clock draws into the compositor's own frame
(`Compositor::drawInto()`) in place of a 12 KB frame of its own. The Home
Assistant server moved there as well.

The rest of this section is the state before that.

As built on 2026-12-23, with two ZeDMD sessions and the encrypted Home
Assistant connection: **184,000 of 196,608 bytes** of main RAM, which leaves
12,608 for the stack, and 61,604 of 65,536 bytes of
core-coupled RAM. The largest stack frames in the linked image are 640 bytes
(the ZeDMD HTTP reply) and 320 (`Hub75Panel::begin()`), by `-fstack-usage`;
miniz's 8 KB helpers are not linked. The deepest chain of the encrypted
handshake adds up to about 1.2 KB.

What made it fit: the main loop takes the compositor's own frame
(`Compositor::pollFrame()`) instead of a 12 KB copy of it, and the DDP sink
moved into the core-coupled RAM in the copy's place. The table below is the
state before that.

On 2026-12-23 a throwaway copy of the tree was built with every module on
`main` wired into `main.cpp`: `Hub75Panel`, `DdpSink`, `DmdStreamServer`,
`zedmd::Device` (HTTP and TCP), `EsphomeServer`, `MdnsResponder` and the idle
`Feed`. Everything compiled and linked against the platform as it is here.
The RAM is the limit:

| Build | Main RAM (196,608) | Result |
|---|---|---|
| Two ZeDMD sessions (the default) | 528 bytes over | Does not link |
| `-DNETDMD_ZEDMD_SESSIONS=1` | 182,144 used | Links. 14,464 bytes left, and the stack lives in them. Flash 98.8 KB. |

Where the main RAM goes in that build:

| Module | Bytes |
|---|---|
| Panel driver: two packed frames and tables, must be main RAM (DMA) | 69,800 |
| This module, the core and the wiring | 57,200 |
| ZeDMD sink, one session (38,056 with two) | 24,600 |
| DMDStream server | 13,380 |
| DDP sink | 12,372 |
| ESPHome server, mDNS responder | 4,800 |

The core-coupled RAM holds 61.5 KB in that build too (compositor, composed
frame, idle `Feed`). Main RAM and core-coupled RAM together are 262,144
bytes, and the image uses about 243,700 of them with one ZeDMD session.

What this module already gave up for it: the receive ring went from 20 to 16
buffers, LwIP's pool from 8 to 4, its heap from 10 to 8 KB, and a 1.5 KB
buffer for split datagrams was removed (15.9 KB together). What is left to
turn, in this module: 1.5 KB per receive buffer, down to perhaps 12. The
larger amounts are elsewhere: the second ZeDMD session (13 KB), the panel
driver's bit depth, and the copies of a frame that each sink and the
compositor keep.

## Resource map

What this module takes from the microcontroller. Priority 0 is the highest;
the core sets 16 levels with no sub-priority.

| Resource | Use | Priority | Handler |
|---|---|---|---|
| TIM11 | For under a millisecond at reset, before anything else runs: measures the external clock. Then reset and switched off. No interrupt. | | |
| Other timers | **None.** | | |
| DMA streams | **None.** The Ethernet MAC has its own DMA engine; DMA1 and DMA2 are free. | | |
| SysTick | The core's 1 ms tick (`millis()`, HAL timeouts) | 0, the core's default | Increments a counter |
| USART3 interrupt | Console, PD8 and PD9 | 14, set by `-DUART_IRQ_PRIO=14` (the core's default is 1) | The core's: one byte per interrupt |
| NMI | Clock security system: the external clock stopped | Fixed, above all | Re-locks the PLL, once per loss, well under 1 ms |
| HardFault | Any processor fault | Fixed | Records where, resets |
| Ethernet interrupt | Not enabled; the MAC is polled | | |
| USB full-speed block, PA9, PA11, PA12 | The [USB](usb.md) network port | 8 | TinyUSB's: moves bytes to and from its buffers |
| External interrupts | None; buttons are polled | | |
| Independent watchdog | Resets the board if the loop stops | | No interrupt |
| Random number generator | Read twice at start-up, then switched off | | |
| Pins | PB0, PB7, PB14 outputs (LEDs, `digitalWrite` only); PD3, PD4 inputs with pull-down (buttons); PD8, PD9 (console); the nine Ethernet pins | | |
| Interrupts masked | Never by this module | | |

Nothing here overlaps what `docs/hub75.md` takes (TIM8, TIM3, DMA2 stream 1,
`DMA2_Stream1_IRQn` at priority 0, ports E and D, PC7). The panel driver's
interrupt and SysTick share priority 0 and so cannot interrupt each other;
both are a microsecond or less. The console is at 14, below the scan.

The core links its `HardwareTimer` class and the timer interrupt vectors into
every firmware (its PWM code refers to them). No timer object is created by
this module; the bring-up firmware's image carries the same symbols.

The main loop is the other shared resource. Whatever `Panel::show()` (1.6 ms
by the panel driver's estimate) and a sink's `feed()` cost is time the
network is not serviced; the receive ring covers it.

## Time

```cpp
#include "sntp.h"

bool timeIsSet();                 // false until the first answer
std::uint32_t utcSeconds();       // since 1970-01-01T00:00:00Z; 0 while not set
std::int64_t utcMilliseconds();   // the same in ms; 0 while not set
bool utcSecondsAt(std::uint32_t now_ms, std::int64_t& utc_seconds);
```

UTC only. Time zone and daylight saving belong to whoever draws the clock
(`lib/idle` has both). Once set, the time stays set if the server later stops
answering.

`utcSecondsAt` has the shape of the idle renderer's `TimeSource::utcSeconds`:
false, and the output left alone, while the time is not set. The idle
module's own `SyncedClock` is not the right source on this board: it counts
the raw tick between answers, which is the 1 % problem below.

- Servers: the one in `NETDMD_TIME_SERVER` (`src/target/settings.h`) first,
  then those the DHCP server offers in option 42. After a failure the next one
  is tried. The default is `time.cloudflare.com`. A server in your own network
  keeps the time right without the internet: set it in `settings_local.h`.
- Schedule: the first request as soon as there is an address, and again each
  time the network comes back; after an answer, again after 64 s, then 128,
  doubling to 1024 s. After a failure, 4 s, then 8, doubling to 64 s.
- An answer is accepted only if it comes from the server asked, carries the
  cookie sent in the request, is a server reply of version 3 or 4 with
  stratum 1 to 15, is not marked unsynchronised, and is dated 2025 or later.
- Half of the network round trip is added to the server's time.
- The client is in `sntp.cpp` because the LwIP library ships the headers of
  LwIP's SNTP application and not its source.

**Rate correction.** Between answers the clock counts the millisecond tick,
and on the internal oscillator the tick can be 1 % off: 36 s per hour. From
the second answer on, the clock compares how much time the server says has
passed with how many ticks it counted, and applies that rate (`wallclock.h`).
In the host check a tick 1 % slow left an error of 2 ms after 1024 s; without
the correction it is 10 s. A rate further off than 3 % is taken for a stepped
server clock and ignored. When the system clock changes source the measured
rate is dropped and the server is asked again at once.

The clock takes times that are slightly out of order: an answer is stamped
inside the network pass, and other callers may come with an older `now_ms`.
Differences are signed, so "a millisecond earlier" is that and not 49.7 days
later. It has to be advanced at least every 24 days, which the loop does on
every pass.

The board has a 32.768 kHz crystal (X2, `docs/hardware.md`). Running the
real-time clock from it would keep time through a reset and without a server.
Not done: it adds an oscillator start-up that needs the bench.

## Board services

### Console

`Serial`, 115200 8N1, on the ST-Link virtual COM port. Every line starts with
the uptime: `[    12.345] net: link up, 100 Mbit/s full duplex`.

During `setup()` a line waits for the UART. From then on a line that does not
fit the 2 KB transmit buffer is dropped and counted, and the next line that
fits is preceded by `(N console lines dropped)`. The console cannot stall the
main loop.

Any key prints the status report, except `c`: that switches the wired port off,
as if the cable were pulled, and on again at the next `c` or after ten minutes.
It is there to test WiFi without touching the board.

| Line | When |
|---|---|
| `netdmd <version>` | Start |
| `clock: internal 16 MHz oscillator, 168000000 Hz` | Start. Or `external 8 MHz from the ST-Link`, or `… (the external clock stopped)`, or `… PLL NOT LOCKED` with 16000000 Hz. |
| `clock: nothing on the external input at reset` | Start. Or `clock: external input measured 256 (8 MHz is 256): used`, or `… measured N …: NOT used`. |
| `reset: power-on` | Start. Or `reset pin`, `software reset`, `WATCHDOG`, `FAULT`. |
| `reset: fault at pc 0x…, called from 0x…, status 0x…` | Start, after a processor fault in the previous run |
| `FAULT: <reason>` | Whenever the red LED is switched on |
| `net: starting (waits up to 5 s for a link)` | Before the driver's blocking start |
| `net: MAC 00:80:e1:xx:xx:xx, hostname netdmd` | After it |
| `net: no link yet` | No cable at start |
| `net: link up, 100 Mbit/s full duplex` / `net: link down` | Each change |
| `net: address 192.168.1.57 mask 255.255.255.0 gateway 192.168.1.1 (DHCP)` / `net: address lost` | Each change |
| `net: DHCP client restarted` | The link poll found the client switched off |
| `udp 4048: listening`, `udp 5353: listening, member of 224.0.0.251`, `tcp 6789: listening`, `… could not listen` | Registration |
| `tcp 6789: 192.168.1.20:51234 connected, 1 open` | Each connection |
| `tcp 6789: peer closed` / `closed by the sink` / `connection lost (<LwIP error>)` / `refused …` | Each end of one |
| `time: SNTP server 192.168.1.5, then those offered by DHCP` | Start |
| `time: 2026-12-23 14:03:22 UTC from 192.168.1.5 (stratum 3)` | First answer |
| `time: corrected by -340 ms, tick rate 3120 ppm` | A later answer that moved the clock by 100 ms or more |
| `clock: the external clock stopped, now on the internal 16 MHz oscillator …` | The ST-Link's clock went away |
| `button MENU: brightness 72 of 255` | Each press and repeat |
| `ha: no encryption key yet, open to any client` / `ha: encryption key set, encrypted clients only` | Start |
| `ha: encryption key set` / `ha: encryption key cleared` | Home Assistant did that |
| `ha: encrypted handshake, 30001 us of arithmetic` | Each encrypted connection |
| `ha: USER held for 10 s: encryption key forgotten` | The button below |
| `button MENU reads active at start-up: ignored until released` | 2 s after start, if so |
| `ready: c on this console …` | End of `setup()` |

The status report: version and uptime; clock and what the probe saw; frames
shown, brightness and the longest loop pass since the last report;
core-coupled RAM in use; link, address, frames received, how full the receive
ring got, frames the MAC dropped; LwIP's heap and pool high-water marks and
drop counts; UDP and TCP counters; the time, its last correction and the
measured tick rate; the fault LED.

A port with many short connections (the ZeDMD handshake on port 80) prints
two lines per connection. They cannot stall the loop; if they crowd the
console, the `logLine` calls in `sockets.cpp` are the place to thin out.

### LEDs

| LED | Meaning |
|---|---|
| All three, 120 ms at power-up | Lamp test |
| Green, PB0 | Link. Off: no link. Blinking twice a second: link, waiting for an address. On: link and address. |
| Blue, PB7 | A 20 ms flash for each frame handed to the panel. With the test pattern: four flashes a second. |
| Red, PB14 | Fault, latched until the next power cycle or clean reset. The console line `FAULT: …` says which. |

Red is lit when the previous run was ended by the watchdog or by a processor
fault, when the PLL did not lock, when the panel's `begin()` fails, when the
Ethernet MAC does not come out of reset, and when the SNTP client cannot get
a socket.

### Buttons

MENU (PD3) raises the brightness, OPTION (PD4) lowers it, through
`Panel::setBrightness`. Ten steps, each about 1.5 times the one below:
4, 8, 12, 20, 32, 48, 72, 108, 164, 255. It starts at 48 and is not stored. A
held button repeats after 500 ms, every 150 ms. Debounce is 25 ms.

The start level is low on purpose: full white at 255 can draw more than the
5 A supply the shield's vendor names (`docs/hardware.md`, "Power").

USER (PC13, the blue button on the Nucleo), held for ten seconds, forgets the
Home Assistant key ([home-assistant.md](home-assistant.md#encryption)).

The buttons read high when pressed, with 100 K to ground on the shield
(`docs/hardware.md`). The pins are inputs with the internal pull-down. A
button that reads pressed from the start is ignored until it is released
once, and the console says so.

Other things set the brightness too (Home Assistant, a pinball host).
`setBrightnessLevel(level)` tells the buttons, so the next press steps on
from that level; `brightnessLevel()` is the current one. Neither touches the
panel.

### Watchdog

The independent watchdog, on its own oscillator, so it works whatever the
system clock does. 20 s during `setup()`, because the Ethernet driver's start
can take 10.8 s in the worst case and the watchdog's oscillator is specified
from 17 to 47 kHz (20 s nominal is at least 13.6 s). 4 s nominal once the
loop runs, reloaded on every pass. Once started it cannot be stopped.

### Faults

A processor fault does not hang: the handler stores the program counter, the
return address and the fault status in the first bytes of the core-coupled
RAM, which the start-up code never touches, and resets. The next start prints
them and lights the red LED. A handler that spun until the watchdog fired
would leave the panel on its last row for seconds.

A reset asked for on purpose (`NVIC_SystemReset()`, for Home Assistant's
restart) leaves no fault record and is reported as `reset: software reset`.

## Wiring in the real modules

One block at the top of `src/target/main.cpp`, marked "Wiring".

- Panel: `Hub75Panel`. `setup()` calls `blankEarly()` before anything else.
- Brightness is applied in one place, `showIfChanged()`, from
  `HaBoardDevice::panelBrightness()`: the level the buttons or Home Assistant
  set, or 0 while Home Assistant has the display off. Off never hides a live
  pinball host.
- A new module that keeps a frame goes in the core-coupled RAM with
  `ccmNew()`, and its size into the `static_assert` in `main.cpp`. There are
  3.9 KB left there.
- A listener that cannot be opened is logged and lights the fault LED.
- Home Assistant is offered two idle screens, "Clock 12-hour" and "Clock
  24-hour". It is not offered text messages: nothing draws them yet.
- mDNS also answers for `zedmd-wifi.local`, the name pinball hosts look for
  when no address is configured. Not tested with a pinball host yet.

## Decisions

| Date | Decision | Why |
|---|---|---|
| 2026-12-23 | LwIP runs in the main loop; only the MAC and PHY driver of STM32Ethernet is called. | Its scheduler runs LwIP in a TIM14 interrupt. No timer and no interrupt are spent on networking. |
| 2026-12-23 | 168 MHz, the same on both clock sources. | Equal to the stock clock tree the bring-up firmware uses; a lost external clock is recovered without touching a peripheral. |
| 2026-12-23 | The external clock is measured before it is used. | The ready flag counts six edges; the input may float when the ST-Link is unpowered, which is the stand-alone case. |
| 2026-12-23 | Clock security system on whenever the external clock is used. | Without it a pulled ST-Link cable stops the processor mid-scan until the watchdog fires. |
| 2026-12-23 | The receive burst is absorbed in the MAC's ring; LwIP's pool is small. | With LwIP in the loop nothing queues inside it. |
| 2026-12-23 | IP fragments are dropped. | No known sender fragments; reassembly costs about 21 KB. |
| 2026-12-23 | Compositor and frames in the core-coupled RAM. | 61 KB of main RAM kept for DMA users. |
| 2026-12-23 | The interface is kept up while the link is down. | LwIP's DHCP client cannot restart on an interface that is down. |
| 2026-12-23 | The MAC passes all multicast; LwIP filters by group. | The vendor driver's hash filter is never switched on by the HAL, and whether its hash matches this MAC is unproven. |
| 2026-12-23 | The time server is a setting, with DHCP option 42 after it. | Time need not depend on the internet connection. |
| 2026-12-23 | The UTC clock corrects for the tick's rate. | The internal oscillator is 1 % accurate. |

## What is verified

All on 2026-12-23, on the host, before the first run on the board.

| Check | Result |
|---|---|
| `pio run -e nucleo_f439zi` | Builds. No compiler warning in the full log of a clean build. Flash 61.7 KB, main RAM 56.1 KB. |
| The same with `-DNETDMD_BENCH_ECHO`, by editing the ini as the checklist says | Builds without warnings: flash 65.4 KB, main RAM 56.7 KB. In the default build no sink is registered and the linker removes the socket glue; this build links it. |
| `pio test -e native` on `main` as of `610a516` | 307 tests pass. None are this module's. |
| `wallclock.h`, `sntp_packet.h`, `buttons.h` | 141 checks pass in a host program built with `-Wall -Wextra -Wconversion` and the address and undefined-behaviour sanitizers: rate correction, out-of-order timestamps, tick wrap at 2^32, the 2036 NTP era, every rejection path of the SNTP parser, calendar conversion, debounce, repeat, a button stuck at start, brightness set from outside. The program is not in the repo (the module has no path under `test/`). |
| Everything wired together, throwaway copy | Compiles and links with one ZeDMD session; RAM figures under [Fitting everything in](#fitting-everything-in). |
| Linked image | Vector table points at this module's NMI and HardFault handlers. Ethernet ring sizes as configured. What of STM32Ethernet is present, and the callers of `malloc`, as listed above. |
| Library source read | LwIP's DHCP, IGMP, TCP write, close and abort paths and timers; the driver; the legacy HAL Ethernet start and MAC filter; the HAL clock functions; the watchdog library. |
| Independent review | A second reviewer read the module against the library sources, before the merged modules were considered. Four defects, all fixed: a loop pass used a time read before the network pass (a frame just received could count as timed out, and the UTC clock could jump 49.7 days after an answer); DHCP could stay off after a long link loss; the SNTP client could stay silent after a network outage of 25 days or more. What was added after that review (the clock measurement, the group listener, the larger tables) has not had a second reader. |

Needed the board when this was written, in the order of the checklist below: that it starts at all;
the clock probe and measurement and both clock sources; the pulled-cable
recovery (the NMI path cannot be exercised any other way); Ethernet link,
DHCP, hostname; link loss and return; the socket glue under load; multicast
reception; SNTP against the real server; the watchdog; LED and button wiring.

## First run, 2026-12-23

Read from the
console, with the ST-Link cable in and no network cable:

| Check | Result |
|---|---|
| Starts, `ready` on the console | 5.4 s after reset; 5.3 s of it is the Ethernet driver waiting for a link |
| Clock | "external 8 MHz from the ST-Link", measured 257 against 256: the probe and the TIM11 measurement work |
| Panel | 156.739 Hz, 0 overruns, 0 DMA errors |
| Listeners | UDP 4048 and 5353 (in group 224.0.0.251), TCP 80, 3333, 6053 and 6789: all open |
| Longest pass of the main loop | 104 us, idle |
| Core-coupled RAM | 61,604 of 65,536 bytes |
| MAC address | Was `02:00:00:00:00:00`, a placeholder from the core. Fixed the same night ([Ethernet](#ethernet)) |

Since then, working on the display: Ethernet, DHCP, Home Assistant and its discovery, DDP, the
time server, and a start on 5 V alone with both USB cables out. Not gone
through one by one: the rest of the checklist below.

## Bench checklist

Do the backup in [flashing.md](flashing.md) first, and install the firmware as
that page says.

The console needs the ST-Link's USB cable, and that cable also supplies the
external clock. So the first run with a console is on the external clock, and
the stand-alone run is judged by LEDs and by the network.

### 1. First power-up, with console

Ethernet cable in, ST-Link USB attached, a serial terminal on its COM port at
115200 8N1, then 5 V on. Expected, with other addresses:

```
[     0.1xx] netdmd 0.1.0-frame
[     0.1xx] clock: external 8 MHz from the ST-Link, 168000000 Hz
[     0.1xx] clock: external input measured 256 (8 MHz is 256): used
[     0.1xx] reset: power-on
[     0.1xx] net: starting (waits up to 5 s for a link)
[     3.xxx] net: MAC 00:80:e1:xx:xx:xx, hostname netdmd
[     3.xxx] net: link up, 100 Mbit/s full duplex
[     3.xxx] time: SNTP server 192.168.1.5, then those offered by DHCP
[     3.xxx] ready: any key on this console prints the status
[     3.xxx] net: address 192.168.1.x mask 255.255.255.0 gateway 192.168.1.1 (DHCP)
[     3.xxx] time: 2026-12-xx xx:xx:xx UTC from 192.168.1.5 (stratum x)
```

- [ ] All three LEDs flash once at power-up.
- [ ] Lines as above. Record both `clock:` lines whatever they say: they
      answer the open question in `docs/hardware.md`, "Clock". `measured 0 …
      NOT used` with the ST-Link attached means the TIM11 measurement does
      not work as written ([Clock](#clock)); the firmware is then on the
      internal oscillator and everything else can still be tested.
- [ ] Green blinks, then stays on. Blue flashes four times a second. Red off.
- [ ] If the text is garbage: the clock is not what the firmware believes.
      Try 115200 × 16 / 168 = 10971 baud to tell.
- [ ] If `time:` does not arrive: press a key; `timeouts` counting up means
      UDP 123 to the server is not getting through from this VLAN.

### 2. The address

- [ ] From a PC on the same network: `ping netdmd`, or `ping` the address
      from the `net: address` line.
- [ ] The UniFi client list shows `netdmd` with the MAC from the console.
      Make the DHCP reservation now if one is wanted.
- [ ] Press a key: the status report prints and `dropped: ring full` is 0.

### 3. Test datagrams

With the firmware as merged no port is open, so a datagram proves reception
only: the board answers with ICMP "port unreachable" and counts it.

```bash
printf 'hello' | nc -u -w1 netdmd 4048
```

- [ ] Status report: `lwip: dropped … udp 1`.

For the socket glue itself, build and flash the bench variant: remove the
`;` before `-DNETDMD_BENCH_ECHO` in `[env:nucleo_f439zi]`. It opens UDP and
TCP port 7. Datagrams and TCP pieces of up to 64 bytes are echoed; longer
ones are counted and not echoed. The console adds `udp 7: listening` and
`tcp 7: listening`.

```bash
printf 'hello' | nc -u -w1 netdmd 7      # prints hello
nc netdmd 7                              # type a line, it comes back; Ctrl-C
```

- [ ] `hello` comes back on UDP.
- [ ] The console prints `tcp 7: … connected, 1 open`, lines are echoed, and
      on Ctrl-C `tcp 7: peer closed`.
- [ ] A third `nc netdmd 7` while two are open is refused: `tcp 7: refused by
      the sink`.
- [ ] Pull the network cable of a PC with a connected `nc`, or power it off:
      about 10 s later `tcp 7: connection lost`.

Load, the case the memory is sized for: 12288-byte frames at 30 per second on
UDP and on TCP at once, for 20 s.

```bash
python3 - netdmd <<'EOF'
import socket, sys, threading, time
host, port, fps, seconds = sys.argv[1], 7, 30, 20
frame = bytes(12288)
def udp():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for n in range(fps * seconds):
        for off in range(0, len(frame), 1440):
            s.sendto(bytes(10) + frame[off:off + 1440], (host, port))
        time.sleep(1 / fps)
def tcp():
    s = socket.create_connection((host, port))
    for n in range(fps * seconds):
        s.sendall(bytes(25) + frame)
        time.sleep(1 / fps)
    s.close()
threads = [threading.Thread(target=f) for f in (udp, tcp)]
[t.start() for t in threads]
[t.join() for t in threads]
print('sent', fps * seconds * 9, 'datagrams and', fps * seconds * (25 + len(frame)), 'TCP bytes')
EOF
```

It prints `sent 5400 datagrams and 7387800 TCP bytes`. Press a key before and
after and compare:

- [ ] `udp: … datagrams` rose by 5400.
- [ ] `tcp: … bytes` rose by 7387800.
- [ ] `dropped: ring full 0, fifo 0`.
- [ ] Record `most in one pass N of 16` and `longest loop pass`.
- [ ] `lwip: … rx pool max` stays at 1 or 2 of 4, and both `failed` counts 0.

Repeat it once the panel driver is wired in: `Panel::show()` is then in the
loop, and that is the number the ring was sized against.

Once the sinks are wired in, the senders written for the simulator work
against the board as they are: `tools/ddp_send.py` and
`tools/dmdstream_send.py` (`docs/simulator.md`). The `udp:` and `tcp:` lines
of the status report count what arrived.

### 4. Link loss

- [ ] Pull the Ethernet cable: `net: link down` within half a second, green
      off. Blue keeps flashing.
- [ ] Put it back: `net: link up …`, green on. No reset line. `ping` answers
      again.
- [ ] Power up with no cable: `net: no link yet` after about 5.5 s; plug it
      in; link and address follow.

### 5. Stand-alone: the reason this firmware exists

5 V and Ethernet only, no USB cable anywhere.

- [ ] LEDs flash once, green blinks then stays on, blue flashes four times a
      second.
- [ ] `ping netdmd` answers.

That is requirement 4 of `docs/index.md`. If the LEDs never light, the
processor is being held in reset: `docs/hardware.md`, "Clock", last point.

### 6. Losing the external clock

Start with the ST-Link USB attached (console says `external 8 MHz`), `ping -t`
running from a PC, then pull the USB cable.

- [ ] Blue keeps flashing without a visible break and `ping` loses at most a
      packet.
- [ ] Re-attach USB and press a key. Either the report says `clock: internal
      16 MHz oscillator (the external clock stopped)`, or the board was reset
      by the ST-Link on attach and the banner is back. Record which.

### 7. Buttons and watchdog

- [ ] MENU: `button MENU: brightness 72 of 255`, and up on each press; held,
      it repeats. OPTION goes down.
- [ ] Leave it running overnight. In the morning: uptime in the status report
      is the night, `reset:` was not printed again, red is off, and
      `time: last correction` is small.

### 8. Multicast, once the Home Assistant module is wired in

- [ ] The console prints `udp 5353: listening, member of 224.0.0.251`.
- [ ] `udp: … datagrams` in the status report counts up by itself on a
      network with other mDNS devices. If it stays at 0, multicast frames are
      not arriving: check `ETH->MACFFR` in `netBegin()`.
- [ ] `ping netdmd.local` from a PC, and the Discovered card in Home
      Assistant (`docs/home-assistant.md`).

## Open points

- **RAM.** Everything together fits only with one ZeDMD session, and then
  with 14.5 KB for the stack ([Fitting everything in](#fitting-everything-in)).
- **The external clock measurement** is written from the reference manual
  and cannot be tried without the board. Its failure is the safe one.
- **A dead PHY.** If the MAC never leaves reset, `netBegin()` reports it and
  the firmware runs without a network. If the driver's PHY reads then hang
  as well (each can wait 65 s in the HAL), the start-up watchdog resets the
  board instead, over and over: the console shows `net: starting` followed
  by `reset: WATCHDOG`. Which of the two happens is the hardware's to say.
- **STM32Ethernet 1.6.1** was published on 2026-12-16, a week before it was
  pinned here. 1.6.0 (2026-10-21) is the alternative if a regression shows.
- **The vendor driver's link-up path** forces 100 Mbit/s full duplex if the
  PHY reports link before it reports negotiation complete
  (`ethernetif_update_config`). Not expected on this PHY, where link follows
  negotiation; if a link ever comes up at half duplex, look there.
- **`io.h`** does not say how long the `reply` writer of
  `DatagramSink::datagram` is valid, or where it sends. Here: during the
  call, to the sender, except on a group port.
- **The watchdog is not told about a slow `Panel::begin()`**: it runs inside
  the 20 s start-up window with the Ethernet start. The panel driver's is
  quick; a module that blocks for seconds in `setup()` would need the window
  widened in `board.cpp`.
