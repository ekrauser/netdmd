// UTC for the board: an SNTP client and the clock it sets.
// See docs/platform.md, "Time".
//
// For whoever draws a clock: call timeIsSet() and utcSeconds() from the main
// loop. Time zone and daylight saving are the caller's business; this is UTC.
#pragma once

#include <cstdint>

namespace netdmd {
namespace platform {

// False from power-up until the first answer from a time server. It does not
// go back to false if the server later stops answering: the clock runs on.
bool timeIsSet();
// Seconds since 1970-01-01T00:00:00Z. 0 while the time is not set.
std::uint32_t utcSeconds();
// The same in milliseconds, for a display that wants to change on the second.
// 0 while the time is not set.
std::int64_t utcMilliseconds();
// UTC at the main loop's now_ms, in the shape of the idle renderer's
// TimeSource (lib/idle, netdmd/idle/time_source.h): false, and utc_seconds
// left alone, while the time is not set.
bool utcSecondsAt(std::uint32_t now_ms, std::int64_t& utc_seconds);

// Starts the client. server is asked first: a host name or a dotted address,
// or null for none. Servers the DHCP server offers (option 42) are asked
// after it. The string must stay valid.
void timeBegin(const char* server);
// Call on every pass of the main loop. network_ready: link up and an address.
void timeService(std::uint32_t now_ms, bool network_ready);
// The millisecond tick changed rate (the system clock moved to another
// oscillator): forget the measured rate and ask the server again now.
void timeTickRateChanged();
void timeLogStatus();

}  // namespace platform
}  // namespace netdmd
