// The scan arithmetic: register values and the refresh rate they give, for
// the clocks the board can have.
#include <unity.h>

#include <cstdint>
#include <cstdio>

#include "hub75/timing.h"

using namespace netdmd::hub75;

namespace {

// The board's usual clocks: 168 MHz from the PLL, APB2 timers at 168 MHz,
// APB1 timers at 84 MHz. The same whether the PLL runs from HSI or HSE.
Clocks clocks168() {
  Clocks c;
  c.hclk_hz = 168000000;
  c.pixel_timer_hz = 168000000;
  c.oe_timer_hz = 84000000;
  return c;
}

std::uint64_t oeNs(const ScanTiming& t, std::uint64_t ticks) {
  return ticks * 1000000000ull / t.oe_tick_hz;
}

void report(const char* what, const ScanTiming& t) {
  char msg[200];
  snprintf(msg, sizeof(msg),
           "%s: %d bit, clk %lu Hz, lsb %lu ns, row %lu ns, frame %lu ns, "
           "refresh %lu.%03lu Hz, duty %lu/1000, %lu irq/s",
           what, t.bit_depth, static_cast<unsigned long>(t.pixel_clock_hz),
           static_cast<unsigned long>(t.lsb_on_ns),
           static_cast<unsigned long>(t.row_ns),
           static_cast<unsigned long>(t.frame_ns),
           static_cast<unsigned long>(t.refresh_mhz / 1000),
           static_cast<unsigned long>(t.refresh_mhz % 1000),
           static_cast<unsigned long>(t.duty_permille),
           static_cast<unsigned long>(t.slots_per_second));
  TEST_MESSAGE(msg);
}

// Everything that must hold for any valid result.
void checkInvariants(const Clocks& c, const ScanSettings& s,
                     const ScanTiming& t) {
  TEST_ASSERT_TRUE(t.valid);
  TEST_ASSERT_EQUAL_INT(s.bit_depth, t.bit_depth);

  // The byte clock is no faster than asked and no faster than the DMA.
  TEST_ASSERT_TRUE(t.pixel_clock_hz <= s.pixel_clock_max_hz);
  const std::uint64_t hclk_per_byte =
      static_cast<std::uint64_t>(t.byte_ticks_min) * c.hclk_hz /
      c.pixel_timer_hz;
  TEST_ASSERT_TRUE(hclk_per_byte >= s.min_hclk_per_byte);
  TEST_ASSERT_TRUE(t.byte_ticks_min >= 2 && t.byte_ticks_min <= 65536);

  std::uint64_t row_ns = 0;
  for (int b = 0; b < t.bit_depth; ++b) {
    // Registers are 16 bits wide.
    TEST_ASSERT_TRUE(t.byte_ticks[b] >= t.byte_ticks_min);
    TEST_ASSERT_TRUE(t.byte_ticks[b] <= 65536);
    TEST_ASSERT_TRUE(t.oe_delay[b] >= 1);
    TEST_ASSERT_TRUE(t.oe_delay[b] + t.oe_on[b] <= 65535);
    // Exact binary weights.
    TEST_ASSERT_EQUAL_UINT32(t.oe_on[0] << b, t.oe_on[b]);
    // Blanking as asked: after the row change for bit 0, after the latch for
    // the rest.
    const std::uint32_t want_blank =
        b == 0 ? s.blank_after_row_ns : s.blank_after_latch_ns;
    TEST_ASSERT_TRUE(oeNs(t, t.oe_delay[b]) + 1 >= want_blank);
    // The line of bytes outlasts the pulse by the blank before the latch.
    const std::uint64_t line_ns = static_cast<std::uint64_t>(t.byte_ticks[b]) *
                                  kLineBytes * 1000000000ull / c.pixel_timer_hz;
    const std::uint64_t pulse_end_ns = oeNs(t, t.oe_delay[b] + t.oe_on[b]) + 1;
    TEST_ASSERT_TRUE(line_ns >= pulse_end_ns + s.blank_before_latch_ns);
    TEST_ASSERT_TRUE(t.slot_ns[b] >= line_ns);
    row_ns += t.slot_ns[b];
  }
  TEST_ASSERT_EQUAL_UINT32(row_ns, t.row_ns);
  TEST_ASSERT_EQUAL_UINT32(row_ns * kRowPairs, t.frame_ns);
  TEST_ASSERT_UINT32_WITHIN(
      1, static_cast<std::uint32_t>(1000000000000ull / t.frame_ns),
      t.refresh_mhz);
  TEST_ASSERT_TRUE(t.duty_permille > 0 && t.duty_permille <= 1000);

  // Every brightness gives pulses the one-pulse timer can make: 0 < ccr and
  // ccr <= arr (RM0090 18.3.10), or no pulse at all.
  OePulse p[kMaxBitDepth];
  for (int level = 0; level < 256; ++level) {
    computeOePulses(t, static_cast<std::uint8_t>(level), p);
    for (int b = 0; b < t.bit_depth; ++b) {
      if (p[b].arr == 0) {
        TEST_ASSERT_EQUAL_UINT16(0, p[b].ccr);
        continue;
      }
      TEST_ASSERT_TRUE(p[b].ccr >= 1);
      TEST_ASSERT_TRUE(p[b].arr >= p[b].ccr);
      TEST_ASSERT_EQUAL_UINT32(t.oe_delay[b], p[b].ccr);
      TEST_ASSERT_TRUE(static_cast<std::uint32_t>(p[b].arr) - p[b].ccr + 1 <=
                       t.oe_on[b]);
    }
  }
}

void test_defaults_at_168_mhz() {
  const Clocks c = clocks168();
  const ScanSettings s;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  report("default", t);

  // 168 MHz / 14 ticks per byte / 2 bytes per clock = 6 MHz exactly.
  TEST_ASSERT_EQUAL_UINT32(14, t.byte_ticks_min);
  TEST_ASSERT_EQUAL_UINT32(6000000, t.pixel_clock_hz);
  // 1250 ns at 84 MHz is 105 ticks exactly.
  TEST_ASSERT_EQUAL_UINT32(0, t.oe_prescaler);
  TEST_ASSERT_EQUAL_UINT32(105, t.oe_on[0]);
  TEST_ASSERT_EQUAL_UINT32(1250, t.lsb_on_ns);
  TEST_ASSERT_EQUAL_UINT32(105u << 7, t.oe_on[7]);
  // 3000 ns and 300 ns at 84 MHz, rounded up.
  TEST_ASSERT_EQUAL_UINT32(252, t.oe_delay[0]);
  TEST_ASSERT_EQUAL_UINT32(26, t.oe_delay[1]);
  // Bits 0 to 4 fit a full-speed line (258 * 14 ticks = 21.5 us); bits 5 to
  // 7 stretch it: 40.6, 80.6 and 160.6 us need 27, 53 and 105 ticks a byte.
  for (int b = 0; b <= 4; ++b) TEST_ASSERT_EQUAL_UINT32(14, t.byte_ticks[b]);
  TEST_ASSERT_EQUAL_UINT32(27, t.byte_ticks[5]);
  TEST_ASSERT_EQUAL_UINT32(53, t.byte_ticks[6]);
  TEST_ASSERT_EQUAL_UINT32(105, t.byte_ticks[7]);

  // The requirement: at least 120 full frames a second, with margin.
  TEST_ASSERT_TRUE(t.refresh_mhz >= 150000);
}

void test_requirement_floor_six_bits() {
  const Clocks c = clocks168();
  ScanSettings s;
  s.bit_depth = 6;
  s.lsb_on_ns = 5000;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  report("6 bit", t);
  TEST_ASSERT_TRUE(t.refresh_mhz >= 120000);
}

void test_depths_six_to_ten_reach_120_hz() {
  // The on-times docs/hub75.md tabulates for each depth.
  const int depths[] = {6, 7, 8, 9, 10};
  const std::uint32_t lsb_ns[] = {5000, 2500, 1250, 750, 375};
  const Clocks c = clocks168();
  for (int i = 0; i < 5; ++i) {
    ScanSettings s;
    s.bit_depth = depths[i];
    s.lsb_on_ns = lsb_ns[i];
    const ScanTiming t = computeScanTiming(c, s);
    checkInvariants(c, s, t);
    report("depth table", t);
    TEST_ASSERT_TRUE(t.refresh_mhz >= 120000);
  }
}

void test_180_mhz() {
  Clocks c;
  c.hclk_hz = 180000000;
  c.pixel_timer_hz = 180000000;
  c.oe_timer_hz = 90000000;
  const ScanSettings s;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  report("180 MHz", t);
  TEST_ASSERT_EQUAL_UINT32(15, t.byte_ticks_min);
  TEST_ASSERT_EQUAL_UINT32(6000000, t.pixel_clock_hz);
  TEST_ASSERT_TRUE(t.refresh_mhz >= 120000);
}

void test_timers_at_hclk() {
  // RCC_DCKCFGR.TIMPRE set: both timers run at HCLK.
  Clocks c = clocks168();
  c.oe_timer_hz = 168000000;
  const ScanSettings s;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  TEST_ASSERT_EQUAL_UINT32(210, t.oe_on[0]);
  TEST_ASSERT_EQUAL_UINT32(0, t.oe_prescaler);
  const ScanTiming ref = computeScanTiming(clocks168(), s);
  TEST_ASSERT_UINT32_WITHIN(ref.refresh_mhz / 100, ref.refresh_mhz,
                            t.refresh_mhz);
}

void test_internal_oscillator_without_pll() {
  // If the PLL never locks the chip runs at 16 MHz. The numbers must still
  // be valid, just slow: the DMA limit sets the byte clock.
  Clocks c;
  c.hclk_hz = 16000000;
  c.pixel_timer_hz = 16000000;
  c.oe_timer_hz = 16000000;
  const ScanSettings s;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  report("16 MHz", t);
  TEST_ASSERT_EQUAL_UINT32(12, t.byte_ticks_min);
  TEST_ASSERT_TRUE(t.refresh_mhz < 120000);  // and the caller can see that
}

void test_slow_apb_clocks() {
  // APB prescalers of 16: timers at an eighth of HCLK.
  Clocks c;
  c.hclk_hz = 168000000;
  c.pixel_timer_hz = 21000000;
  c.oe_timer_hz = 21000000;
  const ScanSettings s;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  // 12 AHB cycles are 1.5 timer ticks: two ticks is the fastest that keeps
  // the DMA limit.
  TEST_ASSERT_EQUAL_UINT32(2, t.byte_ticks_min);
}

void test_prescaler_when_the_pulse_is_long() {
  // 12 bits at 1250 ns: the top bit is on for 2.56 ms, far past 65535 ticks
  // of 84 MHz. The pulse timer must be prescaled and still weigh the bits
  // exactly.
  const Clocks c = clocks168();
  ScanSettings s;
  s.bit_depth = 12;
  const ScanTiming t = computeScanTiming(c, s);
  checkInvariants(c, s, t);
  TEST_ASSERT_TRUE(t.oe_prescaler >= 1);
  TEST_ASSERT_UINT32_WITHIN(s.lsb_on_ns / 10, s.lsb_on_ns, t.lsb_on_ns);
}

void test_invalid_inputs() {
  Clocks c = clocks168();
  ScanSettings s;
  TEST_ASSERT_TRUE(computeScanTiming(c, s).valid);

  c.hclk_hz = 0;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  c = clocks168();
  c.pixel_timer_hz = 0;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  c = clocks168();
  c.oe_timer_hz = 0;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  c = clocks168();

  s.bit_depth = 0;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  s.bit_depth = kMaxBitDepth + 1;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  s = ScanSettings();
  s.lsb_on_ns = 0;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  s = ScanSettings();
  s.pixel_clock_max_hz = 0;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
  s = ScanSettings();
  s.blank_after_row_ns = 2000000;
  TEST_ASSERT_FALSE(computeScanTiming(c, s).valid);
}

void test_brightness_scales_the_pulses() {
  const ScanTiming t = computeScanTiming(clocks168());
  OePulse p[kMaxBitDepth];

  computeOePulses(t, 0, p);
  for (int b = 0; b < t.bit_depth; ++b) {
    TEST_ASSERT_EQUAL_UINT16(0, p[b].arr);
    TEST_ASSERT_EQUAL_UINT16(0, p[b].ccr);
  }

  computeOePulses(t, 255, p);
  for (int b = 0; b < t.bit_depth; ++b) {
    TEST_ASSERT_EQUAL_UINT32(t.oe_on[b],
                             static_cast<std::uint32_t>(p[b].arr) - p[b].ccr + 1);
  }

  // Light output (sum of weighted on-times of a full-white pixel) rises with
  // the level and stays within a tick per bit of a straight line.
  std::uint32_t full = 0;
  for (int b = 0; b < t.bit_depth; ++b) full += t.oe_on[b];
  std::uint32_t before = 0;
  for (int level = 1; level < 256; ++level) {
    computeOePulses(t, static_cast<std::uint8_t>(level), p);
    std::uint32_t sum = 0;
    for (int b = 0; b < t.bit_depth; ++b) {
      if (p[b].arr != 0) sum += static_cast<std::uint32_t>(p[b].arr) - p[b].ccr + 1;
    }
    TEST_ASSERT_TRUE(sum >= before);
    TEST_ASSERT_UINT32_WITHIN(static_cast<std::uint32_t>(t.bit_depth),
                              full * static_cast<std::uint32_t>(level) / 255u,
                              sum);
    before = sum;
  }
}

void test_blank_after_row_is_free_while_it_fits_bit_zero() {
  const Clocks c = clocks168();
  ScanSettings s;
  const ScanTiming base = computeScanTiming(c, s);
  s.blank_after_row_ns = 15000;
  const ScanTiming more = computeScanTiming(c, s);
  checkInvariants(c, s, more);
  TEST_ASSERT_EQUAL_UINT32(base.frame_ns, more.frame_ns);
  s.blank_after_row_ns = 40000;
  const ScanTiming lots = computeScanTiming(c, s);
  checkInvariants(c, s, lots);
  TEST_ASSERT_TRUE(lots.frame_ns > base.frame_ns);
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_defaults_at_168_mhz);
  RUN_TEST(test_requirement_floor_six_bits);
  RUN_TEST(test_depths_six_to_ten_reach_120_hz);
  RUN_TEST(test_180_mhz);
  RUN_TEST(test_timers_at_hclk);
  RUN_TEST(test_internal_oscillator_without_pll);
  RUN_TEST(test_slow_apb_clocks);
  RUN_TEST(test_prescaler_when_the_pulse_is_long);
  RUN_TEST(test_invalid_inputs);
  RUN_TEST(test_brightness_scales_the_pulses);
  RUN_TEST(test_blank_after_row_is_free_while_it_fits_bit_zero);
  return UNITY_END();
}
