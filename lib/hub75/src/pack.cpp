#include "hub75/pack.h"

#include <cmath>

namespace netdmd {
namespace hub75 {

namespace {

int clampDepth(int depth) {
  if (depth < 1) return 1;
  if (depth > kMaxBitDepth) return kMaxBitDepth;
  return depth;
}

// Lead-in and trailer of one line whose pixel bytes are already written.
// line points at byte 1 (pixel 0, clock low).
inline void finishLine(std::uint8_t* line) {
  line[-1] = line[0];
  line[2 * kWidth] = 0;
}

}  // namespace

void buildPackTables(PackTables& tables, int depth, float gamma) {
  depth = clampDepth(depth);
  tables.depth = depth;
  const float top = static_cast<float>((1u << depth) - 1u);
  for (int v = 0; v < 256; ++v) {
    const float x = static_cast<float>(v) / 255.0f;
    float y = std::pow(x, gamma) * top + 0.5f;
    if (y < 0.0f) y = 0.0f;
    if (y > top) y = top;
    tables.gamma[v] = static_cast<std::uint16_t>(y);
  }
  // The ends are exact whatever the rounding of pow() does.
  tables.gamma[0] = 0;
  tables.gamma[255] = static_cast<std::uint16_t>((1u << depth) - 1u);

  const int words = (kMaxBitDepth + 3) / 4;
  for (int w = 0; w < words; ++w) {
    for (int v = 0; v < 256; ++v) {
      std::uint32_t s = 0;
      for (int j = 0; j < 4; ++j) {
        const int bit = 4 * w + j;
        if (bit < depth && ((tables.gamma[v] >> bit) & 1u)) {
          s |= 1u << (8 * j);
        }
      }
      tables.spread[w][v] = s;
    }
  }
}

namespace {

// Size-optimised builds (the firmware is one) would otherwise call this once
// per pixel pair.
#if defined(__GNUC__)
#define HUB75_ALWAYS_INLINE inline __attribute__((always_inline))
#else
#define HUB75_ALWAYS_INLINE inline
#endif

// The six data lines of one pixel pair for four bit planes: byte j of the
// result is the port byte (clock low) for plane 4w + j.
HUB75_ALWAYS_INLINE std::uint32_t pairBits(const std::uint32_t* spread,
                              const std::uint8_t* u, const std::uint8_t* l,
                              unsigned ro, unsigned go, unsigned bo) {
  return spread[u[ro]] | (spread[u[go]] << 1) | (spread[u[bo]] << 2) |
         (spread[l[ro]] << 3) | (spread[l[go]] << 4) | (spread[l[bo]] << 5);
}

// Four bit planes of one row address in one pass. Their lines lie one after
// the other, so one pointer reaches all four. p points at byte 1 of the
// first. This is where show() spends its time.
void packFour(const std::uint32_t* spread, const std::uint8_t* u,
              const std::uint8_t* l, int step, ChannelMap map,
              std::uint8_t* p) {
  const unsigned ro = map.r_line;
  const unsigned go = map.g_line;
  const unsigned bo = map.b_line;
  const std::uint8_t* const end = p + 2 * kWidth;
  for (; p != end; p += 2, u += step, l += step) {
    std::uint32_t bits = pairBits(spread, u, l, ro, go, bo);
    p[0] = static_cast<std::uint8_t>(bits);
    p[1] = static_cast<std::uint8_t>(bits | kClockBit);
    bits >>= 8;
    p[kLineBytes] = static_cast<std::uint8_t>(bits);
    p[kLineBytes + 1] = static_cast<std::uint8_t>(bits | kClockBit);
    bits >>= 8;
    p[2 * kLineBytes] = static_cast<std::uint8_t>(bits);
    p[2 * kLineBytes + 1] = static_cast<std::uint8_t>(bits | kClockBit);
    bits >>= 8;
    p[3 * kLineBytes] = static_cast<std::uint8_t>(bits);
    p[3 * kLineBytes + 1] = static_cast<std::uint8_t>(bits | kClockBit);
  }
}

// The same for the one to three planes left over when the depth is not a
// multiple of four.
void packSome(const std::uint32_t* spread, const std::uint8_t* u,
              const std::uint8_t* l, int step, ChannelMap map,
              std::uint8_t* p, int planes) {
  const std::uint8_t* const end = p + 2 * kWidth;
  for (; p != end; p += 2, u += step, l += step) {
    std::uint32_t bits =
        pairBits(spread, u, l, map.r_line, map.g_line, map.b_line);
    std::uint8_t* q = p;
    for (int j = 0; j < planes; ++j, q += kLineBytes, bits >>= 8) {
      q[0] = static_cast<std::uint8_t>(bits);
      q[1] = static_cast<std::uint8_t>(bits | kClockBit);
    }
  }
}

}  // namespace

void packFrame(const Frame& frame, const PackTables& tables,
               const PackOptions& options, std::uint8_t* out) {
  const ChannelMap map = channelMap(options.order);
  const int depth = tables.depth;
  const int step = options.flip_x ? -3 : 3;
  const int first_x = options.flip_x ? kWidth - 1 : 0;

  for (int pair = 0; pair < kRowPairs; ++pair) {
    // Frame rows shown by the upper-half and lower-half lines of this address.
    const int y_upper = options.flip_y ? kHeight - 1 - pair : pair;
    const int y_lower =
        options.flip_y ? kHeight - 1 - (pair + kRowPairs) : pair + kRowPairs;
    const std::uint8_t* const upper = frame.px(first_x, y_upper);
    const std::uint8_t* const lower = frame.px(first_x, y_lower);
    std::uint8_t* const pair_out = out + lineOffset(depth, pair, 0);

    for (int first = 0; first < depth; first += 4) {
      std::uint8_t* const p = pair_out + first * kLineBytes + 1;
      const std::uint32_t* const spread = tables.spread[first / 4];
      const int planes = depth - first < 4 ? depth - first : 4;
      if (planes == 4) {
        packFour(spread, upper, lower, step, map, p);
      } else {
        packSome(spread, upper, lower, step, map, p, planes);
      }
      for (int j = 0; j < planes; ++j) finishLine(p + j * kLineBytes);
    }
  }
}

void packBlack(int depth, std::uint8_t* out) {
  depth = clampDepth(depth);
  const int lines = kRowPairs * depth;
  for (int n = 0; n < lines; ++n) {
    std::uint8_t* line = out + static_cast<std::size_t>(n) * kLineBytes + 1;
    for (int x = 0; x < kWidth; ++x) {
      line[2 * x] = 0;
      line[2 * x + 1] = kClockBit;
    }
    finishLine(line);
  }
}

}  // namespace hub75
}  // namespace netdmd
