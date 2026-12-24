// The display as Home Assistant sees and controls it: ha::Device for the
// board. docs/home-assistant.md has the rules an
// implementation follows.
#pragma once

#include <Arduino.h>

#include <cstdint>

#include "board.h"
#include "net.h"
#include "netdmd/compositor.h"
#include "netdmd/ha/device.h"
#include "netdmd/idle.h"
#include "wifi.h"

namespace netdmd {
namespace platform {

class HaBoardDevice final : public ha::Device {
 public:
  // Both must outlive this object.
  HaBoardDevice(const Compositor& compositor, idle::Renderer& idle)
      : compositor_(compositor), idle_(idle) {}

  void status(ha::Status& out, std::uint32_t /*now_ms*/) override {
    out.on = on_;
    out.brightness = brightnessLevel();
    out.idle_screen = idle_.settings().hour24 ? 1 : 0;
    out.source = compositor_.shown();
    out.blank = compositor_.showingBlack();
    out.frames_shown = frames_shown_;
    if (!boardAddress(out.ip)) {
      for (std::uint8_t& octet : out.ip) octet = 0;
    }
  }

  // Home Assistant stores these names in automations: do not rename them.
  std::uint8_t idleScreenCount() const override { return 2; }
  const char* idleScreenName(std::uint8_t index) const override {
    return index == 0 ? "Clock 12-hour" : "Clock 24-hour";
  }
  bool setIdleScreen(std::uint8_t index) override {
    if (index >= idleScreenCount()) return false;
    idle::Settings s = idle_.settings();
    s.hour24 = index == 1;
    idle_.setSettings(s);
    return true;
  }

  // Nothing draws a text message yet, so Home Assistant is not offered one.
  bool canShowMessages() const override { return false; }
  bool showMessage(const ha::Message& /*message*/) override { return false; }

  void setPower(bool on) override { on_ = on; }
  void setBrightness(std::uint8_t level) override { setBrightnessLevel(level); }

  void restart() override {
    restart_pending_ = true;
    restart_asked_ms_ = millis();
  }

  // ---- for the main loop ---------------------------------------------------

  void frameShown() { ++frames_shown_; }
  std::uint32_t framesShown() const { return frames_shown_; }

  // What the panel's brightness should be now. Off blanks idle and stream
  // content only: a live pinball host is never hidden (ha/device.h).
  std::uint8_t panelBrightness() const {
    const bool pinball =
        !compositor_.showingBlack() && compositor_.shown() == Source::Pinball;
    return (on_ || pinball) ? brightnessLevel() : 0;
  }

  // Restarts the board once the answer to Home Assistant had time to leave.
  void service(std::uint32_t now_ms) {
    if (restart_pending_ && now_ms - restart_asked_ms_ >= kRestartDelayMs) {
      logLine("restart: asked for by Home Assistant");
      Serial.flush();
      NVIC_SystemReset();
    }
  }

 private:
  static constexpr std::uint32_t kRestartDelayMs = 500;

  const Compositor& compositor_;
  idle::Renderer& idle_;
  std::uint32_t frames_shown_ = 0;
  std::uint32_t restart_asked_ms_ = 0;
  bool on_ = true;
  bool restart_pending_ = false;
};

}  // namespace platform
}  // namespace netdmd
