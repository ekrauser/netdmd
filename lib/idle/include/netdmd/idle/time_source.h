// Where the idle content gets the wall-clock time.
//
// The board and the simulator each provide a TimeSource. SyncedClock is a
// ready-made one for the usual case: something learns the time now and then
// (an NTP answer, the host's clock) and the millisecond counter carries it
// forward in between.
#pragma once

#include <cstdint>

namespace netdmd {
namespace idle {

class TimeSource {
 public:
  virtual ~TimeSource() = default;

  // The wall-clock time at now_ms, as seconds since 1970-01-01T00:00:00Z.
  // now_ms is the same monotonic millisecond count the renderer was called
  // with; a source with a real-time clock of its own may ignore it.
  //
  // Returns false while the time is not known (no answer from the network
  // yet) and leaves utc_seconds alone.
  virtual bool utcSeconds(std::uint32_t now_ms, std::int64_t& utc_seconds) = 0;
};

// A TimeSource that is told the time and then counts on from it. No heap, no
// clock of its own.
class SyncedClock final : public TimeSource {
 public:
  // The wall clock read utc_seconds when the millisecond counter read at_ms.
  // Call it again at every sync; the newest call wins.
  void set(std::int64_t utc_seconds, std::uint32_t at_ms);
  // Forget the time: back to "not set".
  void clear();
  bool isSet() const { return set_; }

  // Call at least once every 24 days so the wrap of the millisecond counter
  // is followed; the renderer calls it on every render(). A now_ms earlier
  // than the last one seen returns the last time instead of going backwards.
  bool utcSeconds(std::uint32_t now_ms, std::int64_t& utc_seconds) override;

 private:
  std::int64_t base_utc_ = 0;
  std::uint32_t base_ms_ = 0;
  bool set_ = false;
};

}  // namespace idle
}  // namespace netdmd
