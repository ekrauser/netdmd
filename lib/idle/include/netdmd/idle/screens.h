// The built-in screens. Each draws a whole 128x32 picture onto a canvas that
// the caller has cleared. They hold no state: what to draw comes in.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/idle/canvas.h"
#include "netdmd/idle/local_time.h"
#include "netdmd/idle/settings.h"

namespace netdmd {
namespace idle {

enum class Screen : std::uint8_t {
  Network,  // hostname, address, link state, firmware version
  NoTime,   // the wall-clock time is not known yet
  Clock,
};

// The words on the clock screen for one moment.
struct ClockText {
  char time[8];        // "9:41", "12:05", "21:41": the colon is always there
  const char* marker;  // "AM" or "PM"; null in 24-hour mode
  char date[24];       // "Wednesday, Dec 23"
};

ClockText clockText(const LocalTime& t, const Settings& settings);

// "192.168.1.57". out needs 16 bytes; a smaller buffer cuts the text short.
void formatAddress(const std::uint8_t address[4], char* out, std::size_t size);

// colon false leaves the colon's place dark; the digits do not move.
void drawClock(Canvas& canvas, const LocalTime& t, bool colon,
               const Settings& settings);
// The clock in colour and in motion; needs no cleared canvas. before is the
// time one minute earlier (its digits roll out), ms_of_minute how far into
// the minute it is, now_ms any millisecond count: it drives the sky.
void drawAnimatedClock(Canvas& canvas, const LocalTime& t, const LocalTime& before,
                       std::uint32_t ms_of_minute, std::uint32_t now_ms,
                       const Settings& settings);
void drawNoTime(Canvas& canvas, const NetworkStatus& network,
                const Settings& settings);
void drawNetwork(Canvas& canvas, const NetworkStatus& network,
                 const Settings& settings);

}  // namespace idle
}  // namespace netdmd
