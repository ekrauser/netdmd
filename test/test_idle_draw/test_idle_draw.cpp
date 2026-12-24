// Fonts and the canvas: text metrics, glyph data, exact pixels, clipping.
#include <unity.h>

#include <climits>
#include <cstdio>
#include <cstring>

#include "netdmd/idle/canvas.h"
#include "netdmd/idle/font.h"

using netdmd::Frame;
using netdmd::kHeight;
using netdmd::kWidth;
using netdmd::idle::Align;
using netdmd::idle::Canvas;
using netdmd::idle::Color;
using netdmd::idle::Font;
using netdmd::idle::kFontDigits;
using netdmd::idle::kFontSmall;
using netdmd::idle::textWidth;

namespace {

constexpr Color kInk{10, 20, 30};
constexpr Color kPaper{1, 2, 3};
constexpr std::uint8_t kGuard = 0xA5;

// A frame with memory either side that drawing must never touch.
struct Guarded {
  std::uint8_t before[256];
  Frame frame;
  std::uint8_t after[256];
};

Guarded g;
Frame ref;

bool guardsIntact() {
  for (std::uint8_t b : g.before) {
    if (b != kGuard) return false;
  }
  for (std::uint8_t b : g.after) {
    if (b != kGuard) return false;
  }
  return true;
}

bool isInk(const Frame& f, int x, int y) {
  const std::uint8_t* p = f.px(x, y);
  return p[0] == kInk.r && p[1] == kInk.g && p[2] == kInk.b;
}

bool isBlack(const Frame& f, int x, int y) {
  const std::uint8_t* p = f.px(x, y);
  return p[0] == 0 && p[1] == 0 && p[2] == 0;
}

int inkCount(const Frame& f) {
  int n = 0;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      if (isInk(f, x, y)) ++n;
    }
  }
  return n;
}

// A glyph's bit at (col, row), read straight from the font data.
bool glyphBit(const Font& font, int index, int col, int row) {
  const std::uint8_t* p =
      font.rows + (index * font.height + row) * font.row_bytes;
  const unsigned bits =
      (static_cast<unsigned>(p[0]) << 8) | (font.row_bytes > 1 ? p[1] : 0u);
  return ((bits << col) & 0x8000u) != 0;
}

}  // namespace

void setUp() {
  std::memset(g.before, kGuard, sizeof(g.before));
  std::memset(g.after, kGuard, sizeof(g.after));
  g.frame.clear();
  ref.clear();
}
void tearDown() {}

// ---- text metrics -------------------------------------------------------

static void test_small_font_metrics() {
  TEST_ASSERT_EQUAL(8, kFontSmall.height);
  TEST_ASSERT_EQUAL(7, kFontSmall.baseline);
  TEST_ASSERT_EQUAL(1, kFontSmall.spacing);

  TEST_ASSERT_EQUAL(0, textWidth(kFontSmall, ""));
  TEST_ASSERT_EQUAL(5, textWidth(kFontSmall, "A"));
  TEST_ASSERT_EQUAL(1, textWidth(kFontSmall, "i"));
  TEST_ASSERT_EQUAL(3, textWidth(kFontSmall, " "));
  // Two glyphs: both widths and one gap.
  TEST_ASSERT_EQUAL(5 + 1 + 1, textWidth(kFontSmall, "Ai"));
  // Nine digits of 5, three dots of 2, eleven gaps.
  TEST_ASSERT_EQUAL(9 * 5 + 3 * 2 + 11, textWidth(kFontSmall, "192.168.1.57"));
  TEST_ASSERT_EQUAL(5, kFontSmall.glyphWidth('A'));
}

static void test_small_font_digits_are_tabular() {
  for (char c = '0'; c <= '9'; ++c) {
    TEST_ASSERT_EQUAL(5, kFontSmall.glyphWidth(c));
  }
}

static void test_small_font_unknown_codes_draw_the_box() {
  const int box = kFontSmall.count - 1;
  TEST_ASSERT_EQUAL(box, kFontSmall.glyphIndex('\x01'));
  TEST_ASSERT_EQUAL(box, kFontSmall.glyphIndex('\x1f'));
  // Above 127: negative as a signed char on the host.
  TEST_ASSERT_EQUAL(box, kFontSmall.glyphIndex(static_cast<char>(0xE9)));
  TEST_ASSERT_EQUAL(box, kFontSmall.glyphIndex(static_cast<char>(0xFF)));
  TEST_ASSERT_EQUAL(5, textWidth(kFontSmall, "\xE9"));
  TEST_ASSERT_EQUAL(0, kFontSmall.glyphIndex(' '));
  TEST_ASSERT_EQUAL('~' - ' ', kFontSmall.glyphIndex('~'));
}

static void test_digit_font_metrics() {
  TEST_ASSERT_EQUAL(22, kFontDigits.height);
  TEST_ASSERT_EQUAL(22, kFontDigits.baseline);
  TEST_ASSERT_EQUAL(4, kFontDigits.spacing);
  for (char c = '0'; c <= '9'; ++c) {
    TEST_ASSERT_EQUAL(16, kFontDigits.glyphWidth(c));
  }
  TEST_ASSERT_EQUAL(4, kFontDigits.glyphWidth(':'));
  TEST_ASSERT_EQUAL(16 + 4 + 16 + 4 + 4 + 4 + 16 + 4 + 16,
                    textWidth(kFontDigits, "12:34"));
  TEST_ASSERT_EQUAL(16 + 4 + 4 + 4 + 16 + 4 + 16, textWidth(kFontDigits, "9:41"));
}

static void test_digit_font_skips_other_codes() {
  TEST_ASSERT_EQUAL(-1, kFontDigits.glyphIndex(' '));
  TEST_ASSERT_EQUAL(-1, kFontDigits.glyphIndex('A'));
  TEST_ASSERT_EQUAL(0, kFontDigits.glyphWidth('A'));
  // A skipped code takes no room and adds no gap.
  TEST_ASSERT_EQUAL(16 + 4 + 16, textWidth(kFontDigits, "1 2"));
  TEST_ASSERT_EQUAL(0, textWidth(kFontDigits, "AM"));
}

// ---- glyph data ---------------------------------------------------------

static void check_font_data(const Font& font, int blank_index) {
  for (int i = 0; i < font.count; ++i) {
    const int w = font.widths[i];
    TEST_ASSERT_TRUE_MESSAGE(w >= 1 && w <= 8 * font.row_bytes, "glyph width");
    int ink = 0;
    for (int row = 0; row < font.height; ++row) {
      for (int col = 0; col < 8 * font.row_bytes; ++col) {
        if (!glyphBit(font, i, col, row)) continue;
        ++ink;
        // No bit to the right of the declared width.
        TEST_ASSERT_TRUE_MESSAGE(col < w, "ink outside the glyph's width");
      }
    }
    if (i == blank_index) {
      TEST_ASSERT_EQUAL_MESSAGE(0, ink, "space has ink");
    } else {
      TEST_ASSERT_TRUE_MESSAGE(ink > 0, "glyph is blank");
    }
  }
}

static void test_small_font_data_is_sound() { check_font_data(kFontSmall, 0); }
static void test_digit_font_data_is_sound() { check_font_data(kFontDigits, -1); }

static void test_fonts_fit_the_display() {
  // Capitals and digits never use the descender row of the small font.
  for (char c = '0'; c <= 'Z'; ++c) {
    if (c > '9' && c < 'A') continue;
    const int i = kFontSmall.glyphIndex(c);
    for (int col = 0; col < 8; ++col) {
      TEST_ASSERT_FALSE(glyphBit(kFontSmall, i, col, kFontSmall.height - 1));
    }
  }
  // Every large digit is lit in its top and bottom rows: it is as tall as
  // the font says.
  for (char c = '0'; c <= '9'; ++c) {
    const int i = kFontDigits.glyphIndex(c);
    bool top = false;
    bool bottom = false;
    for (int col = 0; col < 16; ++col) {
      top = top || glyphBit(kFontDigits, i, col, 0);
      bottom = bottom || glyphBit(kFontDigits, i, col, kFontDigits.height - 1);
    }
    TEST_ASSERT_TRUE(top);
    TEST_ASSERT_TRUE(bottom);
  }
}

// ---- drawing ------------------------------------------------------------

static void test_text_draws_the_glyph() {
  Canvas c(g.frame);
  // '!' is one column: five rows lit, a gap, a dot.
  const int end = c.text(3, 2, "!", kFontSmall, kInk);
  TEST_ASSERT_EQUAL(4, end);
  for (int row = 0; row < 8; ++row) {
    const bool lit = row <= 4 || row == 6;
    TEST_ASSERT_EQUAL(lit, isInk(g.frame, 3, 2 + row));
  }
  TEST_ASSERT_EQUAL(6, inkCount(g.frame));
}

static void test_text_matches_font_data() {
  Canvas c(g.frame);
  const char* s = "Ag8";
  c.text(10, 5, s, kFontSmall, kInk);
  int x = 10;
  int expected = 0;
  for (const char* p = s; *p != '\0'; ++p) {
    const int i = kFontSmall.glyphIndex(*p);
    for (int row = 0; row < kFontSmall.height; ++row) {
      for (int col = 0; col < kFontSmall.widths[i]; ++col) {
        const bool bit = glyphBit(kFontSmall, i, col, row);
        TEST_ASSERT_EQUAL(bit, isInk(g.frame, x + col, 5 + row));
        if (bit) ++expected;
      }
    }
    x += kFontSmall.widths[i] + kFontSmall.spacing;
  }
  TEST_ASSERT_EQUAL(expected, inkCount(g.frame));
}

static void test_large_digit_draws_sixteen_wide() {
  Canvas c(g.frame);
  const int end = c.text(20, 4, "8", kFontDigits, kInk);
  TEST_ASSERT_EQUAL(36, end);
  // The left and right strokes at mid height, the hole between them.
  TEST_ASSERT_TRUE(isInk(g.frame, 20, 4 + 6));
  TEST_ASSERT_TRUE(isInk(g.frame, 35, 4 + 6));
  TEST_ASSERT_TRUE(isBlack(g.frame, 28, 4 + 6));
  // Nothing outside the 16 by 22 cell.
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const bool inside = x >= 20 && x < 36 && y >= 4 && y < 26;
      if (!inside) TEST_ASSERT_TRUE(isBlack(g.frame, x, y));
    }
  }
}

static void test_text_returns_the_end_and_leaves_background() {
  g.frame.fill(kPaper.r, kPaper.g, kPaper.b);
  Canvas c(g.frame);
  const char* s = "netdmd 0.1";
  const int end = c.text(7, 9, s, kFontSmall, kInk);
  TEST_ASSERT_EQUAL(7 + textWidth(kFontSmall, s), end);
  // Every pixel is either ink or the untouched background.
  int ink = 0;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const std::uint8_t* p = g.frame.px(x, y);
      if (isInk(g.frame, x, y)) {
        ++ink;
      } else {
        TEST_ASSERT_EQUAL_UINT8(kPaper.r, p[0]);
        TEST_ASSERT_EQUAL_UINT8(kPaper.g, p[1]);
        TEST_ASSERT_EQUAL_UINT8(kPaper.b, p[2]);
      }
    }
  }
  TEST_ASSERT_TRUE(ink > 0);
}

static void test_alignment() {
  Canvas c(g.frame);
  // "A" is 5 wide.
  TEST_ASSERT_EQUAL(45, c.textAligned(40, 0, Align::Left, "A", kFontSmall, kInk));
  // Centred on 64: starts 2 to the left.
  TEST_ASSERT_EQUAL(67, c.textAligned(64, 8, Align::Center, "A", kFontSmall, kInk));
  // Right: ends in the column left of the anchor.
  TEST_ASSERT_EQUAL(100, c.textAligned(100, 16, Align::Right, "A", kFontSmall, kInk));

  c.clear();
  c.textAligned(kWidth, 0, Align::Right, "H", kFontSmall, kInk);
  TEST_ASSERT_TRUE(isInk(g.frame, kWidth - 1, 0));
  TEST_ASSERT_TRUE(isInk(g.frame, kWidth - 5, 0));
  TEST_ASSERT_TRUE(isBlack(g.frame, kWidth - 6, 0));
}

static void test_rectangles() {
  Canvas c(g.frame);
  c.fillRect(2, 3, 4, 5, kInk);
  TEST_ASSERT_EQUAL(20, inkCount(g.frame));
  TEST_ASSERT_TRUE(isInk(g.frame, 2, 3));
  TEST_ASSERT_TRUE(isInk(g.frame, 5, 7));
  TEST_ASSERT_TRUE(isBlack(g.frame, 6, 7));
  TEST_ASSERT_TRUE(isBlack(g.frame, 5, 8));

  c.clear();
  c.rect(10, 10, 6, 4, kInk);
  // Outline of 6 by 4: 2 * 6 + 2 * 2.
  TEST_ASSERT_EQUAL(16, inkCount(g.frame));
  TEST_ASSERT_TRUE(isInk(g.frame, 10, 10));
  TEST_ASSERT_TRUE(isInk(g.frame, 15, 13));
  TEST_ASSERT_TRUE(isBlack(g.frame, 11, 11));

  c.clear();
  c.hline(0, 0, 10, kInk);
  c.vline(0, 1, 10, kInk);
  c.pixel(50, 20, kInk);
  TEST_ASSERT_EQUAL(21, inkCount(g.frame));

  // Empty and negative sizes draw nothing.
  c.clear();
  c.fillRect(5, 5, 0, 5, kInk);
  c.fillRect(5, 5, 5, -1, kInk);
  c.rect(5, 5, 0, 0, kInk);
  c.hline(5, 5, -3, kInk);
  TEST_ASSERT_EQUAL(0, inkCount(g.frame));

  // Degenerate outlines.
  c.rect(1, 1, 1, 1, kInk);
  TEST_ASSERT_EQUAL(1, inkCount(g.frame));
  c.clear();
  c.rect(1, 1, 5, 1, kInk);
  TEST_ASSERT_EQUAL(5, inkCount(g.frame));
  c.clear();
  c.rect(1, 1, 1, 5, kInk);
  TEST_ASSERT_EQUAL(5, inkCount(g.frame));
  c.clear();
  c.rect(1, 1, 2, 2, kInk);
  TEST_ASSERT_EQUAL(4, inkCount(g.frame));
}

// ---- clipping -----------------------------------------------------------

typedef void (*DrawFn)(Canvas& c, int x, int y);

static void drawSmallText(Canvas& c, int x, int y) {
  c.text(x, y, "Agjy|#", kFontSmall, kInk);
}
static void drawLargeText(Canvas& c, int x, int y) {
  c.text(x, y, "8:1", kFontDigits, kInk);
}
static void drawFill(Canvas& c, int x, int y) { c.fillRect(x, y, 30, 12, kInk); }
static void drawOutline(Canvas& c, int x, int y) { c.rect(x, y, 30, 12, kInk); }
static void drawLines(Canvas& c, int x, int y) {
  c.hline(x, y, 25, kInk);
  c.vline(x, y, 9, kInk);
  c.pixel(x + 3, y + 3, kInk);
}

// Draws a shape whole, well inside a reference frame, then again moved by
// (dx, dy) so it hangs over an edge. Every pixel still on the display must
// equal the reference pixel it came from, everything else must be dark, and
// the memory around the frame must be untouched.
static void check_clipped(DrawFn draw, int dx, int dy) {
  const int home_x = 40;
  const int home_y = 5;
  ref.clear();
  Canvas rc(ref);
  draw(rc, home_x, home_y);
  TEST_ASSERT_TRUE(inkCount(ref) > 0);

  g.frame.clear();
  Canvas c(g.frame);
  draw(c, home_x + dx, home_y + dy);

  TEST_ASSERT_TRUE_MESSAGE(guardsIntact(), "wrote outside the frame");
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const long long sx = static_cast<long long>(x) - dx;
      const long long sy = static_cast<long long>(y) - dy;
      const bool from_ref = sx >= 0 && sx < kWidth && sy >= 0 && sy < kHeight;
      const bool want = from_ref && isInk(ref, static_cast<int>(sx),
                                          static_cast<int>(sy));
      if (want != isInk(g.frame, x, y) || (!want && !isBlack(g.frame, x, y))) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "pixel (%d,%d) wrong at offset (%d,%d)",
                      x, y, dx, dy);
        TEST_FAIL_MESSAGE(msg);
      }
    }
  }
}

static const DrawFn kShapes[] = {drawSmallText, drawLargeText, drawFill,
                                 drawOutline, drawLines};

static void check_all_shapes(int dx, int dy) {
  for (DrawFn fn : kShapes) check_clipped(fn, dx, dy);
}

static void test_clip_left_edge() {
  for (int dx = -39; dx >= -80; --dx) check_all_shapes(dx, 0);
}

static void test_clip_right_edge() {
  for (int dx = 40; dx <= 90; ++dx) check_all_shapes(dx, 0);
}

static void test_clip_top_edge() {
  for (int dy = -4; dy >= -30; --dy) check_all_shapes(0, dy);
}

static void test_clip_bottom_edge() {
  for (int dy = 4; dy <= 30; ++dy) check_all_shapes(0, dy);
}

static void test_clip_corners() {
  const int xs[] = {-45, -41, 70, 86};
  const int ys[] = {-9, -6, 14, 24};
  for (int dx : xs) {
    for (int dy : ys) check_all_shapes(dx, dy);
  }
}

static void test_clip_far_outside() {
  const int far[] = {-1000000, 1000000, INT_MIN + 100, INT_MAX - 100};
  for (int v : far) {
    check_all_shapes(v, 0);
    check_all_shapes(0, v);
    check_all_shapes(v, v);
  }
  // The very ends of the int range, where a sum would overflow.
  Canvas c(g.frame);
  g.frame.clear();
  const int ends[] = {INT_MIN, INT_MAX};
  for (int x : ends) {
    for (int y : ends) {
      c.text(x, y, "edge", kFontSmall, kInk);
      c.text(x, 0, "12:34", kFontDigits, kInk);
      c.textAligned(x, y, Align::Center, "edge", kFontSmall, kInk);
      c.textAligned(x, y, Align::Right, "edge", kFontSmall, kInk);
      c.fillRect(x, y, INT_MAX, INT_MAX, kInk);
      c.rect(x, y, INT_MAX, INT_MAX, kInk);
      c.hline(x, y, INT_MAX, kInk);
      c.vline(x, y, INT_MAX, kInk);
      c.pixel(x, y, kInk);
    }
  }
  TEST_ASSERT_TRUE(guardsIntact());
  // fillRect from INT_MIN with the largest size ends just left of the frame.
  TEST_ASSERT_EQUAL(0, inkCount(g.frame));

  // A rectangle that covers everything fills everything.
  c.fillRect(-5, -5, INT_MAX, INT_MAX, kInk);
  TEST_ASSERT_EQUAL(kWidth * kHeight, inkCount(g.frame));
  TEST_ASSERT_TRUE(guardsIntact());
}

static void test_clip_rectangle() {
  Canvas c(g.frame);
  c.setClip(10, 5, 20, 10);
  c.clear(kInk);
  TEST_ASSERT_EQUAL(200, inkCount(g.frame));
  TEST_ASSERT_TRUE(isInk(g.frame, 10, 5));
  TEST_ASSERT_TRUE(isInk(g.frame, 29, 14));
  TEST_ASSERT_TRUE(isBlack(g.frame, 9, 5));
  TEST_ASSERT_TRUE(isBlack(g.frame, 30, 14));
  TEST_ASSERT_TRUE(isBlack(g.frame, 10, 4));
  TEST_ASSERT_TRUE(isBlack(g.frame, 10, 15));

  // Text is cut at the clip, not at the frame.
  c.resetClip();
  c.clear();
  c.setClip(10, 5, 20, 10);
  c.text(0, 0, "MMMMMMMMMMMMMMMMMMMM", kFontSmall, kInk);
  c.text(0, 8, "MMMMMMMMMMMMMMMMMMMM", kFontSmall, kInk);
  c.text(0, 16, "MMMMMMMMMMMMMMMMMMMM", kFontSmall, kInk);
  c.fillRect(0, 0, kWidth, 1, kInk);
  c.pixel(0, 0, kInk);
  TEST_ASSERT_TRUE(inkCount(g.frame) > 0);
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const bool inside = x >= 10 && x < 30 && y >= 5 && y < 15;
      if (!inside) TEST_ASSERT_TRUE(isBlack(g.frame, x, y));
    }
  }

  // A clip that reaches past the frame is cut to it.
  c.resetClip();
  c.clear();
  c.setClip(-10, -10, 1000, 1000);
  c.clear(kInk);
  TEST_ASSERT_EQUAL(kWidth * kHeight, inkCount(g.frame));

  // An empty clip stops all drawing.
  c.resetClip();
  c.clear();
  const int empties[][4] = {{5, 5, 0, 5}, {5, 5, 5, -2}, {200, 5, 5, 5},
                            {-20, 5, 10, 5}, {5, 40, 5, 5}, {5, -9, 5, 9}};
  for (const int* e : empties) {
    c.setClip(e[0], e[1], e[2], e[3]);
    c.clear(kInk);
    c.text(0, 0, "MMMM", kFontSmall, kInk);
    c.fillRect(0, 0, kWidth, kHeight, kInk);
    c.pixel(0, 0, kInk);
  }
  TEST_ASSERT_EQUAL(0, inkCount(g.frame));
  TEST_ASSERT_TRUE(guardsIntact());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_small_font_metrics);
  RUN_TEST(test_small_font_digits_are_tabular);
  RUN_TEST(test_small_font_unknown_codes_draw_the_box);
  RUN_TEST(test_digit_font_metrics);
  RUN_TEST(test_digit_font_skips_other_codes);
  RUN_TEST(test_small_font_data_is_sound);
  RUN_TEST(test_digit_font_data_is_sound);
  RUN_TEST(test_fonts_fit_the_display);
  RUN_TEST(test_text_draws_the_glyph);
  RUN_TEST(test_text_matches_font_data);
  RUN_TEST(test_large_digit_draws_sixteen_wide);
  RUN_TEST(test_text_returns_the_end_and_leaves_background);
  RUN_TEST(test_alignment);
  RUN_TEST(test_rectangles);
  RUN_TEST(test_clip_left_edge);
  RUN_TEST(test_clip_right_edge);
  RUN_TEST(test_clip_top_edge);
  RUN_TEST(test_clip_bottom_edge);
  RUN_TEST(test_clip_corners);
  RUN_TEST(test_clip_far_outside);
  RUN_TEST(test_clip_rectangle);
  return UNITY_END();
}
