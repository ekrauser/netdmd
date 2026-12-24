// What the sinks and the idle renderer see as the display: the compositor,
// with the simulator's panels behind it.
//
// It is the FrameTarget handed to every producer. Each submit() and release()
// goes to the compositor, which is then asked at once what to show, so every
// frame the compositor picks reaches the panels, in order, even when a sink
// submits several from one read. The board polls the compositor from its
// main loop instead and shows only the newest of such a burst.
#pragma once

#include <cstdint>
#include <string>

#include "log.h"
#include "netdmd/compositor.h"
#include "netdmd/frame.h"
#include "netdmd/frame_target.h"
#include "panels.h"

namespace sim {

class Display final : public netdmd::FrameTarget {
 public:
  // Index kSourceCount counts black: nothing live.
  static constexpr int kKinds = netdmd::kSourceCount + 1;

  // terminal and dump may each be null.
  Display(netdmd::Compositor& compositor, TerminalPanel* terminal,
          DumpPanel* dump)
      : compositor_(compositor), terminal_(terminal), dump_(dump) {}

  void submit(netdmd::Source src, const netdmd::Frame& frame,
              std::uint32_t now_ms) override {
    compositor_.submit(src, frame, now_ms);
    present(now_ms);
  }

  void release(netdmd::Source src, std::uint32_t now_ms) override {
    compositor_.release(src, now_ms);
    present(now_ms);
  }

  // Call often: this is where a source that timed out loses the display.
  void tick(std::uint32_t now_ms) { present(now_ms); }

  static const char* kindName(int kind) {
    static const char* const names[kKinds] = {"idle", "stream", "pinball",
                                              "black"};
    return names[kind];
  }
  std::uint32_t shown(int kind) const { return shown_[kind]; }
  std::uint32_t shownTotal() const { return total_; }

 private:
  void present(std::uint32_t now_ms) {
    if (!compositor_.poll(now_ms, out_)) return;
    const int kind = compositor_.showingBlack()
                         ? netdmd::kSourceCount
                         : static_cast<int>(compositor_.shown());
    ++shown_[kind];
    ++total_;
    if (kind != last_kind_) {
      info("display: %s", kindName(kind));
      last_kind_ = kind;
    }
    if (terminal_ != nullptr) {
      terminal_->setCaption(std::string("netdmd sim  ") + kindName(kind) +
                            "  frame " + std::to_string(total_));
      terminal_->show(out_);
    }
    if (dump_ != nullptr) {
      dump_->label(kindName(kind), now_ms);
      dump_->show(out_);
    }
  }

  netdmd::Compositor& compositor_;
  TerminalPanel* terminal_;
  DumpPanel* dump_;
  netdmd::Frame out_;  // a member: a Frame is not put on the stack
  std::uint32_t shown_[kKinds] = {};
  std::uint32_t total_ = 0;
  int last_kind_ = -1;
};

}  // namespace sim
