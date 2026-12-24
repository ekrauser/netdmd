// Drawing helpers: pixels, rectangles and text on a Frame, clipped.
//
// Every call clips to the clip rectangle, which never extends past the frame,
// so any coordinates are safe: drawing that falls outside is dropped.
#pragma once

#include <cstdint>

#include "netdmd/frame.h"
#include "netdmd/idle/font.h"

namespace netdmd {
namespace idle {

struct Color {
  std::uint8_t r;
  std::uint8_t g;
  std::uint8_t b;
};

constexpr bool operator==(Color a, Color b) {
  return a.r == b.r && a.g == b.g && a.b == b.b;
}
constexpr bool operator!=(Color a, Color b) { return !(a == b); }

constexpr Color kBlack{0, 0, 0};

enum class Align : std::uint8_t {
  Left,    // the text starts at x
  Center,  // the text is centred on x
  Right,   // the text ends in the column left of x
};

class Canvas {
 public:
  // Draws into frame, which must outlive the canvas. The canvas itself is a
  // few words and is fine on the stack.
  explicit Canvas(Frame& frame);

  // Limit drawing to this rectangle, intersected with the frame. An empty or
  // negative size stops all drawing.
  void setClip(int x, int y, int w, int h);
  void resetClip();

  // Fills the clip rectangle.
  void clear(Color c = kBlack);

  void pixel(int x, int y, Color c);
  void hline(int x, int y, int w, Color c);
  void vline(int x, int y, int h, Color c);
  void fillRect(int x, int y, int w, int h, Color c);
  // One-pixel outline whose outer size is w by h.
  void rect(int x, int y, int w, int h, Color c);

  // Draws s with the top-left corner of its first glyph at (x, y). Only set
  // pixels are written: the background shows through. Returns the x just
  // right of the last glyph, which is x + textWidth(font, s).
  int text(int x, int y, const char* s, const Font& font, Color c);
  // As text(), with x as the anchor that align describes. Returns the x just
  // right of the last glyph.
  int textAligned(int x, int y, Align align, const char* s, const Font& font,
                  Color c);

 private:
  void glyph(int x, int y, const Font& font, int index, Color c);

  Frame& frame_;
  // Clip rectangle, half-open: x0 <= x < x1, y0 <= y < y1.
  int x0_;
  int y0_;
  int x1_;
  int y1_;
};

}  // namespace idle
}  // namespace netdmd
