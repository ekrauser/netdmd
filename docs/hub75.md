# Panel driver

The HUB75 driver for the two 64x32 panels: `netdmd::Hub75Panel`, an
implementation of `netdmd::Panel`, and a test-pattern firmware for the bench.

Status 2026-12-23: **runs on the board.** The refresh rate, the picture's
geometry and the colour order are confirmed on the real panels
([Bench checklist](#bench-checklist)). The portable half is unit-tested on the
host. The other numbers on this page are calculated, not measured. [What is verified](#what-is-verified-and-how) says which is which.

| Path | Holds |
|---|---|
| `lib/hub75` | Portable: gamma, colour order, frame packing, scan arithmetic, the scan sequencer, test patterns |
| `lib/hub75/include/hub75/tunables.h` | Every setting, in one header |
| `lib/hub75_stm32` | The scan engine. The only code here that includes Arduino or STM32 headers |
| `src/bringup` | Test-pattern firmware, with its own clock set-up |
| `test/test_hub75_*` | Unit tests, 41 cases |

## Numbers reached

At 168 MHz with the defaults, by calculation (`computeScanTiming`, the same
code the firmware runs and prints):

| | |
|---|---|
| Size | 128x32, 1/16 scan |
| Depth | 8 bits per channel after gamma. 6 to 10 are a one-line change, see [Depth against refresh and RAM](#depth-against-refresh-and-ram) |
| Pixel clock | 6.0 MHz while shifting at full speed |
| Refresh | 156.7 full frames per second (requirement: 120) |
| LEDs on | 79.9 % of each row's time at brightness 255 |
| Interrupts | One, 20,062 times a second |
| Handler time | About 1.1 µs usual, 1.25 µs on the longest path. Estimated from the disassembly (75 and 92 instructions, eight of them accesses to timers on the slower peripheral buses), not measured |
| CPU taken by the scan | About 2 % |
| RAM | 66,048 bytes of frame buffers, 3,588 bytes of tables, about 200 bytes of state |
| `show()` | Blocks about 1.6 ms while it packs. Estimated from the instruction count of the inner loop |

## Design

### Who drives which pin

| Signal | Pin | Driven by |
|---|---|---|
| R0 G0 B0 R1 G1 B1 CLK | PE0 to PE6 | DMA2 stream 1: one byte to the low byte of `GPIOE->ODR` per TIM8 update event |
| Row address A to D, E | PD10 to PD13, PD14 | The interrupt handler, once per row. E stays low |
| Latch | PD15 | The interrupt handler |
| Output enable (low = LEDs on) | PC7 | TIM3 channel 2 in one-pulse mode |

### A line of data

For every row address and every bit of the colour value there is one line:
258 bytes, written to the port as they are. The HUB75 clock is bit 6 of the
data.

```
byte 0          pixel 0, clock low     lead-in
byte 1 + 2x     pixel x, clock low     data changes here
byte 2 + 2x     pixel x, clock high    the panel samples on this edge
byte 257        0                      clock and data low until the next line
```

Bits 0 to 2 are R0 G0 B0 (the upper 16 rows), bits 3 to 5 R1 G1 B1 (the row
16 below). Pixel 0 is sent first.

Two bytes per pixel doubles the buffer. It buys this: data and clock come out
of one stream in a fixed order, so no delay anywhere can put a clock edge on
the wrong side of a data change. If the DMA is slow, a clock phase gets
longer. RM0090 10.3.18 says the same from the DMA's side: when a request
arrives before the stream is ready the request is held, not dropped, "there
is no data loss".

Two alternatives were rejected for failing that test:

- A second DMA stream that sets the clock bit through `BSRR` (half the RAM).
  Two streams have no fixed order when one is delayed, and a CPU access to a
  slow peripheral on the same bus delays a transfer by about as long as the
  gap between them. One swapped pair shifts the rest of the line.
- The clock from a timer pin (PE6 is TIM9 channel 2). Same race, between the
  timer edge and the DMA write.

The lead-in byte makes the first clock edge of a line independent of whether a
timer request was already pending when the stream was enabled: pixel 0 is on
the data lines for one full period before its clock edge either way.

### A slot

Brightness is binary coded. For each row address the engine goes through the
bits, bit 0 first. One bit of one row is a slot:

```
        interrupt                                            interrupt
            |                                                    |
latch   ____|‾|__________________________________________________|‾|___
OE      ‾‾‾‾‾‾‾‾‾‾‾‾‾|________________________|‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾
             <-blank-><----- on: lsb * 2^bit --><-- blank ------->
data    ____|< 258 bytes of the NEXT slot's line, paced by TIM8 >|_____
```

1. The interrupt handler latches the line that was shifted in during the slot
   before. With bit 0 it changes the row address in the same register write.
   Output enable is high.
2. It starts TIM3: after a blanking delay PC7 goes low for exactly this bit's
   on-time and returns high. No software is involved in the pulse.
3. It starts the next line through the DMA. When the last of its 258 bytes is
   out the stream raises transfer-complete, which is the next interrupt.

So the engine is always one line ahead of the picture, and the stream of
bytes is the only time base. A slot that must last longer than a full-speed
line (bits 5 to 7 at the defaults) is given a slower byte clock for its line
instead of padding or a second timer: TIM8's period is set per slot. The
panel does not care how slowly it is shifted.

That is why there is one interrupt and why it comes from the DMA. The Arduino
core defines every timer interrupt handler in `HardwareTimer.cpp` (lines 1663
to 1880 in core 3.1.0), and that file is linked whether or not a sketch uses
it: `TIM3_IRQHandler` and `TIM8_UP_TIM13_IRQHandler` are in the bring-up's
`firmware.elf`, which uses no timer class. A timer handler of our own would
be a duplicate symbol. No DMA handler is defined anywhere in the core.

### What a late interrupt or a slow DMA does

Nothing visible. The on-time is a hardware pulse. Everything else only moves
the end of a slot later, which is dark time:

- The handler runs late (another interrupt, interrupts masked): the row stays
  latched and dark a little longer.
- The DMA misses the pace (bus contention): the line takes longer to shift,
  the pulse has ended long before.
- The firmware stops altogether (fault, breakpoint): the pulse in progress
  ends by itself and nothing starts another. The panel goes dark instead of
  holding one row lit.

The handler checks the one thing that must not happen, the pulse still
running when a line ends, ends the pulse and counts it
(`stats().oe_overruns`). By the arithmetic below it cannot happen.

### No ghosting, by construction

Output enable is high from the end of the pulse until the next pulse starts.
The latch and the address change fall inside that window. Three tunable
times set its size: `kBlankBeforeLatchNs`, `kBlankAfterLatchNs` and, for the
first slot of a row, `kBlankAfterRowNs` (3 µs). Bit 0 is first in each row
because its slot has 15 µs to spare, so the long blank after an address
change costs no refresh.

### No tearing

Two packed frames. `show()` packs into the one the scan is not reading and
marks it ready. The handler takes it at exactly one point: when the next line
to send is the first line of a frame. All lines of a frame come from one
buffer. A `show()` that arrives before the previous one was taken replaces
it: the newest picture wins. The logic is `BufferSwap` and `ScanSequencer` in
`hub75/scan.h`, lock-free on a single core, and tested with packing that
starts and ends at random points of the scan.

### Brightness, gamma, colour order

- **Brightness** scales the output-enable pulses: on-time * level / 255.
  Slot lengths stay, so the refresh rate does not depend on brightness, and
  the picture does not need packing again. It takes effect at a frame
  boundary. All 8 bits of depth survive as long as the shortest pulse still
  lights the LEDs. Bit 0's pulse is 1.25 µs * level / 255: 238 ns at level
  48, 83 ns at 16, 36 ns at 8. Where these panels stop responding is a bench
  question.
- **Gamma** is a table from the 8-bit input to the 8-bit output,
  `out = in^2.2`, built at `begin()`. At 8 bits inputs 1 to 14 come out as 0
  and the 256 inputs land on 184 levels; at 10 bits it is 1 to 7 and 233
  levels. More depth is the cure for that, not a different curve.
- **Colour order** is one of six, named by the LED colour on the panel's R, G
  and B lines. GRB: the line called R lights green.

  | Setting | R line carries | G line carries | B line carries |
  |---|---|---|---|
  | RGB | red | green | blue |
  | RBG | red | blue | green |
  | GRB | green | red | blue |
  | GBR | green | blue | red |
  | BRG | blue | red | green |
  | BGR | blue | green | red |

- **Flip** x and y, for a panel mounted the other way round.

Order, gamma and flip apply to the next `show()`. The driver keeps no copy of
the picture.

## Timing arithmetic

`begin()` reads the clock tree from the RCC registers and works everything
out from the three frequencies it finds. It never looks at which oscillator
they come from. With the PLL at 168 MHz, from HSI or from the external clock:

| Clock | Frequency | Rule |
|---|---|---|
| HCLK | 168 MHz | CPU and DMA |
| TIM8 (APB2, prescaler 2) | 168 MHz | Timer clock is twice the bus clock unless the bus prescaler is 1 (RM0090 6.3.25, `TIMPRE` = 0) |
| TIM3 (APB1, prescaler 4) | 84 MHz | Same rule. One tick is 11.9 ns |

**Byte clock.** Two bytes per pixel. 168 MHz / (2 * 6 MHz) = 14 ticks per
byte, so the pixel clock is 6.0 MHz exactly. The DMA needs 8 AHB cycles per
byte when nothing else wants the bus (AN4031 tables 4 and 5: 4 for the write
to an AHB peripheral through the bus matrix, 4 for the read from RAM), which
leaves 6 spare. `kMinHclkPerByte` (12) is the floor whatever the pixel clock
setting says.

**A line** is 258 bytes * 14 ticks = 3612 ticks = 21.50 µs at full speed.

**On-times.** Bit 0 is on for 1.25 µs = 105 ticks of TIM3 exactly; bit n for
105 * 2^n ticks. The weights are exact powers of two.

**A slot** must outlast blank + on-time + blank. Its line gets
`max(14, ceil(needed ticks / 258))` ticks per byte. Between slots the
handler takes about 150 AHB cycles (0.89 µs, estimated) before the byte clock
runs again.

| Bit | On-time | Blank before on | Ticks per byte | Clock while shifting | Slot |
|---|---|---|---|---|---|
| 0 | 1.25 µs | 3.00 µs (row change) | 14 | 6.00 MHz | 22.39 µs |
| 1 | 2.5 µs | 0.31 µs | 14 | 6.00 MHz | 22.39 µs |
| 2 | 5 µs | 0.31 µs | 14 | 6.00 MHz | 22.39 µs |
| 3 | 10 µs | 0.31 µs | 14 | 6.00 MHz | 22.39 µs |
| 4 | 20 µs | 0.31 µs | 14 | 6.00 MHz | 22.39 µs |
| 5 | 40 µs | 0.31 µs | 27 | 3.11 MHz | 42.36 µs |
| 6 | 80 µs | 0.31 µs | 53 | 1.58 MHz | 82.29 µs |
| 7 | 160 µs | 0.31 µs | 105 | 0.80 MHz | 162.14 µs |

**A row** is the sum, 398.75 µs. **A frame** is 16 rows, 6.380 ms:
**156.7 Hz**. The LEDs of a lit row are on for 255 * 1.25 µs = 318.75 µs of
its 398.75 µs, 79.9 %. Interrupts: 16 * 8 slots * 156.7 = 20,062 a second.

### Depth against refresh and RAM

Each bit adds one slot per row and 8,256 bytes (2 buffers * 16 rows * 258).
Halving bit 0's on-time with each added bit keeps the frame time about level:

| Bits | Bit 0 on | Refresh | LEDs on | Frame buffers |
|---|---|---|---|---|
| 6 | 5 µs | 176.6 Hz | 88.9 % | 49,536 bytes |
| 7 | 2.5 µs | 166.1 Hz | 84.3 % | 57,792 bytes |
| **8** | **1.25 µs** | **156.7 Hz** | **79.9 %** | **66,048 bytes** |
| 9 | 0.75 µs | 129.9 Hz | 79.6 % | 74,304 bytes |
| 10 | 0.38 µs | 122.7 Hz | 76.4 % | 82,560 bytes |

The refresh rate allows 10 bits. The default is 8 for two reasons that are
not about refresh: 82 KB is 42 % of the board's main RAM, and whether these
panels' drivers make a clean 0.38 µs pulse is not known. Both are bench
questions. To change depth set `kBitDepth` and `kLsbOnNs` together.

### What moves the refresh rate

| Change | Refresh at 8 bits |
|---|---|
| Pixel clock limit 3 MHz | 123.1 Hz |
| Pixel clock limit 10 MHz, DMA floor 8 cycles | 169.8 Hz |
| Bit 0 on-time 1.0 µs | 182.0 Hz, LEDs on 74.2 % |
| Bit 0 on-time 1.7 µs | 123.1 Hz, LEDs on 85.4 % |
| Blank after row change up to 15 µs | unchanged |
| System clock 180 MHz | 156.5 Hz |
| PLL not running, bare 16 MHz | 38.5 Hz: the DMA floor limits the byte clock |

The pixel clock matters little because only the five short slots run at it.
The top three bits are 72 % of a row and are set by on-time alone.

## Resources taken

Everything else in the firmware leaves these alone.

| Resource | Use |
|---|---|
| TIM8 | Free-running, undivided. Its update event is the DMA request. No output pin, no interrupt |
| TIM3 | Channel 2, one-pulse, on PC7. No interrupt. The whole timer: do not start a `HardwareTimer` on it |
| DMA2 stream 1, channel 7 | `TIM8_UP` (RM0090 table 44). Priority "very high" among DMA2 streams |
| `DMA2_Stream1_IRQn` | Preemption priority 0 (`kIrqPriority`). Handler in `hub75_panel.cpp` |
| PE0 to PE6 | Outputs. Written as the low byte of `GPIOE->ODR` |
| PD10 to PD15 | Outputs, through `BSRR` |
| PC7 | TIM3 channel 2, alternate function 2 |
| RAM | 66,048 + 3,588 + about 200 bytes, all in `.bss` |
| Interrupts masked | Only in `setBrightness()`, for about 0.5 µs |

Rules that follow:

- **No `analogWrite()` on PA6, PB4, PB5, PC6, PC8 or PC9.** The core maps
  those to TIM3 (`PeripheralPins_NUCLEO_F4x9ZI.c`, `PinMap_TIM`) and would
  reconfigure it. The three user LEDs are safe: PB0 and PB14 map to TIM1, PB7
  to TIM4. Nothing maps to TIM8 by default.
- **Port E pins 8 to 15 are free, through `BSRR` only.** The DMA writes one
  byte, so it never touches them (RM0090 8.4 allows byte access). Code that
  reads `GPIOE->ODR`, changes a bit and writes the word back would overwrite
  a pixel on its way out. `digitalWrite` uses `BSRR` and is fine.
- **The frame buffers must stay in main RAM.** The DMA cannot reach the
  64 KB of core-coupled memory at `0x10000000`. `begin()` refuses if they
  were linked there. Everything that is not read by a DMA (frames in the
  compositor and the sinks, stacks) can go there, and that is where to look
  if RAM runs short: this driver has 35 % of the 192 KB.
- **Interrupt priority.** Anything that runs long in interrupt context must
  be below priority 0 so the scan can preempt it. The core's defaults are
  fine: timer callbacks at 14 (`TIM_IRQ_PRIO`), the UART at 1, SysTick at 0.
  The Ethernet library is understood to do its periodic work in a timer
  callback; its source was not read for this page. A delayed scan interrupt
  is harmless once; a millisecond of delay every few milliseconds would dim
  the panel unevenly.
- **Other DMA2 streams are free.** SDIO uses stream 3 or 6, SPI1 (the
  ESP-12's SPI link) 0 or 2 and 3 or 5 (RM0090 table 44); USART2 is served
  by DMA1. ES0206 Rev 24 lists no DMA limitation for this chip; the "DMA2
  data corruption with concurrent AHB and APB transfers" entry people quote
  is in the F405/F407 sheet.
- TIM1, TIM2, TIM4 to TIM7 and TIM9 to TIM14 are untouched.

## Using it

```cpp
#include "hub75_stm32/hub75_panel.h"

static netdmd::Hub75Panel panel;          // one, static

extern "C" void SystemClock_Config(void) {
  netdmd::Hub75Panel::blankEarly();       // first statement: LEDs off
  // ... clock set-up ...
}

void setup() {
  panel.setBrightness(128);
  if (!panel.begin()) { /* timing impossible with these clocks */ }
}
// compositor.poll(now, frame) returned true:
panel.show(frame);
```

- `begin()` reads the clocks as they are. Call it after the system clock is
  final, and again if the clock changes (the scan restarts black).
- `panel.timing()` holds the computed numbers; `refresh_mhz` below 120000
  means the clock is too slow for the requirement.
- `panel.stats().frames` counts scanned frames. It stops if the scan stops,
  which makes it a liveness check; `begin()` restarts the scan.
- `show()` blocks about 1.6 ms. Call it from the main loop, not from an
  interrupt.

## Tunables

All in `lib/hub75/include/hub75/tunables.h`.

| Name | Default | What it does |
|---|---|---|
| `kBitDepth` | 8 | Bits per channel. RAM and one slot per row each |
| `kGamma` | 2.2 | Exponent of the curve |
| `kColourOrder` | 0 (RGB) | Index into the six orders |
| `kFlipX`, `kFlipY` | false | Mirror; both is a half turn |
| `kPixelClockMaxHz` | 6,000,000 | Upper limit of the HUB75 clock |
| `kMinHclkPerByte` | 12 | Floor for the DMA, in AHB cycles per byte |
| `kLsbOnNs` | 1250 | On-time of bit 0 at full brightness |
| `kBlankAfterRowNs` | 3000 | Dark time after a row address change |
| `kBlankAfterLatchNs` | 300 | Dark time after a latch in the same row |
| `kBlankBeforeLatchNs` | 300 | Dark time before a latch, at least |
| `kGpioSpeed` | 1 | Slew rate of the panel pins, 0 slowest to 3 fastest |
| `kIrqPriority` | 0 | Priority of the scan interrupt |
| `kBringupBrightness` | 48 | Where the test firmware starts |

## Bring-up firmware

`pio run -e hub75_bringup`. How to flash it:
[Backup, restore and flashing](flashing.md).

- **Clock** (`src/bringup/clock.cpp`): 168 MHz from the internal 16 MHz
  oscillator through the PLL (/8, x168, /2). It replaces the core's default
  set-up, which asks for the external clock, and never touches the external
  input. Not 180 MHz: that needs over-drive, which ES0206 2.2.12 marks as
  missing on silicon revisions A and Y, and the board's revision has not
  been read.
- **Pictures**, cycling by themselves: solid red, green, blue and white at
  levels 255, 128, 32 and 8; ramps (four bands, dark at the left); one-pixel
  checkerboard and its inverse; walking row; walking column; `order` (three
  bands lettered R, G, B); `outline` (border, red triangle in the top left
  corner, green and blue lines at the seam between the panels and between the
  upper and lower halves).
- **Buttons.** MENU (PD3): next picture, and stop cycling. OPTION (PD4): next
  brightness (8, 24, 48, 96, 160, 255; starts at 48). USER on the Nucleo:
  next colour order. The shield's buttons connect the pin to 3.3 V and have
  100K to ground, so pressed reads high
  ([schematic](https://github.com/lucky01/PIN2DMD/tree/master/hardware/V4%20NUCLEO-144),
  nets `MENU_BTN` and `OPTION_BTN`).
- **Serial**, 115200 on the ST-Link's virtual COM port: `n` `p` picture,
  `+` `-` brightness, `c` colour order, `x` `y` flip, `a` automatic cycle,
  `s` settings. Settings are printed at start; every two seconds a status
  line gives the computed refresh rate next to the one counted by the
  interrupt.
- **LEDs.** Green blinks once a second; five times a second if `begin()`
  failed. Red: clock fault, `begin()` failed, or an error counter is not
  zero.

## Bench checklist

Results, 2026-12-23, bring-up firmware, brightness 48 of 255, ST-Link cable
in. The panel was watched; the console was read over the ST-Link port.

| Check | Result |
|---|---|
| Refresh | 156.739 Hz computed, 156.0 to 157.0 Hz counted by the scan interrupt. No overruns, no DMA errors. |
| `order` | Green and blue swapped with RGB; right with **RBG**. Letters readable, not mirrored. `kColourOrder` is now 1. |
| `outline` | Right: whole border, triangle top left, green left of blue and above blue at the seams, no gap or doubled column (photo below). `kFlipX` and `kFlipY` stay false. |
| Driver chips | They light without a set-up word, so they are not the kind that needs one (open risk 5). |

![The outline picture on the panel](img/2026-12-23-outline.jpg)

Not checked yet: the walking lines, checkerboard, ramps and solid colours for
ghosting and flicker; brightness above 48. A start on 5 V alone works
(2026-12-23).


**Before power**

1. The flash backup of [flashing.md](flashing.md) step 1 has passed.
2. A current-limited supply or a meter in the 5 V line. Solid white at 255 is
   the heaviest load there is; the firmware starts at 48, about a fifth of
   that. The supply's rating is not recorded.
3. The chip marking of the LED drivers on the back of a panel, written down
   ([open risk](#open-risks) 5).

**First power, on 5 V alone (no USB)**

4. Green LED blinks once a second, red is off. This alone answers the open
   question in [hardware.md](hardware.md): the board starts without the
   ST-Link's clock.
5. The panel shows the cycle. If it stays dark: connect USB and read the
   serial output. If serial is fine and the panel is dark, look at
   [open risk](#open-risks) 5 (driver chips that need a set-up sequence).
6. Step the brightness up (OPTION) with an eye on the current. Judge the
   ramps and the low solid levels at 255: at 48 the shortest pulse is 238 ns
   and the lowest bits may not light.

**Look**

| Picture | Expect | If not |
|---|---|---|
| `order` | Red, green, blue bands left to right, letters readable | Other colours: set the order to RGB (USER button), read the three band colours left to right, that word is `kColourOrder`. Letters mirrored or upside down: `kFlipX`, `kFlipY` |
| `outline` | Whole border; triangle top left; green then blue at the middle seam, green above blue at the half seam | Halves swapped left to right: the panels are chained the other way, `kFlipX`. A missing first or last column: it is a shift count error |
| walking column | One column, 128 positions, left to right, no jump at 63/64 | Two columns or a jump: clock integrity, see below |
| walking row | One row, 32 positions. Nothing in the rows above or below | A faint second row: ghosting, see below |
| checkerboard | Even grey from a distance, sharp squares close up | Sparkle or a sheared pattern: clock integrity |
| ramps | Smooth, dark at the left, no reversals | Reversals or bands swapped: data line or bit weighting fault. The first 8 columns are black by design: the gamma curve at 8 bits |
| solid colours | Even across both panels, no dim half | One half dimmer: R0/R1 half, or supply sag: measure 5 V at the far panel |
| solid white, levels 255 to 8 | Stays neutral grey | Colour cast at low levels: bit 0's pulse is too short for one colour, raise `kLsbOnNs` |

**Measure** (scope or logic analyser on the HUB75 header)

| What | Expect | Source of the number |
|---|---|---|
| CLK frequency in a short slot | 6.00 MHz, 50 % duty | 168 MHz / 28 |
| CLK edges per line | 128 | |
| OE low time, shortest and longest pulse, brightness 255 | 1.25 µs and 160 µs | 105 and 13,440 ticks of 84 MHz |
| OE high before and after the latch pulse | 0.3 µs or more each side; 3 µs after an address change | Tunables |
| Latch pulse width | 150 ns or more | 24 instructions between the two writes |
| Address A period | 2 rows = 797.5 µs | |
| Frame rate | Serial status line: counted within 1 % of computed (156.7 Hz) | A lower counted rate means the DMA cannot keep the pace |
| Error counters | Serial shows none, red LED off | |
| 5 V current, solid white at each brightness | Record it | Sizes the supply |
| CLK and data at the panel end of the cable | Clean edges, high level 3.3 V | The shield has no buffer: see open risk 2 |

**If it ghosts** (a row faintly repeats in its neighbour)

1. Raise `kBlankAfterRowNs` from 3000 to 8000, then 15000. Free up to 15000.
2. Raise `kBlankBeforeLatchNs` to 1000.
3. If only the brightest content ghosts, the panel is slow to discharge:
   lower the brightness, or accept a longer `kBlankAfterRowNs` at some cost
   in refresh.

**If it flickers**

1. Compare counted and computed refresh on the serial line. Counted lower:
   the DMA is missing requests. Lower `kPixelClockMaxHz` to 4,000,000.
2. Both equal and above 120 Hz but flicker shows in a camera only: that is
   the scan, raise the refresh with a shorter `kLsbOnNs`.
3. Flicker that follows network traffic (later, in the full firmware):
   something runs long at priority 0 or with interrupts masked.

**If pixels sparkle, shift or tear sideways**

1. `kPixelClockMaxHz` down to 3,000,000 (costs 34 Hz).
2. `kGpioSpeed` 2 if the edges are slow at the panel, 0 if they ring.
3. Measure the high level against the panel's supply: see open risk 2.

## What is verified and how

| Claim | How | |
|---|---|---|
| Gamma table: ends, monotonic, follows the curve for depths 1 to 12 | Unit test | `test_hub75_pack` |
| All six colour orders put each colour on the right line | Unit test | `test_hub75_pack` |
| Packed bytes clock the right picture into a shift-register model: 128 edges a line, data stable while the clock is high, port low at the end, every depth, order and flip, nothing written outside the buffer | Unit test | `test_hub75_pack` |
| Register values and refresh rate for 168 MHz, 180 MHz, 16 MHz, timers at HCLK, slow bus clocks; every slot outlasts its pulse; every brightness gives a legal one-pulse setting | Unit test | `test_hub75_timing` |
| Slot order, one line ahead, buffer hand-over; no frame mixes two pictures under random `show()` timing | Unit test | `test_hub75_scan` |
| Test pictures | Unit test | `test_hub75_patterns` |
| The scan engine, the clock set-up and the bring-up firmware compile and link without warnings | `pio run -e hub75_bringup`, GCC 12.3.1, core 3.1.0 | |
| The handler writes the registers and values intended (addresses and constants checked one by one) and is the linked `DMA2_Stream1_IRQHandler`; the bring-up's `SystemClock_Config` replaces the core's | Disassembly of `firmware.elf` | |
| The firmware environment still builds | `pio run -e nucleo_f439zi`. It does not use this driver yet, so this only shows nothing else broke | |
| Anything a pin does | **Not verified.** Needs the bench | |

Run on 2026-12-23, `pio test -e native` (116 cases
pass, 41 of them here), `pio run -e hub75_bringup`, `pio run -e nucleo_f439zi`,
`pio run -e sim`.

## Open risks

1. **The DMA's pace is calculated, not measured.** 14 AHB cycles per byte
   against 8 needed with a free bus. CPU accesses to slow peripherals share
   that bus and can hold a transfer back. The design tolerates it (a longer
   clock phase, a lower frame rate), and the serial line shows it (counted
   below computed). The shortest clock phase under contention is about 8
   cycles, 48 ns.
2. **3.3 V logic into 5 V panel inputs with nothing in between.** The shield
   wires PE0 to PE6, PD10 to PD15 and PC7 straight to the HUB75 header: no
   buffer, no level shifter, no series resistor (schematic, nets
   `RGB_DMD_*`). A 74HC245 at 5 V wants 3.5 V for a high. It works with the
   vendor firmware, and upstream asking for 4.8 V fits that. Marginal levels
   show up as sparkle on the clock first.
3. **Output enable floats from reset until the firmware drives it.** No pull
   resistor on the net. `blankEarly()` as the first statement of
   `SystemClock_Config` makes that a few milliseconds. During those, and
   while the board is held in reset or being flashed, one row can be lit
   with whatever the latches hold. Unknown whether the panel pulls its OE
   input.
4. **Pulse widths and blanking times are first guesses.** The driver chip is
   not read. 1.25 µs for bit 0 is conservative for common drivers.
5. **Driver chips that need a set-up sequence.** Some 64x32 P2.5 panels use
   drivers (FM6126A is the usual example) that stay dark until a
   configuration word is clocked in at power-up. This driver does not send
   one. Read the chip marking on the panel before the bench session; if it
   is such a chip the sequence has to be added to `begin()`.
6. **Row addressing is assumed to be four plain address lines.** Panels with
   a shift-register row driver use the same pins differently.
7. **Which end is pixel 0, and the colour order, are not known.** Both are
   settings and both are read off one test picture.
8. **RAM.** 66 KB of 192 KB before the network stack and the sinks are
   linked in. The other modules can use the core-coupled 64 KB; this one
   cannot.
9. **Supply current at full white is not known.**
10. **`show()` takes about 1.6 ms.** At 60 frames a second that is 10 % of
    the CPU, in the main loop. If the network stack needs the time, the
    packer's inner loop is the place to optimise.
11. **Low brightness loses the low bits.** At level 8 bit 0's pulse is 36 ns.
    Night-time dimming may need a second mechanism (scaling the values)
    below some level.
12. **The estimates of handler time and packing time** come from instruction
    counts. A scope on a spare pin toggled in the handler would settle them.

## From the shield schematic

Read on 2026-12-23:

- MENU and OPTION are active high: button to 3.3 V, 100K to ground.
- The HUB75 nets have no buffer, level shifter or resistor, and OE has no
  pull.
- The 74LS123 is on the real-pinball dot clock input (to PB3 and PB10), not
  in any panel signal.
- Upstream's repository is `lucky01/PIN2DMD`. Its hardware README allows
  "unmodified production use only": cite the schematic, do not copy it here.

## Sources

| Document | Used for |
|---|---|
| RM0090 Rev 23, reference manual | 2.1.5 DMA peripheral bus; 6.3.25 `RCC_DCKCFGR` bit 24 `TIMPRE`; 8.4 byte access to GPIO registers; table 44 DMA2 request mapping; 10.3.12 direct mode; 10.3.13 transfer completion; 10.3.17 stream configuration; 10.3.18 error management; 18.3.10 one-pulse mode |
| AN4031 Rev 3, "Using the STM32F2, STM32F4 and STM32F7 Series DMA controller" | 2.2.1 only DMA2's peripheral port reaches AHB peripherals; tables 4 and 5 transfer time; 4.1 to 4.3 order of enabling and disabling |
| ES0206 Rev 24, errata for STM32F427/437/429/439 | No DMA limitation listed; 2.1.3 store before exception return (the handler ends with a barrier); 2.2.7 delay after enabling a peripheral clock (the HAL macros read back); 2.2.12 over-drive missing on revisions A and Y; 2.7 timer limitations, none applies to PWM mode 1 |
| Arduino core for STM32 3.1.0, `PeripheralPins_NUCLEO_F4x9ZI.c` line 180 | PC7 is TIM3 channel 2 on alternate function 2, TIM8 channel 2 on 3 |
| Same, `HardwareTimer.cpp` and `timer.h` | Every timer vector is defined by the core |
| `PIN2DMD_Nucleo144.sch`, `lucky01/PIN2DMD` at commit `4ec0da7` | Panel and button nets |

The ST documents were fetched from st.com on 2026-12-23 and read as text.
The datasheet's alternate-function table was not read; the pin mapping is
taken from the core's table, which ST generates from the same data.
