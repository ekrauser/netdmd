#include "netdmd/idle/time_source.h"

namespace netdmd {
namespace idle {

void SyncedClock::set(std::int64_t utc_seconds, std::uint32_t at_ms) {
  base_utc_ = utc_seconds;
  base_ms_ = at_ms;
  set_ = true;
}

void SyncedClock::clear() { set_ = false; }

bool SyncedClock::utcSeconds(std::uint32_t now_ms, std::int64_t& utc_seconds) {
  if (!set_) return false;
  // Unsigned subtraction is right across a wrap of the counter. Read as
  // signed, a negative result is a now_ms from before the reference (the
  // loop's timestamp was taken before a sync that happened later in the same
  // pass): hold the time instead of leaping 49 days ahead.
  const std::uint32_t elapsed = now_ms - base_ms_;
  if (elapsed < 0x80000000u) {
    // Move the reference forward by the whole seconds that have passed, so
    // the distance to it stays small however long the board runs.
    const std::uint32_t whole = elapsed / 1000u;
    base_utc_ += whole;
    base_ms_ += whole * 1000u;
  }
  utc_seconds = base_utc_;
  return true;
}

}  // namespace idle
}  // namespace netdmd
