#include "hub75/timing.h"

namespace netdmd {
namespace hub75 {

namespace {

constexpr std::uint64_t kNsPerSecond = 1000000000ull;

std::uint64_t ceilDiv(std::uint64_t a, std::uint64_t b) {
  return (a + b - 1) / b;
}

std::uint64_t roundDiv(std::uint64_t a, std::uint64_t b) {
  return (a + b / 2) / b;
}

// Ticks of a clock of hz / div in ns nanoseconds.
std::uint64_t ticksCeil(std::uint64_t ns, std::uint64_t hz, std::uint64_t div) {
  return ceilDiv(ns * hz, kNsPerSecond * div);
}

std::uint64_t ticksRound(std::uint64_t ns, std::uint64_t hz,
                         std::uint64_t div) {
  return roundDiv(ns * hz, kNsPerSecond * div);
}

std::uint64_t nsCeil(std::uint64_t ticks, std::uint64_t hz, std::uint64_t div) {
  return ceilDiv(ticks * kNsPerSecond * div, hz);
}

std::uint64_t atLeast(std::uint64_t v, std::uint64_t floor) {
  return v < floor ? floor : v;
}

}  // namespace

ScanTiming computeScanTiming(const Clocks& clocks,
                             const ScanSettings& settings) {
  ScanTiming t;
  const int depth = settings.bit_depth;
  if (clocks.hclk_hz == 0 || clocks.pixel_timer_hz == 0 ||
      clocks.oe_timer_hz == 0) {
    return t;
  }
  if (depth < 1 || depth > kMaxBitDepth) return t;
  if (settings.pixel_clock_max_hz == 0 || settings.lsb_on_ns == 0) return t;
  // Keeps every product below inside 64 bits.
  if (settings.lsb_on_ns > 1000000u || settings.blank_after_row_ns > 1000000u ||
      settings.blank_after_latch_ns > 1000000u ||
      settings.blank_before_latch_ns > 1000000u) {
    return t;
  }

  const std::uint64_t pixel_hz = clocks.pixel_timer_hz;

  // Fastest byte clock: two bytes per HUB75 clock period, and no faster than
  // the DMA can follow.
  const std::uint64_t by_clock =
      ceilDiv(pixel_hz, 2ull * settings.pixel_clock_max_hz);
  const std::uint64_t by_dma = ceilDiv(
      static_cast<std::uint64_t>(settings.min_hclk_per_byte) * pixel_hz,
      clocks.hclk_hz);
  const std::uint64_t byte_min = atLeast(atLeast(by_clock, by_dma), 2);
  if (byte_min > 65536) return t;

  // Pulse timer prescaler: the smallest that lets the longest pulse, delay
  // included, fit the 16-bit counter.
  const std::uint64_t oe_hz = clocks.oe_timer_hz;
  std::uint64_t div = 1;
  std::uint64_t lsb = 0;
  std::uint64_t delay_row = 0;
  std::uint64_t delay_latch = 0;
  for (;;) {
    lsb = atLeast(ticksRound(settings.lsb_on_ns, oe_hz, div), 1);
    delay_row = atLeast(ticksCeil(settings.blank_after_row_ns, oe_hz, div), 1);
    delay_latch =
        atLeast(ticksCeil(settings.blank_after_latch_ns, oe_hz, div), 1);
    const std::uint64_t longest =
        (depth == 1 ? delay_row : delay_latch) + (lsb << (depth - 1));
    if (longest <= 65535 && delay_row + lsb <= 65535) break;
    // Jump close to the answer, then step.
    const std::uint64_t jump = ceilDiv(longest * div, 65535);
    div = jump > div ? jump : div + 1;
    if (div > 65536) return t;
  }

  const std::uint64_t gap_ns =
      ceilDiv(static_cast<std::uint64_t>(kSlotGapHclk) * kNsPerSecond,
              clocks.hclk_hz);

  std::uint64_t row_ns = 0;
  std::uint64_t on_ns_sum = 0;
  for (int b = 0; b < depth; ++b) {
    const std::uint64_t delay = b == 0 ? delay_row : delay_latch;
    const std::uint64_t on = lsb << b;
    // The slot must outlast delay + on + the blank before the next latch.
    const std::uint64_t need_ns =
        nsCeil(delay + on, oe_hz, div) + settings.blank_before_latch_ns;
    const std::uint64_t need_ticks = ticksCeil(need_ns, pixel_hz, 1);
    const std::uint64_t per_byte =
        atLeast(ceilDiv(need_ticks, kLineBytes), byte_min);
    if (per_byte > 65536) return t;

    t.byte_ticks[b] = static_cast<std::uint32_t>(per_byte);
    t.oe_delay[b] = static_cast<std::uint32_t>(delay);
    t.oe_on[b] = static_cast<std::uint32_t>(on);

    const std::uint64_t slot_ns =
        nsCeil(per_byte * kLineBytes, pixel_hz, 1) + gap_ns;
    t.slot_ns[b] = static_cast<std::uint32_t>(slot_ns);
    row_ns += slot_ns;
    on_ns_sum += on * kNsPerSecond * div / oe_hz;
  }

  const std::uint64_t frame_ns = row_ns * kRowPairs;
  if (frame_ns == 0 || frame_ns > 0xFFFFFFFFull) return t;

  t.bit_depth = depth;
  t.byte_ticks_min = static_cast<std::uint32_t>(byte_min);
  t.oe_prescaler = static_cast<std::uint32_t>(div - 1);
  t.oe_tick_hz = static_cast<std::uint32_t>(oe_hz / div);
  t.pixel_clock_hz = static_cast<std::uint32_t>(pixel_hz / (2 * byte_min));
  t.lsb_on_ns = static_cast<std::uint32_t>(lsb * kNsPerSecond * div / oe_hz);
  t.row_ns = static_cast<std::uint32_t>(row_ns);
  t.frame_ns = static_cast<std::uint32_t>(frame_ns);
  t.refresh_mhz =
      static_cast<std::uint32_t>(kNsPerSecond * 1000ull / frame_ns);
  t.duty_permille = static_cast<std::uint32_t>(on_ns_sum * 1000ull / row_ns);
  t.slots_per_second = static_cast<std::uint32_t>(
      static_cast<std::uint64_t>(kRowPairs) * static_cast<std::uint64_t>(depth) *
      kNsPerSecond / frame_ns);
  t.valid = true;
  return t;
}

void computeOePulses(const ScanTiming& timing, std::uint8_t brightness,
                     OePulse* out) {
  for (int b = 0; b < timing.bit_depth; ++b) {
    const std::uint32_t on = (timing.oe_on[b] * brightness + 127u) / 255u;
    if (!timing.valid || on == 0) {
      out[b] = OePulse();
      continue;
    }
    // One-pulse mode: output off for ccr ticks, on until the counter passes
    // arr, so on-time = arr - ccr + 1 (RM0090 18.3.10).
    out[b].ccr = static_cast<std::uint16_t>(timing.oe_delay[b]);
    out[b].arr = static_cast<std::uint16_t>(timing.oe_delay[b] + on - 1);
  }
}

}  // namespace hub75
}  // namespace netdmd
