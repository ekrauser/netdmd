#include <unity.h>

#include "netdmd/frame.h"

using netdmd::Frame;

static Frame f;

void setUp() {}
void tearDown() {}

static void test_dimensions() {
  TEST_ASSERT_EQUAL(128, netdmd::kWidth);
  TEST_ASSERT_EQUAL(32, netdmd::kHeight);
  TEST_ASSERT_EQUAL(12288, static_cast<int>(netdmd::kFrameBytes));
  TEST_ASSERT_EQUAL(12288, static_cast<int>(sizeof(Frame)));
}

static void test_set_is_row_major_rgb() {
  f.clear();
  f.set(1, 0, 10, 20, 30);
  TEST_ASSERT_EQUAL_UINT8(10, f.rgb[3]);
  TEST_ASSERT_EQUAL_UINT8(20, f.rgb[4]);
  TEST_ASSERT_EQUAL_UINT8(30, f.rgb[5]);
  f.set(0, 1, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT8(1, f.rgb[128 * 3]);
  f.set(127, 31, 7, 8, 9);
  TEST_ASSERT_EQUAL_UINT8(9, f.rgb[netdmd::kFrameBytes - 1]);
}

static void test_set_clips() {
  f.clear();
  f.set(-1, 0, 255, 255, 255);
  f.set(128, 0, 255, 255, 255);
  f.set(0, 32, 255, 255, 255);
  for (std::size_t i = 0; i < netdmd::kFrameBytes; ++i) {
    TEST_ASSERT_EQUAL_UINT8(0, f.rgb[i]);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_dimensions);
  RUN_TEST(test_set_is_row_major_rgb);
  RUN_TEST(test_set_clips);
  return UNITY_END();
}
