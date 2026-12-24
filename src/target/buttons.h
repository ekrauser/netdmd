// Debounce, auto-repeat and the brightness steps for the two shield buttons.
// No Arduino or STM32 headers: this compiles on the host.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace platform {

// One push button, sampled from the main loop.
//
// A button must be seen released before it can fire. If the input reads
// "pressed" from power-up (a stuck button, a wiring fault), nothing fires
// and nothing repeats; see stuckAtStart().
class Button {
 public:
  static constexpr std::uint32_t kDebounceMs = 25;
  static constexpr std::uint32_t kRepeatDelayMs = 500;
  static constexpr std::uint32_t kRepeatEveryMs = 150;

  // pressed: the input reads active right now. Returns true when the button
  // fires: once when a press is accepted, then repeatedly while it is held.
  bool poll(bool pressed, std::uint32_t now_ms) {
    if (!started_) {
      started_ = true;
      raw_ = pressed;
      stable_ = pressed;
      raw_since_ms_ = now_ms;
      armed_ = !pressed;
      return false;
    }
    if (pressed != raw_) {
      raw_ = pressed;
      raw_since_ms_ = now_ms;
    }
    if (raw_ != stable_ && static_cast<std::uint32_t>(now_ms - raw_since_ms_) >= kDebounceMs) {
      stable_ = raw_;
      if (!stable_) {
        armed_ = true;
        held_ = false;
      } else if (armed_) {
        held_ = true;
        next_repeat_ms_ = now_ms + kRepeatDelayMs;
        return true;
      }
    }
    if (held_ && stable_ && static_cast<std::int32_t>(now_ms - next_repeat_ms_) >= 0) {
      next_repeat_ms_ = now_ms + kRepeatEveryMs;
      return true;
    }
    return false;
  }

  // The input has read "pressed" since the first sample and never released.
  bool stuckAtStart() const { return started_ && !armed_; }

 private:
  std::uint32_t raw_since_ms_ = 0;
  std::uint32_t next_repeat_ms_ = 0;
  bool started_ = false;
  bool raw_ = false;
  bool stable_ = false;
  bool armed_ = false;
  bool held_ = false;
};

// A button that acts only when it is held down for a long time, once per
// press. Like Button, it must be seen released first.
class HoldButton {
 public:
  explicit constexpr HoldButton(std::uint32_t hold_ms) : hold_ms_(hold_ms) {}

  bool poll(bool pressed, std::uint32_t now_ms) {
    if (!pressed) {
      armed_ = true;
      down_ = false;
      return false;
    }
    if (!armed_) return false;
    if (!down_) {
      down_ = true;
      since_ms_ = now_ms;
      return false;
    }
    if (static_cast<std::uint32_t>(now_ms - since_ms_) < hold_ms_) return false;
    armed_ = false;
    return true;
  }

 private:
  std::uint32_t hold_ms_;
  std::uint32_t since_ms_ = 0;
  bool armed_ = false;
  bool down_ = false;
};

// Brightness in steps that look even to the eye: each is about 1.5 times the
// one below. The values go to Panel::setBrightness (0 off, 255 full).
class BrightnessSteps {
 public:
  static constexpr std::uint8_t kLevels[] = {4, 8, 12, 20, 32, 48, 72, 108, 164, 255};
  static constexpr std::size_t kCount = sizeof(kLevels) / sizeof(kLevels[0]);
  // Start-up level: 48 of 255. Full white at full brightness can draw more
  // than the 5 A supply the shield's vendor names (docs/hardware.md, "Power").
  static constexpr std::uint8_t kDefaultLevel = 48;

  std::uint8_t level() const { return level_; }
  // Something other than the buttons chose a level (a network command). It
  // need not be one of the steps; the buttons carry on from it.
  void set(std::uint8_t level) { level_ = level; }
  // To the next step above or below. Each returns true if the level changed.
  bool up() {
    for (std::size_t i = 0; i < kCount; ++i) {
      if (kLevels[i] > level_) {
        level_ = kLevels[i];
        return true;
      }
    }
    return false;
  }
  bool down() {
    for (std::size_t i = kCount; i-- > 0;) {
      if (kLevels[i] < level_) {
        level_ = kLevels[i];
        return true;
      }
    }
    return false;
  }

 private:
  std::uint8_t level_ = kDefaultLevel;
};

}  // namespace platform
}  // namespace netdmd
