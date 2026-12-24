// The animated clock, for when nobody streams.
// Integer arithmetic only, so every machine draws the same picture.
#include "netdmd/frame.h"
#include "netdmd/idle/screens.h"

namespace netdmd {
namespace idle {

namespace {

constexpr int kDigitRows = 22;
constexpr int kBarY = 23;
constexpr int kDateY = kHeight - 7;  // no descenders: the line is upper case
constexpr int kMarkerGap = 3;
constexpr int kGlyphs = 6;  // "12:05" and one spare

constexpr Color kTop{255, 196, 80};
constexpr Color kMiddle{255, 60, 130};
constexpr Color kBottom{150, 70, 255};
constexpr Color kDate{240, 138, 176};
constexpr Color kGlow{30, 4, 34};
constexpr Color kStars[3] = {{255, 227, 246}, {255, 113, 206}, {166, 107, 255}};
constexpr Color kWhite{255, 255, 255};

// a at k = 0, b at k = 256.
Color mix(Color a, Color b, int k) {
  const auto ch = [k](int p, int q) {
    return static_cast<std::uint8_t>(p + (q - p) * k / 256);
  };
  return {ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b)};
}

// Repeatable noise, 16 bits.
std::uint32_t noise(std::uint32_t n) {
  n = n * 374761393u + 668265263u;
  n = (n ^ (n >> 13)) * 1274126177u;
  return (n ^ (n >> 16)) & 0xFFFFu;
}

// A smooth wave from 0 to 256 and back, once per 1024 steps of phase.
int wave(std::uint32_t phase) {
  int p = static_cast<int>(phase & 1023u);
  if (p > 512) p = 1024 - p;                        // up and down: 0..512
  return p * p * (3 * 512 - 2 * p) / (512 * 512 * 2);  // eased
}

void drawSky(Canvas& canvas, std::uint32_t now_ms) {
  constexpr int kLast = kHeight - 1;
  for (int y = 0; y < kHeight; ++y) {
    canvas.hline(0, y, kWidth, mix(kBlack, kGlow, 256 * y * y / (kLast * kLast)));
  }
  for (std::uint32_t i = 0; i < 48; ++i) {
    const std::uint32_t speed = 100 + noise(i * 5 + 1) % 300;  // 2.6 to 10 s
    const int w = wave(now_ms * speed / 1024u + noise(i * 5 + 2));
    canvas.pixel(static_cast<int>(noise(i * 5 + 3) % kWidth),
                 static_cast<int>(noise(i * 5 + 4) % kHeight),
                 mix(kBlack, kStars[i % 3], 24 + w * w / 256 * 140 / 256));
  }
  // A shooting star every nine seconds.
  const std::uint32_t lap = now_ms / 9000u;
  const int ms = static_cast<int>(now_ms % 9000u);
  if (ms < 700) {
    const int x = 40 + static_cast<int>(noise(lap * 3 + 1) % 80) - ms * 7 / 100;
    const int y = 1 + static_cast<int>(noise(lap * 3 + 2) % 6) + ms * 22 / 1000;
    for (int s = 8; s >= 0; --s) {
      canvas.pixel(x + s, y - s / 3, mix(kBlack, kWhite, 180 * (9 - s) / 9));
    }
  }
}

// Text with a dark edge, so that it stands out from the sky.
void drawEdged(Canvas& canvas, int x, int y, const char* s, Color c) {
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx != 0 || dy != 0) canvas.text(x + dx, y + dy, s, kFontSmall, kBlack);
    }
  }
  canvas.text(x, y, s, kFontSmall, c);
}

struct Placed {
  int index;  // glyph in kFontDigits
  int x;
  int y;      // negative or positive while a digit rolls
  int level;  // 0..256
};

bool glyphPixel(int index, int col, int row) {
  const std::uint8_t* p =
      kFontDigits.rows + (index * kFontDigits.height + row) * kFontDigits.row_bytes;
  const unsigned bits = (static_cast<unsigned>(p[0]) << 8) | p[1];
  return (bits & (0x8000u >> col)) != 0;
}

void drawDigits(Canvas& canvas, const Placed* placed, int count, int glint) {
  // First a dark box behind each figure, then the figures over all boxes.
  for (int i = 0; i < count; ++i) {
    canvas.fillRect(placed[i].x - 1, 0, kFontDigits.widths[placed[i].index] + 2,
                    kDigitRows + 1, kBlack);
  }
  for (int i = 0; i < count; ++i) {
    const Placed& g = placed[i];
    const int width = kFontDigits.widths[g.index];
    for (int row = 0; row < kDigitRows; ++row) {
      const int y = g.y + row;
      if (y < 0 || y >= kDigitRows) continue;
      const int k = y * 512 / (kDigitRows - 1);
      const Color base = k < 256 ? mix(kTop, kMiddle, k) : mix(kMiddle, kBottom, k - 256);
      for (int col = 0; col < width; ++col) {
        if (!glyphPixel(g.index, col, row)) continue;
        // The glint: a slanted band, 5 pixels to either side of its middle.
        int off = (g.x + col) * 10 + y * 6 - glint;
        if (off < 0) off = -off;
        Color c = off < 50 ? mix(base, kWhite, 192 * (50 - off) / 50) : base;
        if (g.level < 256) c = mix(kBlack, c, g.level);
        canvas.pixel(g.x + col, y, c);
      }
    }
  }
}

}  // namespace

void drawAnimatedClock(Canvas& canvas, const LocalTime& t, const LocalTime& before,
                       std::uint32_t ms_of_minute, std::uint32_t now_ms,
                       const Settings& settings) {
  const ClockText text = clockText(t, settings);
  const ClockText old = clockText(before, settings);
  if (ms_of_minute > 59999) ms_of_minute = 59999;

  drawSky(canvas, now_ms);

  // The time and its AM/PM marker, centred together.
  int width = textWidth(kFontDigits, text.time);
  if (text.marker != nullptr) width += kMarkerGap + textWidth(kFontSmall, text.marker);
  int x = (kWidth - width) / 2;

  // A figure that changed rolls in from below, in the first 0.8 s of the
  // minute. When the number of figures changes ("9:59" to "10:00") there is
  // nothing to pair them with, and the time just changes.
  int len = 0;
  int old_len = 0;
  while (text.time[len] != '\0') ++len;
  while (old.time[old_len] != '\0') ++old_len;
  const int left = ms_of_minute < 800 ? 800 - static_cast<int>(ms_of_minute) : 0;
  const int roll = len == old_len ? (left * left * 24 + 320000) / 640000 : 0;

  Placed placed[kGlyphs * 2];
  int count = 0;
  for (int i = 0; i < len && i < kGlyphs; ++i) {
    const char c = text.time[i];
    const int index = kFontDigits.glyphIndex(c);
    if (c == ':') {
      const int beat = wave((ms_of_minute % 1000u) * 1024u / 1000u + 512u);
      placed[count++] = {index, x, 0, settings.blink_colon ? 90 + beat * 166 / 256 : 256};
    } else {
      const bool rolls = roll > 0 && old.time[i] != c;
      placed[count++] = {index, x, rolls ? roll : 0, 256};
      if (rolls) placed[count++] = {kFontDigits.glyphIndex(old.time[i]), x, roll - 24, 256};
    }
    x += kFontDigits.widths[index] + kFontDigits.spacing;
  }
  drawDigits(canvas, placed, count, static_cast<int>(now_ms % 7000u) - 200);
  if (text.marker != nullptr) {
    drawEdged(canvas, x - kFontDigits.spacing + kMarkerGap,
              kFontDigits.baseline - kFontSmall.baseline, text.marker, kDate);
  }

  // The seconds: lit up to now, brightest at the head.
  constexpr int kBarX = 10;
  constexpr int kBarW = kWidth - 2 * kBarX;
  const int head = static_cast<int>(ms_of_minute * static_cast<unsigned>(kBarW) / 60000u);
  for (int i = 0; i < kBarW; ++i) {
    const int behind = head - i;
    const int k = behind < 0 ? 26 : 90 + (behind < 14 ? 166 * (14 - behind) / 14 : 0);
    canvas.pixel(kBarX + i, kBarY, mix(kBlack, mix(kBottom, kTop, 256 * i / kBarW), k));
  }

  char date[sizeof(text.date)];
  std::size_t n = 0;
  for (; text.date[n] != '\0'; ++n) {
    const char c = text.date[n];
    date[n] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  }
  date[n] = '\0';
  drawEdged(canvas, (kWidth - textWidth(kFontSmall, date)) / 2, kDateY, date, kDate);
}

}  // namespace idle
}  // namespace netdmd
