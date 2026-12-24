#include "netdmd/compositor.h"

namespace netdmd {

namespace {
int index(Source src) { return static_cast<int>(src); }
}  // namespace

Compositor::Compositor() : Compositor(Config{}) {}

Compositor::Compositor(const Config& cfg) : cfg_(cfg) {}

std::uint32_t Compositor::timeoutFor(Source src) const {
  switch (src) {
    case Source::Stream:
      return cfg_.stream_timeout_ms;
    case Source::Pinball:
      return cfg_.pinball_timeout_ms;
    case Source::Idle:
    default:
      return 0;  // never times out
  }
}

void Compositor::submit(Source src, const Frame& frame, std::uint32_t now_ms) {
  Frame& own = slots_[index(src)].frame;
  if (&frame != &own) own = frame;
  submitDrawn(src, now_ms);
}

void Compositor::submitDrawn(Source src, std::uint32_t now_ms) {
  Slot& s = slots_[index(src)];
  s.last_ms = now_ms;
  s.has_frame = true;
  s.dirty = true;
}

void Compositor::release(Source src, std::uint32_t /*now_ms*/) {
  slots_[index(src)].has_frame = false;
}

bool Compositor::live(Source src, std::uint32_t now_ms) const {
  const Slot& s = slots_[index(src)];
  if (!s.has_frame) return false;
  const std::uint32_t timeout = timeoutFor(src);
  if (timeout == 0) return true;
  // Unsigned subtraction stays correct across a wrap of the millisecond clock.
  return static_cast<std::uint32_t>(now_ms - s.last_ms) < timeout;
}

const Frame* Compositor::pollFrame(std::uint32_t now_ms, bool& changed) {
  // A source past its timeout is dropped until it submits again. live() works
  // from an unsigned age, which wraps with the millisecond counter: without
  // this a source that went quiet would look fresh again 49.7 days later and
  // take the display back with its last frame.
  for (int i = 0; i < kSourceCount; ++i) {
    Slot& s = slots_[i];
    if (s.has_frame && !live(static_cast<Source>(i), now_ms)) {
      s.has_frame = false;
    }
  }

  for (int i = kSourceCount - 1; i >= 0; --i) {
    const Source src = static_cast<Source>(i);
    if (!live(src, now_ms)) continue;
    Slot& s = slots_[i];
    changed = first_ || black_ || shown_ != src || s.dirty;
    shown_ = src;
    black_ = false;
    first_ = false;
    s.dirty = false;
    return &s.frame;
  }
  // Nothing live.
  changed = first_ || !black_;
  black_ = true;
  first_ = false;
  return nullptr;
}

bool Compositor::poll(std::uint32_t now_ms, Frame& out) {
  bool changed = false;
  const Frame* frame = pollFrame(now_ms, changed);
  if (!changed) return false;
  if (frame != nullptr) {
    out = *frame;
  } else {
    out.clear();
  }
  return true;
}

}  // namespace netdmd
