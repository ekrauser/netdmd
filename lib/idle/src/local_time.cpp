#include "netdmd/idle/local_time.h"

namespace netdmd {
namespace idle {

namespace {

constexpr std::int64_t kSecondsPerDay = 86400;
// Days from 0000-03-01 to 1970-01-01 in the proleptic Gregorian calendar.
constexpr std::int64_t kEpochShift = 719468;
constexpr std::int64_t kDaysPer400Years = 146097;

// Division that rounds towards minus infinity, for times before 1970.
std::int64_t floorDiv(std::int64_t a, std::int64_t b) {
  std::int64_t q = a / b;
  if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
  return q;
}

std::int64_t floorMod(std::int64_t a, std::int64_t b) {
  return a - floorDiv(a, b) * b;
}

// Day number of the n-th Sunday (n from 1) of a month.
std::int64_t nthSunday(std::int32_t year, unsigned month, unsigned n) {
  const std::int64_t first = daysFromCivil(year, month, 1);
  const unsigned to_sunday = (7 - weekdayFromDays(first)) % 7;
  return first + to_sunday + 7 * static_cast<std::int64_t>(n - 1);
}

// Whether daylight-saving time is in force at a moment given as seconds of
// local standard time.
bool usDstInForce(std::int64_t standard_seconds) {
  std::int32_t year = 0;
  unsigned month = 0;
  unsigned day = 0;
  civilFromDays(floorDiv(standard_seconds, kSecondsPerDay), year, month, day);
  // Forward at 02:00 standard time, second Sunday in March.
  const std::int64_t start = nthSunday(year, 3, 2) * kSecondsPerDay + 2 * 3600;
  // Back at 02:00 daylight time, which is 01:00 standard, first Sunday in
  // November.
  const std::int64_t end = nthSunday(year, 11, 1) * kSecondsPerDay + 1 * 3600;
  return standard_seconds >= start && standard_seconds < end;
}

const char* const kWeekdays[7] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                  "Thursday", "Friday", "Saturday"};
const char* const kWeekdaysShort[7] = {"Sun", "Mon", "Tue", "Wed",
                                       "Thu", "Fri", "Sat"};
const char* const kMonthsShort[12] = {"Jan", "Feb", "Mar", "Apr",
                                      "May", "Jun", "Jul", "Aug",
                                      "Sep", "Oct", "Nov", "Dec"};

}  // namespace

// The two conversions below use the usual trick of counting years from
// 1 March, so the leap day is the last day of the year and months fall into a
// 153-day, five-month pattern. Written from the description in Howard
// Hinnant's "chrono-Compatible Low-Level Date Algorithms"
// (https://howardhinnant.github.io/date_algorithms.html).

std::int64_t daysFromCivil(std::int32_t year, unsigned month, unsigned day) {
  // January and February belong to the previous March-based year.
  const std::int64_t y = static_cast<std::int64_t>(year) - (month <= 2 ? 1 : 0);
  const std::int64_t era = floorDiv(y, 400);
  const std::int64_t year_of_era = y - era * 400;                 // 0..399
  const std::int64_t month_from_march = (month + 9) % 12;         // 0..11
  const std::int64_t day_of_year =
      (153 * month_from_march + 2) / 5 + static_cast<std::int64_t>(day) - 1;
  const std::int64_t day_of_era = year_of_era * 365 + year_of_era / 4 -
                                  year_of_era / 100 + day_of_year;
  return era * kDaysPer400Years + day_of_era - kEpochShift;
}

void civilFromDays(std::int64_t days, std::int32_t& year, unsigned& month,
                   unsigned& day) {
  const std::int64_t shifted = days + kEpochShift;
  const std::int64_t era = floorDiv(shifted, kDaysPer400Years);
  const std::int64_t day_of_era = shifted - era * kDaysPer400Years;  // 0..146096
  const std::int64_t year_of_era =
      (day_of_era - day_of_era / 1460 + day_of_era / 36524 -
       day_of_era / 146096) /
      365;  // 0..399
  const std::int64_t day_of_year =
      day_of_era -
      (365 * year_of_era + year_of_era / 4 - year_of_era / 100);  // 0..365
  const std::int64_t month_from_march = (5 * day_of_year + 2) / 153;  // 0..11
  day = static_cast<unsigned>(day_of_year - (153 * month_from_march + 2) / 5 + 1);
  month = static_cast<unsigned>(month_from_march < 10 ? month_from_march + 3
                                                      : month_from_march - 9);
  year = static_cast<std::int32_t>(year_of_era + era * 400 + (month <= 2 ? 1 : 0));
}

unsigned weekdayFromDays(std::int64_t days) {
  // 1970-01-01 was a Thursday.
  return static_cast<unsigned>(floorMod(days + 4, 7));
}

LocalTime toLocal(std::int64_t utc_seconds, const Zone& zone) {
  const std::int64_t standard =
      utc_seconds + static_cast<std::int64_t>(zone.utc_offset_min) * 60;
  const bool dst = zone.dst == DstRule::UnitedStates && usDstInForce(standard);
  const std::int64_t local = standard + (dst ? 3600 : 0);

  const std::int64_t days = floorDiv(local, kSecondsPerDay);
  const std::int64_t in_day = local - days * kSecondsPerDay;  // 0..86399

  LocalTime t{};
  unsigned month = 0;
  unsigned day = 0;
  civilFromDays(days, t.year, month, day);
  t.month = static_cast<std::uint8_t>(month);
  t.day = static_cast<std::uint8_t>(day);
  t.hour = static_cast<std::uint8_t>(in_day / 3600);
  t.minute = static_cast<std::uint8_t>((in_day / 60) % 60);
  t.second = static_cast<std::uint8_t>(in_day % 60);
  t.weekday = static_cast<std::uint8_t>(weekdayFromDays(days));
  t.dst = dst;
  t.utc_offset_min = static_cast<std::int16_t>(zone.utc_offset_min + (dst ? 60 : 0));
  return t;
}

const char* weekdayName(unsigned weekday) {
  return weekday < 7 ? kWeekdays[weekday] : "?";
}

const char* weekdayShort(unsigned weekday) {
  return weekday < 7 ? kWeekdaysShort[weekday] : "?";
}

const char* monthShort(unsigned month) {
  return month >= 1 && month <= 12 ? kMonthsShort[month - 1] : "?";
}

}  // namespace idle
}  // namespace netdmd
