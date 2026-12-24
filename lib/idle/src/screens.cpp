#include "netdmd/idle/screens.h"

#include "netdmd/frame.h"
#include "strbuf.h"

namespace netdmd {
namespace idle {

namespace {

// Clock screen: digits against the top edge, the date line against the
// bottom. 22 rows of digits, 2 dark rows, 7 rows of text, 1 descender row.
constexpr int kTimeY = 0;
constexpr int kDateY = kHeight - 8;
constexpr int kMarkerGap = 3;

// Status screens: three text lines.
constexpr int kMargin = 2;
constexpr int kLine1Y = 2;
constexpr int kLine2Y = 13;
constexpr int kLine3Y = 24;

}  // namespace

ClockText clockText(const LocalTime& t, const Settings& settings) {
  ClockText out{};

  StrBuf time(out.time, sizeof(out.time));
  if (settings.hour24) {
    time.putUint(t.hour, 2);
    out.marker = nullptr;
  } else {
    const unsigned hour = t.hour % 12u;
    time.putUint(hour == 0 ? 12u : hour);
    out.marker = t.hour < 12 ? "AM" : "PM";
  }
  time.put(':');
  time.putUint(t.minute, 2);

  StrBuf date(out.date, sizeof(out.date));
  switch (settings.date_style) {
    case DateStyle::WeekdayDayMonth:
      date.put(weekdayName(t.weekday));
      date.put(", ");
      date.putUint(t.day);
      date.put(' ');
      date.put(monthShort(t.month));
      break;
    case DateStyle::Iso:
      date.put(weekdayShort(t.weekday));
      date.put(' ');
      date.putInt(t.year, 4);
      date.put('-');
      date.putUint(t.month, 2);
      date.put('-');
      date.putUint(t.day, 2);
      break;
    case DateStyle::WeekdayMonthDay:
    default:
      date.put(weekdayName(t.weekday));
      date.put(", ");
      date.put(monthShort(t.month));
      date.put(' ');
      date.putUint(t.day);
      break;
  }
  return out;
}

void formatAddress(const std::uint8_t address[4], char* out, std::size_t size) {
  StrBuf text(out, size);
  for (int i = 0; i < 4; ++i) {
    if (i > 0) text.put('.');
    text.putUint(address[i]);
  }
}

void drawClock(Canvas& canvas, const LocalTime& t, bool colon,
               const Settings& settings) {
  const ClockText text = clockText(t, settings);

  // The time and its AM/PM marker are centred together.
  int width = textWidth(kFontDigits, text.time);
  if (text.marker != nullptr) {
    width += kMarkerGap + textWidth(kFontSmall, text.marker);
  }
  int x = (kWidth - width) / 2;

  // One glyph at a time, so a hidden colon keeps its room.
  char one[2] = {'\0', '\0'};
  bool first = true;
  for (const char* p = text.time; *p != '\0'; ++p) {
    if (!first) x += kFontDigits.spacing;
    first = false;
    one[0] = *p;
    if (*p != ':' || colon) {
      canvas.text(x, kTimeY, one, kFontDigits, settings.time_color);
    }
    x += kFontDigits.glyphWidth(*p);
  }

  if (text.marker != nullptr) {
    // On the digits' baseline.
    const int y = kTimeY + kFontDigits.baseline - kFontSmall.baseline;
    canvas.text(x + kMarkerGap, y, text.marker, kFontSmall,
                settings.date_color);
  }

  canvas.textAligned(kWidth / 2, kDateY, Align::Center, text.date, kFontSmall,
                     settings.date_color);
}

void drawNoTime(Canvas& canvas, const NetworkStatus& network,
                const Settings& settings) {
  canvas.textAligned(kWidth / 2, 6, Align::Center, "No time yet", kFontSmall,
                     settings.title_color);

  // The second line says how far the network got, which is where the time
  // comes from.
  char address[16];
  const char* line = address;
  Color color = settings.text_color;
  if (!network.link_up) {
    line = "no link";
    color = settings.bad_color;
  } else if (!network.has_address) {
    line = "no address";
    color = settings.bad_color;
  } else {
    formatAddress(network.address, address, sizeof(address));
  }
  canvas.textAligned(kWidth / 2, 18, Align::Center, line, kFontSmall, color);
}

void drawNetwork(Canvas& canvas, const NetworkStatus& network,
                 const Settings& settings) {
  const int right = kWidth - kMargin;

  // Line 1: hostname on the left, firmware version on the right. A hostname
  // too long for the room left of the version is cut, not overlapped.
  const int version_width = textWidth(kFontSmall, network.version);
  canvas.textAligned(right, kLine1Y, Align::Right, network.version, kFontSmall,
                     settings.text_color);
  canvas.setClip(kMargin, 0, right - version_width - 4 - kMargin, kHeight);
  canvas.text(kMargin, kLine1Y, network.hostname, kFontSmall,
              settings.title_color);
  canvas.resetClip();

  // Line 2: address.
  if (network.has_address) {
    char address[16];
    formatAddress(network.address, address, sizeof(address));
    canvas.text(kMargin, kLine2Y, address, kFontSmall, settings.text_color);
  } else {
    canvas.text(kMargin, kLine2Y, "no address", kFontSmall, settings.bad_color);
  }

  // Line 3: link.
  if (network.link_up) {
    canvas.text(kMargin, kLine3Y, "link up", kFontSmall, settings.good_color);
  } else {
    canvas.text(kMargin, kLine3Y, "no link", kFontSmall, settings.bad_color);
  }
}

}  // namespace idle
}  // namespace netdmd
