// The simulator's monotonic clock. Host only: the portable code never reads a
// clock, it is handed now_ms.
#pragma once

#include <chrono>
#include <cstdint>

namespace sim {

class Clock {
 public:
  // start_ms is what nowMs() returns at construction. A value just under 2^32
  // makes the count wrap seconds into a run instead of after 49.7 days.
  explicit Clock(std::uint32_t start_ms = 0)
      : start_(std::chrono::steady_clock::now()), offset_(start_ms) {}

  // Milliseconds since construction. Does not wrap. For the simulator's own
  // deadlines (--duration, flushing a closing connection).
  std::uint64_t upMs() const {
    const auto d = std::chrono::steady_clock::now() - start_;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
  }

  // The now_ms every sink and the compositor are given: wraps at 2^32, like
  // millis() on the board.
  std::uint32_t nowMs() const {
    return static_cast<std::uint32_t>(upMs() + offset_);
  }

 private:
  std::chrono::steady_clock::time_point start_;
  std::uint32_t offset_;
};

}  // namespace sim
