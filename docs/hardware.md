# Hardware

The one display netdmd was written on. Facts here were read from photos, the
shield schematic, ST's manuals and the live board on 2026-12-23; each says
which.

## Board

| | | Source |
|---|---|---|
| Board | ST NUCLEO-F439ZI, MB1137 Rev B | Photo |
| MCU | STM32F439ZI: Cortex-M4F, 180 MHz, 2 MB flash, 192 KB RAM plus 64 KB core-coupled | PlatformIO board data; ST-Link read (device ID `0x419`, 2048 KB flash) |
| Debugger | On-board ST-LINK/V2-1, firmware V2J46M31. Virtual COM port on USART3 (PD8, PD9). | ST-Link read; UM1974 |
| Ethernet | On-board PHY and RJ45, 25 MHz crystal X4 fitted | Photo; UM1974 |
| USB | User USB (CN13) on PA8 to PA12 | Schematic |
| Jumpers as found | JP3 on E5V, JP1 open, both CN4 jumpers on, JP4 and JP5 on, JP6 and JP7 on | Photos |
| 8 MHz crystal X3 | Not fitted. The MCU's HSE input is the ST-Link's MCO output, the board default. | Photo; UM1974 7.8.1 |
| 32.768 kHz crystal X2 | Fitted | Photo |

## Clock

The MCU has no crystal of its own. Its external clock is an 8 MHz signal from
the ST-Link half of the board.

Observed with the PIN2DMD firmware: on 5 V alone the MCU's application does
not start; it starts the instant a USB host enumerates the ST-Link. Why is
not known.

Observed with netdmd (2026-12-23), both USB cables out: the board starts on
5 V alone, so the ST-Link does not hold it in reset. The 8 MHz signal is also
there without a USB host: after a restart by network update the firmware
found it and ran on it. After a power-on it comes too late for the first
look: with 5 V off and on, the board moved to it 5.6 s after the start.
Most of that time is the firmware's own start-up, before the main loop
looks again, so when the signal really appears is not known.

Consequences for netdmd:

- Start on the internal 16 MHz oscillator (HSI) through the PLL. Use the
  external 8 MHz only if it is present, and never wait for it.
- USB device mode needs a clock more accurate than HSI, so the USB port starts
  with the external clock ([USB](usb.md)). Nothing else depends on it.
- Ethernet timing comes from the PHY's own crystal and is unaffected.
- Move to the external clock when it appears after the start
  ([platform.md](platform.md#clock)).

## Shield wiring

PIN2DMD V4 Nucleo-144 shield, silkscreen "(c) 2020 www.pin2dmd.com". Signal to
MCU pin, read from upstream's `PIN2DMD_Nucleo144.sch`.

| Function | Pins |
|---|---|
| HUB75 data and clock | R0 PE0, G0 PE1, B0 PE2, R1 PE3, G1 PE4, B1 PE5, CLK PE6: one port, bits 0 to 6 |
| HUB75 row address | A PD10, B PD11, C PD12, D PD13, E PD14 |
| HUB75 latch, output enable | latch PD15, OE PC7 |
| SD card (SDIO) | CMD PD2, D0 to D3 PC8 to PC11, CK PC12 |
| ESP-12 wifi module | UART PD5 and PD6 (USART2); SPI1 SCK PA5, MISO PA6, MOSI PB5, CS PA4; GPIO0 PA3, GPIO2 PC0, reset PA0 |
| Buttons | MENU PD3, OPTION PD4 (shield); USER PC13 (Nucleo). All read high when pressed; the shield's two have 100K to ground. |
| User LEDs (Nucleo) | green PB0, blue PB7, red PB14 |
| Real-machine input, unused | PB1, PB3 and PB10, PB4, PB8, PB9, PB12, PC2 |
| RS232 (MAX232), unused | TX PB6, RX PB11 |
| CAN, unpopulated | RX PD0, TX PD1 |
| Sensor headers, unpopulated | DHT11 PE9, PIR PE10, IR PE11 |
| Ethernet (Nucleo, untouched by the shield) | PA1, PA2, PA7, PC1, PC4, PC5, PG11, PG13, PB13 |

Fitted on the shield: MENU and OPTION buttons, power LED, 5 V screw terminal,
HUB75 and HUB75 EXT headers, a micro-SD module, an ESP-12 (ESP8266MOD),
MAX232N, 74LS123N. The shield's 5 V terminal feeds the Nucleo's `+5V` pin
(CN11 pin 18) directly.

The HUB75 signals run straight from the MCU pins to the header: no buffer and
no level shifter, so the panels see 3.3 V logic. Output enable (PC7) has no
pull resistor and floats from reset until the firmware drives it, so the
first thing any firmware does is drive it high (`Hub75Panel::blankEarly()`).
The 74LS123 is only in the real-machine dot clock input.

## Panels

| | | Source |
|---|---|---|
| Layout | Two 64x32 panels chained: 128 wide, 32 high | PIN2DMD's standard configuration; libdmdutil read `Size=128x32` |
| Type | P2.5, 1/16 scan. Panel PCB marked `P2.5-16S-…`. | Photo |
| Scan | R0, G0, B0 feed the upper 16 rows, R1, G1, B1 the lower 16. Four address lines; E (PD14) is pin 8 of the connector, ground on a 1/16 panel. | HUB75 convention; the PIN2DMD frame format pairs each pixel with the one 16 rows below |
| Colour order | RBG: the panel's green and blue lines are swapped. The PIN2DMD setting `RGB sequence=1` was the same thing. | Test picture on the panel, 2026-12-23 |
| Driver chip | Not read | |
| Depth reached by PIN2DMD | 6 bits per channel on these pins | PIN2DMD frame format |

## Power

5 V into the shield's screw terminal, shared with the panels. The supply's
rating is not recorded. Upstream's page says a 5 A supply is enough for the
panels and asks for 4.8 V.
