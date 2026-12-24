// The scan bookkeeping the interrupt handler runs: the order of the slots,
// the hand-over of a new frame, and that no frame ever mixes two pictures.
#include <unity.h>

#include <cstdint>
#include <cstring>

#include "hub75/pack.h"
#include "hub75/scan.h"
#include "netdmd/frame.h"

using namespace netdmd;
using namespace netdmd::hub75;

namespace {

constexpr int kDepth = 8;

Frame picture[3];
PackTables tables;
std::uint8_t buffers[2][kRowPairs * kDepth * kLineBytes];

std::uint32_t rngState = 0xC0FFEEu;
std::uint32_t rnd() {
  rngState = rngState * 1664525u + 1013904223u;
  return rngState >> 8;
}

void test_cursor_visits_every_slot_in_buffer_order() {
  const int depths[] = {1, 6, 8, 12};
  for (int depth : depths) {
    ScanCursor c;
    for (int frame = 0; frame < 2; ++frame) {
      for (int n = 0; n < kRowPairs * depth; ++n) {
        TEST_ASSERT_EQUAL_INT(n, c.lineIndex(depth));
        TEST_ASSERT_EQUAL_INT(n / depth, c.row);
        TEST_ASSERT_EQUAL_INT(n % depth, c.bit);
        const bool wrapped = c.advance(depth);
        TEST_ASSERT_EQUAL(n == kRowPairs * depth - 1, wrapped);
      }
      TEST_ASSERT_EQUAL_INT(0, c.lineIndex(depth));
    }
  }
}

void test_swap_hands_over_at_the_frame_start() {
  BufferSwap s;
  TEST_ASSERT_EQUAL_INT(0, s.scanning());
  TEST_ASSERT_FALSE(s.pending());
  TEST_ASSERT_EQUAL_INT(0, s.onFrameStart());  // nothing ready: keeps buffer 0

  const int a = s.beginPack();
  TEST_ASSERT_EQUAL_INT(1, a);
  TEST_ASSERT_EQUAL_INT(0, s.onFrameStart());  // still packing: keeps buffer 0
  s.commit(a);
  TEST_ASSERT_TRUE(s.pending());
  TEST_ASSERT_EQUAL_INT(0, s.scanning());      // not before the frame start
  TEST_ASSERT_EQUAL_INT(1, s.onFrameStart());
  TEST_ASSERT_FALSE(s.pending());
  TEST_ASSERT_EQUAL_UINT32(1, s.swaps());
  TEST_ASSERT_EQUAL_INT(1, s.onFrameStart());  // and stays there

  const int b = s.beginPack();
  TEST_ASSERT_EQUAL_INT(0, b);                 // the buffer the scan left
  s.commit(b);
  TEST_ASSERT_EQUAL_INT(0, s.onFrameStart());
  TEST_ASSERT_EQUAL_UINT32(2, s.swaps());
}

void test_newer_frame_withdraws_one_not_taken_yet() {
  BufferSwap s;
  const int a = s.beginPack();
  s.commit(a);
  // show() again before the scan reached a frame start: same buffer, and
  // the scan must not switch to it while it is being rewritten.
  const int b = s.beginPack();
  TEST_ASSERT_EQUAL_INT(a, b);
  TEST_ASSERT_FALSE(s.pending());
  TEST_ASSERT_EQUAL_INT(0, s.onFrameStart());
  TEST_ASSERT_EQUAL_UINT32(0, s.swaps());
  s.commit(b);
  TEST_ASSERT_EQUAL_INT(1, s.onFrameStart());
}

void test_frame_start_just_before_begin_pack() {
  // The interrupt takes the ready buffer, then the main side asks where to
  // pack: it must get the buffer the scan has just left.
  BufferSwap s;
  s.commit(s.beginPack());
  TEST_ASSERT_EQUAL_INT(1, s.onFrameStart());
  TEST_ASSERT_EQUAL_INT(0, s.beginPack());
}

void test_sequencer_is_one_line_ahead() {
  ScanSequencer seq(kDepth);
  TEST_ASSERT_EQUAL_INT(0, seq.sending().lineIndex(kDepth));
  TEST_ASSERT_EQUAL_UINT32(0, seq.sendingOffset());
  for (int n = 0; n < 3 * kRowPairs * kDepth; ++n) {
    const int slots = kRowPairs * kDepth;
    const ScanCursor shown = seq.lineDone();
    TEST_ASSERT_EQUAL_INT(n % slots, shown.lineIndex(kDepth));
    TEST_ASSERT_EQUAL_INT((n + 1) % slots, seq.sending().lineIndex(kDepth));
    TEST_ASSERT_EQUAL_UINT32(
        static_cast<std::uint32_t>((n + 1) % slots) * kLineBytes,
        seq.sendingOffset());
  }
}

// Runs the scan the way the engine does, with show() calls landing at random
// points, a random number of slots between the start and the end of packing.
// Each frame the panel shows is rebuilt from the lines that were latched and
// must be exactly one of the pictures, never a mix.
void test_no_frame_mixes_two_pictures() {
  buildPackTables(tables, kDepth, 2.2f);
  for (int i = 0; i < 3; ++i) {
    for (std::size_t n = 0; n < kFrameBytes; ++n) {
      picture[i].rgb[n] = static_cast<std::uint8_t>(rnd());
    }
  }
  packBlack(kDepth, buffers[0]);
  packBlack(kDepth, buffers[1]);

  ScanSequencer seq(kDepth);
  // What each buffer holds: -1 black, 0..2 a picture, -2 being rewritten.
  int holds[2] = {-1, -1};
  int packing_into = -1;      // buffer show() is writing, or -1
  int packing_picture = 0;
  int packing_slots_left = 0;
  int next_picture = 0;

  // The line in flight, and the frame being put together from latched lines.
  const std::uint8_t* in_flight = buffers[seq.buffer()] + seq.sendingOffset();
  int in_flight_holds = holds[seq.buffer()];
  int frame_holds = -3;       // content of the frame being shown
  int frames_checked = 0;
  int pictures_seen = 0;
  int last_shown = -1;
  int changes = 0;

  const int slots = kRowPairs * kDepth;
  for (int n = 0; n < 400 * slots; ++n) {
    // Main side: maybe start a show(), maybe finish one.
    if (packing_into < 0 && (rnd() % 97) == 0) {
      packing_into = seq.swap().beginPack();
      packing_picture = next_picture;
      next_picture = (next_picture + 1) % 3;
      packing_slots_left = static_cast<int>(rnd() % (2 * slots));
      holds[packing_into] = -2;
      // Half the frame is written now, the rest when packing "finishes":
      // a scan that read this buffer meanwhile would show garbage.
      std::memset(buffers[packing_into], 0x15, sizeof(buffers[0]) / 2);
    } else if (packing_into >= 0 && packing_slots_left-- <= 0) {
      packFrame(picture[packing_picture], tables, PackOptions(),
                buffers[packing_into]);
      holds[packing_into] = packing_picture;
      seq.swap().commit(packing_into);
      packing_into = -1;
    }

    // Scan side: the line in flight is done.
    TEST_ASSERT_TRUE_MESSAGE(in_flight_holds != -2,
                             "scan sent a line from a buffer being packed");
    const ScanCursor shown = seq.lineDone();
    if (shown.lineIndex(kDepth) == 0) {
      frame_holds = in_flight_holds;
    } else {
      TEST_ASSERT_EQUAL_INT_MESSAGE(frame_holds, in_flight_holds,
                                    "two pictures in one frame");
    }
    // The bytes latched are the bytes of that picture's line.
    static std::uint8_t want[kRowPairs * kDepth * kLineBytes];
    static int want_holds = -3;
    if (want_holds != in_flight_holds) {
      if (in_flight_holds < 0) {
        packBlack(kDepth, want);
      } else {
        packFrame(picture[in_flight_holds], tables, PackOptions(), want);
      }
      want_holds = in_flight_holds;
    }
    TEST_ASSERT_EQUAL_UINT8_ARRAY(
        want + static_cast<std::size_t>(shown.lineIndex(kDepth)) * kLineBytes,
        in_flight, kLineBytes);

    if (shown.lineIndex(kDepth) == slots - 1) {
      ++frames_checked;
      if (frame_holds != last_shown) {
        ++changes;
        last_shown = frame_holds;
      }
      if (frame_holds >= 0) ++pictures_seen;
    }

    // The next line to send. The buffer cannot be the one being packed.
    TEST_ASSERT_TRUE_MESSAGE(seq.buffer() != packing_into,
                             "scan moved to the buffer being packed");
    in_flight = buffers[seq.buffer()] + seq.sendingOffset();
    in_flight_holds = holds[seq.buffer()];
  }

  TEST_ASSERT_EQUAL_INT(400, frames_checked);
  TEST_ASSERT_TRUE(pictures_seen > 300);  // it did leave black
  TEST_ASSERT_TRUE(changes > 50);         // and it did keep changing
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_cursor_visits_every_slot_in_buffer_order);
  RUN_TEST(test_swap_hands_over_at_the_frame_start);
  RUN_TEST(test_newer_frame_withdraws_one_not_taken_yet);
  RUN_TEST(test_frame_start_just_before_begin_pack);
  RUN_TEST(test_sequencer_is_one_line_ahead);
  RUN_TEST(test_no_frame_mixes_two_pictures);
  return UNITY_END();
}
