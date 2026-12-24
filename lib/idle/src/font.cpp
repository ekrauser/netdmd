#include "netdmd/idle/font.h"

namespace netdmd {
namespace idle {

int Font::glyphIndex(char c) const {
  // char is signed on the host and unsigned on the board.
  const unsigned code = static_cast<unsigned char>(c);
  if (code >= first && code < static_cast<unsigned>(first) + count) {
    return static_cast<int>(code - first);
  }
  return missing == kNoGlyph ? -1 : missing;
}

int Font::glyphWidth(char c) const {
  const int index = glyphIndex(c);
  return index < 0 ? 0 : widths[index];
}

int textWidth(const Font& font, const char* s) {
  int width = 0;
  bool first = true;
  for (; *s != '\0'; ++s) {
    const int index = font.glyphIndex(*s);
    if (index < 0) continue;
    if (!first) width += font.spacing;
    first = false;
    width += font.widths[index];
  }
  return width;
}

}  // namespace idle
}  // namespace netdmd
