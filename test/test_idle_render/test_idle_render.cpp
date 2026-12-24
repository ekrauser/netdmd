// The screens and the renderer front: what is shown when, and that nothing
// is redrawn unless the picture changed.
//
// Set NETDMD_IDLE_PPM_DIR to an existing directory to also get every screen
// as an image file:
//
//   mkdir -p out && NETDMD_IDLE_PPM_DIR=$PWD/out pio test -e native -f test_idle_render
#include <unity.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "netdmd/compositor.h"
#include "netdmd/config.h"
#include "netdmd/idle.h"

using netdmd::Frame;
using netdmd::kHeight;
using netdmd::kWidth;
using netdmd::idle::Canvas;
using netdmd::idle::ClockText;
using netdmd::idle::Color;
using netdmd::idle::DateStyle;
using netdmd::idle::Feed;
using netdmd::idle::LocalTime;
using netdmd::idle::NetworkStatus;
using netdmd::idle::Renderer;
using netdmd::idle::Screen;
using netdmd::idle::SyncedClock;
using netdmd::idle::TimeSource;
using netdmd::idle::kFontDigits;
using netdmd::idle::kFontSmall;
namespace zones = netdmd::idle::zones;

// The expected texts below are for one zone, whatever the default is.
struct Settings : netdmd::idle::Settings {
  Settings() { zone = zones::kCentral; }
  Settings(const netdmd::idle::Settings& s) : netdmd::idle::Settings(s) {}
};

namespace {

// 2026-12-23 15:41:00 in Chicago (21:41:00 UTC), a Wednesday. An even second.
constexpr std::int64_t kAfternoon = 1798062060;

class FakeTime final : public TimeSource {
 public:
  bool known = false;
  std::int64_t utc = 0;

  bool utcSeconds(std::uint32_t, std::int64_t& out) override {
    if (!known) return false;
    out = utc;
    return true;
  }
  void at(std::int64_t t) {
    known = true;
    utc = t;
  }
};

class CountingTarget final : public netdmd::FrameTarget {
 public:
  int submits = 0;
  int releases = 0;
  netdmd::Source last_source = netdmd::Source::Pinball;
  std::uint32_t last_ms = 0;
  Frame last;

  void submit(netdmd::Source src, const Frame& frame,
              std::uint32_t now_ms) override {
    ++submits;
    last_source = src;
    last_ms = now_ms;
    last = frame;
  }
  void release(netdmd::Source, std::uint32_t) override { ++releases; }
};

Frame out;
Frame other;
Frame expected;

constexpr std::uint8_t kSentinel = 0x5A;

void poison(Frame& f) { std::memset(f.rgb, kSentinel, sizeof(f.rgb)); }

bool untouched(const Frame& f) {
  for (std::uint8_t b : f.rgb) {
    if (b != kSentinel) return false;
  }
  return true;
}

bool same(const Frame& a, const Frame& b) {
  return std::memcmp(a.rgb, b.rgb, sizeof(a.rgb)) == 0;
}

bool is(const Frame& f, int x, int y, Color c) {
  const std::uint8_t* p = f.px(x, y);
  return p[0] == c.r && p[1] == c.g && p[2] == c.b;
}

int count(const Frame& f, Color c) {
  int n = 0;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (is(f, x, y, c)) ++n;
    }
  }
  return n;
}

int lit(const Frame& f) { return kWidth * kHeight - count(f, netdmd::idle::kBlack); }

// Leftmost and rightmost lit columns within a band of rows.
void extent(const Frame& f, int y0, int y1, int& left, int& right) {
  left = kWidth;
  right = -1;
  for (int y = y0; y < y1; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (is(f, x, y, netdmd::idle::kBlack)) continue;
      if (x < left) left = x;
      if (x > right) right = x;
    }
  }
}

Settings noBootScreen() {
  Settings s;
  s.boot_status_ms = 0;
  return s;
}

LocalTime local(std::int64_t utc, const Settings& s = Settings{}) {
  return netdmd::idle::toLocal(utc, s.zone);
}

// ---- image files --------------------------------------------------------

// One LED per 6x6 block: a lit or dark dot on a darker board, which is close
// to how the panel reads. PPM, binary.
void writePpm(const char* dir, const char* name, const Frame& f) {
  constexpr int kScale = 6;
  char path[512];
  std::snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
  std::FILE* file = std::fopen(path, "wb");
  if (file == nullptr) {
    char msg[600];
    std::snprintf(msg, sizeof(msg), "cannot write %s", path);
    TEST_FAIL_MESSAGE(msg);
  }
  std::fprintf(file, "P6\n%d %d\n255\n", kWidth * kScale, kHeight * kScale);
  for (int y = 0; y < kHeight * kScale; ++y) {
    for (int x = 0; x < kWidth * kScale; ++x) {
      const int sx = x % kScale;
      const int sy = y % kScale;
      const bool corner = (sx == 1 || sx == kScale - 1) &&
                          (sy == 1 || sy == kScale - 1);
      const bool dot = sx > 0 && sy > 0 && !corner;
      const std::uint8_t* p = f.px(x / kScale, y / kScale);
      std::uint8_t rgb[3] = {6, 6, 6};
      if (dot) {
        const bool on = p[0] != 0 || p[1] != 0 || p[2] != 0;
        rgb[0] = on ? p[0] : 22;
        rgb[1] = on ? p[1] : 22;
        rgb[2] = on ? p[2] : 22;
      }
      std::fwrite(rgb, 1, 3, file);
    }
  }
  std::fclose(file);
}

}  // namespace

void setUp() {
  poison(out);
  poison(other);
  expected.clear();
}
void tearDown() {}

// ---- the words on the clock ---------------------------------------------

static void test_clock_text_twelve_hour() {
  Settings s;
  ClockText t = clockText(local(kAfternoon), s);
  TEST_ASSERT_EQUAL_STRING("3:41", t.time);
  TEST_ASSERT_EQUAL_STRING("PM", t.marker);
  TEST_ASSERT_EQUAL_STRING("Wednesday, Dec 23", t.date);

  // Midnight and noon are 12, not 0.
  t = clockText(local(1798093800), s);  // 00:30 Thursday
  TEST_ASSERT_EQUAL_STRING("12:30", t.time);
  TEST_ASSERT_EQUAL_STRING("AM", t.marker);
  TEST_ASSERT_EQUAL_STRING("Thursday, Dec 24", t.date);
  t = clockText(local(1798049100), s);  // 12:05
  TEST_ASSERT_EQUAL_STRING("12:05", t.time);
  TEST_ASSERT_EQUAL_STRING("PM", t.marker);
  t = clockText(local(1798052700), s);  // 13:05
  TEST_ASSERT_EQUAL_STRING("1:05", t.time);
  TEST_ASSERT_EQUAL_STRING("PM", t.marker);
  t = clockText(local(1798090200), s);  // 23:30
  TEST_ASSERT_EQUAL_STRING("11:30", t.time);
  TEST_ASSERT_EQUAL_STRING("PM", t.marker);
}

static void test_clock_text_twenty_four_hour() {
  Settings s;
  s.hour24 = true;
  ClockText t = clockText(local(kAfternoon), s);
  TEST_ASSERT_EQUAL_STRING("15:41", t.time);
  TEST_ASSERT_NULL(t.marker);
  t = clockText(local(1798093800), s);  // 00:30
  TEST_ASSERT_EQUAL_STRING("00:30", t.time);
  // 09:05, zero-padded: 2026-07-04 14:05 UTC is 09:05 daylight time.
  t = clockText(local(1783184400 - 3 * 3600 + 300), s);
  TEST_ASSERT_EQUAL_STRING("09:05", t.time);
  TEST_ASSERT_EQUAL_STRING("Saturday, Jul 4", t.date);
}

static void test_clock_text_date_styles() {
  Settings s;
  s.date_style = DateStyle::WeekdayDayMonth;
  TEST_ASSERT_EQUAL_STRING("Wednesday, 23 Dec",
                           clockText(local(kAfternoon), s).date);
  s.date_style = DateStyle::Iso;
  TEST_ASSERT_EQUAL_STRING("Wed 2026-12-23",
                           clockText(local(kAfternoon), s).date);
  TEST_ASSERT_EQUAL_STRING("Sat 2026-07-04",
                           clockText(local(1783184400), s).date);
}

static void test_every_date_fits_the_display() {
  // Each weekday against each month, with the widest day numbers, in every
  // style: the line is never wider than the panel and never cut short.
  const DateStyle styles[] = {DateStyle::WeekdayMonthDay,
                              DateStyle::WeekdayDayMonth, DateStyle::Iso};
  int widest = 0;
  for (DateStyle style : styles) {
    Settings s;
    s.date_style = style;
    for (int weekday = 0; weekday < 7; ++weekday) {
      for (int month = 1; month <= 12; ++month) {
        for (int day : {8, 20, 28, 30}) {
          LocalTime t{};
          t.year = 2028;
          t.month = static_cast<std::uint8_t>(month);
          t.day = static_cast<std::uint8_t>(day);
          t.weekday = static_cast<std::uint8_t>(weekday);
          const ClockText text = clockText(t, s);
          TEST_ASSERT_TRUE(std::strlen(text.date) + 1 < sizeof(text.date));
          const int w = netdmd::idle::textWidth(kFontSmall, text.date);
          if (w > widest) widest = w;
        }
      }
    }
  }
  TEST_ASSERT_TRUE(widest > 0);
  TEST_ASSERT_TRUE_MESSAGE(widest <= kWidth, "a date line is wider than the panel");
}

static void test_format_address() {
  char buf[16];
  const std::uint8_t a[4] = {192, 168, 1, 57};
  netdmd::idle::formatAddress(a, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_STRING("192.168.1.57", buf);
  const std::uint8_t b[4] = {255, 255, 255, 255};
  netdmd::idle::formatAddress(b, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_STRING("255.255.255.255", buf);
  const std::uint8_t c[4] = {10, 0, 0, 1};
  netdmd::idle::formatAddress(c, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_STRING("10.0.0.1", buf);
  // A short buffer is cut, and still terminated.
  char small[6];
  netdmd::idle::formatAddress(b, small, sizeof(small));
  TEST_ASSERT_EQUAL_STRING("255.2", small);
}

// ---- the clock screen ---------------------------------------------------

static void test_clock_screen_layout() {
  Settings s;
  out.clear();
  Canvas c(out);
  drawClock(c, local(kAfternoon), true, s);

  // Only the two configured colours, on black.
  const int time_px = count(out, s.time_color);
  const int date_px = count(out, s.date_color);
  TEST_ASSERT_TRUE(time_px > 0);
  TEST_ASSERT_TRUE(date_px > 0);
  TEST_ASSERT_EQUAL(time_px + date_px, lit(out));

  // Digits in rows 0 to 21, two dark rows, the date line below.
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (is(out, x, y, s.time_color)) TEST_ASSERT_TRUE(y < 22);
      if (y == 22 || y == 23) TEST_ASSERT_TRUE(is(out, x, y, netdmd::idle::kBlack));
      if (y >= 24) TEST_ASSERT_FALSE(is(out, x, y, s.time_color));
    }
  }

  // "3:41" with "PM" is centred: the margins differ by at most one pixel.
  // The 1's cell has 4 dark columns on its right, which are part of it.
  int left = 0;
  int right = 0;
  extent(out, 0, 22, left, right);
  const int width = netdmd::idle::textWidth(kFontDigits, "3:41") + 3 +
                    netdmd::idle::textWidth(kFontSmall, "PM");
  TEST_ASSERT_EQUAL((kWidth - width) / 2, left);
  TEST_ASSERT_EQUAL(left + width - 1, right);

  // The date line is centred too.
  extent(out, 24, kHeight, left, right);
  const int date_width = netdmd::idle::textWidth(kFontSmall, "Wednesday, Dec 23");
  TEST_ASSERT_EQUAL(kWidth / 2 - date_width / 2, left);
  TEST_ASSERT_EQUAL(left + date_width - 1, right);
}

static void test_hidden_colon_moves_nothing() {
  Settings s;
  out.clear();
  other.clear();
  Canvas with(out);
  Canvas without(other);
  drawClock(with, local(kAfternoon), true, s);
  drawClock(without, local(kAfternoon), false, s);

  // The frames differ only by the colon's 2 dots of 4 by 4.
  int differing = 0;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (std::memcmp(out.px(x, y), other.px(x, y), 3) == 0) continue;
      ++differing;
      TEST_ASSERT_TRUE(is(out, x, y, s.time_color));
      TEST_ASSERT_TRUE(is(other, x, y, netdmd::idle::kBlack));
    }
  }
  TEST_ASSERT_EQUAL(32, differing);
}

static void test_twelve_and_twenty_four_hour_screens_differ() {
  // 20:38 in Chicago: digits whose ink reaches both sides of their cells.
  const std::int64_t evening = kAfternoon + 4 * 3600 + 57 * 60;
  Settings s12;
  Settings s24;
  s24.hour24 = true;
  TEST_ASSERT_EQUAL_STRING("8:38", clockText(local(evening), s12).time);
  TEST_ASSERT_EQUAL_STRING("20:38", clockText(local(evening), s24).time);
  out.clear();
  other.clear();
  Canvas a(out);
  Canvas b(other);
  drawClock(a, local(evening), true, s12);
  drawClock(b, local(evening), true, s24);
  TEST_ASSERT_FALSE(same(out, other));

  // 24-hour: five glyphs and no marker, so the top band is 84 wide, centred,
  // and holds only the time colour.
  int left = 0;
  int right = 0;
  extent(other, 0, 22, left, right);
  TEST_ASSERT_EQUAL((kWidth - 84) / 2, left);
  TEST_ASSERT_EQUAL(left + 84 - 1, right);
  for (int y = 0; y < 22; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      TEST_ASSERT_FALSE(is(other, x, y, s24.date_color));
    }
  }
  // 12-hour: the marker sits right of the digits, on their baseline.
  TEST_ASSERT_TRUE(count(out, s12.date_color) > count(other, s24.date_color));
  bool marker = false;
  for (int y = 15; y < 22; ++y) {
    for (int x = 0; x < kWidth; ++x) marker = marker || is(out, x, y, s12.date_color);
  }
  TEST_ASSERT_TRUE(marker);
  for (int y = 0; y < 15; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      TEST_ASSERT_FALSE(is(out, x, y, s12.date_color));
    }
  }
}

static void test_colours_are_settings() {
  Settings s;
  s.time_color = Color{0, 255, 0};
  s.date_color = Color{0, 0, 255};
  out.clear();
  Canvas c(out);
  drawClock(c, local(kAfternoon), true, s);
  TEST_ASSERT_TRUE(count(out, s.time_color) > 0);
  TEST_ASSERT_TRUE(count(out, s.date_color) > 0);
  TEST_ASSERT_EQUAL(count(out, s.time_color) + count(out, s.date_color), lit(out));

  s.title_color = Color{1, 2, 3};
  s.text_color = Color{4, 5, 6};
  s.good_color = Color{7, 8, 9};
  s.bad_color = Color{10, 11, 12};
  NetworkStatus n;
  n.link_up = true;
  n.setAddress(192, 168, 1, 57);
  out.clear();
  drawNetwork(c, n, s);
  TEST_ASSERT_TRUE(count(out, s.title_color) > 0);
  TEST_ASSERT_TRUE(count(out, s.text_color) > 0);
  TEST_ASSERT_TRUE(count(out, s.good_color) > 0);
  TEST_ASSERT_EQUAL(0, count(out, s.bad_color));
  TEST_ASSERT_EQUAL(count(out, s.title_color) + count(out, s.text_color) +
                        count(out, s.good_color),
                    lit(out));

  n.link_up = false;
  n.clearAddress();
  out.clear();
  drawNetwork(c, n, s);
  TEST_ASSERT_EQUAL(0, count(out, s.good_color));
  TEST_ASSERT_TRUE(count(out, s.bad_color) > 0);
}

// ---- status data --------------------------------------------------------

static void test_network_status_defaults_and_copy() {
  NetworkStatus n;
  TEST_ASSERT_EQUAL_STRING(netdmd::config::kHostname, n.hostname);
  TEST_ASSERT_EQUAL_STRING(netdmd::version(), n.version);
  TEST_ASSERT_FALSE(n.link_up);
  TEST_ASSERT_FALSE(n.has_address);

  NetworkStatus m;
  TEST_ASSERT_TRUE(n == m);
  m.link_up = true;
  TEST_ASSERT_TRUE(n != m);
  m = n;
  m.setAddress(10, 0, 0, 1);
  TEST_ASSERT_TRUE(m.has_address);
  TEST_ASSERT_EQUAL_UINT8(10, m.address[0]);
  TEST_ASSERT_EQUAL_UINT8(1, m.address[3]);
  TEST_ASSERT_TRUE(n != m);
  m.clearAddress();
  TEST_ASSERT_TRUE(n == m);
  m.setHostname("dmd-bench");
  TEST_ASSERT_EQUAL_STRING("dmd-bench", m.hostname);
  TEST_ASSERT_TRUE(n != m);
  m.setHostname("netdmd");
  TEST_ASSERT_TRUE(n == m);

  // Too long: cut to fit, still terminated.
  m.setHostname("a-hostname-that-is-much-longer-than-the-buffer-it-goes-in");
  TEST_ASSERT_EQUAL(NetworkStatus::kHostnameSize - 1, std::strlen(m.hostname));
  m.setVersion("0.1.0-a-version-string-that-does-not-fit");
  TEST_ASSERT_EQUAL(NetworkStatus::kVersionSize - 1, std::strlen(m.version));
  m.setHostname(nullptr);
  TEST_ASSERT_EQUAL_STRING("", m.hostname);
}

static void test_network_screen_shows_the_facts() {
  Settings s;
  NetworkStatus n;
  n.link_up = true;
  n.setAddress(192, 168, 1, 57);
  out.clear();
  Canvas c(out);
  drawNetwork(c, n, s);

  // The same words drawn by hand in the same places.
  Canvas e(expected);
  e.text(2, 2, "netdmd", kFontSmall, s.title_color);
  e.textAligned(kWidth - 2, 2, netdmd::idle::Align::Right, netdmd::version(),
                kFontSmall, s.text_color);
  e.text(2, 13, "192.168.1.57", kFontSmall, s.text_color);
  e.text(2, 24, "link up", kFontSmall, s.good_color);
  TEST_ASSERT_TRUE(same(expected, out));

  // Link down, no address.
  n.link_up = false;
  n.clearAddress();
  out.clear();
  drawNetwork(c, n, s);
  expected.clear();
  e.text(2, 2, "netdmd", kFontSmall, s.title_color);
  e.textAligned(kWidth - 2, 2, netdmd::idle::Align::Right, netdmd::version(),
                kFontSmall, s.text_color);
  e.text(2, 13, "no address", kFontSmall, s.bad_color);
  e.text(2, 24, "no link", kFontSmall, s.bad_color);
  TEST_ASSERT_TRUE(same(expected, out));
}

static void test_long_hostname_gives_way_to_the_version() {
  Settings s;
  s.title_color = Color{1, 2, 3};
  s.text_color = Color{4, 5, 6};
  NetworkStatus n;
  n.setHostname("a-very-long-hostname-indeed-yes");
  n.setVersion("1.22.333-test");
  out.clear();
  Canvas c(out);
  drawNetwork(c, n, s);

  const int version_left = kWidth - 2 - netdmd::idle::textWidth(kFontSmall, n.version);
  int title = 0;
  for (int y = 0; y < 12; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (!is(out, x, y, s.title_color)) continue;
      ++title;
      // The hostname stops short of the version, with a gap.
      TEST_ASSERT_TRUE(x < version_left - 3);
    }
  }
  TEST_ASSERT_TRUE(title > 0);

  // The version is whole: the same pixels as without any hostname.
  n.setHostname("");
  expected.clear();
  Canvas e(expected);
  drawNetwork(e, n, s);
  TEST_ASSERT_EQUAL(count(expected, s.text_color), count(out, s.text_color));
}

static void test_no_time_screen() {
  Settings s;
  NetworkStatus n;
  out.clear();
  Canvas c(out);
  Canvas e(expected);

  drawNoTime(c, n, s);
  e.textAligned(kWidth / 2, 6, netdmd::idle::Align::Center, "No time yet",
                kFontSmall, s.title_color);
  e.textAligned(kWidth / 2, 18, netdmd::idle::Align::Center, "no link",
                kFontSmall, s.bad_color);
  TEST_ASSERT_TRUE(same(expected, out));

  n.link_up = true;
  out.clear();
  drawNoTime(c, n, s);
  expected.clear();
  e.textAligned(kWidth / 2, 6, netdmd::idle::Align::Center, "No time yet",
                kFontSmall, s.title_color);
  e.textAligned(kWidth / 2, 18, netdmd::idle::Align::Center, "no address",
                kFontSmall, s.bad_color);
  TEST_ASSERT_TRUE(same(expected, out));

  n.setAddress(10, 20, 30, 40);
  out.clear();
  drawNoTime(c, n, s);
  expected.clear();
  e.textAligned(kWidth / 2, 6, netdmd::idle::Align::Center, "No time yet",
                kFontSmall, s.title_color);
  e.textAligned(kWidth / 2, 18, netdmd::idle::Align::Center, "10.20.30.40",
                kFontSmall, s.text_color);
  TEST_ASSERT_TRUE(same(expected, out));
}

// ---- the renderer: which screen ----------------------------------------

static void test_network_screen_for_the_first_seconds() {
  FakeTime time;
  time.at(kAfternoon);
  Renderer r(time);  // default settings: 10 s of network screen
  TEST_ASSERT_TRUE(r.render(1000, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);

  // It is the network screen that was drawn.
  Canvas e(expected);
  drawNetwork(e, r.network(), r.settings());
  TEST_ASSERT_TRUE(same(expected, out));

  poison(out);
  TEST_ASSERT_FALSE(r.render(5000, out));
  TEST_ASSERT_FALSE(r.render(10999, out));
  TEST_ASSERT_TRUE(untouched(out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);

  // Ten seconds after the first render, the clock takes over.
  TEST_ASSERT_TRUE(r.render(11000, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);
  expected.clear();
  drawClock(e, local(kAfternoon, r.settings()), true, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
}

static void test_no_time_yet_until_the_time_is_set() {
  FakeTime time;  // not set
  Renderer r(time, noBootScreen());
  TEST_ASSERT_TRUE(r.render(0, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::NoTime);
  Canvas e(expected);
  drawNoTime(e, r.network(), r.settings());
  TEST_ASSERT_TRUE(same(expected, out));

  // Nothing to redraw while it stays unset, however long.
  poison(out);
  for (std::uint32_t t = 1; t < 600000; t += 997) {
    TEST_ASSERT_FALSE(r.render(t, out));
  }
  TEST_ASSERT_TRUE(untouched(out));
  TEST_ASSERT_TRUE(r.screen() == Screen::NoTime);

  // The time arrives: the clock.
  time.at(kAfternoon);
  TEST_ASSERT_TRUE(r.render(600000, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);

  // The time is lost again: back to the notice.
  time.known = false;
  TEST_ASSERT_TRUE(r.render(600100, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::NoTime);
  expected.clear();
  drawNoTime(e, r.network(), r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
}

static void test_no_time_after_the_boot_screen() {
  FakeTime time;  // not set
  Renderer r(time);
  TEST_ASSERT_TRUE(r.render(0, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);
  TEST_ASSERT_TRUE(r.render(10000, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::NoTime);
}

static void test_network_screen_on_demand() {
  FakeTime time;
  time.at(kAfternoon);
  Renderer r(time, noBootScreen());
  TEST_ASSERT_TRUE(r.render(0, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);

  r.showNetwork(50);
  TEST_ASSERT_TRUE(r.render(50, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);
  TEST_ASSERT_FALSE(r.render(50 + Renderer::kShowNetworkMs - 1, out));
  TEST_ASSERT_TRUE(r.render(50 + Renderer::kShowNetworkMs, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);

  // A chosen duration, restarted by asking again.
  r.showNetwork(20000, 3000);
  TEST_ASSERT_TRUE(r.render(20000, out));
  r.showNetwork(22000, 3000);
  TEST_ASSERT_FALSE(r.render(24999, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);
  TEST_ASSERT_TRUE(r.render(25000, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);

  // Ended early.
  r.showNetwork(30000);
  TEST_ASSERT_TRUE(r.render(30000, out));
  r.hideNetwork();
  TEST_ASSERT_TRUE(r.render(30001, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);

  // Asked for before the first render: shown, once, not twice.
  Renderer early(time);
  early.showNetwork(0, 2000);
  TEST_ASSERT_TRUE(early.render(0, out));
  TEST_ASSERT_TRUE(early.screen() == Screen::Network);
  TEST_ASSERT_TRUE(early.render(2000, out));
  TEST_ASSERT_TRUE(early.screen() == Screen::Clock);

  // The screen after start can be cancelled before it shows.
  Renderer skipped(time);
  skipped.hideNetwork();
  TEST_ASSERT_TRUE(skipped.render(0, out));
  TEST_ASSERT_TRUE(skipped.screen() == Screen::Clock);
}

static void test_network_screen_survives_the_millisecond_wrap() {
  FakeTime time;
  time.at(kAfternoon);
  Renderer r(time);
  // Started 4 s before the counter wraps.
  const std::uint32_t start = 0xFFFFFFFFu - 3999u;
  TEST_ASSERT_TRUE(r.render(start, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);
  TEST_ASSERT_FALSE(r.render(start + 9999u, out));  // wrapped, still showing
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);
  TEST_ASSERT_TRUE(r.render(start + 10000u, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);

  // 49.7 days later now_ms passes the start value again. The network screen
  // does not come back.
  TEST_ASSERT_FALSE(r.render(start - 1u, out));
  TEST_ASSERT_FALSE(r.render(start, out));
  TEST_ASSERT_FALSE(r.render(start + 5000u, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);
}

// ---- the renderer: when it redraws --------------------------------------

static void test_unchanged_second_is_not_redrawn() {
  FakeTime time;
  time.at(kAfternoon);
  Renderer r(time, noBootScreen());
  TEST_ASSERT_TRUE(r.render(0, out));

  // The same second, asked about every millisecond.
  poison(out);
  for (std::uint32_t t = 1; t < 1000; ++t) {
    TEST_ASSERT_FALSE(r.render(t, out));
  }
  TEST_ASSERT_TRUE(untouched(out));
}

static void test_colon_blinks_once_a_second() {
  FakeTime time;
  time.at(kAfternoon);  // an even second
  Renderer r(time, noBootScreen());
  Canvas e(expected);

  TEST_ASSERT_TRUE(r.render(0, out));
  drawClock(e, local(kAfternoon), true, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));

  time.at(kAfternoon + 1);
  TEST_ASSERT_TRUE(r.render(1000, out));
  expected.clear();
  drawClock(e, local(kAfternoon + 1), false, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
  TEST_ASSERT_FALSE(r.render(1500, out));

  time.at(kAfternoon + 2);
  TEST_ASSERT_TRUE(r.render(2000, out));
  expected.clear();
  drawClock(e, local(kAfternoon + 2), true, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));

  // One redraw per second over a minute, no more.
  int redraws = 0;
  for (std::uint32_t ms = 2000; ms < 62000; ms += 10) {
    time.at(kAfternoon + ms / 1000);
    if (r.render(ms, out)) ++redraws;
  }
  TEST_ASSERT_EQUAL(59, redraws);
}

static void test_steady_colon_redraws_once_a_minute() {
  FakeTime time;
  time.at(kAfternoon);
  Settings s = noBootScreen();
  s.blink_colon = false;
  Renderer r(time, s);
  TEST_ASSERT_TRUE(r.render(0, out));

  poison(out);
  for (int second = 1; second < 60; ++second) {
    time.at(kAfternoon + second);
    TEST_ASSERT_FALSE(r.render(static_cast<std::uint32_t>(second) * 1000u, out));
  }
  TEST_ASSERT_TRUE(untouched(out));

  time.at(kAfternoon + 60);
  TEST_ASSERT_TRUE(r.render(60000, out));
  Canvas e(expected);
  drawClock(e, local(kAfternoon + 60), true, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
  TEST_ASSERT_EQUAL_STRING("3:42", clockText(local(kAfternoon + 60), s).time);
}

static void test_settings_change_redraws() {
  FakeTime time;
  time.at(kAfternoon);
  Renderer r(time, noBootScreen());
  TEST_ASSERT_TRUE(r.render(0, out));

  // The same settings again: nothing.
  r.setSettings(r.settings());
  TEST_ASSERT_FALSE(r.render(1, out));

  // Each setting the clock shows, one at a time.
  Settings s = r.settings();
  s.hour24 = true;
  r.setSettings(s);
  TEST_ASSERT_TRUE(r.render(2, out));
  TEST_ASSERT_FALSE(r.render(3, out));

  s.zone = zones::kEastern;
  r.setSettings(s);
  TEST_ASSERT_TRUE(r.render(4, out));
  Canvas e(expected);
  drawClock(e, netdmd::idle::toLocal(kAfternoon, zones::kEastern), true, s);
  TEST_ASSERT_TRUE(same(expected, out));
  TEST_ASSERT_EQUAL_STRING(
      "16:41", clockText(netdmd::idle::toLocal(kAfternoon, zones::kEastern), s).time);

  s.date_style = DateStyle::Iso;
  r.setSettings(s);
  TEST_ASSERT_TRUE(r.render(5, out));

  s.time_color = Color{0, 200, 255};
  r.setSettings(s);
  TEST_ASSERT_TRUE(r.render(6, out));
  TEST_ASSERT_TRUE(count(out, s.time_color) > 0);

  s.date_color = Color{9, 9, 9};
  r.setSettings(s);
  TEST_ASSERT_TRUE(r.render(7, out));

  s.blink_colon = false;
  r.setSettings(s);
  TEST_ASSERT_TRUE(r.render(8, out));

  for (Color Settings::*member : {&Settings::title_color, &Settings::text_color,
                                  &Settings::good_color, &Settings::bad_color}) {
    s.*member = Color{77, 66, 55};
    r.setSettings(s);
    TEST_ASSERT_TRUE(r.render(9, out));
  }
  TEST_ASSERT_FALSE(r.render(10, out));

  // invalidate() forces one redraw.
  r.invalidate();
  TEST_ASSERT_TRUE(r.render(11, out));
  TEST_ASSERT_FALSE(r.render(12, out));
}

static void test_network_change_redraws_only_where_it_shows() {
  FakeTime time;
  Renderer r(time);  // boot screen, time not set
  TEST_ASSERT_TRUE(r.render(0, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Network);

  NetworkStatus n = r.network();
  r.setNetwork(n);  // equal
  TEST_ASSERT_FALSE(r.render(1, out));

  n.link_up = true;
  r.setNetwork(n);
  TEST_ASSERT_TRUE(r.render(2, out));
  r.setNetwork(n);
  TEST_ASSERT_FALSE(r.render(3, out));

  n.setAddress(192, 168, 1, 57);
  r.setNetwork(n);
  TEST_ASSERT_TRUE(r.render(4, out));
  Canvas e(expected);
  drawNetwork(e, n, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));

  // On the "No time yet" screen the status shows too.
  TEST_ASSERT_TRUE(r.render(10000, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::NoTime);
  n.setAddress(192, 168, 1, 58);
  r.setNetwork(n);
  TEST_ASSERT_TRUE(r.render(10001, out));
  expected.clear();
  drawNoTime(e, n, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));

  // The clock shows none of it: no redraw.
  time.at(kAfternoon);
  TEST_ASSERT_TRUE(r.render(10002, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);
  n.link_up = false;
  n.clearAddress();
  r.setNetwork(n);
  TEST_ASSERT_FALSE(r.render(10003, out));

  // But the new facts are what the network screen shows when asked for.
  r.showNetwork(10004);
  TEST_ASSERT_TRUE(r.render(10004, out));
  expected.clear();
  drawNetwork(e, n, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
}

static void test_runs_from_a_synced_clock() {
  // The pieces as the board will join them: a SyncedClock, set once, carried
  // by now_ms.
  SyncedClock clock;
  Renderer r(clock, noBootScreen());
  TEST_ASSERT_TRUE(r.render(100, out));
  TEST_ASSERT_TRUE(r.screen() == Screen::NoTime);

  clock.set(kAfternoon + 58, 2000);
  int redraws = 0;
  for (std::uint32_t ms = 2000; ms < 2000 + 4000; ms += 5) {
    if (r.render(ms, out)) ++redraws;
  }
  // 15:41:58, :59, 15:42:00, :01.
  TEST_ASSERT_EQUAL(4, redraws);
  TEST_ASSERT_TRUE(r.screen() == Screen::Clock);
  Canvas e(expected);
  drawClock(e, local(kAfternoon + 61), false, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
}

// ---- the feed -----------------------------------------------------------

static void test_feed_submits_as_idle_only_on_change() {
  static FakeTime time;
  time.at(kAfternoon);
  static Renderer r(time, noBootScreen());
  static CountingTarget target;
  static Feed feed(r, target);

  TEST_ASSERT_TRUE(feed.tick(10));
  TEST_ASSERT_EQUAL(1, target.submits);
  TEST_ASSERT_TRUE(target.last_source == netdmd::Source::Idle);
  TEST_ASSERT_EQUAL_UINT32(10, target.last_ms);
  Canvas e(expected);
  drawClock(e, local(kAfternoon), true, r.settings());
  TEST_ASSERT_TRUE(same(expected, target.last));
  TEST_ASSERT_TRUE(same(expected, feed.frame()));

  for (std::uint32_t t = 11; t < 900; ++t) TEST_ASSERT_FALSE(feed.tick(t));
  TEST_ASSERT_EQUAL(1, target.submits);

  time.at(kAfternoon + 1);
  TEST_ASSERT_TRUE(feed.tick(1010));
  TEST_ASSERT_EQUAL(2, target.submits);
  TEST_ASSERT_EQUAL(0, target.releases);
}

static void test_feed_through_the_compositor() {
  static FakeTime time;
  time.at(kAfternoon);
  static Renderer r(time, noBootScreen());
  static netdmd::Compositor compositor;
  static Feed feed(r, compositor);
  static Frame stream;
  stream.fill(9, 9, 9);

  feed.tick(0);
  TEST_ASSERT_TRUE(compositor.poll(0, out));
  TEST_ASSERT_TRUE(compositor.shown() == netdmd::Source::Idle);
  TEST_ASSERT_TRUE(same(feed.frame(), out));

  // A stream takes the display. The clock keeps ticking underneath.
  compositor.submit(netdmd::Source::Stream, stream, 100);
  TEST_ASSERT_TRUE(compositor.poll(100, out));
  TEST_ASSERT_TRUE(compositor.shown() == netdmd::Source::Stream);
  time.at(kAfternoon + 60);
  TEST_ASSERT_TRUE(feed.tick(5000));
  TEST_ASSERT_FALSE(compositor.poll(5000, out));

  // The stream stops. What comes back is the current time, not a stale one.
  const std::uint32_t later = 100 + netdmd::config::kStreamTimeoutMs;
  TEST_ASSERT_FALSE(feed.tick(later));
  TEST_ASSERT_TRUE(compositor.poll(later, out));
  TEST_ASSERT_TRUE(compositor.shown() == netdmd::Source::Idle);
  Canvas e(expected);
  drawClock(e, local(kAfternoon + 60), true, r.settings());
  TEST_ASSERT_TRUE(same(expected, out));
}

// ---- pictures -----------------------------------------------------------

// Renders every screen through the renderer. With NETDMD_IDLE_PPM_DIR set,
// writes each one there as a PPM.
// ---- the animated clock --------------------------------------------------

static Settings animated() {
  Settings s = noBootScreen();
  s.animate_ms = 50;
  s.hour24 = true;
  return s;
}

static void drawAnimated(Frame& f, std::int64_t utc, unsigned ms, std::uint32_t now,
                         const Settings& s) {
  Canvas canvas(f);
  netdmd::idle::drawAnimatedClock(canvas, local(utc, s), local(utc - 60, s), ms, now, s);
}

static int bright(const Frame& f, int x0, int y0, int x1, int y1) {
  int n = 0;
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const std::uint8_t* p = f.px(x, y);
      if (p[0] > 130 || p[1] > 130 || p[2] > 130) ++n;
    }
  }
  return n;
}

static void test_animated_clock_draws_the_same_digits() {
  // Every pixel of the plain clock's digits is brightly lit in the animated
  // one, in 12-hour and 24-hour mode; the colon is at its brightest at .000.
  for (bool h24 : {true, false}) {
    Settings s = animated();
    s.hour24 = h24;
    Canvas plain(other);
    plain.clear();
    netdmd::idle::drawClock(plain, local(kAfternoon), true, s);
    drawAnimated(out, kAfternoon, 30000, 4321, s);
    int digits = 0;
    for (int y = 0; y < 22; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        if (!is(other, x, y, s.time_color)) continue;
        ++digits;
        const std::uint8_t* p = out.px(x, y);
        TEST_ASSERT_TRUE(p[0] >= 140 && p[2] >= 70);
      }
    }
    TEST_ASSERT_GREATER_THAN(400, digits);
    TEST_ASSERT_GREATER_THAN(150, bright(out, 0, 25, kWidth, kHeight));  // the date
  }
}

static void test_animated_clock_draws_every_pixel() {
  // It does not depend on what was in the frame, and any time is safe.
  const Settings s = animated();
  for (std::uint32_t now : {0u, 350u, 9100u, 123456789u, 0xFFFFFFFFu}) {
    for (unsigned ms : {0u, 1u, 400u, 799u, 800u, 59999u, 4000000u}) {
      std::memset(out.rgb, 0xFF, sizeof(out.rgb));
      other.clear();
      drawAnimated(out, kAfternoon, ms, now, s);
      drawAnimated(other, kAfternoon, ms, now, s);
      TEST_ASSERT_TRUE(same(out, other));
    }
  }
}

static void test_animated_digits_roll_in_their_rows() {
  const Settings s = animated();
  const std::int64_t eight_pm = 1798077600;  // 20:00 in Chicago; before it 19:59
  TEST_ASSERT_EQUAL_STRING("20:00", clockText(local(eight_pm), s).time);
  drawAnimated(out, eight_pm, 0, 100000, s);        // all of "19:59" still
  drawAnimated(other, eight_pm - 60, 0, 100000, s);
  drawAnimated(expected, eight_pm, 800, 100000, s);
  // At .000 the old figures are two rows up at most; at .800 the new stand.
  drawAnimated(other, eight_pm, 30800, 100000, s);
  for (int y = 0; y < 22; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (x >= 62 && x < 66) continue;  // the colon
      TEST_ASSERT_EQUAL_MEMORY(other.px(x, y), expected.px(x, y), 3);
    }
  }
  TEST_ASSERT_FALSE(same(out, expected));
  for (unsigned ms = 0; ms < 800; ms += 50) {
    drawAnimated(out, eight_pm, ms, 100000, s);
    TEST_ASSERT_GREATER_THAN(300, bright(out, 20, 0, 108, 22));  // never empty
    for (int x = 0; x < kWidth; ++x) {
      TEST_ASSERT_EQUAL_MEMORY(expected.px(x, 22), out.px(x, 22), 3);
    }
  }
  // "10:00" after "9:59": another number of figures, so no roll.
  Settings h12 = animated();
  h12.hour24 = false;
  const std::int64_t ten = eight_pm - 10 * 3600;
  TEST_ASSERT_EQUAL_STRING("10:00", clockText(local(ten), h12).time);
  drawAnimated(out, ten, 0, 100000, h12);
  drawAnimated(other, ten, 1000, 100000, h12);
  for (int y = 0; y < 22; ++y) TEST_ASSERT_EQUAL_MEMORY(other.px(0, y), out.px(0, y), 3 * 60);
}

static void test_animated_clock_redraws_on_time() {
  FakeTime time;
  time.at(kAfternoon);
  Renderer r(time, animated());
  TEST_ASSERT_TRUE(r.render(1000, out));
  TEST_ASSERT_FALSE(r.render(1049, out));
  TEST_ASSERT_TRUE(r.render(1050, out));
  // Hidden: once a second. Shown again: at once.
  r.setHidden(true);
  TEST_ASSERT_FALSE(r.render(1100, out));
  TEST_ASSERT_FALSE(r.render(2049, out));
  TEST_ASSERT_TRUE(r.render(2050, out));
  TEST_ASSERT_FALSE(r.render(2200, out));
  r.setHidden(false);
  TEST_ASSERT_TRUE(r.render(2200, out));
  // Across the wrap of the millisecond count.
  TEST_ASSERT_TRUE(r.render(0xFFFFFFF0u, out));
  TEST_ASSERT_FALSE(r.render(0x00000010u, out));
  TEST_ASSERT_TRUE(r.render(0x00000022u, out));
}

static void test_animated_seconds_run_smoothly() {
  // The time source counts whole seconds; the part of a second is made up
  // from now_ms, and stops at .999 if the next second is late.
  FakeTime time;
  time.at(kAfternoon + 30);
  Renderer r(time, animated());
  r.render(5000, out);
  r.render(5400, out);
  drawAnimated(expected, kAfternoon, 30400, 5400, animated());
  TEST_ASSERT_TRUE(same(expected, out));
  r.render(7000, out);
  drawAnimated(expected, kAfternoon, 30999, 7000, animated());
  TEST_ASSERT_TRUE(same(expected, out));
}

static void test_render_every_screen() {
  const char* dir = std::getenv("NETDMD_IDLE_PPM_DIR");
  if (dir != nullptr && dir[0] == '\0') dir = nullptr;

  struct Shot {
    const char* name;
    Screen screen;
    bool time_known;
    std::int64_t utc;
    bool hour24;
    DateStyle date_style;
    bool link_up;
    bool has_address;
  };
  static const Shot kShots[] = {
      {"clock-12h", Screen::Clock, true, kAfternoon, false,
       DateStyle::WeekdayMonthDay, true, true},
      {"clock-12h-colon-off", Screen::Clock, true, kAfternoon + 1, false,
       DateStyle::WeekdayMonthDay, true, true},
      {"clock-12h-morning", Screen::Clock, true, 1798093800 + 9 * 3600 + 660,
       false, DateStyle::WeekdayDayMonth, true, true},
      {"clock-24h", Screen::Clock, true, kAfternoon, true, DateStyle::Iso, true,
       true},
      {"clock-summer", Screen::Clock, true, 1783184400 + 7 * 3600 + 1680, false,
       DateStyle::WeekdayMonthDay, true, true},
      {"no-time", Screen::NoTime, false, 0, false, DateStyle::WeekdayMonthDay,
       true, true},
      {"no-time-no-link", Screen::NoTime, false, 0, false,
       DateStyle::WeekdayMonthDay, false, false},
      {"network", Screen::Network, true, kAfternoon, false,
       DateStyle::WeekdayMonthDay, true, true},
      {"network-no-link", Screen::Network, false, 0, false,
       DateStyle::WeekdayMonthDay, false, false},
  };

  for (const Shot& shot : kShots) {
    FakeTime time;
    if (shot.time_known) time.at(shot.utc);
    Settings s;
    s.hour24 = shot.hour24;
    s.date_style = shot.date_style;
    if (shot.screen != Screen::Network) s.boot_status_ms = 0;
    Renderer r(time, s);
    NetworkStatus n;
    n.link_up = shot.link_up;
    if (shot.has_address) n.setAddress(192, 168, 1, 57);
    r.setNetwork(n);

    poison(out);
    TEST_ASSERT_TRUE_MESSAGE(r.render(0, out), shot.name);
    TEST_ASSERT_TRUE_MESSAGE(r.screen() == shot.screen, shot.name);
    // Something is lit, and most of the panel is dark.
    TEST_ASSERT_TRUE_MESSAGE(lit(out) > 100, shot.name);
    TEST_ASSERT_TRUE_MESSAGE(lit(out) < kWidth * kHeight / 2, shot.name);
    if (dir != nullptr) writePpm(dir, shot.name, out);
  }
  if (dir != nullptr) std::printf("screens written to %s\n", dir);

  // The animated clock: at rest, with the glint on it, and rolling to 20:00.
  if (dir != nullptr) {
    Settings s = animated();
    drawAnimated(out, kAfternoon, 41300, 65500, s);
    writePpm(dir, "clock-animated", out);
    drawAnimated(out, 1798077600, 300, 63700, s);
    writePpm(dir, "clock-animated-roll", out);
    s.hour24 = false;
    drawAnimated(out, kAfternoon, 12000, 66300, s);
    writePpm(dir, "clock-animated-12h", out);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_clock_text_twelve_hour);
  RUN_TEST(test_clock_text_twenty_four_hour);
  RUN_TEST(test_clock_text_date_styles);
  RUN_TEST(test_every_date_fits_the_display);
  RUN_TEST(test_format_address);
  RUN_TEST(test_clock_screen_layout);
  RUN_TEST(test_hidden_colon_moves_nothing);
  RUN_TEST(test_twelve_and_twenty_four_hour_screens_differ);
  RUN_TEST(test_colours_are_settings);
  RUN_TEST(test_network_status_defaults_and_copy);
  RUN_TEST(test_network_screen_shows_the_facts);
  RUN_TEST(test_long_hostname_gives_way_to_the_version);
  RUN_TEST(test_no_time_screen);
  RUN_TEST(test_network_screen_for_the_first_seconds);
  RUN_TEST(test_no_time_yet_until_the_time_is_set);
  RUN_TEST(test_no_time_after_the_boot_screen);
  RUN_TEST(test_network_screen_on_demand);
  RUN_TEST(test_network_screen_survives_the_millisecond_wrap);
  RUN_TEST(test_unchanged_second_is_not_redrawn);
  RUN_TEST(test_colon_blinks_once_a_second);
  RUN_TEST(test_steady_colon_redraws_once_a_minute);
  RUN_TEST(test_settings_change_redraws);
  RUN_TEST(test_network_change_redraws_only_where_it_shows);
  RUN_TEST(test_runs_from_a_synced_clock);
  RUN_TEST(test_feed_submits_as_idle_only_on_change);
  RUN_TEST(test_feed_through_the_compositor);
  RUN_TEST(test_animated_clock_draws_the_same_digits);
  RUN_TEST(test_animated_clock_draws_every_pixel);
  RUN_TEST(test_animated_digits_roll_in_their_rows);
  RUN_TEST(test_animated_clock_redraws_on_time);
  RUN_TEST(test_animated_seconds_run_smoothly);
  RUN_TEST(test_render_every_screen);
  return UNITY_END();
}
