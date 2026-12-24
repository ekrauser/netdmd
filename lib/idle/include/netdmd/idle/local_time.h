// UTC to local time, with United States daylight-saving rules.
//
// There is no time zone database on the board. A zone is a standard offset
// and a rule; the presets below cover the US zones.
#pragma once

#include <cstdint>

namespace netdmd {
namespace idle {

enum class DstRule : std::uint8_t {
  None,
  // In force since 2007: clocks go forward at 02:00 local standard time on the
  // second Sunday in March and back at 02:00 local daylight time on the first
  // Sunday in November. Applied to every year, earlier ones included.
  UnitedStates,
};

struct Zone {
  std::int16_t utc_offset_min;  // standard time, minutes east of UTC
  DstRule dst;
};

constexpr bool operator==(const Zone& a, const Zone& b) {
  return a.utc_offset_min == b.utc_offset_min && a.dst == b.dst;
}
constexpr bool operator!=(const Zone& a, const Zone& b) { return !(a == b); }

namespace zones {
constexpr Zone kUtc{0, DstRule::None};
constexpr Zone kEastern{-300, DstRule::UnitedStates};   // America/New_York
constexpr Zone kCentral{-360, DstRule::UnitedStates};   // America/Chicago
constexpr Zone kMountain{-420, DstRule::UnitedStates};  // America/Denver
constexpr Zone kArizona{-420, DstRule::None};           // America/Phoenix
constexpr Zone kPacific{-480, DstRule::UnitedStates};   // America/Los_Angeles
constexpr Zone kAlaska{-540, DstRule::UnitedStates};    // America/Anchorage
constexpr Zone kHawaii{-600, DstRule::None};            // Pacific/Honolulu
}  // namespace zones

struct LocalTime {
  std::int32_t year;
  std::uint8_t month;    // 1 to 12
  std::uint8_t day;      // 1 to 31
  std::uint8_t hour;     // 0 to 23
  std::uint8_t minute;   // 0 to 59
  std::uint8_t second;   // 0 to 59
  std::uint8_t weekday;  // 0 is Sunday, 6 is Saturday
  bool dst;              // daylight-saving time is in force
  std::int16_t utc_offset_min;  // the offset in force, DST included
};

// Seconds since 1970-01-01T00:00:00Z to the wall-clock time in zone.
LocalTime toLocal(std::int64_t utc_seconds, const Zone& zone);

// Days since 1970-01-01 for a date in the proleptic Gregorian calendar, and
// back. month is 1 to 12, day 1 to 31.
std::int64_t daysFromCivil(std::int32_t year, unsigned month, unsigned day);
void civilFromDays(std::int64_t days, std::int32_t& year, unsigned& month,
                   unsigned& day);
// 0 is Sunday.
unsigned weekdayFromDays(std::int64_t days);

// "Sunday", "Sun", "Jan". Out-of-range input gives "?".
const char* weekdayName(unsigned weekday);
const char* weekdayShort(unsigned weekday);
const char* monthShort(unsigned month);

}  // namespace idle
}  // namespace netdmd
