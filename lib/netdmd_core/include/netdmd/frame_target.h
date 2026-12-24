// How frames get from a producer (a protocol sink, the idle renderer) to the
// display. The compositor implements FrameTarget; producers only see this.
#pragma once

#include <cstdint>

#include "netdmd/frame.h"

namespace netdmd {

// Who a frame came from. Higher value wins when more than one is live.
enum class Source : std::uint8_t {
  Idle = 0,     // built-in content (clock). Shown when nothing else is live.
  Stream = 1,   // general-purpose network frames: DDP, dmdserver DMDStream.
  Pinball = 2,  // a pinball host. Takes the display whenever it is sending.
};
constexpr int kSourceCount = 3;

class FrameTarget {
 public:
  virtual ~FrameTarget() = default;

  // Hand over one complete frame. now_ms is the caller's monotonic clock in
  // milliseconds; it may wrap. The frame is copied before submit() returns.
  virtual void submit(Source src, const Frame& frame, std::uint32_t now_ms) = 0;

  // The producer is gone (client disconnected, stream ended). The source stops
  // being live at once instead of waiting for its timeout.
  virtual void release(Source src, std::uint32_t now_ms) = 0;
};

}  // namespace netdmd
