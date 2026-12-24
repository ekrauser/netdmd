// Decides which source owns the display.
//
// Rule: the highest-priority live source wins (Pinball over Stream over Idle).
// Stream and Pinball stop being live when released or when they have sent
// nothing for their timeout. Idle never times out. With nothing live the
// display is black.
#pragma once

#include <cstdint>

#include "netdmd/config.h"
#include "netdmd/frame.h"
#include "netdmd/frame_target.h"

namespace netdmd {

class Compositor final : public FrameTarget {
 public:
  struct Config {
    std::uint32_t stream_timeout_ms = config::kStreamTimeoutMs;
    std::uint32_t pinball_timeout_ms = config::kPinballTimeoutMs;
  };

  Compositor();
  explicit Compositor(const Config& cfg);

  // frame may be the source's own frame, from drawInto(): then nothing is
  // copied.
  void submit(Source src, const Frame& frame, std::uint32_t now_ms) override;
  void release(Source src, std::uint32_t now_ms) override;

  // For a producer without 12 KB of its own to draw in: draw the source's
  // frame here, then call submitDrawn(). In one go, with no other call to this
  // object in between, only whole pictures are ever shown. A producer that
  // draws in steps (DdpSink) can have a half-drawn one shown, if the display
  // comes back to this source just then.
  Frame& drawInto(Source src) { return slots_[static_cast<int>(src)].frame; }
  void submitDrawn(Source src, std::uint32_t now_ms);

  // Call often (every few milliseconds). When what should be on the display
  // has changed, copies it into out and returns true. Otherwise leaves out
  // alone and returns false. A source found past its timeout here stays gone
  // until its next submit().
  bool poll(std::uint32_t now_ms, Frame& out);

  // The same without the copy, for a caller that has no 12 KB to spare.
  // changed says whether the display has to be updated. Returns the frame
  // that belongs on the display, or null for black. The pointer is valid
  // until the next call of any non-const member.
  const Frame* pollFrame(std::uint32_t now_ms, bool& changed);

  // True if a source is live at now_ms.
  bool live(Source src, std::uint32_t now_ms) const;

  // The source poll() last showed. Meaningful after the first poll().
  Source shown() const { return shown_; }
  bool showingBlack() const { return black_; }

 private:
  struct Slot {
    Frame frame;
    std::uint32_t last_ms = 0;
    bool has_frame = false;
    bool dirty = false;
  };

  std::uint32_t timeoutFor(Source src) const;

  Config cfg_;
  Slot slots_[kSourceCount];
  Source shown_ = Source::Idle;
  bool black_ = false;
  bool first_ = true;
};

}  // namespace netdmd
