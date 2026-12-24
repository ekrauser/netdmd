#include "netdmd/idle/canvas.h"

#include <climits>

namespace netdmd {
namespace idle {

namespace {

// Coordinate sums are done in 64 bits and brought back into int range, so a
// caller's far-off coordinate cannot overflow.
int clampInt(long long v) {
  if (v > INT_MAX) return INT_MAX;
  if (v < INT_MIN) return INT_MIN;
  return static_cast<int>(v);
}

int add(int a, int b) { return clampInt(static_cast<long long>(a) + b); }

int maxInt(int a, int b) { return a > b ? a : b; }
int minInt(int a, int b) { return a < b ? a : b; }

}  // namespace

Canvas::Canvas(Frame& frame)
    : frame_(frame), x0_(0), y0_(0), x1_(kWidth), y1_(kHeight) {}

void Canvas::setClip(int x, int y, int w, int h) {
  x0_ = maxInt(x, 0);
  y0_ = maxInt(y, 0);
  x1_ = w > 0 ? minInt(add(x, w), kWidth) : x0_;
  y1_ = h > 0 ? minInt(add(y, h), kHeight) : y0_;
  // An empty clip is stored as zero-sized so every test against it fails.
  if (x1_ <= x0_ || y1_ <= y0_) {
    x0_ = y0_ = x1_ = y1_ = 0;
  }
}

void Canvas::resetClip() {
  x0_ = 0;
  y0_ = 0;
  x1_ = kWidth;
  y1_ = kHeight;
}

void Canvas::clear(Color c) { fillRect(x0_, y0_, x1_ - x0_, y1_ - y0_, c); }

void Canvas::pixel(int x, int y, Color c) {
  if (x < x0_ || x >= x1_ || y < y0_ || y >= y1_) return;
  std::uint8_t* p = frame_.px(x, y);
  p[0] = c.r;
  p[1] = c.g;
  p[2] = c.b;
}

void Canvas::hline(int x, int y, int w, Color c) { fillRect(x, y, w, 1, c); }

void Canvas::vline(int x, int y, int h, Color c) { fillRect(x, y, 1, h, c); }

void Canvas::fillRect(int x, int y, int w, int h, Color c) {
  if (w <= 0 || h <= 0) return;
  const int left = maxInt(x, x0_);
  const int top = maxInt(y, y0_);
  const int right = minInt(add(x, w), x1_);
  const int bottom = minInt(add(y, h), y1_);
  if (left >= right || top >= bottom) return;
  for (int py = top; py < bottom; ++py) {
    std::uint8_t* p = frame_.px(left, py);
    for (int px = left; px < right; ++px) {
      p[0] = c.r;
      p[1] = c.g;
      p[2] = c.b;
      p += 3;
    }
  }
}

void Canvas::rect(int x, int y, int w, int h, Color c) {
  if (w <= 0 || h <= 0) return;
  hline(x, y, w, c);
  if (h > 1) hline(x, add(y, h - 1), w, c);
  if (h > 2) {
    vline(x, add(y, 1), h - 2, c);
    if (w > 1) vline(add(x, w - 1), add(y, 1), h - 2, c);
  }
}

void Canvas::glyph(int x, int y, const Font& font, int index, Color c) {
  const int w = font.widths[index];
  // Entirely outside? The two tests on the left come first: once they pass,
  // x and y are below the frame size and the sums cannot overflow.
  if (x >= x1_ || y >= y1_) return;
  if (add(x, w) <= x0_ || add(y, font.height) <= y0_) return;

  const std::uint8_t* rows =
      font.rows + static_cast<std::size_t>(index) * font.height * font.row_bytes;
  for (int r = 0; r < font.height; ++r) {
    const int py = y + r;
    if (py < y0_) continue;
    if (py >= y1_) break;
    const std::uint8_t* row = rows + r * font.row_bytes;
    // The row, left-aligned in 16 bits.
    std::uint16_t bits = static_cast<std::uint16_t>(row[0] << 8);
    if (font.row_bytes > 1) bits = static_cast<std::uint16_t>(bits | row[1]);
    for (int col = 0; col < w && bits != 0; ++col) {
      const bool on = (bits & 0x8000u) != 0;
      bits = static_cast<std::uint16_t>(bits << 1);
      if (!on) continue;
      const int px = x + col;
      if (px < x0_ || px >= x1_) continue;
      std::uint8_t* p = frame_.px(px, py);
      p[0] = c.r;
      p[1] = c.g;
      p[2] = c.b;
    }
  }
}

int Canvas::text(int x, int y, const char* s, const Font& font, Color c) {
  bool first = true;
  for (; *s != '\0'; ++s) {
    const int index = font.glyphIndex(*s);
    if (index < 0) continue;
    if (!first) x = add(x, font.spacing);
    first = false;
    glyph(x, y, font, index, c);
    x = add(x, font.widths[index]);
  }
  return x;
}

int Canvas::textAligned(int x, int y, Align align, const char* s,
                        const Font& font, Color c) {
  const int w = textWidth(font, s);
  int start = x;
  if (align == Align::Center) start = add(x, -(w / 2));
  if (align == Align::Right) start = add(x, -w);
  return text(start, y, s, font, c);
}

}  // namespace idle
}  // namespace netdmd
