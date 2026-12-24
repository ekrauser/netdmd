// Every setting of the panel driver that a person may want to change, in one
// place. docs/hub75.md explains each one and what to change when the picture
// ghosts or flickers.
//
// Values marked "bench" are first guesses made without the board. Change them
// here, rebuild, and record what worked in docs/hub75.md.
#pragma once

#include <cstdint>

namespace netdmd {
namespace hub75 {
namespace tune {

// ---- Picture ---------------------------------------------------------------

// Bits per colour channel after gamma, 1 to 12. Each bit costs
// 2 buffers * 16 row addresses * 258 bytes = 8256 bytes of RAM and adds one
// time slot per row. 8 gives 66 KB and about 158 Hz; docs/hub75.md has the
// table for 6 to 10.
constexpr int kBitDepth = 8;

// Exponent of the gamma curve: out = in ^ gamma. Frames arrive as the sender
// sent them (8-bit, meant for a monitor); the LEDs are linear. bench.
constexpr float kGamma = 2.2f;

// Which colour of LED each of the panel's R, G and B lines drives, as an
// index into ColourOrder (0 RGB, 1 RBG, 2 GRB, 3 GBR, 4 BRG, 5 BGR). RBG was
// read off these panels with the bring-up firmware's "order" pattern on
// 2026-12-23. Other panels: do the same.
constexpr int kColourOrder = 1;

// Mirror the picture. Both together turn it by 180 degrees. Neither is needed
// on this display ("order" and "outline" patterns, 2026-12-23).
constexpr bool kFlipX = false;
constexpr bool kFlipY = false;

// ---- Scan timing -----------------------------------------------------------
// All times are requests. The driver turns them into timer ticks from the
// clock frequencies it finds at run time and reports what it got.

// Upper limit of the HUB75 clock while shifting at full speed. The driver
// uses the fastest clock that is not above this. bench.
constexpr std::uint32_t kPixelClockMaxHz = 6000000;

// Fewest AHB clock cycles between two DMA byte transfers. One transfer needs
// 8 (AN4031 tables 4 and 5); the rest is margin for bus contention. Limits
// the pixel clock when the system clock is slow.
constexpr std::uint32_t kMinHclkPerByte = 12;

// How long the LEDs are on for bit 0 at full brightness. Bit n is on for
// 2^n times this. Shorter raises the refresh rate; the panel's drivers set
// the lower limit. bench.
constexpr std::uint32_t kLsbOnNs = 1250;

// Outputs stay off this long after the row address changes, so the row
// before has stopped conducting. Raise it if a row ghosts into its
// neighbour. It is free up to about 15 microseconds: it hides in the slot of
// bit 0. bench.
constexpr std::uint32_t kBlankAfterRowNs = 3000;

// Outputs stay off this long after a latch within the same row. bench.
constexpr std::uint32_t kBlankAfterLatchNs = 300;

// Outputs are off at least this long before the next latch. It also has to
// cover the few hundred nanoseconds between the interrupt starting the two
// timers. bench.
constexpr std::uint32_t kBlankBeforeLatchNs = 300;

// ---- Electrical ------------------------------------------------------------

// Slew rate of the panel pins, the STM32's OSPEEDR value: 0 slowest (2 MHz
// class), 1 medium (25 MHz), 2 fast (50 MHz), 3 fastest (100 MHz). Faster
// edges ring more on the ribbon cable. bench.
constexpr std::uint32_t kGpioSpeed = 1;

// ---- Interrupt -------------------------------------------------------------

// NVIC preemption priority of the scan interrupt, 0 (highest) to 15. It must
// be above anything that runs for long in interrupt context (the Ethernet
// library's timer callback is at 14). A late scan interrupt only makes the
// panel dark for longer; it never changes how long the LEDs are on.
constexpr std::uint32_t kIrqPriority = 0;

// ---- Bring-up firmware -----------------------------------------------------

// Brightness the test firmware starts at. Low on purpose: the supply's
// rating is not recorded and solid white at 255 is the heaviest load.
constexpr std::uint8_t kBringupBrightness = 48;

}  // namespace tune
}  // namespace hub75
}  // namespace netdmd
