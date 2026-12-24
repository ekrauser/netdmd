// Unit tests for the DDP sink. Run on the host: pio test -e native
//
// referenceSend() below builds the packets of the renderer this display was
// made for, the same as tools/ddp_send.py (docs/protocols.md), so the sink is
// tested against what is really sent.
#include <unity.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "netdmd/compositor.h"
#include "netdmd/sink_ddp.h"

using netdmd::DdpSink;
using netdmd::Frame;
using netdmd::Source;
using netdmd::kFrameBytes;
using netdmd::kHeight;
using netdmd::kWidth;

namespace {

// ---------------------------------------------------------------- fixture ---

struct Recorder final : netdmd::FrameTarget {
  int submits = 0;
  int releases = 0;
  Source last_src = Source::Idle;
  std::uint32_t last_ms = 0;
  Frame last;

  void submit(Source src, const Frame& frame, std::uint32_t now_ms) override {
    ++submits;
    last_src = src;
    last_ms = now_ms;
    last = frame;
  }
  void release(Source, std::uint32_t) override { ++releases; }

  void reset() {
    submits = 0;
    releases = 0;
    last_src = Source::Idle;
    last_ms = 0;
    last.fill(0xEE, 0xEE, 0xEE);  // not a value any test draws
  }
};

// The working frame between two guard blocks: a write outside it lands in one
// of them.
struct Guarded {
  std::uint8_t before[64];
  Frame work;
  std::uint8_t after[64];
  DdpSink sink;

  Guarded(netdmd::FrameTarget& t, const DdpSink::Config& c) : sink(t, work, c) {
    std::memset(before, 0xA5, sizeof(before));
    std::memset(after, 0xA5, sizeof(after));
  }
  bool intact() const {
    for (std::uint8_t b : before) {
      if (b != 0xA5) return false;
    }
    for (std::uint8_t b : after) {
      if (b != 0xA5) return false;
    }
    return true;
  }
};

Recorder rec;
alignas(Guarded) unsigned char storage[sizeof(Guarded)];
Guarded* guarded = nullptr;

Frame want;                          // what a test expects on the display
std::uint8_t canvas[kFrameBytes];    // a sender's image, up to 128x32
std::uint8_t pkt[2048];              // one datagram being built
std::uint8_t reference_seq = 0;

DdpSink& make(const DdpSink::Config& cfg) {
  if (guarded != nullptr) guarded->~Guarded();
  guarded = new (storage) Guarded(rec, cfg);
  return guarded->sink;
}

DdpSink& make(int canvas_width, DdpSink::Align align) {
  DdpSink::Config cfg;
  cfg.canvas_width = canvas_width;
  cfg.align = align;
  return make(cfg);
}

DdpSink& makeDefault() { return make(DdpSink::Config{}); }

// ---------------------------------------------------------------- helpers ---

constexpr std::uint8_t kV1 = 0x40;
constexpr std::uint8_t kPush = 0x01;
constexpr std::uint8_t kQuery = 0x02;
constexpr std::uint8_t kReply = 0x04;
constexpr std::uint8_t kStorage = 0x08;
constexpr std::uint8_t kTimecode = 0x10;

// Builds a datagram in pkt and returns its size. length_field is what the
// header claims; data_len is how many data bytes really follow.
std::size_t makePacket(std::uint8_t flags, std::uint8_t seq, std::uint8_t type,
                       std::uint8_t id, std::uint32_t offset,
                       std::uint16_t length_field, const std::uint8_t* data,
                       std::size_t data_len) {
  std::size_t n = 0;
  pkt[n++] = flags;
  pkt[n++] = seq;
  pkt[n++] = type;
  pkt[n++] = id;
  pkt[n++] = static_cast<std::uint8_t>(offset >> 24);
  pkt[n++] = static_cast<std::uint8_t>(offset >> 16);
  pkt[n++] = static_cast<std::uint8_t>(offset >> 8);
  pkt[n++] = static_cast<std::uint8_t>(offset);
  pkt[n++] = static_cast<std::uint8_t>(length_field >> 8);
  pkt[n++] = static_cast<std::uint8_t>(length_field);
  if (flags & kTimecode) {
    pkt[n++] = 0xDE;
    pkt[n++] = 0xAD;
    pkt[n++] = 0xBE;
    pkt[n++] = 0xEF;
  }
  if (data_len > 0) std::memcpy(&pkt[n], data, data_len);
  return n + data_len;
}

// A plain write packet: type and ID as the reference sender sets them.
void send(DdpSink& sink, std::uint8_t flags, std::uint32_t offset,
          const std::uint8_t* data, std::size_t len, std::uint32_t now = 0) {
  const std::size_t n = makePacket(flags, 0, 0x01, 0x01, offset,
                                   static_cast<std::uint16_t>(len), data, len);
  sink.datagram(pkt, n, nullptr, now);
}

void sendPush(DdpSink& sink, std::uint32_t now = 0) {
  send(sink, kV1 | kPush, 0, nullptr, 0, now);
}

// What DDPSender._send(data, base) puts on the wire: 1440-byte chunks,
// header '!BBBBIH' (flags, seq, 0x01, 0x01, base + off, len), sequence
// rolling 1 to 15, push on the last chunk only. Returns the packet count.
int referenceSend(DdpSink& sink, const std::uint8_t* data, std::size_t n,
                  std::uint32_t base, std::uint32_t now = 0) {
  int packets = 0;
  std::size_t off = 0;
  while (off < n) {
    std::size_t chunk = n - off;
    if (chunk > 1440) chunk = 1440;
    reference_seq = static_cast<std::uint8_t>(reference_seq % 15 + 1);
    const bool last = off + chunk >= n;
    const std::size_t len = makePacket(
        static_cast<std::uint8_t>(kV1 | (last ? kPush : 0)), reference_seq,
        0x01, 0x01, static_cast<std::uint32_t>(base + off),
        static_cast<std::uint16_t>(chunk), data + off, chunk);
    sink.datagram(pkt, len, nullptr, now);
    off += chunk;
    ++packets;
  }
  return packets;
}

// DDPSender.send_rows(frame, y0, y1, width).
int referenceSendRows(DdpSink& sink, const std::uint8_t* frame,
                      std::size_t frame_len, int y0, int y1, int width) {
  const std::size_t start = static_cast<std::size_t>(y0) * width * 3;
  std::size_t end = static_cast<std::size_t>(y1) * width * 3;
  if (end > frame_len) end = frame_len;
  if (start >= end) return 0;
  return referenceSend(sink, frame + start, end - start,
                       static_cast<std::uint32_t>(start));
}

// Pixel (x, y) of a sender's image: R = x + 1, G = y + 1, B = tag. No
// channel of a drawn pixel is 0 unless tag is, so black means "not drawn".
void fillCanvas(int width, std::uint8_t tag) {
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < width; ++x) {
      std::uint8_t* p = &canvas[(static_cast<std::size_t>(y) * width + x) * 3];
      p[0] = static_cast<std::uint8_t>(x + 1);
      p[1] = static_cast<std::uint8_t>(y + 1);
      p[2] = tag;
    }
  }
}

// The display showing rows [y0, y1) of that image with its left edge at x0.
void wantCanvasRows(int width, int x0, std::uint8_t tag, int y0, int y1) {
  for (int y = y0; y < y1; ++y) {
    for (int x = 0; x < width; ++x) {
      want.set(x0 + x, y, static_cast<std::uint8_t>(x + 1),
               static_cast<std::uint8_t>(y + 1), tag);
    }
  }
}

void assertShown() {
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want.rgb, rec.last.rgb, kFrameBytes);
}

}  // namespace

void setUp() {
  rec.reset();
  want.clear();
  reference_seq = 0;
}

void tearDown() {
  // No test may have written outside the sink's working frame.
  if (guarded != nullptr) TEST_ASSERT_TRUE(guarded->intact());
}

// ------------------------------------------------- the reference sender ---

static void test_reference_frame_64_wide_centred() {
  DdpSink& sink = make(64, DdpSink::Align::Centre);
  fillCanvas(64, 7);

  // DDPSender.send(frame): 6144 bytes in four packets of 1440 and one of 384.
  TEST_ASSERT_EQUAL_INT(5, referenceSend(sink, canvas, 6144, 0, 4242));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  TEST_ASSERT_TRUE(rec.last_src == Source::Stream);
  TEST_ASSERT_EQUAL_UINT32(4242, rec.last_ms);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);

  wantCanvasRows(64, 32, 7, 0, kHeight);  // columns 32 to 95
  assertShown();

  const DdpSink::Stats& st = sink.stats();
  TEST_ASSERT_EQUAL_UINT32(5, st.packets);
  TEST_ASSERT_EQUAL_UINT32(1, st.frames);
  TEST_ASSERT_EQUAL_UINT32(0, st.sequence_jumps);
  TEST_ASSERT_EQUAL_UINT32(0, st.clipped);
  TEST_ASSERT_EQUAL_UINT32(0, st.dropped_type);
  TEST_ASSERT_EQUAL_UINT32(0, st.dropped_destination);
}

static void test_reference_push_only_on_last_packet() {
  DdpSink& sink = make(64, DdpSink::Align::Centre);
  fillCanvas(64, 9);
  // The five packets of one frame, one at a time, exactly as _send() makes
  // them: push is on the fifth and only there.
  const std::size_t sizes[5] = {1440, 1440, 1440, 1440, 384};
  std::size_t off = 0;
  for (int i = 0; i < 5; ++i) {
    const bool last = i == 4;
    const std::size_t n = makePacket(
        static_cast<std::uint8_t>(kV1 | (last ? kPush : 0)),
        static_cast<std::uint8_t>(i + 1), 0x01, 0x01,
        static_cast<std::uint32_t>(off), static_cast<std::uint16_t>(sizes[i]),
        canvas + off, sizes[i]);
    TEST_ASSERT_EQUAL_INT(0, rec.submits);
    sink.datagram(pkt, n, nullptr, 0);
    off += sizes[i];
  }
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  wantCanvasRows(64, 32, 9, 0, kHeight);
  assertShown();
}

static void test_reference_row_band_keeps_the_rest() {
  DdpSink& sink = make(64, DdpSink::Align::Centre);
  fillCanvas(64, 1);
  referenceSend(sink, canvas, 6144, 0);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);

  // send_rows(frame, 12, 20): rows 12 to 19 of a new image, 1536 bytes at
  // byte offset 2304, in two packets, push on the second.
  fillCanvas(64, 2);
  TEST_ASSERT_EQUAL_INT(2, referenceSendRows(sink, canvas, 6144, 12, 20, 64));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);

  wantCanvasRows(64, 32, 1, 0, kHeight);
  wantCanvasRows(64, 32, 2, 12, 20);
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().sequence_jumps);
}

static void test_reference_frame_with_default_config_is_not_scaled() {
  // Canvas 128 (the default): the sender's 6144 bytes are 16 rows of 128.
  // Documented, not pretty: the setting for this sender is canvas_width 64.
  DdpSink& sink = makeDefault();
  fillCanvas(64, 3);
  referenceSend(sink, canvas, 6144, 0);
  std::memcpy(want.rgb, canvas, 6144);
  assertShown();
}

// ------------------------------------------------------------- geometry ---

static void test_full_width_frame() {
  DdpSink& sink = makeDefault();
  TEST_ASSERT_EQUAL_INT(128, sink.config().canvas_width);
  fillCanvas(128, 5);
  // 12288 bytes: eight packets of 1440 and one of 768.
  TEST_ASSERT_EQUAL_INT(9, referenceSend(sink, canvas, kFrameBytes, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  std::memcpy(want.rgb, canvas, kFrameBytes);
  assertShown();
}

static void test_canvas_left_centre_right() {
  fillCanvas(64, 4);

  DdpSink& left = make(64, DdpSink::Align::Left);
  referenceSend(left, canvas, 6144, 0);
  want.clear();
  wantCanvasRows(64, 0, 4, 0, kHeight);
  assertShown();

  DdpSink& centre = make(64, DdpSink::Align::Centre);
  referenceSend(centre, canvas, 6144, 0);
  want.clear();
  wantCanvasRows(64, 32, 4, 0, kHeight);
  assertShown();

  DdpSink& right = make(64, DdpSink::Align::Right);
  referenceSend(right, canvas, 6144, 0);
  want.clear();
  wantCanvasRows(64, 64, 4, 0, kHeight);
  assertShown();
}

static void test_odd_canvas_width() {
  // 63 wide: 65 spare columns, 32 on the left and 33 on the right.
  fillCanvas(63, 6);
  DdpSink& sink = make(63, DdpSink::Align::Centre);
  referenceSend(sink, canvas, 63 * 32 * 3, 0);
  wantCanvasRows(63, 32, 6, 0, kHeight);
  assertShown();

  DdpSink& right = make(63, DdpSink::Align::Right);
  referenceSend(right, canvas, 63 * 32 * 3, 0);
  want.clear();
  wantCanvasRows(63, 65, 6, 0, kHeight);
  assertShown();
}

static void test_canvas_width_out_of_range_means_full_width() {
  const DdpSink::Align left = DdpSink::Align::Left;
  TEST_ASSERT_EQUAL_INT(128, make(0, left).config().canvas_width);
  TEST_ASSERT_EQUAL_INT(128, make(-5, left).config().canvas_width);
  TEST_ASSERT_EQUAL_INT(128, make(129, left).config().canvas_width);
  TEST_ASSERT_EQUAL_INT(1, make(1, left).config().canvas_width);
}

static void test_one_pixel_wide_canvas() {
  DdpSink& sink = make(1, DdpSink::Align::Right);
  fillCanvas(1, 8);
  referenceSend(sink, canvas, 32 * 3, 0);
  wantCanvasRows(1, 127, 8, 0, kHeight);
  assertShown();
}

static void test_set_config_blanks_and_moves() {
  DdpSink& sink = make(64, DdpSink::Align::Left);
  fillCanvas(64, 4);
  referenceSend(sink, canvas, 6144, 0);

  DdpSink::Config cfg;
  cfg.canvas_width = 64;
  cfg.align = DdpSink::Align::Right;
  sink.setConfig(cfg);
  sendPush(sink);
  assertShown();  // black: the old picture is gone

  referenceSendRows(sink, canvas, 6144, 0, 2, 64);
  wantCanvasRows(64, 64, 4, 0, 2);
  assertShown();
}

static void test_offsets_are_bytes_not_pixels() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[4] = {11, 22, 33, 44};
  send(sink, kV1 | kPush, 1, d, 4);  // starts at the G of pixel 0
  want.rgb[1] = 11;
  want.rgb[2] = 22;
  want.rgb[3] = 33;
  want.rgb[4] = 44;
  assertShown();
}

static void test_offset_is_big_endian() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[2] = {7, 8};
  // 0x00002FFE = 12286: bytes 00 00 2F FE on the wire, the last two bytes of
  // the frame.
  send(sink, kV1 | kPush, 0x00002FFEu, d, 2);
  want.rgb[kFrameBytes - 2] = 7;
  want.rgb[kFrameBytes - 1] = 8;
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().clipped);
}

// ------------------------------------------------------ order and push ---

static void test_packets_in_any_order() {
  DdpSink& sink = makeDefault();
  fillCanvas(128, 5);
  // Nine chunks of a 128x32 frame, sent in a scrambled order with no push,
  // then a zero-length push.
  const int order[9] = {8, 2, 5, 0, 7, 3, 1, 6, 4};
  for (int i : order) {
    const std::size_t off = static_cast<std::size_t>(i) * 1440;
    std::size_t len = kFrameBytes - off;
    if (len > 1440) len = 1440;
    send(sink, kV1, static_cast<std::uint32_t>(off), canvas + off, len);
  }
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  sendPush(sink, 99);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(99, rec.last_ms);
  std::memcpy(want.rgb, canvas, kFrameBytes);
  assertShown();
}

static void test_zero_length_push_shows_the_buffer_again() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[3] = {1, 2, 3};
  send(sink, kV1, 0, d, 3);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  sendPush(sink);
  sendPush(sink);
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(2, sink.stats().frames);
  want.rgb[0] = 1;
  want.rgb[1] = 2;
  want.rgb[2] = 3;
  assertShown();
}

// On the board the working frame is the compositor's own.
static void test_working_frame_inside_the_compositor() {
  static netdmd::Compositor comp;
  static Frame shown;
  static Frame idle;
  idle.fill(9, 9, 9);
  comp.submit(Source::Idle, idle, 0);
  DdpSink sink(comp, comp.drawInto(Source::Stream));
  TEST_ASSERT_TRUE(comp.poll(0, shown));
  TEST_ASSERT_EQUAL_UINT8(9, shown.rgb[0]);

  // Data without a push changes nothing on the display.
  const std::uint8_t red[3] = {200, 0, 0};
  std::size_t n = makePacket(kV1, 1, 0x0B, 1, 0, 3, red, 3);
  sink.datagram(pkt, n, nullptr, 10);
  TEST_ASSERT_FALSE(comp.poll(10, shown));
  TEST_ASSERT_EQUAL_UINT8(9, shown.rgb[0]);

  // The push shows it, with what came before the push.
  const std::uint8_t green[3] = {0, 100, 0};
  n = makePacket(kV1 | kPush, 2, 0x0B, 1, 3, 3, green, 3);
  sink.datagram(pkt, n, nullptr, 20);
  TEST_ASSERT_TRUE(comp.poll(20, shown));
  TEST_ASSERT_EQUAL_UINT8(200, shown.rgb[0]);
  TEST_ASSERT_EQUAL_UINT8(100, shown.rgb[4]);
  TEST_ASSERT_EQUAL_UINT8(0, shown.rgb[6]);

  // A later packet changes its own pixels and keeps the rest.
  n = makePacket(kV1 | kPush, 3, 0x0B, 1, 6, 3, red, 3);
  sink.datagram(pkt, n, nullptr, 30);
  TEST_ASSERT_TRUE(comp.poll(30, shown));
  TEST_ASSERT_EQUAL_UINT8(200, shown.rgb[0]);
  TEST_ASSERT_EQUAL_UINT8(100, shown.rgb[4]);
  TEST_ASSERT_EQUAL_UINT8(200, shown.rgb[6]);
}

static void test_push_before_any_data_shows_black() {
  DdpSink& sink = makeDefault();
  sendPush(sink);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  assertShown();
}

static void test_push_to_all_devices_id() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[3] = {9, 9, 9};
  send(sink, kV1, 0, d, 3);
  // The broadcast push of the specification's sample code, sent to ID 255.
  const std::size_t n = makePacket(kV1 | kPush, 0, 0x00, 255, 0, 0, nullptr, 0);
  sink.datagram(pkt, n, nullptr, 0);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

static void test_no_push_no_frame() {
  DdpSink& sink = makeDefault();
  fillCanvas(128, 5);
  for (std::size_t off = 0; off < kFrameBytes; off += 1440) {
    std::size_t len = kFrameBytes - off;
    if (len > 1440) len = 1440;
    send(sink, kV1, static_cast<std::uint32_t>(off), canvas + off, len);
  }
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(9, sink.stats().packets);
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().frames);
}

// ------------------------------------------------------------- timecode ---

static void test_timecode_header_is_14_bytes() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[6] = {1, 2, 3, 4, 5, 6};
  const std::size_t n =
      makePacket(kV1 | kTimecode | kPush, 1, 0x01, 0x01, 3, 6, d, 6);
  TEST_ASSERT_EQUAL_UINT32(14 + 6, n);
  sink.datagram(pkt, n, nullptr, 0);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  // Data starts after the timecode: no DE AD BE EF on the display.
  for (int i = 0; i < 6; ++i) want.rgb[3 + i] = d[i];
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().truncated);
}

static void test_timecode_packet_too_short_for_its_header() {
  DdpSink& sink = makeDefault();
  makePacket(kV1 | kTimecode | kPush, 1, 0x01, 0x01, 0, 0, nullptr, 0);
  for (std::size_t n = 10; n < 14; ++n) sink.datagram(pkt, n, nullptr, 0);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(4, sink.stats().dropped_short);
  sink.datagram(pkt, 14, nullptr, 0);  // header only: a zero-length push
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

// ------------------------------------------------------------- clipping ---

static void test_data_running_past_the_frame_is_clipped() {
  DdpSink& sink = makeDefault();
  std::uint8_t d[30];
  for (int i = 0; i < 30; ++i) d[i] = static_cast<std::uint8_t>(100 + i);
  send(sink, kV1 | kPush, static_cast<std::uint32_t>(kFrameBytes - 10), d, 30);
  for (int i = 0; i < 10; ++i) want.rgb[kFrameBytes - 10 + i] = d[i];
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(1, sink.stats().clipped);
  TEST_ASSERT_EQUAL_UINT32(20, sink.stats().clipped_bytes);
}

static void test_offset_past_the_frame_writes_nothing() {
  DdpSink& sink = makeDefault();
  std::uint8_t d[1440];
  std::memset(d, 0xFF, sizeof(d));
  send(sink, kV1, static_cast<std::uint32_t>(kFrameBytes), d, 100);
  send(sink, kV1, static_cast<std::uint32_t>(kFrameBytes) + 1, d, 100);
  send(sink, kV1, 0x7FFFFFFFu, d, 1440);
  send(sink, kV1, 0xFFFFFFFFu, d, 1440);
  // offset + length wraps to 0x10 in 32 bits: must still write nothing.
  send(sink, kV1, 0xFFFFFFF0u, d, 0x20);
  // Each of the offset's high bytes counts: these are not offsets 0 and 1.
  send(sink, kV1, 0x01000000u, d, 8);
  send(sink, kV1, 0x00010001u, d, 8);
  sendPush(sink);
  assertShown();  // black
  TEST_ASSERT_EQUAL_UINT32(7, sink.stats().clipped);
  TEST_ASSERT_EQUAL_UINT32(100 + 100 + 1440 + 1440 + 0x20 + 8 + 8,
                           sink.stats().clipped_bytes);
}

static void test_clipping_uses_the_senders_canvas() {
  // A 64-wide canvas ends at byte 6144, not at the display's 12288.
  DdpSink& sink = make(64, DdpSink::Align::Centre);
  std::uint8_t d[6] = {1, 2, 3, 4, 5, 6};
  send(sink, kV1 | kPush, 6144 - 3, d, 6);
  want.set(32 + 63, 31, 1, 2, 3);  // the canvas's last pixel, nothing else
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(1, sink.stats().clipped);
  TEST_ASSERT_EQUAL_UINT32(3, sink.stats().clipped_bytes);

  send(sink, kV1 | kPush, 6144, d, 6);  // wholly outside
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(2, sink.stats().clipped);
}

static void test_largest_datagram_at_the_last_byte() {
  DdpSink& sink = make(64, DdpSink::Align::Right);
  static std::uint8_t big[1500];
  std::memset(big, 0x77, sizeof(big));
  send(sink, kV1 | kPush, 6143, big, sizeof(big));
  // The blue of canvas pixel (63, 31) is the blue of display pixel (127, 31).
  want.rgb[kFrameBytes - 1] = 0x77;
  assertShown();
}

// ---------------------------------------------- length field against data ---

static void test_length_field_larger_than_the_datagram() {
  DdpSink& sink = makeDefault();
  std::uint8_t d[40];
  std::memset(d, 0x55, sizeof(d));
  const std::size_t n = makePacket(kV1 | kPush, 0, 0x01, 0x01, 0, 100, d, 40);
  sink.datagram(pkt, n, nullptr, 0);
  for (int i = 0; i < 40; ++i) want.rgb[i] = 0x55;
  assertShown();  // 40 bytes written, push honoured
  TEST_ASSERT_EQUAL_UINT32(1, sink.stats().truncated);
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().clipped);
}

static void test_bytes_after_the_length_field_are_ignored() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  const std::size_t n = makePacket(kV1 | kPush, 0, 0x01, 0x01, 0, 6, d, 9);
  sink.datagram(pkt, n, nullptr, 0);
  for (int i = 0; i < 6; ++i) want.rgb[i] = d[i];
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().truncated);
}

// ------------------------------------------------------ ignored packets ---

static void test_short_packets_are_dropped() {
  DdpSink& sink = makeDefault();
  makePacket(kV1 | kPush, 0, 0x01, 0x01, 0, 0, nullptr, 0);
  for (std::size_t n = 0; n < 10; ++n) sink.datagram(pkt, n, nullptr, 0);
  sink.datagram(nullptr, 0, nullptr, 0);
  sink.datagram(nullptr, 64, nullptr, 0);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(12, sink.stats().dropped_short);
  TEST_ASSERT_EQUAL_UINT32(12, sink.stats().packets);
}

static void test_wrong_version_is_dropped() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[3] = {255, 255, 255};
  send(sink, 0x00 | kPush, 0, d, 3);  // version 0
  send(sink, 0x80 | kPush, 0, d, 3);  // version 2
  send(sink, 0xC0 | kPush, 0, d, 3);  // version 3
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(3, sink.stats().dropped_version);
  sendPush(sink);
  assertShown();  // black: none of them wrote
}

static void test_query_reply_storage_are_dropped() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[3] = {255, 255, 255};
  send(sink, kV1 | kQuery, 0, d, 3);
  send(sink, kV1 | kQuery | kPush, 0, d, 3);
  TEST_ASSERT_EQUAL_UINT32(2, sink.stats().dropped_query);

  send(sink, kV1 | kReply | kPush, 0, d, 3);
  send(sink, kV1 | kReply | kQuery | kPush, 0, d, 3);  // reply wins
  TEST_ASSERT_EQUAL_UINT32(2, sink.stats().dropped_reply);
  TEST_ASSERT_EQUAL_UINT32(2, sink.stats().dropped_query);

  send(sink, kV1 | kStorage | kPush, 0, d, 3);
  TEST_ASSERT_EQUAL_UINT32(1, sink.stats().dropped_storage);

  // The discovery broadcast of the specification: a query for JSON status.
  const std::size_t n = makePacket(kV1 | kQuery, 0, 0, 251, 0, 0, nullptr, 0);
  sink.datagram(pkt, n, nullptr, 0);
  TEST_ASSERT_EQUAL_UINT32(3, sink.stats().dropped_query);

  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  sendPush(sink);
  assertShown();  // black
}

static void test_other_destinations_are_dropped() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[3] = {255, 255, 255};
  const std::uint8_t ids[] = {0, 2, 200, 246, 250, 251, 254};
  for (std::uint8_t id : ids) {
    const std::size_t n = makePacket(kV1 | kPush, 0, 0x01, id, 0, 3, d, 3);
    sink.datagram(pkt, n, nullptr, 0);
  }
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(7, sink.stats().dropped_destination);

  const std::uint8_t ok[] = {1, 255};
  for (std::uint8_t id : ok) {
    const std::size_t n = makePacket(kV1 | kPush, 0, 0x01, id, 0, 3, d, 3);
    sink.datagram(pkt, n, nullptr, 0);
  }
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(7, sink.stats().dropped_destination);
}

static void test_data_types() {
  DdpSink& sink = makeDefault();
  const std::uint8_t d[3] = {1, 2, 3};

  // RGB, or not stated: 0x01 is the reference sender (and the sample code in
  // the specification), 0x0B is RGB 8-bit by the letter of the specification
  // and what WLED sends, 0x0A is RGB with another size value (the size bits
  // are not looked at), 0x00 is "undefined".
  const std::uint8_t rgb[] = {0x00, 0x01, 0x0A, 0x0B};
  for (std::uint8_t type : rgb) {
    const std::size_t n = makePacket(kV1 | kPush, 0, type, 0x01, 0, 3, d, 3);
    sink.datagram(pkt, n, nullptr, 0);
  }
  TEST_ASSERT_EQUAL_INT(4, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().dropped_type);

  // Not RGB: HSL, RGBW (0x1B is what WLED sends for it), greyscale,
  // customer-defined.
  const std::uint8_t other[] = {0x13, 0x1A, 0x1B, 0x23, 0x81, 0xFF};
  for (std::uint8_t type : other) {
    const std::size_t n = makePacket(kV1 | kPush, 0, type, 0x01, 0, 3, d, 3);
    sink.datagram(pkt, n, nullptr, 0);
  }
  TEST_ASSERT_EQUAL_INT(4, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(6, sink.stats().dropped_type);
}

// ---------------------------------------------------------------- stats ---

static void test_sequence_jumps() {
  DdpSink& sink = makeDefault();
  const std::uint8_t seqs[] = {1, 2, 3,   // in step
                               5,         // 4 is missing
                               5,         // repeated
                               15,        // 6 to 14 missing
                               1,         // 15 rolls to 1: in step
                               0,         // unsequenced: not looked at
                               2};        // follows the 1
  for (std::uint8_t seq : seqs) {
    const std::size_t n = makePacket(kV1, seq, 0x01, 0x01, 0, 0, nullptr, 0);
    sink.datagram(pkt, n, nullptr, 0);
  }
  TEST_ASSERT_EQUAL_UINT32(3, sink.stats().sequence_jumps);

  // Only the low nibble is the sequence number.
  const std::size_t n = makePacket(kV1, 0xF3, 0x01, 0x01, 0, 0, nullptr, 0);
  sink.datagram(pkt, n, nullptr, 0);
  TEST_ASSERT_EQUAL_UINT32(3, sink.stats().sequence_jumps);
}

static void test_reset_stats() {
  DdpSink& sink = makeDefault();
  sendPush(sink);
  sink.datagram(pkt, 3, nullptr, 0);
  TEST_ASSERT_EQUAL_UINT32(2, sink.stats().packets);
  TEST_ASSERT_EQUAL_UINT32(1, sink.stats().frames);
  TEST_ASSERT_EQUAL_UINT32(1, sink.stats().dropped_short);
  sink.resetStats();
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().packets);
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().frames);
  TEST_ASSERT_EQUAL_UINT32(0, sink.stats().dropped_short);
}

static void test_never_releases_and_never_replies() {
  struct CountingWriter final : netdmd::ByteWriter {
    int writes = 0;
    bool write(const std::uint8_t*, std::size_t) override {
      ++writes;
      return true;
    }
  } writer;

  DdpSink& sink = makeDefault();
  const std::size_t q = makePacket(kV1 | kQuery, 1, 0, 251, 0, 0, nullptr, 0);
  sink.datagram(pkt, q, &writer, 0);
  const std::size_t p =
      makePacket(kV1 | kPush, 2, 0x01, 0x01, 0, 0, nullptr, 0);
  sink.datagram(pkt, p, &writer, 0);
  TEST_ASSERT_EQUAL_INT(0, writer.writes);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

static int runAll() {
  UNITY_BEGIN();
  RUN_TEST(test_reference_frame_64_wide_centred);
  RUN_TEST(test_reference_push_only_on_last_packet);
  RUN_TEST(test_reference_row_band_keeps_the_rest);
  RUN_TEST(test_reference_frame_with_default_config_is_not_scaled);
  RUN_TEST(test_full_width_frame);
  RUN_TEST(test_canvas_left_centre_right);
  RUN_TEST(test_odd_canvas_width);
  RUN_TEST(test_canvas_width_out_of_range_means_full_width);
  RUN_TEST(test_one_pixel_wide_canvas);
  RUN_TEST(test_set_config_blanks_and_moves);
  RUN_TEST(test_offsets_are_bytes_not_pixels);
  RUN_TEST(test_offset_is_big_endian);
  RUN_TEST(test_packets_in_any_order);
  RUN_TEST(test_zero_length_push_shows_the_buffer_again);
  RUN_TEST(test_working_frame_inside_the_compositor);
  RUN_TEST(test_push_before_any_data_shows_black);
  RUN_TEST(test_push_to_all_devices_id);
  RUN_TEST(test_no_push_no_frame);
  RUN_TEST(test_timecode_header_is_14_bytes);
  RUN_TEST(test_timecode_packet_too_short_for_its_header);
  RUN_TEST(test_data_running_past_the_frame_is_clipped);
  RUN_TEST(test_offset_past_the_frame_writes_nothing);
  RUN_TEST(test_clipping_uses_the_senders_canvas);
  RUN_TEST(test_largest_datagram_at_the_last_byte);
  RUN_TEST(test_length_field_larger_than_the_datagram);
  RUN_TEST(test_bytes_after_the_length_field_are_ignored);
  RUN_TEST(test_short_packets_are_dropped);
  RUN_TEST(test_wrong_version_is_dropped);
  RUN_TEST(test_query_reply_storage_are_dropped);
  RUN_TEST(test_other_destinations_are_dropped);
  RUN_TEST(test_data_types);
  RUN_TEST(test_sequence_jumps);
  RUN_TEST(test_reset_stats);
  RUN_TEST(test_never_releases_and_never_replies);
  return UNITY_END();
}

// The board build of this file exists only to prove the sink compiles and
// links for the target (docs/protocols.md, "Checks").
#ifdef ARDUINO
#include <Arduino.h>
void setup() {
  delay(2000);
  runAll();
}
void loop() {}
#else
int main(int, char**) { return runAll(); }
#endif
