// Choosing a baud rate both chips can produce.
//
// Each UART divides its clock by an integer: the module 80 MHz, the board its
// APB1 clock (45 MHz at 180 MHz). Few rates are exact on both, so the pair of
// dividers is searched for. The board's clock comes from its internal RC
// oscillator and may be off by a percent or more; the module's comes from a
// crystal. ClockRatio measures the board's error against the module's clock,
// and the search runs on the measured clock, not the nominal one.
#pragma once

#include <cstdint>

namespace netif_esp {

constexpr std::uint32_t kModuleUartClockHz = 80000000;
// 115200 x 40, the top of the range Espressif documents for the ESP8266 UART.
constexpr std::uint32_t kModuleMaxBaud = 4608000;
// The rate both sides start at and fall back to. It is also the rate of the
// module's ROM loader session.
constexpr std::uint32_t kBaseBaud = 115200;
constexpr std::uint32_t kModuleBaseDivider = kModuleUartClockHz / kBaseBaud;
// The STM32 USART needs a divider of at least 8 (oversampling by 8).
constexpr std::uint32_t kHostMinDivider = 8;
// Largest mismatch between the two rates a plan may have. A UART tolerates
// about 3 percent; the rest is margin for the clock drifting after it was
// measured.
constexpr std::uint32_t kBaudTolerancePpm = 5000;

struct BaudPlan {
  std::uint32_t host_divider = 0;
  std::uint32_t module_divider = 0;
  std::uint32_t baud = 0;        // the module's rate, which is the exact one
  std::int32_t error_ppm = 0;    // host rate against module rate
};

std::uint32_t nearest_divider(std::uint32_t clock_hz, std::uint32_t baud);

// The base-rate plan for a host UART clock.
BaudPlan base_plan(std::uint32_t host_clock_hz);

// The fastest pair at or below max_baud whose rates agree within
// tolerance_ppm. Falls back to the base rate.
BaudPlan plan_baud(std::uint32_t host_clock_hz, std::uint32_t max_baud,
                   std::uint32_t tolerance_ppm = kBaudTolerancePpm);

// host_clock_hz corrected by a measured error.
std::uint32_t apply_ppm(std::uint32_t clock_hz, std::int32_t ppm);

// Estimates how fast the host's clock runs against the module's, from pairs
// of (host time, module time) taken when a Status frame arrives.
//
// A sample can only be late, never early: the module stamps a frame before
// it sends it, and the host notes the time after it arrived. A stamp taken
// before a slow call on the module, a frame queued behind others, a main
// loop that came round late: each makes "host time minus module time" too
// large for that sample. So the truth is the lower edge of the samples, and
// the estimate is the slope of the longest side of their lower convex hull.
// Any number of late samples drop out as long as two good ones are far
// enough apart.
class ClockRatio {
 public:
  void reset();
  void add(std::uint32_t host_ms, std::uint32_t module_ms);
  // True once two good samples span long enough to mean something.
  bool valid() const { return valid_; }
  // Positive: the host's clock is fast. Zero until valid.
  std::int32_t ppm() const { return ppm_; }

 private:
  static constexpr int kMaxSamples = 16;
  void solve();

  int n_ = 0;
  std::uint32_t host0_ = 0;
  std::uint32_t module0_ = 0;
  std::int32_t x_[kMaxSamples] = {};  // module ms since the first sample
  std::int32_t y_[kMaxSamples] = {};  // host ms minus module ms, same origin
  bool valid_ = false;
  std::int32_t ppm_ = 0;
};

// A span shorter than this gives no estimate: with a millisecond of jitter at
// each end, 1000 ms resolves about 0.2 percent.
constexpr std::uint32_t kClockRatioMinSpanMs = 1000;
// An estimate beyond this is a broken measurement, not a clock.
constexpr std::int32_t kClockRatioMaxPpm = 80000;

}  // namespace netif_esp
