# USB

The display on a USB cable, for a PC that should not depend on the network:
pinball at full speed, and everything else that works over the network.

Status, 2026-12-23: works on the display with Windows 11. What was tested and
what was not: [Checks](#checks).

## Use it

1. Plug a USB data cable from the PC into the Nucleo's micro-USB port **beside
   the Ethernet jack**. The other one is the programming port.
2. Windows 11 sets up a network adapter called "netdmd LED display" by itself.
   There is nothing to install.
3. The display is at **192.168.128.32** on that cable. The PC gets
   192.168.128.33.

The display still needs its own 5 V. USB does not power it.

For pinball, give that address to the pinball software exactly as for a
network display ([Pinball compatibility](pinball.md)):

```ini
[zedmdwifi]
enabled = true
wifi.address = 192.168.128.32
```

Updates work too: `tools/netdmd_update.py push 192.168.128.32`.

Good to know:

- **Only the PC on the cable can reach the display there.** Home Assistant on
  another machine needs Ethernet or WiFi. USB does not switch WiFi off, so
  pinball over USB and Home Assistant over WiFi go together.
- **The PC's internet connection is not affected.** The display names no
  router and no name server, so the PC sends nothing else that way.
- **After power-on USB takes a few seconds.** It waits for the board's
  accurate clock ([below](#the-clock)).
- **If your network uses 192.168.128.x**, change `NETDMD_USB_ADDRESS` in
  `src/target/settings_local.h`.

`tools/netdmd_update.py status ADDRESS` shows the state of the port:

| `usb` | Means |
|---|---|
| `up` | A PC has set the adapter up |
| `no-pc` | The port is on. No cable, a cable without data wires, a sleeping PC, or a PC that did not accept the device |
| `waiting-for-clock` | The external clock stopped. The port is back when the clock is |
| `off` | The external clock has not appeared since the start |

`usb dropped` counts frames lost in either direction for want of a buffer.

## How it works

The board is a USB network adapter of the standard kind CDC-NCM, with the
display as the one machine behind it. To LwIP it is a third interface beside
Ethernet and WiFi. The listeners take connections from any interface, so
pinball, DDP, DMDStream, Home Assistant's port and updates needed no change.

| Part | Where |
|---|---|
| The interface, the port, the descriptors | `src/target/usb.cpp` |
| The USB stack: TinyUSB 0.21.0 with one later fix | `lib/tinyusb` |
| Its settings | `src/target/config/tusb_config.h` |
| The PC's address: a DHCP server for one client | `lib/dhcp_server` |

TinyUSB's interrupt (`OTG_FS_IRQHandler`, priority 8) moves bytes between the
USB block and its buffers. Everything else runs in the main loop, in
`usbService()`.

**Why not a USB ZeDMD.** A real ZeDMD on USB is a serial port. The host
library looks for it only behind four known USB identifiers, which belong to
other makers' chips (libzedmd `src/ZeDMDComm.cpp:615-641`, read 2026-12-23).
With one of its own, the port would have to be set by hand. It would also
carry pinball and nothing else.

### The clock

USB allows a full-speed device 0.25 % of clock error. The board's internal
oscillator is off by about 2 % ([Hardware](hardware.md#clock)). So the port
starts when the board has moved to the external clock, and disconnects if that
clock stops.

### Windows

- A Microsoft OS 2.0 descriptor with the compatible ID `WINNCM` makes Windows
  use its own driver, `UsbNcm.sys`, without asking.
- **Code 10, `0xC0000483`.** Since the update KB5124008 (September 2026) that
  driver refuses a device whose two "divisor" values are below 4. TinyUSB
  0.21.0 sends 1. Seen here, and gone with TinyUSB's own fix
  ([pull request 3914](https://github.com/hathach/tinyusb/pull/3914)), which
  `lib/tinyusb` includes.
- Microsoft lists the driver for Windows 11 and Server 2022. Windows 10 was
  not tried.

### Identifier

The device calls itself `1209:0001`. That is
[pid.codes](https://pid.codes/1209/0001/)' identifier for private tests: other
people's experiments use it as well, and it is not meant for something that is
passed on. The project needs one of its own before that.

## Memory

9.0 KB, nearly all of it TinyUSB's: two buffers of 2 KB each way. The STM32F4's
full-speed USB has no DMA, so they could be in either memory.

What made room: the DDP sink draws into the compositor's own frame for the
stream in place of a 12 KB frame of its own, and the DMDStream server moved to
the core-coupled RAM. [Board platform](platform.md#fitting-everything-in) has
the budget.

## Checks

On 2026-12-23, on the display, with Windows 11 24H2 (build 26100). "Worst
case" is `tools/pinball`'s noise recording: every pixel new in every picture,
so nothing compresses, sent by libdmdutil 0.15.0 with 16 ms between pictures.

| Check | Result |
|---|---|
| Plugged in | Adapter up by itself, address by DHCP, ping under 1 ms, the PC's default route unchanged |
| dmdext 3.0.0, `test -d zedmdwifi` | Finds the display and shows its picture |
| Worst case over USB, 30 s, Ethernet also in | 60.5 pictures a second shown, nothing dropped |
| The same over Ethernet, for comparison | About 60 |
| Ethernet cable pulled, USB in | WiFi answers; Home Assistant and its picture stream came back by themselves about 2 min 20 s later. For the first 90 s Home Assistant had not noticed that the old connection was dead |
| Worst case over USB, 30 s, with Home Assistant connected over WiFi | 59.8 pictures a second shown, nothing dropped on USB. Home Assistant saw the source change to pinball and back, and all 28 HTTP requests over WiFi were answered |
| Picture stream over WiFi, USB in | 19.7 pictures a second. The WiFi module drops 1.6 packets a second, as it did before there was USB ([WiFi](wifi.md)) |
| Update pushed over USB | 29 s, restart included |
| Stack never used, after all that | 10.6 KB |

`lib/dhcp_server` has unit tests (`test/test_dhcp_server`).

Not tested: a power-on with only USB and 5 V, a PC that goes to sleep, Linux
and macOS, hours of play, a real pinball game.
