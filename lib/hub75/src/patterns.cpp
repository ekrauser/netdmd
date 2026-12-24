#include "hub75/patterns.h"

namespace netdmd {
namespace hub75 {

namespace {

// 5x7 letters, one byte per row, bit 4 is the left column.
constexpr std::uint8_t kGlyphR[7] = {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
constexpr std::uint8_t kGlyphG[7] = {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F};
constexpr std::uint8_t kGlyphB[7] = {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};

constexpr int kGlyphScale = 3;  // 15 x 21 pixels on the panel

int wrap(int step, int count) {
  const int m = step % count;
  return m < 0 ? m + count : m;
}

void drawGlyph(Frame& frame, const std::uint8_t* glyph, int left, int top) {
  for (int gy = 0; gy < 7; ++gy) {
    for (int gx = 0; gx < 5; ++gx) {
      if (!((glyph[gy] >> (4 - gx)) & 1u)) continue;
      for (int dy = 0; dy < kGlyphScale; ++dy) {
        for (int dx = 0; dx < kGlyphScale; ++dx) {
          frame.set(left + gx * kGlyphScale + dx, top + gy * kGlyphScale + dy,
                    255, 255, 255);
        }
      }
    }
  }
}

void drawRamps(Frame& frame) {
  for (int y = 0; y < kHeight; ++y) {
    const int band = y / 8;  // 0 red, 1 green, 2 blue, 3 white
    for (int x = 0; x < kWidth; ++x) {
      const std::uint8_t v = static_cast<std::uint8_t>(x * 2);
      frame.set(x, y, (band == 0 || band == 3) ? v : 0,
                (band == 1 || band == 3) ? v : 0,
                (band == 2 || band == 3) ? v : 0);
    }
  }
}

void drawOrder(Frame& frame) {
  // Three bands of 42, 43 and 43 columns.
  constexpr int kEdge1 = 42;
  constexpr int kEdge2 = 85;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      frame.set(x, y, x < kEdge1 ? 255 : 0, (x >= kEdge1 && x < kEdge2) ? 255 : 0,
                x >= kEdge2 ? 255 : 0);
    }
  }
  const int glyph_w = 5 * kGlyphScale;
  const int top = (kHeight - 7 * kGlyphScale) / 2;
  drawGlyph(frame, kGlyphR, (kEdge1 - glyph_w) / 2, top);
  drawGlyph(frame, kGlyphG, kEdge1 + (kEdge2 - kEdge1 - glyph_w) / 2, top);
  drawGlyph(frame, kGlyphB, kEdge2 + (kWidth - kEdge2 - glyph_w) / 2, top);
}

void drawOutline(Frame& frame) {
  frame.clear();
  // The seams: last column of the first panel green, first of the second
  // blue; last row of the upper half green, first of the lower half blue.
  for (int y = 0; y < kHeight; ++y) {
    frame.set(kWidth / 2 - 1, y, 0, 255, 0);
    frame.set(kWidth / 2, y, 0, 0, 255);
  }
  for (int x = 0; x < kWidth; ++x) {
    frame.set(x, kHeight / 2 - 1, 0, 255, 0);
    frame.set(x, kHeight / 2, 0, 0, 255);
  }
  // White border, drawn last so the corners and edges are whole.
  for (int x = 0; x < kWidth; ++x) {
    frame.set(x, 0, 255, 255, 255);
    frame.set(x, kHeight - 1, 255, 255, 255);
  }
  for (int y = 0; y < kHeight; ++y) {
    frame.set(0, y, 255, 255, 255);
    frame.set(kWidth - 1, y, 255, 255, 255);
  }
  // Red triangle in the top left corner: which way up, which way round.
  for (int y = 1; y < 8; ++y) {
    for (int x = 1; x < 9 - y; ++x) frame.set(x, y, 255, 0, 0);
  }
}

}  // namespace

const char* patternName(Pattern pattern) {
  switch (pattern) {
    case Pattern::SolidRed: return "solid red";
    case Pattern::SolidGreen: return "solid green";
    case Pattern::SolidBlue: return "solid blue";
    case Pattern::SolidWhite: return "solid white";
    case Pattern::Ramps: return "ramps";
    case Pattern::Checkerboard: return "checkerboard";
    case Pattern::WalkingRow: return "walking row";
    case Pattern::WalkingColumn: return "walking column";
    case Pattern::Order: return "order";
    case Pattern::Outline: return "outline";
  }
  return "?";
}

int patternSteps(Pattern pattern) {
  switch (pattern) {
    case Pattern::SolidRed:
    case Pattern::SolidGreen:
    case Pattern::SolidBlue:
    case Pattern::SolidWhite:
      return kSolidLevelCount;
    case Pattern::Checkerboard: return 2;
    case Pattern::WalkingRow: return kHeight;
    case Pattern::WalkingColumn: return kWidth;
    case Pattern::Ramps:
    case Pattern::Order:
    case Pattern::Outline:
      return 1;
  }
  return 1;
}

std::uint32_t patternStepMs(Pattern pattern) {
  switch (pattern) {
    case Pattern::WalkingRow: return 150;
    case Pattern::WalkingColumn: return 40;
    case Pattern::Checkerboard: return 2500;
    case Pattern::Ramps:
    case Pattern::Order:
    case Pattern::Outline:
      return 6000;
    default: return 1500;
  }
}

void drawPattern(Frame& frame, Pattern pattern, int step) {
  const int s = wrap(step, patternSteps(pattern));
  switch (pattern) {
    case Pattern::SolidRed: frame.fill(kSolidLevels[s], 0, 0); break;
    case Pattern::SolidGreen: frame.fill(0, kSolidLevels[s], 0); break;
    case Pattern::SolidBlue: frame.fill(0, 0, kSolidLevels[s]); break;
    case Pattern::SolidWhite:
      frame.fill(kSolidLevels[s], kSolidLevels[s], kSolidLevels[s]);
      break;
    case Pattern::Ramps: drawRamps(frame); break;
    case Pattern::Checkerboard:
      for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
          const std::uint8_t v = ((x + y + s) & 1) ? 0 : 255;
          frame.set(x, y, v, v, v);
        }
      }
      break;
    case Pattern::WalkingRow:
      frame.clear();
      for (int x = 0; x < kWidth; ++x) frame.set(x, s, 255, 255, 255);
      break;
    case Pattern::WalkingColumn:
      frame.clear();
      for (int y = 0; y < kHeight; ++y) frame.set(s, y, 255, 255, 255);
      break;
    case Pattern::Order: drawOrder(frame); break;
    case Pattern::Outline: drawOutline(frame); break;
  }
}

}  // namespace hub75
}  // namespace netdmd
