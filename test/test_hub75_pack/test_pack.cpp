// Gamma, colour order and frame packing. The packed bytes are checked by
// feeding them to a model of the panel's shift registers, the way the data
// port would see them, and comparing what the model ends up showing.
#include <unity.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "hub75/colour_order.h"
#include "hub75/pack.h"
#include "netdmd/frame.h"

using namespace netdmd;
using namespace netdmd::hub75;

namespace {

constexpr std::size_t kGuard = 64;
constexpr std::uint8_t kGuardByte = 0xA5;

Frame frame;
PackTables tables;
// Room for the deepest packed frame plus guard bytes on both sides.
std::uint8_t arena[kGuard + kRowPairs * kMaxBitDepth * kLineBytes + kGuard];
std::uint8_t arena2[kGuard + kRowPairs * kMaxBitDepth * kLineBytes + kGuard];

std::uint8_t* packed() { return arena + kGuard; }

// What the panel shows after a whole packed frame: per pixel and LED line
// (0 R, 1 G, 2 B as the connector names them) the sum of 2^bit over the bit
// planes in which that line was on.
std::uint16_t shown[kHeight][kWidth][3];

std::uint32_t rngState = 0x12345678u;
std::uint8_t rnd() {
  rngState = rngState * 1664525u + 1013904223u;
  return static_cast<std::uint8_t>(rngState >> 24);
}

void randomFrame(Frame& f) {
  for (std::size_t i = 0; i < kFrameBytes; ++i) f.rgb[i] = rnd();
}

// Clocks one line into a 128-stage shift register and checks the waveform on
// the way. out[n] is the data sampled on the n-th rising clock edge.
void clockLine(const std::uint8_t* line, std::uint8_t out[kWidth]) {
  int edges = 0;
  std::uint8_t prev = 0;  // the port idles low between lines
  for (int i = 0; i < kLineBytes; ++i) {
    const std::uint8_t cur = line[i];
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, cur & 0x80, "bit 7 must stay clear");
    const bool rising = (cur & kClockBit) && !(prev & kClockBit);
    if (cur & kClockBit) {
      // Data may only change while the clock is low: set-up before the
      // rising edge, and no change while it is high.
      TEST_ASSERT_EQUAL_UINT8_MESSAGE(prev & kDataMask, cur & kDataMask,
                                      "data changed with the clock high");
    }
    if (rising) {
      TEST_ASSERT_TRUE_MESSAGE(edges < kWidth, "more than 128 clock edges");
      out[edges++] = cur & kDataMask;
    }
    prev = cur;
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(kWidth, edges, "clock edges in a line");
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, prev, "line must end with the port low");
}

void decode(const std::uint8_t* buf, int depth) {
  std::memset(shown, 0, sizeof(shown));
  std::uint8_t px[kWidth];
  for (int pair = 0; pair < kRowPairs; ++pair) {
    for (int bit = 0; bit < depth; ++bit) {
      clockLine(buf + lineOffset(depth, pair, bit), px);
      for (int x = 0; x < kWidth; ++x) {
        for (int c = 0; c < 3; ++c) {
          if (px[x] & (1u << c)) {
            shown[pair][x][c] = static_cast<std::uint16_t>(
                shown[pair][x][c] + (1u << bit));
          }
          if (px[x] & (8u << c)) {
            shown[pair + kRowPairs][x][c] = static_cast<std::uint16_t>(
                shown[pair + kRowPairs][x][c] + (1u << bit));
          }
        }
      }
    }
  }
}

// The LED line that lights colour c (0 R, 1 G, 2 B) on a panel of this
// order, taken from the order's name: GRB means the R line lights green.
int lineForColour(ColourOrder order, int c) {
  const char* name = colourOrderName(order);
  const char want = "RGB"[c];
  for (int i = 0; i < 3; ++i) {
    if (name[i] == want) return i;
  }
  TEST_FAIL_MESSAGE("colour missing from order name");
  return 0;
}

void checkShown(const Frame& f, const PackOptions& opt) {
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const int fx = opt.flip_x ? kWidth - 1 - x : x;
      const int fy = opt.flip_y ? kHeight - 1 - y : y;
      const std::uint8_t* p = f.px(fx, fy);
      for (int c = 0; c < 3; ++c) {
        const int line = lineForColour(opt.order, c);
        if (tables.gamma[p[c]] != shown[y][x][line]) {
          char msg[96];
          snprintf(msg, sizeof(msg), "pixel %d,%d colour %d order %s", x, y, c,
                   colourOrderName(opt.order));
          TEST_ASSERT_EQUAL_UINT16_MESSAGE(tables.gamma[p[c]],
                                           shown[y][x][line], msg);
        }
      }
    }
  }
}

void checkGuards(const std::uint8_t* a, int depth) {
  for (std::size_t i = 0; i < kGuard; ++i) {
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(kGuardByte, a[i], "wrote before buffer");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(kGuardByte,
                                    a[kGuard + packedBytes(depth) + i],
                                    "wrote past buffer");
  }
}

void packAndCheck(int depth, float gamma, const PackOptions& opt) {
  buildPackTables(tables, depth, gamma);
  std::memset(arena, kGuardByte, sizeof(arena));
  packFrame(frame, tables, opt, packed());
  checkGuards(arena, depth);
  decode(packed(), depth);
  checkShown(frame, opt);
}

// ---- gamma -----------------------------------------------------------------

void test_gamma_ends_and_monotonic() {
  const float gammas[] = {1.0f, 1.8f, 2.2f, 2.8f};
  for (float g : gammas) {
    for (int depth = 1; depth <= kMaxBitDepth; ++depth) {
      buildPackTables(tables, depth, g);
      TEST_ASSERT_EQUAL_INT(depth, tables.depth);
      TEST_ASSERT_EQUAL_UINT16(0, tables.gamma[0]);
      TEST_ASSERT_EQUAL_UINT16((1u << depth) - 1u, tables.gamma[255]);
      for (int v = 1; v < 256; ++v) {
        TEST_ASSERT_TRUE(tables.gamma[v] >= tables.gamma[v - 1]);
      }
    }
  }
}

void test_gamma_one_is_a_straight_line() {
  buildPackTables(tables, 8, 1.0f);
  for (int v = 0; v < 256; ++v) TEST_ASSERT_EQUAL_UINT16(v, tables.gamma[v]);
  buildPackTables(tables, 6, 1.0f);
  for (int v = 0; v < 256; ++v) {
    TEST_ASSERT_UINT16_WITHIN(1, (v * 63 + 127) / 255, tables.gamma[v]);
  }
}

void test_gamma_follows_the_power_curve() {
  const int depths[] = {6, 8, 10, 12};
  for (int depth : depths) {
    buildPackTables(tables, depth, 2.2f);
    const double top = static_cast<double>((1u << depth) - 1u);
    for (int v = 0; v < 256; ++v) {
      const double want = std::pow(v / 255.0, 2.2) * top;
      const double got = static_cast<double>(tables.gamma[v]);
      // Rounded to nearest: never more than half a step off, plus the
      // difference between float and double pow().
      TEST_ASSERT_TRUE(got > want - 0.51 && got < want + 0.51);
    }
  }
  // Two values worked out by hand for 8 bits: (128/255)^2.2 * 255 = 55.98,
  // (64/255)^2.2 * 255 = 12.18.
  buildPackTables(tables, 8, 2.2f);
  TEST_ASSERT_EQUAL_UINT16(56, tables.gamma[128]);
  TEST_ASSERT_EQUAL_UINT16(12, tables.gamma[64]);
}

void test_depth_is_clamped() {
  buildPackTables(tables, 0, 2.2f);
  TEST_ASSERT_EQUAL_INT(1, tables.depth);
  buildPackTables(tables, 99, 2.2f);
  TEST_ASSERT_EQUAL_INT(kMaxBitDepth, tables.depth);
}

void test_spread_matches_gamma() {
  const int depths[] = {1, 5, 8, 12};
  for (int depth : depths) {
    buildPackTables(tables, depth, 2.2f);
    for (int v = 0; v < 256; ++v) {
      for (int bit = 0; bit < kMaxBitDepth; ++bit) {
        const std::uint32_t byte =
            (tables.spread[bit / 4][v] >> (8 * (bit % 4))) & 0xFFu;
        const std::uint32_t want =
            bit < depth ? ((tables.gamma[v] >> bit) & 1u) : 0u;
        TEST_ASSERT_EQUAL_UINT32(want, byte);
      }
    }
  }
}

// ---- colour order ----------------------------------------------------------

void test_colour_order_names_and_maps() {
  const char* want[kColourOrderCount] = {"RGB", "RBG", "GRB",
                                         "GBR", "BRG", "BGR"};
  bool seen[27] = {};
  for (int i = 0; i < kColourOrderCount; ++i) {
    const ColourOrder o = static_cast<ColourOrder>(i);
    TEST_ASSERT_EQUAL_STRING(want[i], colourOrderName(o));
    const ChannelMap m = channelMap(o);
    // A permutation of the three channels.
    TEST_ASSERT_TRUE(m.r_line < 3 && m.g_line < 3 && m.b_line < 3);
    TEST_ASSERT_TRUE(m.r_line != m.g_line && m.g_line != m.b_line &&
                     m.r_line != m.b_line);
    // The line named X in the order carries frame channel X.
    TEST_ASSERT_EQUAL_CHAR(want[i][0], "RGB"[m.r_line]);
    TEST_ASSERT_EQUAL_CHAR(want[i][1], "RGB"[m.g_line]);
    TEST_ASSERT_EQUAL_CHAR(want[i][2], "RGB"[m.b_line]);
    const int key = m.r_line * 9 + m.g_line * 3 + m.b_line;
    TEST_ASSERT_FALSE(seen[key]);  // all six are different
    seen[key] = true;
  }
  ColourOrder o = ColourOrder::RGB;
  for (int i = 0; i < kColourOrderCount; ++i) o = nextColourOrder(o);
  TEST_ASSERT_TRUE(o == ColourOrder::RGB);
}

void test_pure_colours_land_on_the_right_line() {
  buildPackTables(tables, 8, 1.0f);
  for (int i = 0; i < kColourOrderCount; ++i) {
    PackOptions opt;
    opt.order = static_cast<ColourOrder>(i);
    for (int c = 0; c < 3; ++c) {
      frame.clear();
      frame.px(5, 3)[c] = 255;    // upper half
      frame.px(77, 19)[c] = 255;  // lower half, same row address
      std::memset(arena, kGuardByte, sizeof(arena));
      packFrame(frame, tables, opt, packed());
      decode(packed(), 8);
      const int line = lineForColour(opt.order, c);
      for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
          for (int l = 0; l < 3; ++l) {
            const bool lit = (l == line) &&
                             ((x == 5 && y == 3) || (x == 77 && y == 19));
            TEST_ASSERT_EQUAL_UINT16(lit ? 255 : 0, shown[y][x][l]);
          }
        }
      }
    }
  }
}

// ---- line format -----------------------------------------------------------

void test_line_layout() {
  buildPackTables(tables, 8, 1.0f);
  frame.clear();
  frame.set(0, 0, 255, 0, 0);      // first pixel sent, upper half, R0
  frame.set(127, 16, 0, 0, 255);   // last pixel sent, lower half, B1
  packFrame(frame, tables, PackOptions(), packed());
  const std::uint8_t* line = packed() + lineOffset(8, 0, 7);
  TEST_ASSERT_EQUAL_HEX8(0x01, line[0]);              // lead-in: pixel 0, clock low
  TEST_ASSERT_EQUAL_HEX8(0x01, line[1]);              // pixel 0, clock low
  TEST_ASSERT_EQUAL_HEX8(0x01 | kClockBit, line[2]);  // pixel 0, clock high
  TEST_ASSERT_EQUAL_HEX8(0x00, line[3]);              // pixel 1, clock low
  TEST_ASSERT_EQUAL_HEX8(kClockBit, line[4]);
  TEST_ASSERT_EQUAL_HEX8(0x20, line[255]);            // pixel 127: B1
  TEST_ASSERT_EQUAL_HEX8(0x20 | kClockBit, line[256]);
  TEST_ASSERT_EQUAL_HEX8(0x00, line[257]);            // trailer
  TEST_ASSERT_EQUAL_INT(258, kLineBytes);
  TEST_ASSERT_EQUAL_UINT32(16u * 8u * 258u, packedBytes(8));
  TEST_ASSERT_EQUAL_UINT32(258u * (3u * 8u + 5u), lineOffset(8, 3, 5));
}

void test_rows_pair_up_sixteen_apart() {
  buildPackTables(tables, 4, 1.0f);
  frame.clear();
  frame.set(10, 9, 0, 255, 0);   // upper half: row address 9, G0
  frame.set(10, 25, 255, 0, 0);  // lower half: row address 9, R1
  packFrame(frame, tables, PackOptions(), packed());
  for (int pair = 0; pair < kRowPairs; ++pair) {
    for (int bit = 0; bit < 4; ++bit) {
      const std::uint8_t* line = packed() + lineOffset(4, pair, bit);
      const std::uint8_t want = pair == 9 ? 0x02 | 0x08 : 0x00;
      TEST_ASSERT_EQUAL_HEX8(want, line[1 + 2 * 10]);
      TEST_ASSERT_EQUAL_HEX8(0x00, line[1 + 2 * 11]);
    }
  }
}

// ---- whole frames ----------------------------------------------------------

void test_random_frame_default_depth() {
  randomFrame(frame);
  packAndCheck(8, 2.2f, PackOptions());
}

void test_random_frame_every_depth() {
  for (int depth = 1; depth <= kMaxBitDepth; ++depth) {
    randomFrame(frame);
    packAndCheck(depth, 2.2f, PackOptions());
  }
}

void test_random_frame_every_order_and_flip() {
  for (int i = 0; i < kColourOrderCount; ++i) {
    for (int flips = 0; flips < 4; ++flips) {
      PackOptions opt;
      opt.order = static_cast<ColourOrder>(i);
      opt.flip_x = (flips & 1) != 0;
      opt.flip_y = (flips & 2) != 0;
      randomFrame(frame);
      packAndCheck(8, 2.2f, opt);
    }
  }
}

void test_flips_move_a_corner_pixel() {
  buildPackTables(tables, 8, 1.0f);
  frame.clear();
  frame.set(0, 0, 255, 255, 255);
  const int want_x[4] = {0, kWidth - 1, 0, kWidth - 1};
  const int want_y[4] = {0, 0, kHeight - 1, kHeight - 1};
  for (int flips = 0; flips < 4; ++flips) {
    PackOptions opt;
    opt.flip_x = (flips & 1) != 0;
    opt.flip_y = (flips & 2) != 0;
    packFrame(frame, tables, opt, packed());
    decode(packed(), 8);
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        const bool lit = x == want_x[flips] && y == want_y[flips];
        TEST_ASSERT_EQUAL_UINT16(lit ? 255 : 0, shown[y][x][0]);
      }
    }
  }
}

void test_full_white_and_black() {
  buildPackTables(tables, 8, 2.2f);
  frame.fill(255, 255, 255);
  packFrame(frame, tables, PackOptions(), packed());
  for (int n = 0; n < kRowPairs * 8; ++n) {
    const std::uint8_t* line = packed() + static_cast<std::size_t>(n) * kLineBytes;
    for (int x = 0; x < kWidth; ++x) {
      TEST_ASSERT_EQUAL_HEX8(0x3F, line[1 + 2 * x]);
      TEST_ASSERT_EQUAL_HEX8(0x7F, line[2 + 2 * x]);
    }
  }
  frame.clear();
  packFrame(frame, tables, PackOptions(), packed());
  decode(packed(), 8);
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      for (int c = 0; c < 3; ++c) TEST_ASSERT_EQUAL_UINT16(0, shown[y][x][c]);
    }
  }
}

void test_pack_black_equals_a_packed_black_frame() {
  const int depths[] = {1, 6, 8, 12};
  for (int depth : depths) {
    buildPackTables(tables, depth, 2.2f);
    std::memset(arena, kGuardByte, sizeof(arena));
    std::memset(arena2, kGuardByte, sizeof(arena2));
    frame.clear();
    packFrame(frame, tables, PackOptions(), arena + kGuard);
    packBlack(depth, arena2 + kGuard);
    checkGuards(arena2, depth);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(arena + kGuard, arena2 + kGuard,
                                  packedBytes(depth));
  }
}

void test_repacking_leaves_nothing_behind() {
  buildPackTables(tables, 8, 2.2f);
  std::memset(arena, kGuardByte, sizeof(arena));
  std::memset(arena2, kGuardByte, sizeof(arena2));
  randomFrame(frame);
  packFrame(frame, tables, PackOptions(), arena + kGuard);
  frame.clear();
  packFrame(frame, tables, PackOptions(), arena + kGuard);
  packBlack(8, arena2 + kGuard);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(arena2 + kGuard, arena + kGuard,
                                packedBytes(8));
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_gamma_ends_and_monotonic);
  RUN_TEST(test_gamma_one_is_a_straight_line);
  RUN_TEST(test_gamma_follows_the_power_curve);
  RUN_TEST(test_depth_is_clamped);
  RUN_TEST(test_spread_matches_gamma);
  RUN_TEST(test_colour_order_names_and_maps);
  RUN_TEST(test_pure_colours_land_on_the_right_line);
  RUN_TEST(test_line_layout);
  RUN_TEST(test_rows_pair_up_sixteen_apart);
  RUN_TEST(test_random_frame_default_depth);
  RUN_TEST(test_random_frame_every_depth);
  RUN_TEST(test_random_frame_every_order_and_flip);
  RUN_TEST(test_flips_move_a_corner_pixel);
  RUN_TEST(test_full_white_and_black);
  RUN_TEST(test_pack_black_equals_a_packed_black_frame);
  RUN_TEST(test_repacking_leaves_nothing_behind);
  return UNITY_END();
}
