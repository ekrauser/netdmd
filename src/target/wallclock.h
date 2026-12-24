// UTC kept on the board's millisecond tick, corrected by a time source.
// No Arduino or STM32 headers: this compiles on the host.
//
// The tick comes from the internal RC oscillator when no ST-Link is attached,
// and that is accurate to about 1 %: half a minute per hour. So the clock
// does more than add ticks to the last answer. From two answers it measures
// how fast the tick really runs and applies that rate in between.
#pragma once

#include <cstdint>

namespace netdmd {
namespace platform {

class WallClock {
 public:
  // Two answers closer together than this say nothing useful about the rate.
  static constexpr std::uint32_t kMinRateSpanMs = 30000;
  // A rate further off than this is a stepped clock, not a slow oscillator.
  static constexpr std::int32_t kMaxRatePpm = 30000;  // 3 %

  bool isSet() const { return set_; }

  // Fold the time since the last call into the clock. Call it often, at
  // least every 24 days: the millisecond count wraps after 49.7 days and this
  // is what carries the clock across the wrap.
  //
  // A now_ms earlier than the last one seen moves nothing. Callers do not
  // all read the tick at the same instant, and an unsigned difference would
  // turn "one millisecond earlier" into 49.7 days later.
  void advance(std::uint32_t now_ms) {
    const std::int32_t delta = static_cast<std::int32_t>(now_ms - local_ms_);
    if (delta <= 0) return;
    const std::uint32_t elapsed = static_cast<std::uint32_t>(delta);
    local_ms_ = now_ms;
    if (!set_) return;
    span_ms_ += elapsed;
    const std::int64_t scaled =
        static_cast<std::int64_t>(elapsed) * rate_ppm_ + remainder_;
    utc_ms_ += elapsed + scaled / 1000000;
    remainder_ = scaled % 1000000;
  }

  // A time source says: at local instant now_ms, UTC was utc_ms (milliseconds
  // since 1970-01-01T00:00:00Z).
  void set(std::int64_t utc_ms, std::uint32_t now_ms) {
    advance(now_ms);
    // If now_ms is behind the last advance(), carry the answer forward to it.
    utc_ms += static_cast<std::int32_t>(local_ms_ - now_ms);
    if (set_) {
      last_step_ms_ = utc_ms - utc_ms_;
      if (rate_span_valid_ && span_ms_ >= kMinRateSpanMs) {
        // Over span_ms_ local milliseconds the source counted true_ms.
        const std::int64_t true_ms = utc_ms - sync_utc_ms_;
        const std::int64_t span = static_cast<std::int64_t>(span_ms_);
        const std::int64_t ppm = (true_ms - span) * 1000000 / span;
        if (ppm >= -kMaxRatePpm && ppm <= kMaxRatePpm) {
          rate_ppm_ = static_cast<std::int32_t>(ppm);
        }
      }
    } else {
      last_step_ms_ = 0;
    }
    utc_ms_ = utc_ms;
    sync_utc_ms_ = utc_ms;
    span_ms_ = 0;
    remainder_ = 0;
    rate_span_valid_ = true;
    set_ = true;
  }

  // The tick changed rate (the system clock moved to another oscillator).
  // Drop the measured rate and do not measure across the change.
  void forgetRate() {
    rate_ppm_ = 0;
    remainder_ = 0;
    rate_span_valid_ = false;
  }

  // UTC in milliseconds since 1970. Meaningful only when isSet(). now_ms may
  // be a little earlier than the last advance(): the difference is signed.
  std::int64_t utcMs(std::uint32_t now_ms) const {
    const std::int32_t delta = static_cast<std::int32_t>(now_ms - local_ms_);
    const std::int64_t scaled = static_cast<std::int64_t>(delta) * rate_ppm_ + remainder_;
    return utc_ms_ + delta + scaled / 1000000;
  }

  // How much faster (+) or slower (-) true time runs than the local tick.
  std::int32_t ratePpm() const { return rate_ppm_; }
  // How far the last set() moved the clock: what the error had grown to.
  std::int64_t lastStepMs() const { return last_step_ms_; }

 private:
  std::int64_t utc_ms_ = 0;        // UTC at local_ms_
  std::int64_t sync_utc_ms_ = 0;   // UTC given by the last set()
  std::int64_t remainder_ = 0;     // carried part of the rate correction
  std::int64_t last_step_ms_ = 0;
  std::uint64_t span_ms_ = 0;      // uncorrected local time since the last set()
  std::uint32_t local_ms_ = 0;
  std::int32_t rate_ppm_ = 0;
  bool set_ = false;
  bool rate_span_valid_ = false;
};

// A UTC date and time, for the console.
struct CivilTime {
  int year = 1970;
  int month = 1;   // 1 to 12
  int day = 1;     // 1 to 31
  int hour = 0;
  int minute = 0;
  int second = 0;
};

// Seconds since 1970-01-01T00:00:00Z to a calendar date. The day arithmetic
// is Howard Hinnant's civil_from_days (public domain,
// https://howardhinnant.github.io/date_algorithms.html).
inline CivilTime civilFromUnix(std::int64_t unix_seconds) {
  std::int64_t days = unix_seconds / 86400;
  std::int64_t rest = unix_seconds % 86400;
  if (rest < 0) {
    rest += 86400;
    --days;
  }
  const std::int64_t z = days + 719468;
  const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const std::int64_t doe = z - era * 146097;
  const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const std::int64_t mp = (5 * doy + 2) / 153;

  CivilTime t;
  t.day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
  t.month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
  t.year = static_cast<int>(yoe + era * 400 + (t.month <= 2 ? 1 : 0));
  t.hour = static_cast<int>(rest / 3600);
  t.minute = static_cast<int>((rest % 3600) / 60);
  t.second = static_cast<int>(rest % 60);
  return t;
}

}  // namespace platform
}  // namespace netdmd
