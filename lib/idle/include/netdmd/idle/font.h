// Bitmap fonts for the built-in content.
//
// Both fonts are this project's own bitmaps, drawn for this display. They are
// constant data: they live in flash and use no RAM.
#pragma once

#include <cstdint>

namespace netdmd {
namespace idle {

constexpr std::uint8_t kNoGlyph = 0xFF;

struct Font {
  // Glyph bitmaps in character-code order. Each glyph is `height` rows of
  // `row_bytes` bytes; the most significant bit of a row is its leftmost
  // pixel. Bits right of the glyph's width are zero.
  const std::uint8_t* rows;
  // Width in pixels of each glyph.
  const std::uint8_t* widths;
  std::uint8_t first;      // character code of the first glyph
  std::uint8_t count;      // number of glyphs
  std::uint8_t height;     // rows per glyph, descender rows included
  std::uint8_t row_bytes;  // 1 (up to 8 pixels wide) or 2 (up to 16)
  std::uint8_t spacing;    // blank columns between two glyphs
  // Rows from the top of a glyph down to and including the baseline: capital
  // letters and digits fill rows 0 to baseline - 1.
  std::uint8_t baseline;
  // Glyph drawn for a code outside first..first+count-1, or kNoGlyph to draw
  // nothing and take no room for such a code.
  std::uint8_t missing;

  // Index of the glyph drawn for c, or -1 when nothing is drawn.
  int glyphIndex(char c) const;
  // Width of the glyph drawn for c; 0 when nothing is drawn.
  int glyphWidth(char c) const;
};

// Text: printable ASCII (32 to 126), proportional, capitals 7 rows high in an
// 8-row cell, digits all 5 wide. Any other code draws a hollow box.
extern const Font kFontSmall;

// Clock digits: '0' to '9' and ':' only, 22 rows high, digits all 16 wide.
// Other codes draw nothing.
extern const Font kFontDigits;

// Width in pixels of s in font: the glyph widths plus the spacing between
// them. An empty string is 0 wide.
int textWidth(const Font& font, const char* s);

}  // namespace idle
}  // namespace netdmd
