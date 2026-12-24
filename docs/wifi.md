# WiFi through the shield's ESP-12

Optional WiFi for netdmd, through the ESP-12 module that is already soldered on the shield.

Status, 2026-12-23: working. With the network cable out it joins the wireless
network, Home Assistant and a DDP stream find it there, and it goes back to the cable when that returns. It
shows 18.8 of the stream's 20 full frames a second over WiFi, 19.9 on the
cable ([First run](#first-run-2026-12-23)). Still open in the
[bench checklist](#bench-checklist): the 3.3 V supply under load, a packet
capture and a run of days. The longest run so far is 3.5 hours (2026-12-23,
on 5 V alone): Home Assistant showed 17.6 to 20.3 pictures a second, one
damaged frame on the link, and one loss of connection of a few seconds
without a restart, cause not known. The module's firmware is part of the
display's ([Updates over the network](updates.md)).

## Limits

- Wired Ethernet stays the main transport. WiFi is for placing the display
  where there is no cable.
- Optional is literal. With the module missing, unconfigured or dead, the
  display starts and works as it does without this code, and nothing waits
  for the module. Every call into this library returns at once.
- It costs nothing from the five requirements in [index](index.md). In
  particular the pinball path stays on the wire: see
  [What the display needs](#what-the-display-needs).

## Recommendation

Use the module as a **WiFi network card**: it associates with the access
point and passes whole Ethernet frames to and from the board over the UART,
and the board's LwIP gets a second network interface that does its own DHCP.
Every protocol netdmd speaks works over it unchanged, including mDNS and
broadcast, with no address translation and no port list.

The link is the UART (USART2, PD5 and PD6) at 4.2 Mbaud, with the module's
hardware RTS as flow control. That carries up to 32 full 128x32 frames a
second. The module's
firmware is built in this repo (`pio run -e esp12`) and the board programs it
into the module through the module's ROM loader.

What would change this:

- **To SPI**, if WiFi has to carry more than about 27 full frames a second
  (pinball at full rate over WiFi), or if the UART cannot be made clean above
  1 Mbaud on this shield. SPI is clocked by the board, so the board's
  inaccurate oscillator stops mattering, and Espressif measured 0.38 to
  0.85 MB/s at 10 MHz. The framing and state machines here carry over; the
  module-side SPI slave driver is the new work.
- **To the IP router (PPP with NAT)**, if the frame tap and frame injection
  this design uses on the module ([risk 1](#open-risks)) do not work on the
  real chip. Same wires, same flow control, same programmer.
- **To Espressif's AT firmware**: only if the module turned out to be
  impossible to reprogram and happened to hold it.
- **To ESPHome on the module**: only if the display stopped being a frame
  sink and became a Home Assistant entity and nothing else.

## What the shield gives

Read on 2026-12-23 from the vendor's EAGLE schematic
(`PIN2DMD_Nucleo144.sch`, parsed as XML; not in this repo) and from the
vendor's `firmware/wifi` folder.

| Module pin | Board pin | On the shield |
|---|---|---|
| VCC, CH_PD | Nucleo `+3V3` | CH_PD is tied to 3.3 V: the module is always enabled |
| RST (REST) | PA0 | Direct. No pull-up on the shield |
| GPIO0 | PA3 | Direct. No pull-up on the shield |
| GPIO2 | PC0 | Direct. No pull-up on the shield |
| GPIO15 | PA4 | R3, 10 kΩ to ground |
| TXD (GPIO1) | PD6, USART2 RX | Direct |
| RXD (GPIO3) | PD5, USART2 TX | Direct |
| GPIO14 | PA5, SPI1 SCK | Direct |
| GPIO12 | PA6, SPI1 MISO | Direct |
| GPIO13 | PB5, SPI1 MOSI | Direct |
| GPIO4, GPIO5, GPIO16, ADC | not connected | |

What follows from that:

- **The pin set is Espressif's.** HSPI on GPIO12 to 15 with GPIO0 and GPIO2 as
  "write ready" and "read ready" is the wiring of Espressif's "SPI Wi-Fi
  Passthrough 2-Interrupt Mode" ([S1] chapter 7). That is why GPIO0 and GPIO2
  reach the board.
- **The SPI pins are also the UART's flow-control pins.** GPIO15 is U0RTS and
  GPIO13 is U0CTS ([S1] table 1-6). A UART link gets real hardware flow
  control on the module's side from the wires that are there. On the board
  PA4 and PB5 are not USART2's CTS and RTS pins (those are PD3 and PD4, the
  shield's buttons), so the board's side is a GPIO it looks at.
- **The board holds every strap.** The ESP8266 starts its firmware with GPIO15
  low, GPIO0 high and GPIO2 high, and its ROM loader with GPIO0 low instead
  ([S6]). R3 holds GPIO15 low. A board pin driving PA4 high at the module's
  reset selects SDIO boot and the module does not start; an idle-high SPI
  chip select does exactly that ([S5], `SPISlave_Master` example).
- **Reset is the RST pin, not the enable pin.** Espressif prefers resetting
  through CH_PD ([S8]); here that is tied high, so reset goes through RST.
- **Power comes from the Nucleo's 3.3 V regulator**, 500 mA at most for the
  board and its shield, 300 mA on ST-Link USB power ([S12] 7.4.1, 7.4.3). The
  ESP8266 draws 170 mA typical transmitting 802.11b, 120 mA at 802.11n, 50 to
  56 mA receiving ([S2] table 5-3), with higher peaks: Espressif asks for a
  500 mA supply ([S8]). [Risk 7](#open-risks).
- **The vendor's WiFi firmware is esp-link.** `firmware/wifi/user1.bin`
  contains the strings `esp-link - 2016-08-01 13:49:24 - development` and
  `PIN2DMD`. esp-link is JeeLabs' transparent serial bridge with a web page on
  its own access point, BSD 2-clause ([S16]). The vendor's instructions flash
  `boot_v1.5.bin` at 0x00000, `user1.bin` at 0x01000 and `blank.bin` at
  0x3FE000, an address that exists only on a 4 MB flash. Whether this unit's
  module was ever flashed with it is not known.
- **The vendor programs the module through the board.** `nucleo_esp_loader.bin`
  is a board firmware for that. netdmd does the same with its own code
  ([In-place programming](#in-place-programming)).

## What the display needs

A 128x32 RGB frame is 12288 bytes. As the reference sender sends it
([Protocols](protocols.md)): DDP, at most 1440 data bytes a packet, so nine
packets, each with 10 bytes of DDP, 8 of UDP, 20 of IP and 14 of Ethernet
header.

| | 128x32 | 64x32 |
|---|---|---|
| Pixel bytes | 12288 | 6144 |
| Packets | 9 (8 x 1440 + 768) | 5 (4 x 1440 + 384) |
| As Ethernet frames | 12288 + 9 x 52 = 12756 bytes | 6144 + 5 x 52 = 6404 bytes |
| On this link, worst case | 12844 bytes | 6450 bytes |

The last row adds, per packet, one type byte, two CRC bytes, one byte per 254
for the stuffing and one terminator: 1492 becomes 1502. It is a bound, not an
average: [the framing](#the-link-protocol) cannot do worse whatever the pixels
are.

What has to be carried:

| Use | Load | Needs |
|---|---|---|
| The reference sender: 64x32 at 5 to 10 a second | 32 to 65 kB/s | 0.33 to 0.65 Mbaud |
| The same sender filling the display: 128x32 at 10 a second | 128 kB/s | 1.3 Mbaud |
| DMDStream (TCP), 128x32 RGB24 | about 12.9 kB a frame; TCP slows the sender to the link | as DDP |
| Pinball, worst case: full RGB565 frames at 60 a second | about 520 kB/s | 5.2 Mbaud: more than this UART can do |

So a 2.5 Mbaud link covers the everyday use with room. It does not cover
pinball at full rate in the worst case, and it does not have to: the cabinet
is wired, and WiFi is for the display standing somewhere else. Pinball over
WiFi will work as far as the stream fits (ZeDMD sends only changed zones, and
compresses, [ZeDMD notes](zedmd.md)); it is not promised.

## The links and their limits

### UART

- **ESP8266:** baud rate = 80 MHz / n, n an integer ([S3] `uart.c`,
  `eagle_soc.h`). Documented range "300 to 115200 * 40", 4.608 Mbaud ([S1]
  11.3.1). Receive and transmit FIFOs of 128 bytes ([S1] 11.2).
- **STM32F439, USART2:** on APB1, 45 MHz at most. Baud rate = PCLK1 / n, n at
  least 16 with oversampling by 16 and at least 8 with oversampling by 8
  ([S11] 30.3.4), so 2.81 and 5.62 Mbit/s at most ([S10] table 8).
- **Both are integer dividers of different clocks**, so only some rates exist
  on both. `plan_baud` (`lib/netif_esp/src/baud.cpp`) searches for the fastest
  pair within 0.5 percent of each other. The receiver tolerates 3.33 to
  3.75 percent with oversampling by 16, and 3 to 3.75 percent with
  oversampling by 8 and one sample per bit ([S11] tables 145 and 146), so
  0.5 percent leaves the rest for drift.
- **PCLK1 is the platform's choice.** The Arduino core's stock clock set-up
  for this board runs the system at 168 MHz from the external 8 MHz and PCLK1
  at 42 MHz (`variant_NUCLEO_F4x9ZI.cpp`, read 2026-12-23); the MCU can run
  at 180 MHz with PCLK1 at 45 MHz. The library reads the clock at run time
  (`HAL_RCC_GetPCLK1Freq`).

Frames a second are bytes a second over 12844 (128x32) and 6450 (64x32), ten
bits to the byte:

| PCLK1 | Board n | Module n | Baud | Mismatch | 128x32 a second | 64x32 a second |
|---|---|---|---|---|---|---|
| either | 390 or 364 | 694 | 115274 (base rate) | under 0.1 % | 0.9 | 1.8 |
| 45 MHz | 45 | 80 | 1000000 | 0 | 7.8 | 15.5 |
| 45 MHz | 18 | 32 | **2500000** (default) | 0 | **19.5** | 38.8 |
| 45 MHz | 13 | 23 | 3478260 | 0.48 % | 27.1 | 53.9 |
| 45 MHz | 10 | 18 | 4444444 | 1.25 %: outside the plan's tolerance | 34.6 | 68.9 |
| 42 MHz | 21 | 40 | 2000000 | 0 | 15.6 | 31.0 |
| 42 MHz | 20 | 38 | **2105263** (default) | 0.25 % | **16.4** | 32.6 |
| 42 MHz | 10 | 19 | 4210526 | 0.25 % | 32.8 | 65.3 |

The ceiling of this link is therefore 27 to 33 full frames a second. The
board firmware asks for the last row (`cfg.max_baud` in
`src/target/wifi.cpp`), which ran on this shield without a damaged frame
(2026-12-23). The library's own default limit stays 2.5 Mbaud
(`EspWifiConfig::max_baud`). The Arduino core's developers record a loopback
test of the module's UART at 3 Mbaud in a source comment ([S5] `uart.cpp`).

**The board has no crystal.** Its clock is the internal RC oscillator through
the PLL ([Hardware](hardware.md), "Clock"): good to a percent or so, where
the module's crystal is good to parts per million. (The datasheet's figures
for the oscillator were not looked up; the link does not depend on them.) A
fixed pair of dividers would spend the UART's tolerance on that error. The
link measures it instead: see
[Baud rate and the board's clock](#baud-rate-and-the-boards-clock).

### SPI

- **ESP8266 as slave:** 20 MHz at most, and at most 64 bytes of data a
  transfer, each transfer being a command byte, an address byte and the data
  ([S1] 4.1.2, 4.5.2.4). "Since the ESP8266 does not have DMA, it can only
  transmit 64 bytes per time at most", and the slave raises a handshake line
  when it is ready for the next one ([S4] SPI example README). The Arduino
  core's `SPISlave` library uses 32 bytes a transfer ([S5]).
- **STM32F439, SPI1:** on APB2, 90 MHz; clock = 90 MHz / 2^k, so 11.25 MHz is
  the fastest step under the module's 20 MHz ([S10] 3.25, table 35).
- **Espressif's measurement** ([S4] SPI example README), two ESP8266 at
  160 MHz, 64 bytes a transfer, their RTOS SDK driver, load on the radio not
  stated: at 10 MHz, slave to master, 378 KB/s ("normal") to 845 KB/s ("high
  performance"); at 20 MHz, 450 KB/s to 1.31 MB/s.

At 12756 bytes a frame and five percent for chunk headers, the 10 MHz figures
are about 28 to 63 full frames a second: one and a half to three times the
UART at 2.5 Mbaud. No measurement of an ESP8266 as an SPI network adapter for
another MCU was found.

## The options

| | 1. IP router on the UART | 2. AT firmware | 3. Frames over SPI | 4. ESPHome | **Built: network card on the UART** |
|---|---|---|---|---|---|
| What crosses the link | IP packets (SLIP or PPP) | Commands and socket data | Ethernet frames, or display frames | One TCP stream | Ethernet frames |
| netdmd's protocols over WiFi | All, through port forwards | Each one again, on a second socket layer | All (Ethernet frames) | None as they are | All, unchanged |
| mDNS, broadcast, own DHCP lease | No (NAT) | No | Yes | No | Yes |
| 128x32 a second | 19.7 at 2.5 Mbaud; half that on some pixel values | about 19.8 at 2.5 Mbaud | about 28 to 63 by Espressif's figures | no datagram path | 19.5 at 2.5 Mbaud, any pixels |
| Module firmware built here | Possible | No | Yes | No | Yes: `pio run -e esp12` |
| Licence of what is reused | LGPL core, BSD LwIP; or MIT | Espressif binary | LGPL core | GPLv3 | LGPL core, BSD LwIP |
| Effort | Medium | Medium, and permanent | High | Low, for the wrong thing | Medium: done to the bench |

### 1. The module as an IP router on the UART

SLIP or PPP on the UART, a point-to-point interface in the board's LwIP, and
the module routing between it and the wireless network.

- **What exists.** `martin-ger/esp_slip_router`: SLIP with NAT and port
  mapping, MIT, built with the NONOS SDK and esp-open-sdk against a bundled
  binary LwIP 1.4 with NAT; default 115200 baud; "known to work with up to
  57600 bauds" with RTS/CTS ([S15]). The ESP8266 Arduino core's `lwIP_PPP`
  library: a PPP server over a serial port, which its source calls "still
  beta / a work in progress", and which uses NAT because "proxy arp is needed
  but we don't have it" ([S5] `PPPServer.cpp`). Its example runs at 38400 baud
  on a software serial port, polls the port every millisecond for at most 128
  bytes, and says of its own port forwarding "could not make this work yet"
  ([S5] `PPPServer.ino`, `PPPServer.h`).
- **Throughput.** As the UART: about 19.7 a second at 2.5 Mbaud in the best
  case (12630 bytes of IP packets a frame, plus delimiters).
  SLIP sends 0xC0 and 0xDB as two bytes ([S14] `slipif.c`), and 0xC0 is the
  grey level 192: a frame of that grey doubles on the wire and the rate
  halves to about 10. PPP escapes 0x7E and 0x7D the same way ([S14]
  `ppp_impl.h`). SLIP has no checksum of its own ([S14] `slipif.c`); PPP has
  a 16-bit one.
- **What NAT costs.** netdmd is a server. Every port it listens on needs a
  forward on the module (`ip_portmap_add`, one port each, [S5] `napt.h`), so
  the module's firmware has to know netdmd's port list. Multicast and
  broadcast do not cross: no mDNS, so nothing that finds the display by name
  on the wireless side. The address the network sees is the module's.
- **Board side.** `PPP_SUPPORT` or `slipif` enabled in the platform's LwIP
  options, and PPP input kept in the main loop ([S14] `ppp.txt`).
- **Credentials.** In the module's flash. `esp_slip_router` takes them on a
  TCP console and stores them as a plain struct ([S15]).
- **Programming.** Any image can go in through the ROM loader, as built here.
- **WiFi loss.** The module reconnects by itself; the board's interface stays
  up and does not know, unless a status channel is added beside the IP link.
- **Effort.** Medium. Less protocol to write than what was built, more to
  work around: a beta PPP server or a 2015 SDK build, and the port forwards.

### 2. Espressif's AT firmware

- **What exists.** ESP-AT for the ESP8266, last release v2.3.0.0_esp8266 of
  2025-08-14, built on Espressif's RTOS SDK, with the command core as a
  binary library ([S17]). It needs a 2 MB flash; the module has 4 MB.
- **Throughput.** The AT UART goes up to 4.5 Mbaud ([S17] `AT+UART_CUR`). At
  2.5 Mbaud a 128x32 frame is about 12288 + 9 x 40 bytes with the `+IPD`
  headers: 19.8 a second. In passive receive mode the buffer is 5760 bytes
  and "data will be lost when the buffer is full" for UDP ([S17]): one display
  frame is 12.7 kB.
- **What it costs.** The board gets a second socket layer beside LwIP, and
  every protocol has to be wired to both. At most five connections and one
  TCP server ([S17]); netdmd listens on three ports already.
- **Pins.** v2 firmware puts the AT port on GPIO13 and GPIO15 by default
  ([S17] hardware connection), which on this shield are PB5 and PA4: not a
  UART on the board. A variant on GPIO1 and GPIO3 exists, without flow
  control.
- **Credentials.** `AT+CWJAP`, stored in the module's flash ([S17]).
- **Programming.** Through the ROM loader like any image, but the image is
  Espressif's: it cannot be built by `pio run -e esp12`, so the repo would
  carry or fetch a binary. "ESP8266 AT does not support SPI transmission"
  ([S17]).
- **WiFi loss.** Unsolicited `WIFI DISCONNECT` lines the board has to parse.
- **Licence.** "ESPRESSIF MIT License", for use on Espressif products.
- **Effort.** Medium to start, and it never ends: the second socket layer is
  paid again for every protocol added.

### 3. A custom firmware that bridges frames over SPI

Two readings. Bridging *network* frames over SPI is the design that was
built, on a different wire. Bridging *display* frames (the module receives
DDP and sends pixels) puts netdmd's protocol sinks on the module, a second
implementation of each and none of the handshaking pinball needs; it is not
considered further.

- **Throughput.** The best of the four: about 28 to 63 full frames a second
  by Espressif's own numbers ([SPI](#spi)).
- **What it costs.** A slave driver on the module that reloads a 64-byte
  buffer from an interrupt for every transfer, about 200 transfers a display
  frame, with the radio's interrupts in between; a handshake line (GPIO2 or
  GPIO0, both straps); chip select on a strap pin that must be low at every
  module reset; the board polling as master. Half duplex ([S9]).
- **What it avoids.** The baud-rate question. SPI is clocked by the board, so
  the board's oscillator error does not matter.
- **The UART stays in use anyway**: the ROM loader talks on it, so SPI adds a
  second link instead of replacing one.
- **Credentials, programming, WiFi loss.** As built.
- **Effort.** High, most of it on the module where nothing can be tested
  without hardware.

### 4. ESPHome on the module

- **What it is.** A firmware generator configured in YAML; runtime code under
  GPLv3 ([S18] `LICENSE`). It has no routing, NAT, PPP or SLIP component
  ([S18], component list read 2026-12-23). Its `uart_tcp` component bridges
  one TCP connection to the UART, "plain TCP with no encryption and no
  authentication"; `oxan/esphome-stream-server` does the same, GPLv3 ([S18]).
- **Throughput.** DDP is UDP and has no path. For one TCP stream: the main
  loop runs every 16 ms and the UART buffer defaults to 256 bytes ([S18]),
  which bounds a polled bridge to about 16 kB/s unless both are changed (an
  inference from those two numbers, not a measurement).
- **Where "native Home Assistant" belongs.** On the board, so that it works
  on the wire, which is the main transport. On the module it would exist only
  when the cable is out.
- **Credentials.** Compiled into the firmware from `secrets.yaml`, or entered
  on its fallback access point or over Improv serial ([S18]).
- **Programming.** The image is built by ESPHome, outside this repo. In place
  through the ROM loader like any image; afterwards ESPHome updates itself
  over WiFi.
- **Licence.** A YAML file is not GPL code, but any custom component for the
  bridge would be, and this repo takes none
  ([Architecture](architecture.md), decisions).
- **Effort.** Low to get a module on the network, with nothing netdmd needs.

### Built: the module as a network card on the UART

Option 1's wire with option 3's layer. Espressif does this for the ESP32
family as ESP-Hosted, "802.3 Ethernet interface" to the host ([S19]); it has
no ESP8266 version, and no ESP8266 firmware doing it was found.

- **Throughput.** 32.8 a second at the 4.2 Mbaud the board uses; 16.4 to 19.5
  at the library's default ([UART](#uart)). Independent of pixel
  values.
- **Credentials, programming, WiFi loss, licences.** The sections below.
- **Effort.** Medium, and spent: what remains is the bench.

## The design as built

```
 access point                 ESP-12 (src/esp)                    board (lib/netif_esp)
 ------------                 ----------------                    ---------------------
              802.11   station interface                  UART0 <-> USART2, PD6/PD5
   frames  <--------->  tap on receive, inject on send  <=================> HostLink
                        ModuleLink: heartbeat, baud,       COBS + CRC-16    Controller
                        queue, setup-portal rule           RTS: GPIO15->PA4 EspWifi: LwIP "wl" interface
                                                           reset PA0, GPIO0 PA3   (DHCP, ARP, everything above)
```

- **The module holds no IP address that matters.** The board's LwIP runs
  DHCP, ARP and everything above over the frames it is handed. The board's
  interface takes the module's station MAC address, because an access point
  delivers only to the address that associated.
- **One interface at a time.** WiFi runs only while the wired link has been
  down for five seconds, and stops two seconds after it returns
  (`Failover`, `lib/netif_esp/include/netif_esp/failover.h`). A wired display
  never starts the radio. One interface up at a time also keeps LwIP's
  routing unambiguous: with two interfaces in one subnet it picks whichever
  was added last ([S14] `ip4_route`).
- **Off means reset.** While WiFi is not wanted the board holds the module's
  reset low: no radio, no stray access point from whatever firmware is on it.
- **The module speaks only when spoken to.** Until it hears a valid `Hello`
  it sends nothing and keeps its radio off. Under a board firmware that does
  not know it (PIN2DMD restored), it is inert.

Where the code is:

| Path | What | Runs on |
|---|---|---|
| `lib/netif_esp/src/*.cpp` | Framing, protocol, both link state machines, baud planning, ROM-loader client, update policy | Board, module, host tests |
| `lib/netif_esp/src/stm32/` | USART2 with DMA, pins, the LwIP interface, the bench bridge | Board only (`#if defined(ARDUINO_ARCH_STM32)`) |
| `src/esp/` | Module firmware: UART, radio, setup portal | Module |
| `lib/netif_esp/examples/esp_bridge/` | Bench firmware: PC serial port to the module | Board, bench only |
| `test/test_wifi_*` | 55 unit tests and the simulated wire | Host |

### The link protocol

Version 1. Defined in `lib/netif_esp/include/netif_esp/protocol.h`.

A frame on the wire is `COBS( type | payload | CRC-16 )` followed by a zero
byte.

- **COBS** (Cheshire and Baker, 1999, [S20]) removes every zero from the
  frame for one extra byte per 254, so the zero terminator is unambiguous and
  the size is bounded: no payload makes a frame more than 0.5 percent longer.
  After noise the receiver is in step again at the next zero.
- **CRC-16/CCITT-FALSE** over type and payload, sent high byte first. The
  ROM's boot text at 74880 baud, a wrong baud rate and a lost byte all end as
  a dropped, counted frame.
- Fields inside payloads are little-endian.

| Type | Direction | Payload |
|---|---|---|
| `0x01` Ethernet | both | One Ethernet II frame without FCS, 14 to 1514 bytes |
| `0x10` Hello | board to module | Protocol version; flags: radio on, setup portal allowed, ready for frames from the air. Sent every second: the heartbeat, and the board's wish |
| `0x11` SetBaud | board to module | The module's UART divider (32 bits) |
| `0x12` SetCredentials | board to module | Flags (store in flash or keep in RAM); SSID; passphrase |
| `0x13` Command | board to module | 1 forget the stored network, 2 restart |
| `0x20` Status | module to board | Answer to every Hello, and sent on any change: protocol version, radio state, flags, RSSI, channel, last disconnect reason, MAC address, firmware build, uptime in ms, drop and error counters, SSID |
| `0x21` BaudAck | module to board | The divider, echoed at the old rate before the module switches |
| `0x22` Log | module to board | One line of text |

The radio state in Status is the interface's link state on the board:
`Connected` raises the link, anything else drops it.

The module forwards frames from the air only while the last Hello had the
"ready" flag, which the board sets once the link is up. During bring-up the
module's queue holds nothing but its own answers: at 115200 baud a single
full frame ahead of a Status would delay it by 131 ms.

### Bring-up and the heartbeat

`HostLink` (`lib/netif_esp/src/host_link.cpp`), every step driven by
`poll(now_ms)`:

1. **Disabled.** Reset held.
2. **Reset** for 20 ms, then 400 ms for the module to start. Everything
   received is discarded.
3. **Probing** at the base rate, 115200, always starting from the nominal
   clock: a Hello every 200 ms. The base rate is tried as is, then
   2.5 percent slow, then 2.5 percent fast, 1.2 s each, which finds a module
   even when the board's clock is 5 percent off. No answer after 3.6 s:
   **Absent**.
4. **Calibrating** for 2 s: each Status carries the module's uptime, and the
   board compares the module's milliseconds with its own. A result more than
   4 percent from the probing step that worked contradicts the fact that the
   UART worked, and is not used; after 6 s without a usable result the plan
   is made for the probing step instead.
5. **SetBaud**, BaudAck at the old rate, both sides switch, and the board
   must get an answer at the new rate within a second.
6. **Up.** Hello every second, now with the "ready" flag. No valid frame for
   3.5 s is a failure; 12 s while the module reports its setup page up, whose
   web server can hold the module for a client's 5 s read timeout. If the
   rate stays at 115200, the board's divider moves to the one for the clock
   as measured.

Failures, all of which end in a reset of the module and a new attempt:

| Failure | Detected by | Effect on the rate |
|---|---|---|
| No answer while probing | 3.6 s | none: goes to Absent |
| Module firmware of another protocol version | its Status | none: goes to Absent |
| No BaudAck, or no answer at the new rate | 0.4 s twice, or 1 s | limit halved |
| More than 16 damaged frames in 10 s | CRC failures on either side | limit halved |
| Silence for 3.5 s with damaged frames arriving | heartbeat | limit halved |
| Silence for 3.5 s with nothing arriving | heartbeat | none: the module restarted |
| The module never lets the board send | 2 s with a full queue | none |
| The board's transmitter never goes idle for the rate switch | 0.4 s | limit halved |

Four failures in a row, or no answer, put the link in **Absent**: reset held,
next attempt after 10 s, then 30 s, 60 s, and every 5 minutes. A halved limit
stays for the power cycle. The module has the matching rules: no valid frame
within 1.5 s of a rate switch and it returns to the base rate; no Hello for
3.5 s and it turns the radio off and returns to the base rate.

### Baud rate and the board's clock

The board's milliseconds and its UART clock come from the same oscillator.
If the board counts 2040 ms while the module's crystal counts 2000, the
board's clock is 2 percent fast, and so is every baud rate it makes.
`ClockRatio` measures that during the two seconds of calibration, and
`plan_baud` then searches the divider pairs for the clock as measured.

A sample can only be late, never early. The module stamps a Status before
it sends it and the board notes the time after it arrived, so a stamp taken
before a slow call, a frame queued behind others, or a main loop that came
round late all make that sample's "board time minus module time" too large.
The estimate is therefore the slope of the lower edge of the samples (the
longest side of their lower convex hull, at least a second long): late
samples drop out, however many, as long as two good ones are far enough
apart. A millisecond of rounding at each end resolves about 0.2 percent.
On the module, every call that can take long is made after that poll's
answers are queued (`ModuleLink::apply_radio`): switching the ESP8266's
radio on alone takes 100 ms.
Because both dividers can move, a pair within 0.5 percent exists at 1 Mbaud
or more for any error up to 6 percent (unit test
`test_baud_plan_any_clock_error`).

The measured error is in `EspWifiInfo::clock_ppm`, and
`tools/netdmd_update.py status` shows it with the link's rate.

A pair that fits can still be a slow one. With the limit at 4.3 Mbaud, an
accurate clock gets 4,210,526 baud. Measured on the board (2026-12-23), on
its internal oscillator: 21,711 ppm fast, 3,076,923 baud, no damaged frames,
and 7 to 18 of the sender's 20 pictures a second. After the move to the
external clock: 0 ppm, 4,210,526 baud, 18 pictures a second.

So the board uses the accurate clock as soon as there is one
([platform.md](platform.md#clock)), and `HostLink::clock_changed` then starts
the link again: it measures the clock anew and picks the rate from the top.
The picture stops for the few seconds that takes.

### Flow control

- **Module to board:** none needed. The board receives by DMA into an 8 KB
  ring, 19 ms of line at 4.2 Mbaud, and the main loop empties it. One thing
  takes longer than that: the arithmetic of an encrypted Home Assistant
  connection, 30 ms. Frames that arrive during it can be lost.
- **Board to module:** the module's UART raises RTS (GPIO15, the board's
  PA4) when its 128-byte receive FIFO holds 56 bytes. The board sends in DMA
  transfers of at most 64 bytes and reads PA4 before each, so a transfer that
  starts as RTS rises still fits. The ESP8266 Arduino core has no call for
  hardware flow control; `src/esp/main.cpp` sets `UART_CONF1` directly ([S1]
  11.3.10).
- RTS is looked at only while the module's firmware runs. Toward the ROM
  loader, and in the bench bridge, the board sends regardless: to the ROM
  GPIO15 is a strap, not a signal.
- The board never drives PA4. PB5 (the module's CTS), PA5 and PA6 are left
  unconfigured on the board; the module pulls its ends up.

### Credentials

WiFi credentials are configuration. There are none in the source, in the
build, or in git.

**Where they are stored:** in the module's flash, in the SDK's own
configuration sectors, the last 12 KB of the 4 MB (0x3FD000 to 0x3FFFFF,
[S5] `core_esp8266_main.cpp`), as every ESP8266 firmware stores them. They
are not encrypted: the ESP8266 has no flash encryption, and whoever holds the
board can read the module's flash through the ROM loader. Programming the
module's firmware does not touch those sectors, so the network survives a
firmware update.

**How they get there:** two ways, both ending in the same store.

1. **The setup access point.** A module that is wanted (cable out), has no
   network stored and is allowed to (`EspWifiConfig::portal_allowed`,
   default true) opens an open network `netdmd-setup-XXXX` (the last two
   bytes of its MAC address) with one page at `http://192.168.4.1/`: network
   name, with the networks it can see offered, and passphrase. A phone that
   joins is taken to the page by itself. Saving stores the network and closes
   the access point. The module's LED blinks while it is up.
   The rules (`ModuleLink::update_portal`, unit test `test_setup_portal_rules`):
   it never opens while a network is stored, even an unreachable one; it
   closes after ten minutes and stays closed until the module restarts; the
   board can forbid it. Within those ten minutes anyone in range can give the
   display a network to join. Nobody can read one back: the page never shows
   a stored passphrase.
2. **From the board:** `EspWifi::set_credentials(ssid, passphrase)`, for
   whatever configuration the platform grows (an SD card file, a page on the
   wired network, a serial console). The board keeps the copy in RAM and
   gives it again whenever the module reports it has none.

`EspWifi::forget_credentials()` erases the stored network.

The source of truth is the module. The alternative, the board storing the
credentials and the module keeping them in RAM only, is what the protocol's
"keep in RAM" flag is for; it becomes attractive when the board has a
configuration store, which it does not yet (`config.h`: "comes later").

### WiFi loss and other failures

| Event | What happens |
|---|---|
| Module missing, blank, or holding other firmware | Probing gets no answer: Absent in 4 s, reset held, retried at growing intervals. The display is unaffected |
| No network stored | Radio state `NoCredentials` or `Portal`; the interface's link stays down |
| Access point gone, or wrong passphrase | The module's SDK keeps retrying. Status goes to `Connecting` with the reason code; the board drops the interface's link at once and restores the default route to the wired interface. The compositor falls back to idle content after the stream timeout, as for any silent sender |
| Access point back | Status `Connected`; link up; LwIP checks its lease again |
| Module restarts (watchdog, brown-out) | It comes back at the base rate and silent. The board notices in 3.5 s, resets it and brings the link up again: about 6 s, plus the time to associate |
| Board restarts | The board resets the module at start-up |
| Board firmware hangs | The module turns its radio off after 3.5 s |
| A client holds the setup page's web server | The module's loop can stop for up to 5 s. The board waits 12 s while the setup page is up |
| Line errors | Frames fail their CRC and are dropped. TCP retransmits; a DDP frame misses a packet. Enough of them lower the rate |
| More frames arrive than the UART carries | The module drops whole frames at the tail of its 16 KB queue and counts them (`EspWifiInfo::module_dropped`) |
| Cable plugged in | After 2 s the module goes into reset and the wired interface carries on |
| The address changes, either way | Home Assistant follows by itself, because the display signs off and announces itself again until it does ([Home Assistant](home-assistant.md)) |

### In-place programming

The board programs the module through the ESP8266's ROM loader: GPIO0 low at
reset, then Espressif's serial protocol on the same UART. `RomLoader`
(`lib/netif_esp/src/rom_loader.cpp`) is written from Espressif's protocol
description ([S6], [S7]); esptool's source is GPL and none of it is used.

What it does, at 115200 baud, driven by `poll()`:

1. Reset with GPIO0 low; 150 ms for the ROM, whose boot text is discarded;
   GPIO0 released.
2. `SYNC` (0x08) until answered, up to 16 times, three resets. The ROM
   measures the baud rate from the sync packet itself. No answer: failed in
   under 10 s.
3. `FLASH_BEGIN` (0x02): the ROM erases here, and takes up to 40 ms a KB.
   The size sent is corrected for a fault in the ESP8266 ROM, which erases
   more than it is asked to ([S7] appendix A.2; `rom_erase_size`).
4. `FLASH_DATA` (0x03), 1024 bytes a block, each with its checksum and
   acknowledged by the ROM after it has written the block. A refused block
   is sent again, three times at most. A block that gets no answer fails the
   update: answers carry no sequence number, so repeating after silence could
   pair a late answer with the wrong block.
5. Reset. No `FLASH_END`: the ROM's own restart is a jump, and the board has
   the reset pin.

Only commands the ROM itself has are used; nothing is uploaded to the
module's RAM. A 323 KB image takes 33 s (measured 2026-12-23): 316 blocks at
11.5 kB/s are 29 s on the wire, and the ROM erases and writes in between.

**The image** is `.pio/build/esp12/firmware.bin`, written at offset 0 as
built. Its header carries the flash settings the environment sets: DOUT mode
(works with any flash chip), 40 MHz, 4 MB (checked 2026-12-23: bytes
`e9 02 03 40`). It stands behind the board's firmware in the same slot, put
there by `tools/netdmd_update.py`, and the board reads it from its own flash
(`moduleImage()` in `src/target/update.cpp`).

**The build number** is the image's own CRC, which the Arduino core's
`elf2bin.py` writes at offset 0x1014. The module firmware reports it in every
Status (`__crc_val`), and `netdmd_update.py` puts the same four bytes into the
slot's header. The same source gives the same number, so an update that does
not change the module leaves it alone. A board that carries an image therefore knows whether the module runs
it. The module also checks the CRC of its own flash at start-up
(`ESP.checkFlashCRC()`) and reports the result, which is the verification
after an update (`Controller::update_verified`): the ROM has no command to
read flash back or checksum it ([S6]).

**When it happens** (`Controller`, unit tests in `test_wifi_loader`):

- `EspWifi::start_check(now_ms)`: starts the module, cable or not, asks what
  it runs, programs it if that is another build or nothing, and asks again.
  The radio stays off while the cable is in. The result is `Matches`,
  `Absent` (not even the ROM answered) or `Failed`. The firmware calls it
  after every update, after going back from one, and when the module turns out
  to run another build while WiFi is in use; once in a run at most.
- `EspWifi::start_update(now_ms)`: programs without asking first. Not used by
  the firmware, nor is `EspWifiConfig::auto_update`.
- A failed update leaves the module unprogrammed and held in reset, and the
  display as it is without WiFi.

**Restoring the vendor's WiFi firmware** is the same procedure with three
files and three offsets (`RomLoader::start` takes an offset), or the bench
bridge and esptool. It is not wired into `EspWifi`.

## Resources taken on the STM32

| Resource | Use |
|---|---|
| USART2 | The link. 8N1. No interrupt enabled |
| DMA1 Stream 5, channel 4 | USART2 receive, circular, into an 8 KB ring ([S11] table 43) |
| DMA1 Stream 6, channel 4 | USART2 transmit, 64 bytes at a time ([S11] table 43) |
| Interrupts | None. Both directions are polled |
| PD5, PD6 | USART2 TX and RX, alternate function 7; pull-up on RX |
| PA0 | Module reset: driven low, or input with pull-up |
| PA3 | Module GPIO0: driven low to enter the ROM loader, else input with pull-up |
| PC0 | Module GPIO2: input with pull-up, never driven (the ROM drives it in loader mode, [S6]) |
| PA4 | Module GPIO15, its RTS: input, never driven |
| PA5, PA6, PB5 | Not configured. SPI1 is not used |
| RAM | 17.8 KB static: 8.3 KB receive ring, 4 KB transmit queue, 5.5 KB state including the programmer's buffers |
| Flash | 12.5 KB of code, plus the module's image, 323 KB, in each slot |
| LwIP | One more `netif`; frames in are copied into `PBUF_POOL` buffers |

Measured on a build against the platform's libraries
([below](#what-is-verified-and-how)). TIM14 and its interrupt are
STM32Ethernet's, not this library's.

## What the platform has to provide

The board's Ethernet and LwIP set-up is in `src/target`, with `STM32duino
LwIP` 2.2.1 and `STM32Ethernet` 1.6.1. Against those versions, this is what
the WiFi interface needs.

1. **LwIP's own checksums, switchable per interface.** STM32Ethernet's
   default options define `CHECKSUM_BY_HARDWARE`, which compiles LwIP's
   checksum code out. A packet that leaves through the module passes no
   Ethernet MAC, so it would go out with a zero checksum and be dropped by
   its receiver. Software checksums on for everything is not the fix either:
   STM32Ethernet switches the MAC's checksum insertion on unconditionally
   (`ethernetif.cpp`, `ChecksumMode = ETH_CHECKSUM_BY_HARDWARE`), and that MAC
   produces a wrong ICMP checksum when the field is not zero ([S11],
   "Transmit checksum offload"). So: compile them in, enable per-interface
   control, and let `EspWifi` switch them off for the wired interface.
   `esp_wifi.cpp` refuses to compile otherwise, with this page's name in the
   error. A file `STM32lwipopts.h` on the include path of every library:

   ```c
   #ifndef STM32LWIPOPTS_H
   #define STM32LWIPOPTS_H
   #include "lwipopts_default.h"
   #undef CHECKSUM_GEN_IP
   #undef CHECKSUM_GEN_UDP
   #undef CHECKSUM_GEN_TCP
   #undef CHECKSUM_GEN_ICMP
   #undef CHECKSUM_CHECK_IP
   #undef CHECKSUM_CHECK_UDP
   #undef CHECKSUM_CHECK_TCP
   #define CHECKSUM_GEN_IP 1
   #define CHECKSUM_GEN_UDP 1
   #define CHECKSUM_GEN_TCP 1
   #define CHECKSUM_GEN_ICMP 1
   #define CHECKSUM_CHECK_IP 1
   #define CHECKSUM_CHECK_UDP 1
   #define CHECKSUM_CHECK_TCP 1
   #define LWIP_CHECKSUM_CTRL_PER_NETIF 1
   #endif
   ```

   `lwipopts_extra.h` cannot do it: the defaults are defined after it is
   included. The scratch build used a folder added with `-I` in
   `build_flags`.
2. **One context for LwIP.** STM32Ethernet runs LwIP from a TIM14 interrupt
   every millisecond (`stm32_eth.cpp`). `EspWifi::poll` calls into LwIP and
   LwIP calls into the link's transmit queue; the two must not interleave.
   `EspWifiConfig::lwip_lock` and `lwip_unlock` are called around every such
   use. With STM32Ethernet's scheduler as it is, they mask and unmask that
   interrupt (the example below). The same holds for every LwIP call the
   platform makes from the main loop; that is the platform's own question.
3. **`poll()` on every pass of the main loop**, and a pass at least every
   30 ms. Longer stalls overflow the receive ring; the frames are lost and
   their CRCs catch it.
4. **Hands off** USART2, DMA1 Streams 5 and 6, and PA0, PA3, PA4, PC0, PD5,
   PD6. No `HardwareSerial` on USART2. PA5, PA6 and PB5 left alone. If the
   panel driver wants DMA1 Stream 5 or 6, say so: transmit can move off DMA.
5. **A fixed PCLK1 after `begin()`.** If the clock source is switched at run
   time, do it before.
6. **Listeners on any address.** A socket bound to the wired interface's
   address is not reachable over WiFi. STM32Ethernet's server and UDP classes
   bind to any.
7. **The wired link's state**, as a bool, for `poll()`.
8. **Never blocking on the wire.** `Ethernet.begin(mac)` waits for a DHCP
   lease up to its timeout (`STM32Ethernet.cpp`, `beginWithDHCP`); a display
   with no cable has to get past that for WiFi to matter.

If WiFi is never wired in, one line is still worth having: PA0 driven low at
start-up keeps whatever firmware is on the module from running its own
access point.

## Adding it to the board firmware

```cpp
#include <STM32Ethernet.h>

#include "netif_esp/esp_wifi.h"

extern struct netif gnetif;            // STM32Ethernet's interface

static netif_esp::EspWifi wifi;        // static: it holds 5 KB

static void lwip_lock() { HAL_NVIC_DisableIRQ(TIM8_TRG_COM_TIM14_IRQn); }
static void lwip_unlock() { HAL_NVIC_EnableIRQ(TIM8_TRG_COM_TIM14_IRQn); }

void setup() {
  // ... Ethernet first: LwIP has to be initialised ...
  netif_esp::EspWifiConfig cfg;
  cfg.wired_netif = &gnetif;
  cfg.lwip_lock = lwip_lock;
  cfg.lwip_unlock = lwip_unlock;
  wifi.begin(cfg);
}

void loop() {
  wifi.poll(millis(), Ethernet.linkStatus() == LinkON);
  // ...
}
```

With the module's image at hand, also set `cfg.image`, `cfg.image_size` and
`cfg.image_build`; without them the board cannot program the module.

`wifi.info(&info)` gives the idle screen and Home Assistant what there is to
show: link and radio state, SSID, RSSI, IP address, baud rate, measured clock
error, module build, counters, update progress. `cfg.module_log` receives the
module's log lines.

These lines were compiled, as written, against the platform's libraries.

## The module firmware

`[env:esp12]` in `platformio.ini`: ESP8266 Arduino core 3.1.2, board
`esp12e`, CPU at 160 MHz, flash mode DOUT. 319 KB of flash; 53.9 KB of the
80 KB of RAM static, of which 16 KB is the queue toward the board (one
128x32 DDP frame is 13 KB of it).

- **Receive** is a tap, not a diversion. Core 3.1.2 calls LwIP's
  `ethernet_input` directly for every received frame; the `netif->input`
  pointer is an asserting stub, and the change that makes it overridable is
  in no tagged core release ([S13], PR 64). The core's `phy_capture` hook
  sees every frame of the station interface in both directions; the firmware
  copies received ARP and IPv4 frames to the board from it, the way the
  core's own Netdump library captures. The module's stack sees the same
  frames and drops them: nothing is addressed to it.
- **Transmit** is the station interface's `linkoutput` with a buffer
  allocated as `PBUF_RAW_TX`, which leaves the driver its header room.
- **The station has a link-local address** made from its MAC address,
  169.254.x.y, and never uses it. With an address configured the SDK treats
  the station as fully up the moment it is associated.
- **The serial port has its own driver**, with a ring each way that the
  UART's interrupt empties and fills. The core's driver has no buffer for
  sending: a write goes into the 128-byte FIFO, which is empty again after
  0.3 ms at 4.2 Mbaud, long before the main loop comes round. Sending starts
  in the capture hook, with the first frame of a burst.
- **Modem sleep is off**: the display is mains powered, and sleep holds
  frames back at the access point for up to a beacon interval.
- **The LED** (GPIO2, on the module): lit when associated, blinking while the
  setup access point is up.
- It is never uploaded by PlatformIO; there is no upload port.

## What is verified, and how

Run on 2026-12-23, in this worktree.

| What | How | Result |
|---|---|---|
| Framing, queue, protocol encoding, baud planning, clock measurement with late samples | `pio test -e native -f test_wifi_framing` | 14 tests pass |
| Bring-up, baud agreement with the clock 0.7 to 4 percent off, frames both ways, every failure in the table above, portal rules, failover | `pio test -e native -f test_wifi_link`: the real `HostLink` and `ModuleLink` against each other over a simulated UART that garbles bytes when the two rates differ by 3 percent, with a radio whose calls block | 26 tests pass |
| ROM-loader client, erase-size correction, update policy | `pio test -e native -f test_wifi_loader`: against a model of the ROM written from the same documents | 15 tests pass |
| Everything else in the repo | `pio test -e native` | 64 of 64 pass (9 were there before) |
| Module firmware | `pio run -e esp12` | Builds, no warnings in this module's code |
| Board firmware and the other environments | `pio run -e nucleo_f439zi`, `-e hub75_bringup`, `-e sim` | Build; none of them uses this library yet |
| Board side: USART2 driver, LwIP interface, the lines in "Adding it", with the image linked | A scratch project outside the repo with `STM32duino LwIP` 2.2.1, `STM32Ethernet` 1.6.1 and the options file above | Compiles and links, no warnings. Not run |
| The checksum guard | The same project without the options file | Fails to compile with the intended message |
| Bench bridge example | A second scratch project, no LwIP | Compiles and links. Not run |
| The compile-only code, read against the vendor sources | A second reader with no part in writing it checked the module firmware against the ESP8266 core's source, the USART2 driver against the device header, and the LwIP interface against the platform's libraries | Six findings, all fixed, five of them now covered by a test. Nothing found in the USART2 driver |

The first of those findings would have stopped the link on the bench: the
module stamped its Status before switching the radio on, a call that takes
100 ms, and sent it after. The board's clock would have measured 5 percent
slow on every bring-up, and no rate switch would have succeeded. The
simulated radio in the tests returned at once, so 48 passing tests said
nothing about it. It now blocks (`test_radio_that_blocks_does_not_skew_the_clock`),
and the measurement no longer trusts a single sample.

**Not verified, and cannot be without the board:** anything that touches the
module, the pins, the UART at any rate, the radio, LwIP with two interfaces,
or the ROM loader itself. The ROM model in the tests and the client were
written by the same hand from the same documents, so a misreading of the
protocol passes the tests and fails on the bench.

## Bench checklist

After
[Backup, restore and flashing](flashing.md) step 1. Results so far are in
[First run](#first-run-2026-12-23). Power the board from its 5 V supply (JP3 on E5V), not from the ST-Link's
USB alone: the 3.3 V budget on USB is 300 mA. About two hours in all.

1. **Look before touching** (5 min). Multimeter on the module: VCC 3.3 V;
   GPIO15 (PA4) at 0 V; RST, GPIO0, GPIO2 near 3.3 V with the board running
   netdmd without this library. Record the module's marking (ESP-12, 12E or
   12F) and take a photo. *Pass: straps as stated.*
2. **Bridge firmware** (15 min). `pio run -e esp_bridge`, and flash it per
   `flashing.md`. Blue LED on: module held in its ROM loader, ST-Link virtual
   COM port bridged to it at 115200. The panel stays dark meanwhile.
3. **Identify the module, writing nothing** (10 min). On Windows, with
   esptool 4.8.1 in a virtual environment, started through
   `tools/esptool_stlink.py`: esptool alone cannot connect, because the
   ST-Link loses bytes each time pyserial applies the port settings again.
   The same wrapper goes in front of the esptool commands below.

   ```
   python esptool_stlink.py --chip esp8266 --port COMx --baud 115200 --before no_reset --after no_reset flash_id
   ```

   *Pass: chip is ESP8266EX; flash size 4 MB.* If the flash is smaller, stop:
   the image header and `board_build` settings need changing first.
   Reset the board between esptool runs (each run needs a fresh ROM loader).
   The spellings are esptool 4's; version 5 writes `flash-id`, `read-flash`,
   `write-flash` and `no-reset`.
4. **Back up the module** (15 min). Twice, and compare:

   ```
   py -m esptool --port COMx --baud 115200 --before no_reset --after no_reset read_flash 0 0x400000 esp12-flash-read1.bin
   ```

   About six minutes each. The file may hold a WiFi passphrase from an
   earlier esp-link set-up: it is private, stays beside the board's flash
   backup, and never goes in git. Run `strings` on it and record what
   firmware it was.
5. **First programming, with the known tool** (5 min):

   ```
   py -m esptool --port COMx --baud 115200 --before no_reset --after no_reset write_flash --flash_mode dout --flash_size 4MB 0x0 firmware.bin
   ```

   Then power-cycle with MENU held (the bridge starts the module's firmware
   instead of the ROM). The module prints nothing: it waits to be spoken to.
   *Pass: esptool reports the hash verified.*
6. **Link** (20 min). Board firmware with `EspWifi` added as above,
   `cfg.module_log` printing to `Serial`, no network cable. *Pass, within
   10 s of start-up:* `info.link` is `Up`; a log line `esp12 build ... heap
   ... reset: ...`; `info.baud` 2500000 or 2105263; `info.rx_errors` not
   growing. **Record `info.clock_ppm` and the free heap.** If the link stays
   at 115200 or `Absent`, read `info.fault` against the failure table.
7. **Credentials** (10 min). The module's LED blinks; a phone sees
   `netdmd-setup-XXXX`; the page opens; enter the network. *Pass:* LED
   steady, `info.radio` `Connected`, `info.ip` not zero, the display answers
   `ping`, and the lease shows in UniFi under the name `netdmd` with the
   module's MAC address.
8. **Is the module's own stack quiet** (10 min). Packet capture on the
   wireless network while pinging and opening a TCP port on the display.
   *Pass: one answer per request, no TCP resets or ICMP errors from the
   link-local address.*
9. **Frames** (20 min). A DDP sender, such as `tools/ddp_send.py`, at
   128x32 and 10 a second for ten minutes. *Pass:* picture steady,
   `module_dropped` and `rx_errors` not growing. Then raise the rate until
   `module_dropped` grows and record it against the table in
   [UART](#uart). DMDStream the same way.
10. **Power** (10 min). Scope or meter on 3.3 V at the module while it
    associates and under load. *Pass: no dip below 3.0 V, no board reset, no
    change in the panel.* If it dips: a bulk capacitor at the module, or a
    lower transmit power.
11. **Failover** (10 min). Cable in: within 2 s the LED goes dark and the
    wired address answers. Cable out: WiFi answers within about 15 s.
    Access point off and on: the display falls back to idle content and
    comes back. Board reset button: comes back.
12. **The board's own programmer.** Passed 2026-12-23, first try: 33 s, the
    module reports the new build with its own flash check passed, and joined
    the stored network again. As part of an update, with the rest of its
    tests: [Updates over the network](updates.md#tests-on-the-display).
13. **Regression** (5 min). Cable in, WiFi code present: the display behaves
    as before, and `poll()` is not visible in the panel's refresh.
14. **Under PIN2DMD.** When the restore test of `flashing.md` runs: the
    module must stay dark (LED off, no access point).

## First run, 2026-12-23

Steps 2 to 6 of the checklist.

| What | Result |
|---|---|
| Module | ESP8266EX, 26 MHz crystal, 4 MB flash (Winbond, id ef 4016) |
| What was on it | Espressif's AT firmware, SDK compiled 2016-08-09. No esp-link |
| Backup | Taken, and compared with the module by checksum (`verify_flash`): same |
| Programming with esptool | 21 s, hash verified |
| Link | Up 2.5 s after the module is started, 2,105,263 baud, clock error 0 ppm, no damaged frame |
| Free memory on the module | 28,352 bytes of heap |
| Setup network | `netdmd-setup-XXXX`, open, channel 1, seen from the PC at 90 percent |
| Board | 188,056 bytes of main RAM and 63,136 of core-coupled RAM used; 6,808 bytes of stack never used; longest loop pass 4.7 ms with WiFi running |

The network was then entered on the setup page, and the display joined
it (channel 2, -41 to -54 dBm).

| A stream of 20 full pictures, 180 packets a second | Packets arrived, a second | Counted as lost by the module, a second | Whole pictures a second |
|---|---|---|---|
| WiFi, link at 2.1 Mbaud, the core's serial driver | 50 to 58 | 3 to 6 | 0.8 to 1.6 |
| WiFi, link at 4.2 Mbaud, the core's serial driver | 168.0 | 14.4 | 18.3 |
| **WiFi, link at 4.2 Mbaud, interrupt-driven sending** | **168.8** | **1.6** | **18.8** |
| Cable, same board firmware | 179 | none | 19.9 |

A picture is nine packets and one lost packet spoils it. At 2.1 Mbaud the link
carries 16 pictures a second, too few for this stream, and most of the loss
never reached the module's counter. The likely reason, not tested: with its
queue full the module's main loop spent its time feeding the serial port, two
milliseconds at a stretch, and the radio's own buffers ran over. That loop is
gone. The runs were 15 to 30 seconds long, the first one 94. No frame was
damaged at either speed. About one picture a second is still lost; where is
not known.

| Changeover | Result |
|---|---|
| Cable really pulled, and the board restarted without it | WiFi up by itself; after the cable went back in, the wired address answered |
| Cable test on | WiFi address after 8.5 s, Home Assistant connected 8.1 s later |
| Cable test off | Wired link after 2.1 s, Home Assistant connected 18.3 s later |

Three faults the tests could not show:

- **Home Assistant lost the display after the change from WiFi back to the
  cable**, and was still trying the old address three minutes later. It
  ignores an announced address while it takes the old connection for alive,
  and an announcement that repeats what it has heard does not make it look
  again. The display now signs off and comes back until a client connects
  (`lib/ha_mdns`, `MdnsResponder::poll`).

- **The module froze at start-up** when the board's first Hello arrived during
  the module's flash check, and its watchdog reset it, over and over. The
  board saw only silence (`NoAnswer`). `src/esp/main.cpp` had switched on the
  UART's receive timeout, which the core's interrupt handler never clears
  while fewer bytes wait than its "FIFO full" mark. Removed. The crash report
  was read out of the board's receive ring through the ST-Link
  (`ST-LINK_CLI -Dump`), which works for any later fault of that kind.
- **esptool could not connect** through the ST-Link: see step 3.

Not run yet: steps 1, 8, 10, 12 and 14, and the ten-minute run of step 9.

## Open risks

1. **Frame tap and injection** (`phy_capture`, `linkoutput`) work on the chip:
   see First run. They are interfaces of core 3.1.2; a later core may change
   them.
2. **The station with a link-local address** stays associated and passes
   frames. Whether the module's own stack keeps quiet is checklist 8.
3. **Multi-megabaud on this PCB.** Clean at 4.2 Mbaud over runs of half a
   minute. If frames fail later, the link lowers its own rate, down to 115200,
   where a 64x32 frame takes half a second.
4. **RTS on a strap pin.** GPIO15 has to be low at reset and is then driven
   by the module. The board never drives it; if a later change does, the
   module stops booting.
5. **The board's oscillator.** Measured at bring-up, then assumed stable.
   The panels warm the board. If the error moves by more than about
   2 to 3 percent after calibration the link sees damaged frames and renegotiates;
   the thresholds are untried.
6. **The ROM loader client** has met only its own model of the ROM, and the
   erase fault is modelled from Espressif's description of the workaround.
7. **3.3 V current.** The Nucleo's regulator gives 500 mA for the MCU at
   180 MHz, the Ethernet PHY and the module, and Espressif asks for 500 mA
   for the module alone. Checklist 10.
8. **Flash size and module variant are assumed**: 4 MB (from the vendor's
   flashing address), and an ESP-12 with the usual reset network. Checklist 1
   and 3.
9. **Memory on the module.** About 30 KB of heap should remain; the firmware
   reports the real figure in its log line.
10. **Two interfaces in LwIP**: the default-route switch and DHCP on the
    second interface work (First run), for 3.5 hours so far.
11. **Concurrency with LwIP** depends on the lock the platform supplies
    ([above](#what-the-platform-has-to-provide), item 2).
12. **The setup access point is open** for up to ten minutes on an
    unconfigured module, and the stored passphrase is readable by whoever
    holds the board. Both are how ESP8266 devices are; `portal_allowed`
    turns the first off.
13. **Rate.** At most 32 full frames a second. Pinball at full rate over WiFi
    needs the SPI link.
14. **Multicast** (mDNS, IGMP): the display's announcements reach Home
    Assistant over WiFi. Questions sent to the group were not tested.
15. **Calls in the ESP8266 core that take time.** Two are known and allowed
    for: switching the radio on (100 ms) and the setup page's web server
    (up to 5 s). Another one that holds the module's main loop for more than
    3.5 s outside the setup page makes the board reset the module. The log
    line and `info.fault` show it.

## Licences

| What | Licence | How it is used |
|---|---|---|
| `lib/netif_esp`, `src/esp`, tests | This repo's | Written for it. No code copied |
| ESP8266 Arduino core 3.1.2 | LGPL 2.1 ([S5] `LICENSE`) | Linked into the module firmware only |
| Espressif NONOS SDK, inside the core | "Espressif MIT License", for use on the ESP8266 ([S5] `tools/sdk/License`) | Binary, linked into the module firmware |
| LwIP and the core's LwIP glue | BSD 3-clause ([S14] `COPYING`, [S13] file headers) | Module firmware; board firmware through the platform's library |
| esptool | GPL 2 or later | Not used in the build and not copied. Its documentation ([S6]) and Espressif's application note ([S7]) are the source for the ROM protocol; `rom_erase_size` implements the correction as [S7] describes it. The bench checklist runs esptool as a tool |
| COBS | An algorithm from a paper ([S20]) | Implemented here |

The module firmware is a separate program from the board firmware. A module
image in the same update file as the board firmware is two programs in one file.

## Sources

Read 2026-12-23. Documents were fetched and searched as text; quotations are
from those texts.

- **[S1]** Espressif, *ESP8266 Technical Reference* v1.7.
  <https://www.espressif.com/sites/default/files/documentation/esp8266-technical_reference_en.pdf>
- **[S2]** Espressif, *ESP8266EX Datasheet* v7.1.
  <https://www.espressif.com/sites/default/files/documentation/0a-esp8266ex_datasheet_en.pdf>
- **[S3]** Espressif, ESP8266_NONOS_SDK, `driver_lib/driver/uart.c`,
  `include/eagle_soc.h`. <https://github.com/espressif/ESP8266_NONOS_SDK>
- **[S4]** Espressif, ESP8266_RTOS_SDK, `examples/peripherals/spi/README.md`.
  <https://github.com/espressif/ESP8266_RTOS_SDK>
- **[S5]** esp8266/Arduino, tag 3.1.2: `libraries/SPISlave`,
  `libraries/lwIP_PPP`, `cores/esp8266/uart.cpp`, `core_esp8266_main.cpp`,
  `Esp.cpp`, `tools/elf2bin.py`, `tools/sdk/lwip2/include/lwip/napt.h`,
  `LICENSE`. <https://github.com/esp8266/Arduino/tree/3.1.2>. The installed
  package (`framework-arduinoespressif8266` 3.30102.0) was read as well.
- **[S6]** Espressif, esptool documentation for the ESP8266: "Serial
  Protocol" and "Boot Mode Selection".
  <https://docs.espressif.com/projects/esptool/en/latest/esp8266/advanced-topics/serial-protocol.html>
- **[S7]** Espressif, application note *ESP8266 Firmware Download Protocol*
  v1.2.
  <https://documentation.espressif.com/esp8266-sdk_application_note_firmware_download_protocol_en.pdf>
- **[S8]** Espressif, *ESP8266 Hardware Design Guidelines* v2.8.
  <https://www.espressif.com/sites/default/files/documentation/esp8266_hardware_design_guidelines_en.pdf>
- **[S9]** Espressif FAQ, SPI.
  <https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/spi.html>
- **[S10]** ST, DS9484 Rev 14, *STM32F437xx STM32F439xx* datasheet.
  <https://www.st.com/resource/en/datasheet/stm32f439zi.pdf>
- **[S11]** ST, RM0090 Rev 23, STM32F4 reference manual.
  <https://www.st.com/resource/en/reference_manual/dm00031020-stm32f405-415-stm32f407-417-stm32f427-437-and-stm32f429-439-advanced-arm-based-32-bit-mcus-stmicroelectronics.pdf>
- **[S12]** ST, UM1974 Rev 11, *STM32 Nucleo-144 boards (MB1137)*.
  <https://www.st.com/resource/en/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf>
- **[S13]** d-a-v/esp82xx-nonos-linklayer, the core's LwIP glue, at the
  commit core 3.1.2 pins (`8e3c4eec`): `glue-lwip/lwip-git.c`,
  `glue-esp/lwip-esp.c`; and pull request 64, "Allow overriding
  netif->input". <https://github.com/d-a-v/esp82xx-nonos-linklayer>
- **[S14]** LwIP 2.1.3 and the platform's 2.2.1: `src/core/ipv4/ip4.c`,
  `src/netif/slipif.c`, `src/netif/ppp/pppos.c`, `doc/ppp.txt`, `COPYING`.
  <https://github.com/lwip-tcpip/lwip>. STM32Ethernet 1.6.1
  (`src/lwipopts_default.h`, `src/utility/stm32_eth.cpp`,
  `src/utility/ethernetif.cpp`) was read from the installed library.
- **[S15]** martin-ger/esp_slip_router, `README.md`, `LICENSE`.
  <https://github.com/martin-ger/esp_slip_router>
- **[S16]** jeelabs/esp-link, `README.md`, `LICENSE.txt`.
  <https://github.com/jeelabs/esp-link>
- **[S17]** espressif/esp-at, branch `release/v2.3.0.0_esp8266`: `docs/en`,
  `LICENSE`. <https://github.com/espressif/esp-at/tree/release/v2.3.0.0_esp8266>
- **[S18]** esphome/esphome `LICENSE` and `esphome/core/application.h`;
  esphome-docs, `uart` and `uart_tcp` components; oxan/esphome-stream-server.
  <https://github.com/esphome/esphome>
- **[S19]** espressif/esp-hosted-mcu, `README.md`.
  <https://github.com/espressif/esp-hosted-mcu>
- **[S20]** S. Cheshire and M. Baker, "Consistent Overhead Byte Stuffing",
  IEEE/ACM Transactions on Networking, vol. 7, no. 2, 1999.
