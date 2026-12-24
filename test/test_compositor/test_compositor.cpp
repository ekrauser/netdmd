#include <unity.h>

#include "netdmd/compositor.h"

using netdmd::Compositor;
using netdmd::Frame;
using netdmd::Source;

static Frame a, b, c, out;

void setUp() {
  a.fill(1, 1, 1);
  b.fill(2, 2, 2);
  c.fill(3, 3, 3);
  out.fill(99, 99, 99);
}
void tearDown() {}

static void test_black_when_nothing_live() {
  Compositor comp;
  TEST_ASSERT_TRUE(comp.poll(0, out));
  TEST_ASSERT_EQUAL_UINT8(0, out.rgb[0]);
  TEST_ASSERT_TRUE(comp.showingBlack());
  TEST_ASSERT_FALSE(comp.poll(1, out));
}

static void test_priority_pinball_over_stream_over_idle() {
  Compositor comp;
  comp.submit(Source::Idle, a, 0);
  TEST_ASSERT_TRUE(comp.poll(0, out));
  TEST_ASSERT_EQUAL_UINT8(1, out.rgb[0]);

  comp.submit(Source::Stream, b, 10);
  TEST_ASSERT_TRUE(comp.poll(10, out));
  TEST_ASSERT_EQUAL_UINT8(2, out.rgb[0]);

  comp.submit(Source::Pinball, c, 20);
  TEST_ASSERT_TRUE(comp.poll(20, out));
  TEST_ASSERT_EQUAL_UINT8(3, out.rgb[0]);
  TEST_ASSERT_TRUE(comp.shown() == Source::Pinball);

  // A lower-priority frame does not take the display back.
  comp.submit(Source::Stream, b, 30);
  TEST_ASSERT_FALSE(comp.poll(30, out));
  TEST_ASSERT_EQUAL_UINT8(3, out.rgb[0]);
}

static void test_draw_in_place() {
  Compositor comp;
  // Drawing alone shows nothing.
  comp.drawInto(Source::Idle) = a;
  TEST_ASSERT_TRUE(comp.poll(0, out));
  TEST_ASSERT_TRUE(comp.showingBlack());
  comp.submitDrawn(Source::Idle, 10);
  TEST_ASSERT_TRUE(comp.poll(10, out));
  TEST_ASSERT_EQUAL_UINT8(1, out.rgb[0]);
  TEST_ASSERT_FALSE(comp.poll(11, out));
  // Behind a stream it does not reach the display, and it is there after.
  comp.submit(Source::Stream, b, 20);
  TEST_ASSERT_TRUE(comp.poll(20, out));
  comp.drawInto(Source::Idle) = c;
  comp.submitDrawn(Source::Idle, 30);
  TEST_ASSERT_FALSE(comp.poll(30, out));
  TEST_ASSERT_EQUAL_UINT8(2, out.rgb[0]);
  comp.release(Source::Stream, 40);
  TEST_ASSERT_TRUE(comp.poll(40, out));
  TEST_ASSERT_EQUAL_UINT8(3, out.rgb[0]);
}

static void test_no_change_no_copy() {
  Compositor comp;
  comp.submit(Source::Idle, a, 0);
  TEST_ASSERT_TRUE(comp.poll(0, out));
  out.fill(99, 99, 99);
  TEST_ASSERT_FALSE(comp.poll(5, out));
  TEST_ASSERT_EQUAL_UINT8(99, out.rgb[0]);
}

static void test_timeout_falls_back() {
  Compositor::Config cfg;
  cfg.stream_timeout_ms = 100;
  cfg.pinball_timeout_ms = 50;
  Compositor comp(cfg);
  comp.submit(Source::Idle, a, 0);
  comp.submit(Source::Stream, b, 0);
  comp.submit(Source::Pinball, c, 0);
  TEST_ASSERT_TRUE(comp.poll(0, out));
  TEST_ASSERT_EQUAL_UINT8(3, out.rgb[0]);

  TEST_ASSERT_TRUE(comp.poll(50, out));  // pinball timed out
  TEST_ASSERT_EQUAL_UINT8(2, out.rgb[0]);

  TEST_ASSERT_TRUE(comp.poll(100, out));  // stream timed out
  TEST_ASSERT_EQUAL_UINT8(1, out.rgb[0]);

  TEST_ASSERT_FALSE(comp.poll(100000, out));  // idle never times out
}

static void test_release_is_immediate() {
  Compositor comp;
  comp.submit(Source::Idle, a, 0);
  comp.submit(Source::Pinball, c, 0);
  TEST_ASSERT_TRUE(comp.poll(0, out));
  comp.release(Source::Pinball, 1);
  TEST_ASSERT_TRUE(comp.poll(1, out));
  TEST_ASSERT_EQUAL_UINT8(1, out.rgb[0]);
}

static void test_clock_wrap() {
  Compositor::Config cfg;
  cfg.stream_timeout_ms = 100;
  Compositor comp(cfg);
  const std::uint32_t near_wrap = 0xFFFFFFF0u;
  comp.submit(Source::Stream, b, near_wrap);
  TEST_ASSERT_TRUE(comp.live(Source::Stream, near_wrap + 0x20u));  // wrapped
  TEST_ASSERT_FALSE(comp.live(Source::Stream, near_wrap + 100u));
}

// A source that timed out stays gone until it sends again, even when the
// millisecond counter wraps (every 49.7 days) and comes back round to the
// time of its last frame.
static void test_timed_out_source_stays_gone_across_wrap() {
  Compositor::Config cfg;
  cfg.stream_timeout_ms = 100;
  cfg.pinball_timeout_ms = 100;
  Compositor comp(cfg);
  comp.submit(Source::Idle, a, 0);
  comp.submit(Source::Stream, b, 1000);
  comp.submit(Source::Pinball, c, 1000);
  TEST_ASSERT_TRUE(comp.poll(1000, out));
  TEST_ASSERT_EQUAL_UINT8(3, out.rgb[0]);
  TEST_ASSERT_TRUE(comp.poll(1100, out));  // both timed out
  TEST_ASSERT_EQUAL_UINT8(1, out.rgb[0]);
  TEST_ASSERT_TRUE(comp.shown() == Source::Idle);

  // The counter runs on, wraps, and reaches 1000 again.
  TEST_ASSERT_FALSE(comp.poll(0x80000000u, out));
  TEST_ASSERT_FALSE(comp.poll(0xFFFFFFFFu, out));
  TEST_ASSERT_FALSE(comp.poll(999, out));
  TEST_ASSERT_FALSE(comp.poll(1000, out));
  TEST_ASSERT_FALSE(comp.poll(1050, out));
  TEST_ASSERT_FALSE(comp.live(Source::Stream, 1050));
  TEST_ASSERT_FALSE(comp.live(Source::Pinball, 1050));
  TEST_ASSERT_TRUE(comp.shown() == Source::Idle);
  TEST_ASSERT_EQUAL_UINT8(1, out.rgb[0]);

  // A new frame makes the source live again.
  comp.submit(Source::Stream, b, 1060);
  TEST_ASSERT_TRUE(comp.poll(1060, out));
  TEST_ASSERT_EQUAL_UINT8(2, out.rgb[0]);
}

// pollFrame() picks as poll() does and hands out the frame itself.
static void test_poll_frame_without_copy() {
  Compositor comp;
  bool changed = false;
  TEST_ASSERT_NULL(comp.pollFrame(0, changed));  // nothing live: black
  TEST_ASSERT_TRUE(changed);
  TEST_ASSERT_NULL(comp.pollFrame(1, changed));
  TEST_ASSERT_FALSE(changed);

  comp.submit(Source::Idle, a, 2);
  const Frame* f = comp.pollFrame(2, changed);
  TEST_ASSERT_NOT_NULL(f);
  TEST_ASSERT_TRUE(changed);
  TEST_ASSERT_EQUAL_UINT8(1, f->rgb[0]);

  comp.submit(Source::Pinball, c, 3);
  f = comp.pollFrame(3, changed);
  TEST_ASSERT_TRUE(changed);
  TEST_ASSERT_EQUAL_UINT8(3, f->rgb[0]);
  f = comp.pollFrame(4, changed);  // still the frame, no update needed
  TEST_ASSERT_FALSE(changed);
  TEST_ASSERT_EQUAL_UINT8(3, f->rgb[0]);

  comp.release(Source::Pinball, 5);
  f = comp.pollFrame(5, changed);
  TEST_ASSERT_TRUE(changed);
  TEST_ASSERT_EQUAL_UINT8(1, f->rgb[0]);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_black_when_nothing_live);
  RUN_TEST(test_priority_pinball_over_stream_over_idle);
  RUN_TEST(test_draw_in_place);
  RUN_TEST(test_no_change_no_copy);
  RUN_TEST(test_timeout_falls_back);
  RUN_TEST(test_release_is_immediate);
  RUN_TEST(test_clock_wrap);
  RUN_TEST(test_timed_out_source_stays_gone_across_wrap);
  RUN_TEST(test_poll_frame_without_copy);
  return UNITY_END();
}
