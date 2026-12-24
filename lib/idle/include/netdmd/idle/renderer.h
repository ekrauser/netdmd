// The front of the idle content: one object the main loop calls. It picks
// the screen and redraws only when what is shown has changed.
//
// Screen choice, first match wins:
//   1. the network screen, for Settings::boot_status_ms after the first
//      render() and for a while after showNetwork();
//   2. "No time yet", while the TimeSource has no time;
//   3. the clock.
#pragma once

#include <cstdint>

#include "netdmd/frame.h"
#include "netdmd/frame_target.h"
#include "netdmd/idle/screens.h"
#include "netdmd/idle/settings.h"
#include "netdmd/idle/time_source.h"

namespace netdmd {
namespace idle {

class Renderer {
 public:
  static constexpr std::uint32_t kShowNetworkMs = 10000;

  // time must outlive the renderer.
  explicit Renderer(TimeSource& time);
  Renderer(TimeSource& time, const Settings& settings);

  const Settings& settings() const { return settings_; }
  // Takes effect at the next render(). Equal settings cause no redraw.
  void setSettings(const Settings& settings);

  const NetworkStatus& network() const { return network_; }
  // The board's current network facts. An equal status causes no redraw.
  void setNetwork(const NetworkStatus& network);

  // Show the network screen from now for duration_ms (a button press, a
  // command). Calling it again restarts the time.
  void showNetwork(std::uint32_t now_ms,
                   std::uint32_t duration_ms = kShowNetworkMs);
  // End the network screen early, the one after start included.
  void hideNetwork();

  // Tell it whether something else has the display. The animated clock is then
  // redrawn once a second only, which keeps a current picture ready.
  void setHidden(bool hidden) { hidden_ = hidden; }

  // Make the next render() draw even if nothing changed.
  void invalidate() { dirty_ = true; }

  // Call from the main loop, as often as it runs. When the picture has
  // changed since the last call that returned true, draws all of it into out
  // and returns true. Otherwise leaves out alone and returns false. The
  // first call always draws.
  //
  // now_ms is the monotonic millisecond count; it may wrap.
  bool render(std::uint32_t now_ms, Frame& out);

  // The screen the last render() chose. Meaningful after the first render().
  Screen screen() const { return screen_; }

 private:
  TimeSource& time_;
  Settings settings_;
  NetworkStatus network_;

  Screen screen_ = Screen::Network;
  bool started_ = false;
  bool dirty_ = true;

  bool status_active_ = false;
  std::uint32_t status_start_ms_ = 0;
  std::uint32_t status_duration_ms_ = 0;

  // What the clock screen last drew.
  std::int64_t drawn_minute_ = 0;
  bool drawn_colon_ = false;

  // The animated clock: when it last drew, and when the current second began.
  bool hidden_ = false;
  std::uint32_t drawn_ms_ = 0;
  std::int64_t second_ = -1;
  std::uint32_t second_ms_ = 0;
};

// Renders and hands the result to the compositor (or any FrameTarget) as
// Source::Idle. It owns the 12 KB working frame, so declare it static or as
// a member of a long-lived object: never on the stack on the board.
class Feed {
 public:
  // Both must outlive the feed.
  Feed(Renderer& renderer, FrameTarget& target);

  // Call from the main loop. Submits a frame when the picture changed and
  // returns true; otherwise does nothing and returns false.
  bool tick(std::uint32_t now_ms);

  // The frame last submitted.
  const Frame& frame() const { return frame_; }

 private:
  Renderer& renderer_;
  FrameTarget& target_;
  Frame frame_;
};

}  // namespace idle
}  // namespace netdmd
