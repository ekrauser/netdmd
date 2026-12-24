// The bench test pictures.
#include <unity.h>

#include <cstdint>
#include <cstring>

#include "hub75/patterns.h"
#include "netdmd/frame.h"

using namespace netdmd;
using namespace netdmd::hub75;

namespace {

Frame f, g;

bool is(const Frame& fr, int x, int y, int r, int gr, int b) {
  const std::uint8_t* p = fr.px(x, y);
  return p[0] == r && p[1] == gr && p[2] == b;
}

int countLit(const Frame& fr) {
  int n = 0;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const std::uint8_t* p = fr.px(x, y);
      if (p[0] || p[1] || p[2]) ++n;
    }
  }
  return n;
}

void test_names_steps_and_times() {
  for (int i = 0; i < kPatternCount; ++i) {
    const Pattern p = static_cast<Pattern>(i);
    TEST_ASSERT_NOT_NULL(patternName(p));
    TEST_ASSERT_TRUE(std::strlen(patternName(p)) > 1);
    TEST_ASSERT_TRUE(patternSteps(p) >= 1);
    TEST_ASSERT_TRUE(patternStepMs(p) >= 20);
  }
}

void test_steps_wrap() {
  for (int i = 0; i < kPatternCount; ++i) {
    const Pattern p = static_cast<Pattern>(i);
    const int steps = patternSteps(p);
    drawPattern(f, p, 1);
    drawPattern(g, p, 1 + steps);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f.rgb, g.rgb, kFrameBytes);
    drawPattern(g, p, 1 - steps);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f.rgb, g.rgb, kFrameBytes);
  }
}

void test_solids() {
  const Pattern solids[4] = {Pattern::SolidRed, Pattern::SolidGreen,
                             Pattern::SolidBlue, Pattern::SolidWhite};
  for (int i = 0; i < 4; ++i) {
    TEST_ASSERT_EQUAL_INT(kSolidLevelCount, patternSteps(solids[i]));
    for (int s = 0; s < kSolidLevelCount; ++s) {
      const int v = kSolidLevels[s];
      drawPattern(f, solids[i], s);
      for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
          TEST_ASSERT_TRUE(is(f, x, y, (i == 0 || i == 3) ? v : 0,
                              (i == 1 || i == 3) ? v : 0,
                              (i == 2 || i == 3) ? v : 0));
        }
      }
    }
  }
  TEST_ASSERT_EQUAL_UINT8(255, kSolidLevels[0]);  // full first
}

void test_ramps() {
  drawPattern(f, Pattern::Ramps, 0);
  for (int y = 0; y < kHeight; ++y) {
    const int band = y / 8;
    for (int x = 0; x < kWidth; ++x) {
      const std::uint8_t* p = f.px(x, y);
      const int v = x * 2;
      TEST_ASSERT_EQUAL_UINT8((band == 0 || band == 3) ? v : 0, p[0]);
      TEST_ASSERT_EQUAL_UINT8((band == 1 || band == 3) ? v : 0, p[1]);
      TEST_ASSERT_EQUAL_UINT8((band == 2 || band == 3) ? v : 0, p[2]);
    }
  }
  TEST_ASSERT_TRUE(is(f, 0, 0, 0, 0, 0));        // dark at the left
  TEST_ASSERT_TRUE(is(f, 127, 0, 254, 0, 0));    // bright at the right
}

void test_checkerboard() {
  drawPattern(f, Pattern::Checkerboard, 0);
  drawPattern(g, Pattern::Checkerboard, 1);
  TEST_ASSERT_TRUE(is(f, 0, 0, 255, 255, 255));
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const bool on = ((x + y) & 1) == 0;
      TEST_ASSERT_TRUE(is(f, x, y, on ? 255 : 0, on ? 255 : 0, on ? 255 : 0));
      // Step 1 is the inverse.
      TEST_ASSERT_TRUE(is(g, x, y, on ? 0 : 255, on ? 0 : 255, on ? 0 : 255));
    }
  }
}

void test_walking_row_and_column() {
  TEST_ASSERT_EQUAL_INT(kHeight, patternSteps(Pattern::WalkingRow));
  TEST_ASSERT_EQUAL_INT(kWidth, patternSteps(Pattern::WalkingColumn));
  for (int s = 0; s < kHeight; ++s) {
    drawPattern(f, Pattern::WalkingRow, s);
    TEST_ASSERT_EQUAL_INT(kWidth, countLit(f));
    for (int x = 0; x < kWidth; ++x) {
      TEST_ASSERT_TRUE(is(f, x, s, 255, 255, 255));
    }
  }
  for (int s = 0; s < kWidth; ++s) {
    drawPattern(f, Pattern::WalkingColumn, s);
    TEST_ASSERT_EQUAL_INT(kHeight, countLit(f));
    for (int y = 0; y < kHeight; ++y) {
      TEST_ASSERT_TRUE(is(f, s, y, 255, 255, 255));
    }
  }
}

void test_order_pattern() {
  drawPattern(f, Pattern::Order, 0);
  // Every pixel is the band's pure colour or the white of a letter.
  int white[3] = {0, 0, 0};
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const int band = x < 42 ? 0 : (x < 85 ? 1 : 2);
      if (is(f, x, y, 255, 255, 255)) {
        ++white[band];
      } else {
        TEST_ASSERT_TRUE(is(f, x, y, band == 0 ? 255 : 0, band == 1 ? 255 : 0,
                            band == 2 ? 255 : 0));
      }
    }
  }
  // A letter in each band.
  TEST_ASSERT_TRUE(white[0] > 100 && white[1] > 100 && white[2] > 100);
  // Three different letters: the white shapes, each taken relative to the
  // 15 x 21 box centred in its band, differ pairwise.
  const int box_left[3] = {(42 - 15) / 2, 42 + (43 - 15) / 2, 85 + (43 - 15) / 2};
  const int box_top = (32 - 21) / 2;
  int differ[3] = {0, 0, 0};  // R-G, G-B, R-B
  for (int y = 0; y < 21; ++y) {
    for (int x = 0; x < 15; ++x) {
      const bool r = is(f, box_left[0] + x, box_top + y, 255, 255, 255);
      const bool gg = is(f, box_left[1] + x, box_top + y, 255, 255, 255);
      const bool b = is(f, box_left[2] + x, box_top + y, 255, 255, 255);
      if (r != gg) ++differ[0];
      if (gg != b) ++differ[1];
      if (r != b) ++differ[2];
    }
  }
  TEST_ASSERT_TRUE(differ[0] > 0 && differ[1] > 0 && differ[2] > 0);
  // All of each letter is inside its box.
  int inside[3] = {0, 0, 0};
  for (int band = 0; band < 3; ++band) {
    for (int y = 0; y < 21; ++y) {
      for (int x = 0; x < 15; ++x) {
        if (is(f, box_left[band] + x, box_top + y, 255, 255, 255)) ++inside[band];
      }
    }
    TEST_ASSERT_EQUAL_INT(white[band], inside[band]);
  }
  // Band edges and corners are colour, not letter.
  TEST_ASSERT_TRUE(is(f, 0, 0, 255, 0, 0));
  TEST_ASSERT_TRUE(is(f, 41, 31, 255, 0, 0));
  TEST_ASSERT_TRUE(is(f, 42, 0, 0, 255, 0));
  TEST_ASSERT_TRUE(is(f, 84, 31, 0, 255, 0));
  TEST_ASSERT_TRUE(is(f, 85, 0, 0, 0, 255));
  TEST_ASSERT_TRUE(is(f, 127, 31, 0, 0, 255));
  // The R is not left-right symmetric: its top left is lit, its top right is
  // not. A mirrored panel shows.
  const int left = (42 - 15) / 2;
  const int top = (32 - 21) / 2;
  TEST_ASSERT_TRUE(is(f, left, top, 255, 255, 255));
  TEST_ASSERT_TRUE(is(f, left + 14, top, 255, 0, 0));
}

void test_outline_pattern() {
  drawPattern(f, Pattern::Outline, 0);
  // Border complete.
  for (int x = 0; x < kWidth; ++x) {
    TEST_ASSERT_TRUE(is(f, x, 0, 255, 255, 255));
    TEST_ASSERT_TRUE(is(f, x, kHeight - 1, 255, 255, 255));
  }
  for (int y = 0; y < kHeight; ++y) {
    TEST_ASSERT_TRUE(is(f, 0, y, 255, 255, 255));
    TEST_ASSERT_TRUE(is(f, kWidth - 1, y, 255, 255, 255));
  }
  // Seam between the two panels: green on the first, blue on the second.
  TEST_ASSERT_TRUE(is(f, 63, 5, 0, 255, 0));
  TEST_ASSERT_TRUE(is(f, 64, 5, 0, 0, 255));
  // Seam between the upper and lower halves.
  TEST_ASSERT_TRUE(is(f, 20, 15, 0, 255, 0));
  TEST_ASSERT_TRUE(is(f, 20, 16, 0, 0, 255));
  // Corner mark: top left only.
  TEST_ASSERT_TRUE(is(f, 1, 1, 255, 0, 0));
  TEST_ASSERT_TRUE(is(f, 7, 1, 255, 0, 0));
  TEST_ASSERT_TRUE(is(f, 1, 7, 255, 0, 0));
  TEST_ASSERT_TRUE(is(f, 8, 1, 0, 0, 0));
  TEST_ASSERT_TRUE(is(f, 126, 1, 0, 0, 0));
  TEST_ASSERT_TRUE(is(f, 1, 30, 0, 0, 0));
  TEST_ASSERT_TRUE(is(f, 126, 30, 0, 0, 0));
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_names_steps_and_times);
  RUN_TEST(test_steps_wrap);
  RUN_TEST(test_solids);
  RUN_TEST(test_ramps);
  RUN_TEST(test_checkerboard);
  RUN_TEST(test_walking_row_and_column);
  RUN_TEST(test_order_pattern);
  RUN_TEST(test_outline_pattern);
  return UNITY_END();
}
