#include "netdmd/idle/renderer.h"

namespace netdmd {
namespace idle {

namespace {

// Division and remainder that round towards minus infinity, so a time before
// 1970 still gives a sane minute and second.
std::int64_t floorDiv(std::int64_t a, std::int64_t b) {
  std::int64_t q = a / b;
  if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
  return q;
}

}  // namespace

Renderer::Renderer(TimeSource& time) : time_(time) {}

Renderer::Renderer(TimeSource& time, const Settings& settings)
    : time_(time), settings_(settings) {}

void Renderer::setSettings(const Settings& settings) {
  if (settings == settings_) return;
  settings_ = settings;
  dirty_ = true;
}

void Renderer::setNetwork(const NetworkStatus& network) {
  if (network == network_) return;
  network_ = network;
  // The clock shows none of it.
  if (screen_ != Screen::Clock) dirty_ = true;
}

void Renderer::showNetwork(std::uint32_t now_ms, std::uint32_t duration_ms) {
  status_active_ = duration_ms > 0;
  status_start_ms_ = now_ms;
  status_duration_ms_ = duration_ms;
}

void Renderer::hideNetwork() {
  status_active_ = false;
  // Also cancels the screen after start if render() has not run yet.
  started_ = true;
}

bool Renderer::render(std::uint32_t now_ms, Frame& out) {
  if (!started_) {
    started_ = true;
    if (!status_active_ && settings_.boot_status_ms > 0) {
      showNetwork(now_ms, settings_.boot_status_ms);
    }
  }
  // Once over, the network screen stays over until asked for again: without
  // this a wrap of now_ms, 49 days later, would bring it back.
  if (status_active_ &&
      static_cast<std::uint32_t>(now_ms - status_start_ms_) >=
          status_duration_ms_) {
    status_active_ = false;
  }

  std::int64_t utc = 0;
  const bool have_time = time_.utcSeconds(now_ms, utc);
  const Screen screen = status_active_ ? Screen::Network
                        : have_time    ? Screen::Clock
                                       : Screen::NoTime;

  bool changed = dirty_ || screen != screen_;
  std::int64_t minute = 0;
  bool colon = true;
  const bool animated = screen == Screen::Clock && settings_.animate_ms > 0;
  if (animated) {
    if (utc != second_) {
      second_ = utc;
      second_ms_ = now_ms;
    }
    const std::uint32_t period =
        hidden_ && settings_.animate_ms < 1000 ? 1000 : settings_.animate_ms;
    if (static_cast<std::uint32_t>(now_ms - drawn_ms_) >= period) changed = true;
  } else if (screen == Screen::Clock) {
    // Offsets are whole minutes, so the minute and the parity of the second
    // change at the same instants in UTC as on the wall.
    minute = floorDiv(utc, 60);
    colon = !settings_.blink_colon || (utc - floorDiv(utc, 2) * 2) == 0;
    if (minute != drawn_minute_ || colon != drawn_colon_) changed = true;
  }
  if (!changed) return false;

  Canvas canvas(out);
  canvas.clear();
  switch (screen) {
    case Screen::Network:
      drawNetwork(canvas, network_, settings_);
      break;
    case Screen::NoTime:
      drawNoTime(canvas, network_, settings_);
      break;
    case Screen::Clock:
      if (animated) {
        // The time source counts whole seconds; the rest is counted here.
        std::uint32_t ms = now_ms - second_ms_;
        if (ms > 999) ms = 999;
        const std::int64_t second = utc - floorDiv(utc, 60) * 60;
        drawAnimatedClock(canvas, toLocal(utc, settings_.zone),
                          toLocal(utc - 60, settings_.zone),
                          static_cast<std::uint32_t>(second) * 1000u + ms, now_ms, settings_);
        break;
      }
      drawClock(canvas, toLocal(utc, settings_.zone), colon, settings_);
      break;
  }

  screen_ = screen;
  dirty_ = false;
  drawn_minute_ = minute;
  drawn_colon_ = colon;
  drawn_ms_ = now_ms;
  return true;
}

Feed::Feed(Renderer& renderer, FrameTarget& target)
    : renderer_(renderer), target_(target) {
  frame_.clear();
}

bool Feed::tick(std::uint32_t now_ms) {
  if (!renderer_.render(now_ms, frame_)) return false;
  target_.submit(Source::Idle, frame_, now_ms);
  return true;
}

}  // namespace idle
}  // namespace netdmd
