// The arithmetic of the scan: from clock frequencies and the requested times
// to timer register values, and from those to the refresh rate.
//
// How a frame is scanned (docs/hub75.md has the picture):
//
//   for each of the 16 row addresses
//     for each bit of the colour value, bit 0 first     <- one "slot"
//       latch the line of data that was shifted in during the slot before
//       turn the LEDs on for lsb_on * 2^bit              (the pulse timer)
//       meanwhile shift in the next line                 (pixel timer + DMA)
//
// A slot ends when its 258 bytes have gone out. A slot that has to stay up
// longer than a full-speed line takes gets a slower byte clock instead of
// padding, so one stream of bytes is the only time base and one interrupt per
// slot is the only software involved.
//
// Nothing here reads a clock or a register. The STM32 engine passes in what
// it found; the unit tests pass in whatever they like.
#pragma once

#include <cstdint>

#include "hub75/pack.h"
#include "hub75/tunables.h"

namespace netdmd {
namespace hub75 {

struct Clocks {
  std::uint32_t hclk_hz = 0;         // AHB clock: CPU and DMA
  std::uint32_t pixel_timer_hz = 0;  // input clock of the timer that paces the bytes
  std::uint32_t oe_timer_hz = 0;     // input clock of the timer that makes the OE pulse
};

struct ScanSettings {
  int bit_depth = tune::kBitDepth;
  std::uint32_t pixel_clock_max_hz = tune::kPixelClockMaxHz;
  std::uint32_t min_hclk_per_byte = tune::kMinHclkPerByte;
  std::uint32_t lsb_on_ns = tune::kLsbOnNs;
  std::uint32_t blank_after_row_ns = tune::kBlankAfterRowNs;
  std::uint32_t blank_after_latch_ns = tune::kBlankAfterLatchNs;
  std::uint32_t blank_before_latch_ns = tune::kBlankBeforeLatchNs;
};

// AHB cycles from the end of one line to the byte clock running again:
// interrupt entry (12) plus nearly all of the handler, which restarts the
// clock last. An estimate from the handler's instruction count (about 75 on
// the usual path, eight of them slow writes to the timers), not a
// measurement. It only enters the reported refresh rate, as about 0.2 % of
// it.
constexpr std::uint32_t kSlotGapHclk = 150;

struct ScanTiming {
  bool valid = false;
  int bit_depth = 0;

  // ---- register values ----
  // Pixel timer: counts its input clock undivided. Ticks per byte in the slot
  // that shows bit b (auto-reload value is this minus one).
  std::uint32_t byte_ticks_min = 0;
  std::uint32_t byte_ticks[kMaxBitDepth] = {};
  // Pulse timer: prescaler register value, and per bit the ticks from start
  // to LEDs on and the ticks they stay on at brightness 255.
  std::uint32_t oe_prescaler = 0;
  std::uint32_t oe_tick_hz = 0;
  std::uint32_t oe_delay[kMaxBitDepth] = {};
  std::uint32_t oe_on[kMaxBitDepth] = {};

  // ---- what that amounts to ----
  std::uint32_t pixel_clock_hz = 0;  // HUB75 clock at full speed
  std::uint32_t lsb_on_ns = 0;       // bit 0 on-time actually reached
  std::uint32_t slot_ns[kMaxBitDepth] = {};
  std::uint32_t row_ns = 0;         // one row address, all its slots
  std::uint32_t frame_ns = 0;       // 16 row addresses
  std::uint32_t refresh_mhz = 0;    // full frames per second, times 1000
  std::uint32_t duty_permille = 0;  // LEDs-on share of a row's time, at 255
  std::uint32_t slots_per_second = 0;  // = interrupts per second
};

// valid is false when the clocks or settings cannot be met (a clock of zero,
// a depth outside 1..kMaxBitDepth, a value that does not fit its register).
ScanTiming computeScanTiming(const Clocks& clocks,
                             const ScanSettings& settings = ScanSettings());

// What the pulse timer is loaded with for one slot: compare value (ticks of
// delay) and auto-reload value. arr == 0 means no pulse at all.
struct OePulse {
  std::uint16_t ccr = 0;
  std::uint16_t arr = 0;
};

// Scales the on-times by brightness / 255. Slot lengths do not change, so
// neither does the refresh rate. out holds timing.bit_depth entries.
void computeOePulses(const ScanTiming& timing, std::uint8_t brightness,
                     OePulse* out);

}  // namespace hub75
}  // namespace netdmd
