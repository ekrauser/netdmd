#include "netif_esp/baud.h"

namespace netif_esp {

namespace {

// Host rate against module rate, in parts per million, for a pair of dividers.
std::int32_t mismatch_ppm(std::uint32_t host_clock_hz, std::uint32_t host_div,
                          std::uint32_t module_div) {
  // host_rate / module_rate = (host_clock / host_div) / (80 MHz / module_div)
  const std::uint64_t num =
      static_cast<std::uint64_t>(host_clock_hz) * module_div * 1000000u;
  const std::uint64_t den =
      static_cast<std::uint64_t>(host_div) * kModuleUartClockHz;
  const std::int64_t ratio_ppm = static_cast<std::int64_t>((num + den / 2) / den);
  return static_cast<std::int32_t>(ratio_ppm - 1000000);
}

}  // namespace

std::uint32_t nearest_divider(std::uint32_t clock_hz, std::uint32_t baud) {
  if (baud == 0) return 0;
  return (clock_hz + baud / 2) / baud;
}

BaudPlan base_plan(std::uint32_t host_clock_hz) {
  BaudPlan p;
  p.module_divider = kModuleBaseDivider;
  p.baud = kModuleUartClockHz / kModuleBaseDivider;
  p.host_divider = nearest_divider(host_clock_hz, p.baud);
  p.error_ppm = mismatch_ppm(host_clock_hz, p.host_divider, p.module_divider);
  return p;
}

BaudPlan plan_baud(std::uint32_t host_clock_hz, std::uint32_t max_baud,
                   std::uint32_t tolerance_ppm) {
  if (max_baud > kModuleMaxBaud) max_baud = kModuleMaxBaud;
  if (max_baud > kBaseBaud) {
    // Smallest module divider whose rate does not exceed max_baud.
    std::uint32_t md = (kModuleUartClockHz + max_baud - 1) / max_baud;
    for (; md < kModuleBaseDivider; ++md) {
      // host_div = host_clock / (80 MHz / md), rounded.
      const std::uint64_t num = static_cast<std::uint64_t>(host_clock_hz) * md;
      const std::uint32_t hd = static_cast<std::uint32_t>(
          (num + kModuleUartClockHz / 2) / kModuleUartClockHz);
      if (hd < kHostMinDivider) continue;
      const std::int32_t err = mismatch_ppm(host_clock_hz, hd, md);
      const std::uint32_t mag =
          static_cast<std::uint32_t>(err < 0 ? -err : err);
      if (mag <= tolerance_ppm) {
        BaudPlan p;
        p.host_divider = hd;
        p.module_divider = md;
        p.baud = kModuleUartClockHz / md;
        p.error_ppm = err;
        return p;
      }
    }
  }
  return base_plan(host_clock_hz);
}

std::uint32_t apply_ppm(std::uint32_t clock_hz, std::int32_t ppm) {
  const std::int64_t delta =
      static_cast<std::int64_t>(clock_hz) * ppm / 1000000;
  return static_cast<std::uint32_t>(static_cast<std::int64_t>(clock_hz) + delta);
}

void ClockRatio::reset() {
  n_ = 0;
  valid_ = false;
  ppm_ = 0;
}

void ClockRatio::add(std::uint32_t host_ms, std::uint32_t module_ms) {
  if (n_ == 0) {
    host0_ = host_ms;
    module0_ = module_ms;
    x_[0] = 0;
    y_[0] = 0;
    n_ = 1;
    return;
  }
  // Unsigned subtraction keeps working across a wrap of either counter.
  const std::uint32_t dm = module_ms - module0_;
  const std::uint32_t dh = host_ms - host0_;
  if (dm > 0x7FFFFFFFu || dh > 0x7FFFFFFFu) {
    // The module's clock went backwards: it restarted. Start over from here.
    reset();
    add(host_ms, module_ms);
    return;
  }
  const std::int32_t x = static_cast<std::int32_t>(dm);
  if (x <= x_[n_ - 1]) return;  // the same millisecond tells nothing new
  if (n_ == kMaxSamples) {
    for (int i = 1; i < kMaxSamples; ++i) {
      x_[i - 1] = x_[i];
      y_[i - 1] = y_[i];
    }
    --n_;
  }
  x_[n_] = x;
  y_[n_] = static_cast<std::int32_t>(dh) - x;
  ++n_;
  solve();
}

// The lower convex hull of the samples, left to right, and the slope of its
// longest side.
void ClockRatio::solve() {
  int hull[kMaxSamples];
  int k = 0;
  for (int i = 0; i < n_; ++i) {
    while (k >= 2) {
      const int a = hull[k - 2];
      const int b = hull[k - 1];
      const std::int64_t cross =
          static_cast<std::int64_t>(x_[b] - x_[a]) * (y_[i] - y_[a]) -
          static_cast<std::int64_t>(y_[b] - y_[a]) * (x_[i] - x_[a]);
      if (cross > 0) break;  // b is below the line from a to i: it stays
      --k;
    }
    hull[k++] = i;
  }
  std::int32_t best_dx = 0;
  std::int32_t best_dy = 0;
  for (int j = 0; j + 1 < k; ++j) {
    const std::int32_t dx = x_[hull[j + 1]] - x_[hull[j]];
    if (dx > best_dx) {
      best_dx = dx;
      best_dy = y_[hull[j + 1]] - y_[hull[j]];
    }
  }
  valid_ = false;
  ppm_ = 0;
  if (best_dx < static_cast<std::int32_t>(kClockRatioMinSpanMs)) return;
  const std::int64_t ppm = static_cast<std::int64_t>(best_dy) * 1000000 / best_dx;
  if (ppm > kClockRatioMaxPpm || ppm < -kClockRatioMaxPpm) return;
  ppm_ = static_cast<std::int32_t>(ppm);
  valid_ = true;
}

}  // namespace netif_esp
