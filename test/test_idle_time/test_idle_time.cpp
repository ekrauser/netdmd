// UTC to local time, the United States daylight-saving rule, and SyncedClock.
//
// Expected values were taken from the IANA zone database (Python zoneinfo) on
// 2026-12-23. test_matches_the_zone_database repeats the comparison against
// the host's own copy, hour by hour, when the host has one.
#include <unity.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>

#include "netdmd/idle/local_time.h"
#include "netdmd/idle/time_source.h"

using netdmd::idle::DstRule;
using netdmd::idle::LocalTime;
using netdmd::idle::SyncedClock;
using netdmd::idle::Zone;
using netdmd::idle::toLocal;
namespace zones = netdmd::idle::zones;

void setUp() {}
void tearDown() {}

namespace {

void expectLocal(std::int64_t utc, const Zone& zone, int year, int month,
                 int day, int hour, int minute, int second, int weekday,
                 bool dst, int line) {
  const LocalTime t = toLocal(utc, zone);
  char msg[64];
  std::snprintf(msg, sizeof(msg), "utc %lld (line %d)",
                static_cast<long long>(utc), line);
  TEST_ASSERT_EQUAL_MESSAGE(year, t.year, msg);
  TEST_ASSERT_EQUAL_MESSAGE(month, t.month, msg);
  TEST_ASSERT_EQUAL_MESSAGE(day, t.day, msg);
  TEST_ASSERT_EQUAL_MESSAGE(hour, t.hour, msg);
  TEST_ASSERT_EQUAL_MESSAGE(minute, t.minute, msg);
  TEST_ASSERT_EQUAL_MESSAGE(second, t.second, msg);
  TEST_ASSERT_EQUAL_MESSAGE(weekday, t.weekday, msg);
  TEST_ASSERT_EQUAL_MESSAGE(dst, t.dst, msg);
  TEST_ASSERT_EQUAL_MESSAGE(zone.utc_offset_min + (dst ? 60 : 0),
                            t.utc_offset_min, msg);
}

#define EXPECT_LOCAL(utc, zone, y, mo, d, h, mi, s, wd, dst) \
  expectLocal(utc, zone, y, mo, d, h, mi, s, wd, dst, __LINE__)

enum { Sun, Mon, Tue, Wed, Thu, Fri, Sat };

}  // namespace

// ---- calendar -----------------------------------------------------------

static void test_days_from_civil_known_dates() {
  using netdmd::idle::daysFromCivil;
  TEST_ASSERT_EQUAL_INT64(0, daysFromCivil(1970, 1, 1));
  TEST_ASSERT_EQUAL_INT64(-1, daysFromCivil(1969, 12, 31));
  TEST_ASSERT_EQUAL_INT64(11017, daysFromCivil(2000, 3, 1));
  TEST_ASSERT_EQUAL_INT64(20810, daysFromCivil(2026, 12, 23));
  TEST_ASSERT_EQUAL_INT64(-25567, daysFromCivil(1900, 1, 1));
  TEST_ASSERT_EQUAL_INT64(47846, daysFromCivil(2100, 12, 31));
}

static void test_civil_round_trip_every_day() {
  using netdmd::idle::civilFromDays;
  using netdmd::idle::daysFromCivil;
  using netdmd::idle::weekdayFromDays;
  static const int kDaysIn[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  // Walk a calendar forward one day at a time, 1890 to 2110, and check the
  // conversions agree with it both ways. 1900 and 2100 are not leap years;
  // 2000 is.
  std::int64_t days = netdmd::idle::daysFromCivil(1890, 1, 1);
  unsigned weekday = weekdayFromDays(days);
  for (int year = 1890; year <= 2110; ++year) {
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    for (int month = 1; month <= 12; ++month) {
      const int length = kDaysIn[month - 1] + (month == 2 && leap ? 1 : 0);
      for (int day = 1; day <= length; ++day) {
        if (daysFromCivil(year, month, day) != days) {
          TEST_FAIL_MESSAGE("daysFromCivil disagrees with the calendar");
        }
        std::int32_t y = 0;
        unsigned m = 0;
        unsigned d = 0;
        civilFromDays(days, y, m, d);
        if (y != year || static_cast<int>(m) != month ||
            static_cast<int>(d) != day) {
          TEST_FAIL_MESSAGE("civilFromDays disagrees with the calendar");
        }
        if (weekdayFromDays(days) != weekday) {
          TEST_FAIL_MESSAGE("weekday does not advance by one a day");
        }
        ++days;
        weekday = (weekday + 1) % 7;
      }
    }
  }
}

static void test_weekdays() {
  using netdmd::idle::daysFromCivil;
  using netdmd::idle::weekdayFromDays;
  TEST_ASSERT_EQUAL(Thu, weekdayFromDays(0));  // 1970-01-01
  TEST_ASSERT_EQUAL(Wed, weekdayFromDays(-1));
  TEST_ASSERT_EQUAL(Wed, weekdayFromDays(daysFromCivil(2026, 12, 23)));
  TEST_ASSERT_EQUAL(Sat, weekdayFromDays(daysFromCivil(2000, 1, 1)));
  TEST_ASSERT_EQUAL(Tue, weekdayFromDays(daysFromCivil(2028, 2, 29)));
}

static void test_names() {
  using namespace netdmd::idle;
  TEST_ASSERT_EQUAL_STRING("Sunday", weekdayName(0));
  TEST_ASSERT_EQUAL_STRING("Saturday", weekdayName(6));
  TEST_ASSERT_EQUAL_STRING("?", weekdayName(7));
  TEST_ASSERT_EQUAL_STRING("Wed", weekdayShort(3));
  TEST_ASSERT_EQUAL_STRING("?", weekdayShort(99));
  TEST_ASSERT_EQUAL_STRING("Jan", monthShort(1));
  TEST_ASSERT_EQUAL_STRING("Dec", monthShort(12));
  TEST_ASSERT_EQUAL_STRING("?", monthShort(0));
  TEST_ASSERT_EQUAL_STRING("?", monthShort(13));
}

// ---- zones --------------------------------------------------------------

static void test_utc_is_unchanged() {
  EXPECT_LOCAL(0, zones::kUtc, 1970, 1, 1, 0, 0, 0, Thu, false);
  EXPECT_LOCAL(1798062060, zones::kUtc, 2026, 12, 23, 21, 41, 0, Wed, false);
  EXPECT_LOCAL(1783184400, zones::kUtc, 2026, 7, 4, 17, 0, 0, Sat, false);
}

static void test_default_zone_is_chicago() {
  TEST_ASSERT_EQUAL(-360, zones::kCentral.utc_offset_min);
  TEST_ASSERT_TRUE(zones::kCentral.dst == DstRule::UnitedStates);
  EXPECT_LOCAL(1798062060, zones::kCentral, 2026, 12, 23, 15, 41, 0, Wed, false);
  EXPECT_LOCAL(1783184400, zones::kCentral, 2026, 7, 4, 12, 0, 0, Sat, true);
}

// Second Sunday in March: 01:59:59 standard is followed by 03:00:00 daylight.
static void test_spring_forward() {
  // 2026: 8 March, the earliest the change can fall (1 March is a Sunday).
  EXPECT_LOCAL(1772956799, zones::kCentral, 2026, 3, 8, 1, 59, 59, Sun, false);
  EXPECT_LOCAL(1772956800, zones::kCentral, 2026, 3, 8, 3, 0, 0, Sun, true);
  // 2027: 14 March, the latest it can fall.
  EXPECT_LOCAL(1805011199, zones::kCentral, 2027, 3, 14, 1, 59, 59, Sun, false);
  EXPECT_LOCAL(1805011200, zones::kCentral, 2027, 3, 14, 3, 0, 0, Sun, true);
  // The Sunday before is still standard time all day.
  EXPECT_LOCAL(1805011200 - 7 * 86400, zones::kCentral, 2027, 3, 7, 2, 0, 0, Sun,
               false);
}

// First Sunday in November: 01:59:59 daylight is followed by 01:00:00
// standard, so the hour from 01:00 runs twice.
static void test_fall_back() {
  // 2026: 1 November, the earliest.
  EXPECT_LOCAL(1793516399, zones::kCentral, 2026, 11, 1, 1, 59, 59, Sun, true);
  EXPECT_LOCAL(1793516400, zones::kCentral, 2026, 11, 1, 1, 0, 0, Sun, false);
  EXPECT_LOCAL(1793516400 - 3600, zones::kCentral, 2026, 11, 1, 1, 0, 0, Sun,
               true);
  EXPECT_LOCAL(1793516400 + 3600, zones::kCentral, 2026, 11, 1, 2, 0, 0, Sun,
               false);
  // 2027: 7 November, the latest.
  EXPECT_LOCAL(1825570799, zones::kCentral, 2027, 11, 7, 1, 59, 59, Sun, true);
  EXPECT_LOCAL(1825570800, zones::kCentral, 2027, 11, 7, 1, 0, 0, Sun, false);
  // The Sunday before (31 October) is still daylight time.
  EXPECT_LOCAL(1825570800 - 7 * 86400, zones::kCentral, 2027, 10, 31, 2, 0, 0,
               Sun, true);
}

static void test_year_end() {
  EXPECT_LOCAL(1798783199, zones::kCentral, 2026, 12, 31, 23, 59, 59, Thu, false);
  EXPECT_LOCAL(1798783200, zones::kCentral, 2027, 1, 1, 0, 0, 0, Fri, false);
  // The year has already turned in UTC while it is still the old year here.
  EXPECT_LOCAL(1798783200 - 6 * 3600, zones::kCentral, 2026, 12, 31, 18, 0, 0,
               Thu, false);
  // And in a zone east of UTC it turns first.
  const Zone east{120, DstRule::None};
  EXPECT_LOCAL(1798783200 - 8 * 3600, east, 2027, 1, 1, 0, 0, 0, Fri, false);
}

static void test_leap_day() {
  EXPECT_LOCAL(1835460000, zones::kCentral, 2028, 2, 29, 12, 0, 0, Tue, false);
  EXPECT_LOCAL(1835503200, zones::kCentral, 2028, 3, 1, 0, 0, 0, Wed, false);
  EXPECT_LOCAL(1835503200 - 1, zones::kCentral, 2028, 2, 29, 23, 59, 59, Tue,
               false);
  // 2100 is not a leap year: 28 February is followed by 1 March.
  EXPECT_LOCAL(4107585600LL, zones::kCentral, 2100, 3, 1, 6, 0, 0, Mon, false);
  EXPECT_LOCAL(4107585600LL - 86400, zones::kCentral, 2100, 2, 28, 6, 0, 0, Sun,
               false);
}

static void test_other_us_zones() {
  // Each zone changes at its own 02:00, so at one instant some have changed
  // and some have not.
  EXPECT_LOCAL(1772956799, zones::kEastern, 2026, 3, 8, 3, 59, 59, Sun, true);
  EXPECT_LOCAL(1772956799, zones::kPacific, 2026, 3, 7, 23, 59, 59, Sat, false);
  EXPECT_LOCAL(1793516399, zones::kEastern, 2026, 11, 1, 1, 59, 59, Sun, false);
  EXPECT_LOCAL(1793516399, zones::kPacific, 2026, 10, 31, 23, 59, 59, Sat, true);
  EXPECT_LOCAL(1783184400, zones::kEastern, 2026, 7, 4, 13, 0, 0, Sat, true);
  EXPECT_LOCAL(1783184400, zones::kMountain, 2026, 7, 4, 11, 0, 0, Sat, true);
  EXPECT_LOCAL(1783184400, zones::kPacific, 2026, 7, 4, 10, 0, 0, Sat, true);
  EXPECT_LOCAL(1783184400, zones::kAlaska, 2026, 7, 4, 9, 0, 0, Sat, true);
  // No daylight saving in Arizona and Hawaii.
  EXPECT_LOCAL(1783184400, zones::kArizona, 2026, 7, 4, 10, 0, 0, Sat, false);
  EXPECT_LOCAL(1783184400, zones::kHawaii, 2026, 7, 4, 7, 0, 0, Sat, false);
  EXPECT_LOCAL(1798062060, zones::kArizona, 2026, 12, 23, 14, 41, 0, Wed, false);
}

static void test_outside_32_bits() {
  // One second past the end of a signed 32-bit time.
  EXPECT_LOCAL(2147483648LL, zones::kCentral, 2038, 1, 18, 21, 14, 8, Mon, false);
  // Before 1970.
  EXPECT_LOCAL(-1, zones::kCentral, 1969, 12, 31, 17, 59, 59, Wed, false);
  EXPECT_LOCAL(-1, zones::kUtc, 1969, 12, 31, 23, 59, 59, Wed, false);
}

// Hour by hour from 2007 (when the current rule began) to 2037, against the
// zone database on the machine running the test.
static void test_matches_the_zone_database() {
#if defined(__unix__) || defined(__APPLE__)
  struct Case {
    const char* tz;
    Zone zone;
  };
  static const Case kCases[] = {
      {"America/New_York", zones::kEastern},
      {"America/Chicago", zones::kCentral},
      {"America/Denver", zones::kMountain},
      {"America/Phoenix", zones::kArizona},
      {"America/Los_Angeles", zones::kPacific},
      {"America/Anchorage", zones::kAlaska},
      {"Pacific/Honolulu", zones::kHawaii},
  };
  const std::int64_t begin = netdmd::idle::daysFromCivil(2007, 1, 1) * 86400;
  const std::int64_t end = netdmd::idle::daysFromCivil(2038, 1, 1) * 86400;

  // Is there a zone database at all? Without one every zone reads as UTC.
  setenv("TZ", "America/Chicago", 1);
  tzset();
  std::time_t probe = 1783184400;  // 2026-07-04 17:00 UTC
  std::tm probe_tm{};
  localtime_r(&probe, &probe_tm);
  if (probe_tm.tm_hour != 12 || probe_tm.tm_isdst <= 0) {
    TEST_IGNORE_MESSAGE("no zone database on this host");
  }

  long checked = 0;
  for (const Case& c : kCases) {
    setenv("TZ", c.tz, 1);
    tzset();
    // A step just under an hour walks through every minute and second.
    for (std::int64_t utc = begin; utc < end; utc += 3599) {
      std::time_t tt = static_cast<std::time_t>(utc);
      std::tm tm{};
      localtime_r(&tt, &tm);
      const LocalTime t = toLocal(utc, c.zone);
      const bool same =
          t.year == tm.tm_year + 1900 && t.month == tm.tm_mon + 1 &&
          t.day == tm.tm_mday && t.hour == tm.tm_hour &&
          t.minute == tm.tm_min && t.second == tm.tm_sec &&
          t.weekday == tm.tm_wday && t.dst == (tm.tm_isdst > 0) &&
          t.utc_offset_min == tm.tm_gmtoff / 60;
      if (!same) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "%s differs at utc %lld", c.tz,
                      static_cast<long long>(utc));
        TEST_FAIL_MESSAGE(msg);
      }
      ++checked;
    }
  }
  TEST_ASSERT_TRUE(checked > 1000000);
#else
  TEST_IGNORE_MESSAGE("needs a POSIX host");
#endif
}

// ---- SyncedClock --------------------------------------------------------

static void test_clock_not_set() {
  SyncedClock clock;
  std::int64_t utc = 1234;
  TEST_ASSERT_FALSE(clock.isSet());
  TEST_ASSERT_FALSE(clock.utcSeconds(0, utc));
  TEST_ASSERT_FALSE(clock.utcSeconds(5000, utc));
  TEST_ASSERT_EQUAL_INT64(1234, utc);  // left alone
}

static void test_clock_counts_on_from_a_sync() {
  SyncedClock clock;
  std::int64_t utc = 0;
  clock.set(1798062060, 5000);
  TEST_ASSERT_TRUE(clock.isSet());
  TEST_ASSERT_TRUE(clock.utcSeconds(5000, utc));
  TEST_ASSERT_EQUAL_INT64(1798062060, utc);
  TEST_ASSERT_TRUE(clock.utcSeconds(5999, utc));
  TEST_ASSERT_EQUAL_INT64(1798062060, utc);
  TEST_ASSERT_TRUE(clock.utcSeconds(6000, utc));
  TEST_ASSERT_EQUAL_INT64(1798062061, utc);
  TEST_ASSERT_TRUE(clock.utcSeconds(5000 + 3600 * 1000, utc));
  TEST_ASSERT_EQUAL_INT64(1798062060 + 3600, utc);

  // A later sync replaces the earlier one.
  clock.set(1798062060 + 3605, 5000 + 3600 * 1000);
  TEST_ASSERT_TRUE(clock.utcSeconds(5000 + 3600 * 1000 + 1000, utc));
  TEST_ASSERT_EQUAL_INT64(1798062060 + 3606, utc);

  clock.clear();
  TEST_ASSERT_FALSE(clock.isSet());
  TEST_ASSERT_FALSE(clock.utcSeconds(5000 + 3600 * 1000 + 2000, utc));
}

static void test_clock_does_not_go_backwards() {
  SyncedClock clock;
  std::int64_t utc = 0;
  // The loop took its timestamp, then a sync arrived with a later one.
  clock.set(1000000, 10000);
  TEST_ASSERT_TRUE(clock.utcSeconds(9990, utc));
  TEST_ASSERT_EQUAL_INT64(1000000, utc);
  TEST_ASSERT_TRUE(clock.utcSeconds(11000, utc));
  TEST_ASSERT_EQUAL_INT64(1000001, utc);
  // An older timestamp after a newer one holds the time.
  TEST_ASSERT_TRUE(clock.utcSeconds(10500, utc));
  TEST_ASSERT_EQUAL_INT64(1000001, utc);
}

static void test_clock_follows_the_millisecond_wrap() {
  SyncedClock clock;
  std::int64_t utc = 0;
  const std::uint32_t before = 0xFFFFFFFFu - 2499u;  // 2.5 s before the wrap
  clock.set(2000000, before);
  TEST_ASSERT_TRUE(clock.utcSeconds(before + 2000u, utc));
  TEST_ASSERT_EQUAL_INT64(2000002, utc);
  TEST_ASSERT_TRUE(clock.utcSeconds(before + 3000u, utc));  // wrapped
  TEST_ASSERT_EQUAL_INT64(2000003, utc);

  // Run for 120 days, asked once a minute: more than two wraps.
  std::uint32_t now = before + 3000u;
  const std::uint32_t minutes = 120u * 24u * 60u;
  for (std::uint32_t i = 0; i < minutes; ++i) {
    now += 60000u;
    clock.utcSeconds(now, utc);
  }
  TEST_ASSERT_EQUAL_INT64(2000003 + static_cast<std::int64_t>(minutes) * 60, utc);

  // Asked once every 20 days it still follows.
  for (int i = 0; i < 10; ++i) {
    now += 20u * 86400u * 1000u;
    clock.utcSeconds(now, utc);
  }
  TEST_ASSERT_EQUAL_INT64(
      2000003 + static_cast<std::int64_t>(minutes) * 60 + 200LL * 86400, utc);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_days_from_civil_known_dates);
  RUN_TEST(test_civil_round_trip_every_day);
  RUN_TEST(test_weekdays);
  RUN_TEST(test_names);
  RUN_TEST(test_utc_is_unchanged);
  RUN_TEST(test_default_zone_is_chicago);
  RUN_TEST(test_spring_forward);
  RUN_TEST(test_fall_back);
  RUN_TEST(test_year_end);
  RUN_TEST(test_leap_day);
  RUN_TEST(test_other_us_zones);
  RUN_TEST(test_outside_32_bits);
  RUN_TEST(test_matches_the_zone_database);
  RUN_TEST(test_clock_not_set);
  RUN_TEST(test_clock_counts_on_from_a_sync);
  RUN_TEST(test_clock_does_not_go_backwards);
  RUN_TEST(test_clock_follows_the_millisecond_wrap);
  return UNITY_END();
}
