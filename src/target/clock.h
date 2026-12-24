// System clock start-up. See docs/platform.md, "Clock".
//
// clock.cpp replaces the Arduino core's SystemClock_Config(). The core calls
// it before any static object is constructed and before setup().
#pragma once

#include <cstdint>

namespace netdmd {
namespace platform {

enum class ClockSource : std::uint8_t {
  Internal,          // 16 MHz internal oscillator through the PLL
  External,          // 8 MHz from the ST-Link through the PLL
  InternalAfterLoss, // started on the external clock, which then stopped
  InternalNoPll,     // the PLL did not lock: running at 16 MHz. A hardware fault.
};

// What the probe of the external input found at reset.
struct ExternalProbe {
  bool ready = false;         // something toggled the input
  bool accepted = false;      // and it measured as 8 MHz
  std::uint16_t counts = 0;   // the measurement; kExternalProbeNominal is 8 MHz
};
constexpr std::uint16_t kExternalProbeNominal = 256;

ClockSource clockSource();
const ExternalProbe& externalProbe();
// For the console, for example "internal 16 MHz oscillator".
const char* clockSourceText();

// True once after the external clock stopped while in use. By then the
// firmware is already back at full speed on the internal oscillator; the
// caller only reports it and tells the time keeper its tick changed rate.
bool takeClockLossEvent();

// Call on every pass of the main loop. While the board runs on the internal
// oscillator this looks for the external clock, and moves to it once it has
// measured right a few times. True once when that happened: every rate in the
// board has then changed by the internal oscillator's error, up to about two
// percent, in a pause of a few hundred microseconds.
bool clockService(std::uint32_t now_ms);
// When the clock in use was taken, in milliseconds since the start. 0: at the
// start.
std::uint32_t clockSinceMs();

}  // namespace platform
}  // namespace netdmd
