// Unit tests for the DMDStream sink. Run on the host: pio test -e native
#include <unity.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "netdmd/sink_dmdstream.h"

using netdmd::DmdStreamServer;
using netdmd::Frame;
using netdmd::Source;
using netdmd::StreamSink;
using netdmd::kFrameBytes;
using netdmd::kHeight;
using netdmd::kWidth;
namespace dmdstream = netdmd::dmdstream;

namespace {

// ---------------------------------------------------------------- fixture ---

struct Recorder final : netdmd::FrameTarget {
  int submits = 0;
  int releases = 0;
  Source last_src = Source::Idle;
  std::uint32_t last_submit_ms = 0;
  std::uint32_t last_release_ms = 0;
  char log[64];           // 'S' per submit, 'R' per release, in order
  std::uint8_t tags[64];  // rgb[0] of each submitted frame
  Frame last;

  void submit(Source src, const Frame& frame, std::uint32_t now_ms) override {
    if (submits < 64) tags[submits] = frame.rgb[0];
    ++submits;
    last_src = src;
    last_submit_ms = now_ms;
    last = frame;
    note('S');
  }
  void release(Source src, std::uint32_t now_ms) override {
    ++releases;
    last_src = src;
    last_release_ms = now_ms;
    note('R');
  }
  void note(char c) {
    const std::size_t n = std::strlen(log);
    if (n + 1 < sizeof(log)) {
      log[n] = c;
      log[n + 1] = '\0';
    }
  }
  void reset() {
    submits = 0;
    releases = 0;
    last_src = Source::Idle;
    last_submit_ms = 0;
    last_release_ms = 0;
    log[0] = '\0';
    std::memset(tags, 0, sizeof(tags));
    last.fill(0xEE, 0xEE, 0xEE);
  }
};

// DMDStream never writes to a peer. Every test checks that in tearDown().
struct CountingWriter final : netdmd::ByteWriter {
  int writes = 0;
  bool write(const std::uint8_t*, std::size_t) override {
    ++writes;
    return true;
  }
};

// The server between two guard blocks. The working frame is its last member,
// so a write past the frame's end lands in `after`.
struct Guarded {
  std::uint8_t before[64];
  DmdStreamServer server;
  std::uint8_t after[64];

  explicit Guarded(netdmd::FrameTarget& t) : server(t) {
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
CountingWriter peer;
alignas(Guarded) unsigned char storage[sizeof(Guarded)];
Guarded* guarded = nullptr;
DmdStreamServer* server = nullptr;

Frame want;

// One header and the largest payload accepted: 256x64 RGB24.
constexpr std::size_t kWireBytes = dmdstream::kHeaderBytes + 256u * 64u * 3u;
std::uint8_t wire[kWireBytes];

constexpr std::size_t kNative24 = 128u * 32u * 3u;
constexpr std::size_t kNative565 = 128u * 32u * 2u;

// A second native frame, for tests that need one connection's frame kept
// while another connection sends through wire.
std::uint8_t a_frame[dmdstream::kHeaderBytes + kNative24];

// ---------------------------------------------------------------- helpers ---

enum class Order { Little, Big };

void put16(std::uint8_t* p, std::uint16_t v, Order order) {
  if (order == Order::Big) {
    p[0] = static_cast<std::uint8_t>(v >> 8);
    p[1] = static_cast<std::uint8_t>(v);
  } else {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
  }
}

void put32(std::uint8_t* p, std::uint32_t v, Order order) {
  for (int i = 0; i < 4; ++i) {
    const int shift = order == Order::Big ? 24 - 8 * i : 8 * i;
    p[i] = static_cast<std::uint8_t>(v >> shift);
  }
}

// Writes a 25-byte header at out and returns 25.
std::size_t putHeader(std::uint8_t* out, std::uint32_t mode, std::uint16_t w,
                      std::uint16_t h, std::uint32_t length,
                      Order order = Order::Little, bool buffered = false,
                      bool disconnect_others = false) {
  std::memcpy(out, "DMDStream", 10);  // with its terminating zero
  out[10] = 1;
  put32(out + 11, mode, order);
  put16(out + 15, w, order);
  put16(out + 17, h, order);
  out[19] = buffered ? 1 : 0;
  out[20] = disconnect_others ? 1 : 0;
  put32(out + 21, length, order);
  return dmdstream::kHeaderBytes;
}

// A 128x32 RGB24 picture: pixel (x, y) is (tag, x, y). rgb[0] is the tag,
// which is what Recorder::tags keeps.
void fillNative24(std::uint8_t* p, std::uint8_t tag) {
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      *p++ = tag;
      *p++ = static_cast<std::uint8_t>(x);
      *p++ = static_cast<std::uint8_t>(y);
    }
  }
}

// Header and payload of a native RGB24 frame at out. Returns its size.
std::size_t putNative24(std::uint8_t* out, std::uint8_t tag,
                        Order order = Order::Little, bool buffered = false,
                        bool disconnect_others = false) {
  const std::size_t n = putHeader(out, 2, 128, 32, kNative24, order, buffered,
                                  disconnect_others);
  fillNative24(out + n, tag);
  return n + kNative24;
}

void wantNative24(std::uint8_t tag) { fillNative24(want.rgb, tag); }

// The 4x2 example of the libdmdutil README, byte for byte.
const std::uint8_t kReadmeExample[] = {
    0x44, 0x4d, 0x44, 0x53, 0x74, 0x72, 0x65, 0x61, 0x6d, 0x00,  // "DMDStream"
    0x01,                    // version 1
    0x02, 0x00, 0x00, 0x00,  // Mode::RGB24
    0x04, 0x00,              // width 4
    0x02, 0x00,              // height 2
    0x00,                    // not buffered
    0x00,                    // don't disconnect others
    0x18, 0x00, 0x00, 0x00,  // payload length 24
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

StreamSink* connect() {
  StreamSink* c = server->accept(peer, 0);
  TEST_ASSERT_NOT_NULL(c);
  return c;
}

// Feeds n bytes in pieces of `chunk` bytes. True if every feed() said to go on.
bool feedChunks(StreamSink* c, const std::uint8_t* data, std::size_t n,
                std::size_t chunk, std::uint32_t now = 0) {
  std::size_t off = 0;
  while (off < n) {
    std::size_t len = n - off;
    if (len > chunk) len = chunk;
    if (!c->feed(data + off, len, now)) return false;
    off += len;
  }
  return true;
}

// Feeds n bytes in pieces of 1 to 97 bytes, sizes from a fixed sequence.
bool feedRagged(StreamSink* c, const std::uint8_t* data, std::size_t n,
                std::uint32_t seed) {
  std::uint32_t state = seed;
  std::size_t off = 0;
  while (off < n) {
    state = state * 1664525u + 1013904223u;
    std::size_t len = 1 + (state >> 24) % 97;
    if (len > n - off) len = n - off;
    if (!c->feed(data + off, len, 0)) return false;
    off += len;
  }
  return true;
}

// Sends a whole native frame on c in one feed().
bool showNative(StreamSink* c, std::uint8_t tag, std::uint32_t now = 0,
                bool buffered = false, bool disconnect_others = false) {
  const std::size_t n =
      putNative24(wire, tag, Order::Little, buffered, disconnect_others);
  return c->feed(wire, n, now);
}

void assertShown() {
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want.rgb, rec.last.rgb, kFrameBytes);
}

// RGB565 to RGB888 the way docs/protocols.md states it: the top bits are
// repeated into the low bits.
void expand565(std::uint16_t v, std::uint8_t* out) {
  const unsigned r5 = v >> 11, g6 = (v >> 5) & 63u, b5 = v & 31u;
  out[0] = static_cast<std::uint8_t>((r5 << 3) | (r5 >> 2));
  out[1] = static_cast<std::uint8_t>((g6 << 2) | (g6 >> 4));
  out[2] = static_cast<std::uint8_t>((b5 << 3) | (b5 >> 2));
}

// A pixel value that differs from its neighbours in every direction.
std::uint16_t value565(std::uint32_t i) {
  return static_cast<std::uint16_t>(i * 40503u + 12345u);
}

}  // namespace

void setUp() {
  rec.reset();
  peer.writes = 0;
  want.clear();
  if (guarded != nullptr) guarded->~Guarded();
  guarded = new (storage) Guarded(rec);
  server = &guarded->server;
}

void tearDown() {
  TEST_ASSERT_TRUE(guarded->intact());
  TEST_ASSERT_EQUAL_INT(0, peer.writes);
}

// ----------------------------------------------------------------- parser ---

static void test_readme_example_header() {
  dmdstream::Header h;
  TEST_ASSERT_TRUE(dmdstream::HeaderStatus::Ok ==
                   dmdstream::parseHeader(kReadmeExample, h));
  TEST_ASSERT_EQUAL_UINT32(2, h.mode);
  TEST_ASSERT_EQUAL_UINT16(4, h.width);
  TEST_ASSERT_EQUAL_UINT16(2, h.height);
  TEST_ASSERT_FALSE(h.buffered);
  TEST_ASSERT_FALSE(h.disconnect_others);
  TEST_ASSERT_EQUAL_UINT32(24, h.length);
  TEST_ASSERT_FALSE(h.big_endian);
  TEST_ASSERT_EQUAL_UINT32(25 + 24, sizeof(kReadmeExample));
}

static void test_readme_example_stream_is_read_and_dropped() {
  // 4x2 is not a size netdmd shows. The frame is read whole, nothing is
  // shown, the connection stays open and the next frame is in sync.
  StreamSink* c = connect();
  TEST_ASSERT_TRUE(c->feed(kReadmeExample, sizeof(kReadmeExample), 0));
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_dropped_size);

  TEST_ASSERT_TRUE(showNative(c, 7));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  wantNative24(7);
  assertShown();
}

static void test_readme_example_one_byte_at_a_time() {
  StreamSink* c = connect();
  for (int round = 0; round < 3; ++round) {
    TEST_ASSERT_TRUE(feedChunks(c, kReadmeExample, sizeof(kReadmeExample), 1));
  }
  TEST_ASSERT_EQUAL_UINT32(3, server->stats().frames_dropped_size);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
}

static void test_header_both_byte_orders() {
  std::uint8_t hdr[dmdstream::kHeaderBytes];
  dmdstream::Header h;

  // As libdmdutil 0.10.0 and later sends it: network byte order.
  putHeader(hdr, 3, 256, 64, 256u * 64u * 2u, Order::Big, true, true);
  TEST_ASSERT_TRUE(dmdstream::HeaderStatus::Ok ==
                   dmdstream::parseHeader(hdr, h));
  TEST_ASSERT_EQUAL_UINT32(3, h.mode);
  TEST_ASSERT_EQUAL_UINT16(256, h.width);
  TEST_ASSERT_EQUAL_UINT16(64, h.height);
  TEST_ASSERT_EQUAL_UINT32(32768, h.length);
  TEST_ASSERT_TRUE(h.buffered);
  TEST_ASSERT_TRUE(h.disconnect_others);
  TEST_ASSERT_TRUE(h.big_endian);

  // The same header as 0.9.1 and earlier sent it, and as the README shows.
  putHeader(hdr, 3, 256, 64, 256u * 64u * 2u, Order::Little, false, false);
  TEST_ASSERT_TRUE(dmdstream::HeaderStatus::Ok ==
                   dmdstream::parseHeader(hdr, h));
  TEST_ASSERT_EQUAL_UINT16(256, h.width);
  TEST_ASSERT_EQUAL_UINT32(32768, h.length);
  TEST_ASSERT_FALSE(h.buffered);
  TEST_ASSERT_FALSE(h.big_endian);
}

static void test_header_errors() {
  std::uint8_t hdr[dmdstream::kHeaderBytes];
  dmdstream::Header h;
  using dmdstream::HeaderStatus;

  putHeader(hdr, 2, 128, 32, kNative24);
  hdr[0] = 'd';
  TEST_ASSERT_TRUE(HeaderStatus::BadMagic == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 2, 128, 32, kNative24);
  hdr[9] = ' ';  // "DMDStream " without the terminating zero
  TEST_ASSERT_TRUE(HeaderStatus::BadMagic == dmdstream::parseHeader(hdr, h));

  putHeader(hdr, 2, 128, 32, kNative24);
  hdr[10] = 0;
  TEST_ASSERT_TRUE(HeaderStatus::BadVersion == dmdstream::parseHeader(hdr, h));
  hdr[10] = 2;
  TEST_ASSERT_TRUE(HeaderStatus::BadVersion == dmdstream::parseHeader(hdr, h));

  // Mode 1 in either byte order, with the zero sizes libdmdutil sends.
  putHeader(hdr, 1, 0, 0, 0, Order::Little);
  TEST_ASSERT_TRUE(HeaderStatus::ModeData == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 1, 0, 0, 0, Order::Big);
  TEST_ASSERT_TRUE(HeaderStatus::ModeData == dmdstream::parseHeader(hdr, h));

  const std::uint32_t bad_modes[] = {0, 4, 10, 255, 0x02000002u, 0x00020000u,
                                     0x00000200u, 0xFFFFFFFFu};
  for (std::uint32_t mode : bad_modes) {
    putHeader(hdr, mode, 128, 32, kNative24, Order::Little);
    TEST_ASSERT_TRUE(HeaderStatus::BadMode == dmdstream::parseHeader(hdr, h));
    putHeader(hdr, mode, 128, 32, kNative24, Order::Big);
    TEST_ASSERT_TRUE(HeaderStatus::BadMode == dmdstream::parseHeader(hdr, h));
  }

  // Length must be width * height * bytes per pixel of the mode.
  putHeader(hdr, 2, 128, 32, kNative24 - 1);
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 2, 128, 32, kNative24 + 1);
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 2, 128, 32, kNative565);  // RGB565's length on RGB24
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 3, 128, 32, kNative24);  // and the other way round
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 2, 128, 32, 0);
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 2, 0, 0, 24);
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  // 65535 x 65535 x 3 does not fit 32 bits. Its low 32 bits are not a match.
  putHeader(hdr, 2, 65535, 65535, 0xFFFA0003u);
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));
  // Width and height in the other byte order than mode and length.
  putHeader(hdr, 2, 128, 32, kNative24, Order::Little);
  put16(hdr + 15, 128, Order::Big);
  put16(hdr + 17, 32, Order::Big);
  TEST_ASSERT_TRUE(HeaderStatus::BadLength == dmdstream::parseHeader(hdr, h));

  // A size netdmd does not show is still a well-formed header.
  putHeader(hdr, 2, 192, 64, 192u * 64u * 3u);
  TEST_ASSERT_TRUE(HeaderStatus::Ok == dmdstream::parseHeader(hdr, h));
  putHeader(hdr, 3, 0, 0, 0);
  TEST_ASSERT_TRUE(HeaderStatus::Ok == dmdstream::parseHeader(hdr, h));
}

// --------------------------------------------------------------- chunking ---

static void test_native_rgb24_in_one_buffer() {
  StreamSink* c = connect();
  const std::size_t n = putNative24(wire, 5);
  TEST_ASSERT_EQUAL_UINT32(25 + 12288, n);
  TEST_ASSERT_TRUE(c->feed(wire, n, 777));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  TEST_ASSERT_TRUE(rec.last_src == Source::Stream);
  TEST_ASSERT_EQUAL_UINT32(777, rec.last_submit_ms);
  wantNative24(5);
  assertShown();
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_shown);
}

static void test_one_byte_at_a_time() {
  StreamSink* c = connect();
  const std::size_t n = putNative24(wire, 6);
  // Not shown until the very last byte.
  TEST_ASSERT_TRUE(feedChunks(c, wire, n - 1, 1));
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_TRUE(c->feed(wire + n - 1, 1, 31));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(31, rec.last_submit_ms);
  wantNative24(6);
  assertShown();

  // And again on the same connection.
  putNative24(wire, 8);
  TEST_ASSERT_TRUE(feedChunks(c, wire, n, 1));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  wantNative24(8);
  assertShown();
}

static void test_several_frames_in_one_buffer() {
  StreamSink* c = connect();
  std::size_t n = 0;
  n += putNative24(wire + n, 1);
  n += putNative24(wire + n, 2);
  n += putNative24(wire + n, 3);
  TEST_ASSERT_TRUE(n <= sizeof(wire));
  TEST_ASSERT_TRUE(c->feed(wire, n, 0));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);
  TEST_ASSERT_EQUAL_UINT8(1, rec.tags[0]);
  TEST_ASSERT_EQUAL_UINT8(2, rec.tags[1]);
  TEST_ASSERT_EQUAL_UINT8(3, rec.tags[2]);
  wantNative24(3);
  assertShown();
}

static void test_frame_boundary_inside_a_chunk() {
  // The end of one frame and the start of the next header in the same feed().
  StreamSink* c = connect();
  std::size_t n = 0;
  n += putNative24(wire + n, 1);
  n += putNative24(wire + n, 2);
  const std::size_t one = 25 + kNative24;
  TEST_ASSERT_TRUE(c->feed(wire, one - 5, 0));
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  // The frame's last 5 bytes and the first 11 of the next header.
  TEST_ASSERT_TRUE(c->feed(wire + one - 5, 5 + 11, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  TEST_ASSERT_TRUE(c->feed(wire + one + 11, n - one - 11, 0));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  wantNative24(2);
  assertShown();
}

static void test_mixed_stream_in_ragged_chunks() {
  // native RGB24, the README's 4x2, 128x16 RGB565, native RGB565 big-endian,
  // native RGB24 again: one byte stream, cut at arbitrary places.
  std::size_t n = 0;
  n += putNative24(wire + n, 1);
  std::memcpy(wire + n, kReadmeExample, sizeof(kReadmeExample));
  n += sizeof(kReadmeExample);
  n += putHeader(wire + n, 3, 128, 16, 128u * 16u * 2u);
  for (std::uint32_t i = 0; i < 128u * 16u; ++i, n += 2) {
    put16(wire + n, value565(i), Order::Little);
  }
  n += putHeader(wire + n, 3, 128, 32, kNative565, Order::Big);
  for (std::uint32_t i = 0; i < 128u * 32u; ++i, n += 2) {
    put16(wire + n, value565(i + 7), Order::Big);
  }
  n += putNative24(wire + n, 9);
  TEST_ASSERT_TRUE(n <= sizeof(wire));

  for (std::uint32_t seed = 1; seed <= 5; ++seed) {
    rec.reset();
    StreamSink* c = connect();
    TEST_ASSERT_TRUE(feedRagged(c, wire, n, seed));
    TEST_ASSERT_EQUAL_INT(4, rec.submits);  // all but the 4x2
    TEST_ASSERT_EQUAL_UINT8(1, rec.tags[0]);
    TEST_ASSERT_EQUAL_UINT8(9, rec.tags[3]);
    wantNative24(9);
    assertShown();
    c->closed(0);
  }
  TEST_ASSERT_EQUAL_UINT32(5, server->stats().frames_dropped_size);
  TEST_ASSERT_EQUAL_UINT32(20, server->stats().frames_shown);
}

static void test_empty_feed_is_harmless() {
  StreamSink* c = connect();
  TEST_ASSERT_TRUE(c->feed(wire, 0, 0));
  TEST_ASSERT_TRUE(c->feed(nullptr, 0, 0));
  TEST_ASSERT_TRUE(showNative(c, 4));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

// ---------------------------------------------------------- pixel formats ---

static void test_rgb565_known_values() {
  // First pixels: red, green, blue, white, black, mid grey. Both byte orders.
  const std::uint16_t v[6] = {0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000, 0x8410};
  const std::uint8_t rgb[6][3] = {{255, 0, 0},     {0, 255, 0},
                                  {0, 0, 255},     {255, 255, 255},
                                  {0, 0, 0},       {132, 130, 132}};
  const Order orders[2] = {Order::Little, Order::Big};
  for (Order order : orders) {
    rec.reset();
    StreamSink* c = connect();
    std::size_t n = putHeader(wire, 3, 128, 32, kNative565, order);
    std::memset(wire + n, 0, kNative565);
    for (int i = 0; i < 6; ++i) put16(wire + n + 2 * i, v[i], order);
    n += kNative565;
    TEST_ASSERT_TRUE(c->feed(wire, n, 0));
    TEST_ASSERT_EQUAL_INT(1, rec.submits);
    for (int i = 0; i < 6; ++i) {
      TEST_ASSERT_EQUAL_UINT8_ARRAY(rgb[i], &rec.last.rgb[i * 3], 3);
    }
    TEST_ASSERT_EQUAL_UINT8(0, rec.last.rgb[6 * 3]);
    c->closed(0);
  }
}

static void test_rgb565_native_byte_at_a_time() {
  const Order orders[2] = {Order::Little, Order::Big};
  for (Order order : orders) {
    rec.reset();
    StreamSink* c = connect();
    std::size_t n = putHeader(wire, 3, 128, 32, kNative565, order);
    for (std::uint32_t i = 0; i < 128u * 32u; ++i, n += 2) {
      put16(wire + n, value565(i), order);
      expand565(value565(i), &want.rgb[i * 3]);
    }
    TEST_ASSERT_TRUE(feedChunks(c, wire, n, 1));
    TEST_ASSERT_EQUAL_INT(1, rec.submits);
    assertShown();
    // Odd-sized pieces split every other pixel.
    TEST_ASSERT_TRUE(feedChunks(c, wire, n, 3));
    TEST_ASSERT_EQUAL_INT(2, rec.submits);
    assertShown();
    c->closed(0);
  }
}

static void test_big_endian_rgb24() {
  StreamSink* c = connect();
  const std::size_t n = putNative24(wire, 5, Order::Big);
  TEST_ASSERT_TRUE(feedChunks(c, wire, n, 1000));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  wantNative24(5);
  assertShown();
}

// ------------------------------------------------------------------ sizes ---

// Source pixel (sx, sy), channel ch, of the 256x64 RGB24 test picture.
static std::uint8_t halfSource(int sx, int sy, int ch) {
  return static_cast<std::uint8_t>(sx * 3 + sy * 7 + ch * 31 + (sx * sy) % 5);
}

static void test_256x64_rgb24_is_halved_with_a_box_filter() {
  std::size_t n = putHeader(wire, 2, 256, 64, 256u * 64u * 3u);
  for (int sy = 0; sy < 64; ++sy) {
    for (int sx = 0; sx < 256; ++sx) {
      for (int ch = 0; ch < 3; ++ch) wire[n++] = halfSource(sx, sy, ch);
    }
  }
  // Each output pixel: the four source pixels of its 2x2 block, summed,
  // plus 2, divided by 4.
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      for (int ch = 0; ch < 3; ++ch) {
        const unsigned sum =
            halfSource(2 * x, 2 * y, ch) + halfSource(2 * x + 1, 2 * y, ch) +
            halfSource(2 * x, 2 * y + 1, ch) +
            halfSource(2 * x + 1, 2 * y + 1, ch);
        want.px(x, y)[ch] = static_cast<std::uint8_t>((sum + 2) / 4);
      }
    }
  }

  StreamSink* c = connect();
  TEST_ASSERT_TRUE(c->feed(wire, n, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  assertShown();

  TEST_ASSERT_TRUE(feedRagged(c, wire, n, 42));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  assertShown();

  rec.last.fill(0xEE, 0xEE, 0xEE);
  TEST_ASSERT_TRUE(feedChunks(c, wire, n, 1));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);
  assertShown();
}

static void test_256x64_box_filter_rounding() {
  // Blocks worked out by hand. Red channel of the four pixels of a block,
  // and the result.
  struct Block {
    int x, y;
    std::uint8_t a, b, c, d;
    std::uint8_t out;
  };
  const Block blocks[] = {
      {0, 0, 255, 255, 255, 255, 255},  // 1020 / 4
      {1, 0, 0, 0, 0, 1, 0},            // 1 / 4 = 0.25 -> 0
      {2, 0, 0, 0, 1, 1, 1},            // 0.5 -> 1 (half rounds up)
      {3, 0, 1, 1, 1, 0, 1},            // 0.75 -> 1
      {127, 0, 255, 0, 0, 0, 64},       // 63.75 -> 64
      {0, 31, 0, 0, 255, 255, 128},     // 127.5 -> 128
      {127, 31, 10, 20, 30, 40, 25},    // corner block
  };
  std::size_t n = putHeader(wire, 2, 256, 64, 256u * 64u * 3u);
  std::memset(wire + n, 0, 256u * 64u * 3u);
  for (const Block& b : blocks) {
    const std::size_t top =
        n + (static_cast<std::size_t>(2 * b.y) * 256 + 2 * b.x) * 3;
    const std::size_t bottom = top + 256 * 3;
    wire[top] = b.a;
    wire[top + 3] = b.b;
    wire[bottom] = b.c;
    wire[bottom + 3] = b.d;
    want.px(b.x, b.y)[0] = b.out;
  }
  n += 256u * 64u * 3u;

  StreamSink* c = connect();
  TEST_ASSERT_TRUE(c->feed(wire, n, 0));
  assertShown();
}

static void test_256x64_rgb565() {
  const Order orders[2] = {Order::Little, Order::Big};
  for (Order order : orders) {
    rec.reset();
    std::size_t n = putHeader(wire, 3, 256, 64, 256u * 64u * 2u, order);
    for (std::uint32_t i = 0; i < 256u * 64u; ++i, n += 2) {
      put16(wire + n, value565(i), order);
    }
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        unsigned sum[3] = {0, 0, 0};
        for (int dy = 0; dy < 2; ++dy) {
          for (int dx = 0; dx < 2; ++dx) {
            std::uint8_t rgb[3];
            expand565(value565(static_cast<std::uint32_t>(
                          (2 * y + dy) * 256 + 2 * x + dx)),
                      rgb);
            for (int ch = 0; ch < 3; ++ch) sum[ch] += rgb[ch];
          }
        }
        for (int ch = 0; ch < 3; ++ch) {
          want.px(x, y)[ch] = static_cast<std::uint8_t>((sum[ch] + 2) / 4);
        }
      }
    }
    StreamSink* c = connect();
    TEST_ASSERT_TRUE(feedRagged(c, wire, n, 7));
    TEST_ASSERT_EQUAL_INT(1, rec.submits);
    assertShown();
    c->closed(0);
  }
}

static void test_128x16_is_centred_vertically() {
  StreamSink* c = connect();
  // A full bright frame first: the bars above and below must not keep it.
  std::size_t n = putHeader(wire, 2, 128, 32, kNative24);
  std::memset(wire + n, 0xFF, kNative24);
  TEST_ASSERT_TRUE(c->feed(wire, n + kNative24, 0));

  n = putHeader(wire, 2, 128, 16, 128u * 16u * 3u);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      wire[n++] = 200;
      wire[n++] = static_cast<std::uint8_t>(x);
      wire[n++] = static_cast<std::uint8_t>(y);
      want.set(x, y + 8, 200, static_cast<std::uint8_t>(x),
               static_cast<std::uint8_t>(y));
    }
  }
  TEST_ASSERT_TRUE(feedChunks(c, wire, n, 1));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  assertShown();  // rows 0 to 7 and 24 to 31 are black
}

static void test_128x16_rgb565() {
  StreamSink* c = connect();
  std::size_t n = putHeader(wire, 3, 128, 16, 128u * 16u * 2u, Order::Big);
  for (std::uint32_t i = 0; i < 128u * 16u; ++i, n += 2) {
    put16(wire + n, value565(i), Order::Big);
    expand565(value565(i), &want.rgb[(i + 8u * 128u) * 3]);
  }
  TEST_ASSERT_TRUE(feedRagged(c, wire, n, 3));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  assertShown();
}

static void test_other_sizes_are_read_and_dropped_in_sync() {
  StreamSink* c = connect();
  struct Size {
    std::uint16_t w, h;
  };
  const Size sizes[] = {{4, 2},   {64, 32},  {128, 64}, {192, 64}, {256, 32},
                        {32, 128}, {1, 1},    {0, 0},    {128, 0},  {0, 32},
                        {127, 32}, {128, 31}, {64, 16},  {129, 33}};
  std::memset(wire, 0xFF, sizeof(wire));
  std::uint32_t dropped = 0;
  for (std::uint32_t mode = 2; mode <= 3; ++mode) {
    for (const Size& s : sizes) {
      const std::uint32_t length = static_cast<std::uint32_t>(s.w) * s.h *
                                   (mode == 3 ? 2u : 3u);
      TEST_ASSERT_TRUE(length + 25 <= sizeof(wire));
      putHeader(wire, mode, s.w, s.h, length);
      TEST_ASSERT_TRUE(feedChunks(c, wire, 25 + length, 500));
      std::memset(wire, 0xFF, 25);
      ++dropped;
      TEST_ASSERT_EQUAL_UINT32(dropped, server->stats().frames_dropped_size);
    }
  }
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  // Still in sync after 28 frames of other sizes.
  TEST_ASSERT_TRUE(showNative(c, 3));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  wantNative24(3);
  assertShown();
}

static void test_large_unsupported_frame_is_skipped() {
  // 1024x768 RGB24: 2 359 296 payload bytes, read and dropped.
  StreamSink* c = connect();
  std::uint8_t hdr[dmdstream::kHeaderBytes];
  const std::uint32_t length = 1024u * 768u * 3u;
  putHeader(hdr, 2, 1024, 768, length, Order::Big);
  TEST_ASSERT_TRUE(c->feed(hdr, sizeof(hdr), 0));
  std::memset(wire, 0x5A, sizeof(wire));
  std::uint32_t left = length;
  while (left > 0) {
    const std::uint32_t n = left > 4096u ? 4096u : left;
    TEST_ASSERT_TRUE(c->feed(wire, n, 0));
    left -= n;
  }
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_dropped_size);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_TRUE(showNative(c, 2));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

// --------------------------------------------------------- bad connections ---

static void test_mode_1_is_refused() {
  const Order orders[2] = {Order::Little, Order::Big};
  std::uint32_t refused = 0;
  for (Order order : orders) {
    StreamSink* c = connect();
    std::uint8_t hdr[dmdstream::kHeaderBytes];
    putHeader(hdr, 1, 0, 0, 0, order);
    TEST_ASSERT_TRUE(c->feed(hdr, 24, 5));
    TEST_ASSERT_FALSE(c->feed(hdr + 24, 1, 5));  // closed at the 25th byte
    ++refused;
    TEST_ASSERT_EQUAL_UINT32(refused, server->stats().closed_mode_data);
    // It keeps saying "close" until the transport does.
    TEST_ASSERT_FALSE(showNative(c, 9));
    c->closed(6);
  }
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_EQUAL_INT(0, server->connections());
}

static void test_bad_magic_closes_at_the_first_wrong_byte() {
  StreamSink* http = connect();
  const char* get = "GET / HTTP/1.1\r\n";
  TEST_ASSERT_FALSE(
      http->feed(reinterpret_cast<const std::uint8_t*>(get), 1, 0));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_bad_magic);
  http->closed(0);

  // Right for eight bytes, wrong at the ninth.
  StreamSink* c = connect();
  const std::uint8_t almost[] = {'D', 'M', 'D', 'S', 't', 'r', 'e', 'a', 'X'};
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE(c->feed(&almost[i], 1, 0));
  TEST_ASSERT_FALSE(c->feed(&almost[8], 1, 0));
  TEST_ASSERT_EQUAL_UINT32(2, server->stats().closed_bad_magic);
  c->closed(0);

  // The terminating zero is part of the magic.
  StreamSink* d = connect();
  const std::uint8_t unterminated[] = {'D', 'M', 'D', 'S', 't',
                                       'r', 'e', 'a', 'm', '1'};
  TEST_ASSERT_FALSE(d->feed(unterminated, sizeof(unterminated), 0));
  TEST_ASSERT_EQUAL_UINT32(3, server->stats().closed_bad_magic);
  d->closed(0);

  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
}

static void test_bad_version_closes_at_its_byte() {
  StreamSink* c = connect();
  std::uint8_t hdr[dmdstream::kHeaderBytes];
  putHeader(hdr, 2, 128, 32, kNative24);
  hdr[10] = 2;
  TEST_ASSERT_TRUE(c->feed(hdr, 10, 0));
  TEST_ASSERT_FALSE(c->feed(hdr + 10, 1, 0));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_bad_version);
  c->closed(0);
}

static void test_bad_mode_closes() {
  const std::uint32_t modes[] = {0, 4, 0x02000002u};
  std::uint32_t closed = 0;
  for (std::uint32_t mode : modes) {
    StreamSink* c = connect();
    const std::size_t n = putHeader(wire, mode, 128, 32, kNative24);
    fillNative24(wire + n, 1);
    TEST_ASSERT_FALSE(c->feed(wire, n + kNative24, 0));
    ++closed;
    TEST_ASSERT_EQUAL_UINT32(closed, server->stats().closed_bad_mode);
    c->closed(0);
  }
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
}

static void test_bad_length_closes() {
  StreamSink* c = connect();
  // 128x32 RGB24 announced with the length of an RGB565 frame.
  const std::size_t n = putHeader(wire, 2, 128, 32, kNative565);
  fillNative24(wire + n, 1);
  TEST_ASSERT_FALSE(c->feed(wire, n + kNative565, 0));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_bad_length);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);
  c->closed(0);

  // An unsupported size with a wrong length is closed too, not skipped.
  StreamSink* d = connect();
  putHeader(wire, 2, 4, 2, 25);
  TEST_ASSERT_FALSE(d->feed(wire, 25, 0));
  TEST_ASSERT_EQUAL_UINT32(2, server->stats().closed_bad_length);
  d->closed(0);
}

static void test_bad_header_after_good_frames_closes_and_releases() {
  StreamSink* c = connect();
  TEST_ASSERT_TRUE(showNative(c, 1, 10));
  std::size_t n = putNative24(wire, 2);
  std::memcpy(wire + n, "garbage", 7);
  // The good frame in the same buffer is shown, then the connection goes.
  TEST_ASSERT_FALSE(c->feed(wire, n + 7, 20));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_bad_magic);
  // It was the only connection: the display is given back at once.
  TEST_ASSERT_EQUAL_STRING("SSR", rec.log);
  TEST_ASSERT_EQUAL_UINT32(20, rec.last_release_ms);
  c->closed(30);
  TEST_ASSERT_EQUAL_STRING("SSR", rec.log);  // not released twice
}

// ---------------------------------------------------- several connections ---

static void test_newest_connection_is_shown_and_older_resumes() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  TEST_ASSERT_EQUAL_UINT8(1, rec.last.rgb[0]);

  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 2));
  TEST_ASSERT_EQUAL_UINT8(2, rec.last.rgb[0]);

  // a is paused: its frames are read (it stays connected) and not shown.
  TEST_ASSERT_TRUE(showNative(a, 3));
  TEST_ASSERT_TRUE(showNative(a, 4));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  TEST_ASSERT_EQUAL_UINT8(2, rec.last.rgb[0]);
  TEST_ASSERT_EQUAL_UINT32(2, server->stats().frames_dropped_paused);

  // b closes: no release while a is still there, and a's next frame shows.
  b->closed(100);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_TRUE(showNative(a, 5));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);
  wantNative24(5);
  assertShown();

  // a closes: it was the last one.
  a->closed(200);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);
  TEST_ASSERT_TRUE(rec.last_src == Source::Stream);
  TEST_ASSERT_EQUAL_UINT32(200, rec.last_release_ms);
  TEST_ASSERT_EQUAL_STRING("SSSR", rec.log);
}

static void test_three_connections_resume_in_reverse_order() {
  StreamSink* a = connect();
  StreamSink* b = connect();
  StreamSink* c = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  TEST_ASSERT_TRUE(showNative(b, 2));
  TEST_ASSERT_TRUE(showNative(c, 3));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);

  TEST_ASSERT_TRUE(showNative(a, 11));  // paused
  TEST_ASSERT_TRUE(showNative(b, 12));  // paused
  TEST_ASSERT_EQUAL_INT(3, rec.submits);

  c->closed(0);
  TEST_ASSERT_TRUE(showNative(a, 21));  // still paused: b is newer
  TEST_ASSERT_EQUAL_INT(3, rec.submits);
  TEST_ASSERT_TRUE(showNative(b, 22));
  TEST_ASSERT_EQUAL_INT(4, rec.submits);
  TEST_ASSERT_EQUAL_UINT8(22, rec.last.rgb[0]);

  b->closed(0);
  TEST_ASSERT_TRUE(showNative(a, 31));
  TEST_ASSERT_EQUAL_INT(5, rec.submits);
  TEST_ASSERT_EQUAL_UINT8(31, rec.last.rgb[0]);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);

  a->closed(0);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);
}

static void test_older_connection_closing_changes_nothing() {
  StreamSink* a = connect();
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  TEST_ASSERT_TRUE(showNative(b, 2));
  a->closed(0);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_TRUE(showNative(b, 3));
  TEST_ASSERT_EQUAL_UINT8(3, rec.last.rgb[0]);
  b->closed(0);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);
}

static void test_recency_is_by_connection_not_by_last_frame() {
  // a sends after b connected and sent: b is still the one shown.
  StreamSink* a = connect();
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 2));
  TEST_ASSERT_TRUE(showNative(a, 1));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  TEST_ASSERT_EQUAL_UINT8(2, rec.last.rgb[0]);
}

static void test_silent_connection_does_not_take_the_display() {
  // A peer that connects and sends nothing (a port probe) pauses nobody.
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  StreamSink* probe = connect();
  TEST_ASSERT_TRUE(showNative(a, 2));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);

  // Not even with a partial header.
  TEST_ASSERT_TRUE(probe->feed(kReadmeExample, 24, 0));
  TEST_ASSERT_TRUE(showNative(a, 3));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);

  // Its first complete header makes it the one shown.
  TEST_ASSERT_TRUE(probe->feed(kReadmeExample + 24, 1, 0));
  TEST_ASSERT_TRUE(showNative(a, 4));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);

  probe->closed(0);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_TRUE(showNative(a, 5));
  TEST_ASSERT_EQUAL_INT(4, rec.submits);
}

static void test_garbage_connection_does_not_disturb_the_stream() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  StreamSink* bad = connect();
  const std::uint8_t junk[4] = {0x16, 0x03, 0x01, 0x02};  // a TLS hello
  TEST_ASSERT_FALSE(bad->feed(junk, sizeof(junk), 0));
  bad->closed(0);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_TRUE(showNative(a, 2));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
}

// ---------------------------------------------- switching inside a frame ---

static void test_frame_interrupted_by_a_newer_connection_is_not_shown() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));

  // a is half-way through its next frame when b connects and shows one.
  const std::size_t n = putNative24(a_frame, 2);
  TEST_ASSERT_TRUE(a->feed(a_frame, n / 2, 0));

  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 3));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  b->closed(0);

  // The rest of a's frame arrives. Its first half was overwritten by b's
  // frame, so it must not be shown.
  TEST_ASSERT_TRUE(a->feed(a_frame + n / 2, n - n / 2, 0));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_dropped_paused);

  // a's next whole frame is shown.
  TEST_ASSERT_TRUE(showNative(a, 4));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);
  wantNative24(4);
  assertShown();
}

static void test_bytes_received_while_paused_are_not_shown() {
  StreamSink* a = connect();
  const std::size_t n = putNative24(a_frame, 2);
  TEST_ASSERT_TRUE(a->feed(a_frame, 1000, 0));

  // b takes the display with a frame of a size that is not shown, so the
  // working frame is untouched; but a keeps sending while paused.
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(b->feed(kReadmeExample, sizeof(kReadmeExample), 0));
  TEST_ASSERT_TRUE(a->feed(a_frame + 1000, 1000, 0));
  b->closed(0);

  TEST_ASSERT_TRUE(a->feed(a_frame + 2000, n - 2000, 0));
  TEST_ASSERT_EQUAL_INT(0, rec.submits);  // 1000 bytes of it were dropped
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_dropped_paused);

  TEST_ASSERT_TRUE(a->feed(a_frame, n, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

static void test_untouched_frame_survives_a_brief_newcomer() {
  StreamSink* a = connect();
  const std::size_t n = putNative24(a_frame, 2);
  TEST_ASSERT_TRUE(a->feed(a_frame, 5000, 0));

  // A newcomer connects, sends a frame of a size that is not shown, and
  // leaves, all between two of a's chunks. a lost no bytes and the working
  // frame was not touched: a's frame is whole and is shown.
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(b->feed(kReadmeExample, sizeof(kReadmeExample), 0));
  b->closed(0);
  StreamSink* probe = connect();
  probe->closed(0);

  TEST_ASSERT_TRUE(a->feed(a_frame + 5000, n - 5000, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  wantNative24(2);
  assertShown();
}

static void test_connection_closing_inside_a_frame() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  const std::size_t n = putNative24(wire, 2);
  TEST_ASSERT_TRUE(a->feed(wire, n - 100, 0));
  a->closed(50);
  TEST_ASSERT_EQUAL_INT(1, rec.submits);  // the cut frame is never shown
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_cut);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);

  // The slot starts clean for the next peer: no left-over payload count.
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 3));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  wantNative24(3);
  assertShown();
}

static void test_slot_reuse_forgets_a_partial_header() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(a->feed(kReadmeExample, 13, 0));
  a->closed(0);
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 3));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
}

static void test_slot_reuse_starts_silent() {
  // b showed frames and left. The peer that gets b's slot has sent nothing
  // yet, so it does not pause a.
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 2));
  b->closed(0);
  StreamSink* c = connect();
  TEST_ASSERT_EQUAL_PTR(b, c);
  TEST_ASSERT_TRUE(showNative(a, 3));
  TEST_ASSERT_EQUAL_INT(3, rec.submits);
  TEST_ASSERT_EQUAL_UINT8(3, rec.last.rgb[0]);
}

static void test_abandoned_rgb565_frame_leaves_no_residue() {
  // a loses the display with half a pixel received. Its next frame must not
  // start with that stray byte.
  StreamSink* a = connect();
  std::size_t n = putHeader(a_frame, 3, 128, 32, kNative565);
  for (std::uint32_t i = 0; i < 128u * 32u; ++i, n += 2) {
    put16(a_frame + n, value565(i), Order::Little);
    expand565(value565(i), &want.rgb[i * 3]);
  }
  TEST_ASSERT_TRUE(a->feed(a_frame, 25 + 1001, 0));  // 500 pixels and a byte

  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 2));
  TEST_ASSERT_TRUE(a->feed(a_frame + 25 + 1001, 3000, 0));  // while paused
  b->closed(0);
  TEST_ASSERT_TRUE(a->feed(a_frame + 25 + 4001, n - 25 - 4001, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);  // b's frame only

  TEST_ASSERT_TRUE(a->feed(a_frame, n, 0));
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
  assertShown();
}

static void test_abandoned_256x64_frame_leaves_no_residue() {
  // a loses the display in the middle of a row pair, with sums pending. Its
  // next frame must not have them added in.
  std::size_t n = putHeader(wire, 2, 256, 64, 256u * 64u * 3u);
  std::memset(wire + n, 200, 256u * 64u * 3u);
  n += 256u * 64u * 3u;

  StreamSink* a = connect();
  TEST_ASSERT_TRUE(a->feed(wire, 25 + 256 * 3 + 300, 0));  // a row and a bit
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(b->feed(kReadmeExample, sizeof(kReadmeExample), 0));
  TEST_ASSERT_TRUE(a->feed(wire + 25 + 256 * 3 + 300, 10, 0));  // while paused
  b->closed(0);
  TEST_ASSERT_TRUE(
      a->feed(wire + 25 + 256 * 3 + 310, n - (25 + 256 * 3 + 310), 0));
  TEST_ASSERT_EQUAL_INT(0, rec.submits);

  TEST_ASSERT_TRUE(a->feed(wire, n, 0));
  TEST_ASSERT_EQUAL_INT(1, rec.submits);
  want.fill(200, 200, 200);
  assertShown();
}

// -------------------------------------------------------- disconnectOthers ---

static void test_disconnect_others_closes_older_connections() {
  StreamSink* a = connect();
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  TEST_ASSERT_TRUE(showNative(b, 2));
  StreamSink* k = connect();
  TEST_ASSERT_TRUE(showNative(k, 3, 0, false, true));
  TEST_ASSERT_EQUAL_UINT32(2, server->stats().closed_by_other);
  TEST_ASSERT_EQUAL_UINT8(3, rec.last.rgb[0]);

  // The older connections are told to close the next time they send.
  TEST_ASSERT_FALSE(showNative(a, 4));
  TEST_ASSERT_FALSE(b->feed(wire, 1, 0));
  a->closed(0);
  b->closed(0);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_EQUAL_INT(1, server->connections());

  TEST_ASSERT_TRUE(showNative(k, 5));
  TEST_ASSERT_EQUAL_UINT8(5, rec.last.rgb[0]);
  k->closed(9);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);
}

static void test_disconnect_others_release_does_not_wait_for_zombies() {
  // k closes while the connections it disconnected have not been closed by
  // the transport yet: k was the last one that could show anything.
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  StreamSink* k = connect();
  TEST_ASSERT_TRUE(showNative(k, 2, 0, false, true));
  k->closed(70);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);
  TEST_ASSERT_EQUAL_UINT32(70, rec.last_release_ms);
  TEST_ASSERT_EQUAL_INT(1, server->connections());  // a's slot is still taken

  TEST_ASSERT_FALSE(showNative(a, 3));  // a does not come back
  a->closed(80);
  TEST_ASSERT_EQUAL_INT(1, rec.releases);
  TEST_ASSERT_EQUAL_INT(0, server->connections());
  TEST_ASSERT_EQUAL_INT(2, rec.submits);
}

static void test_disconnect_others_from_a_paused_connection_is_ignored() {
  StreamSink* oldest = connect();
  TEST_ASSERT_TRUE(showNative(oldest, 9));
  StreamSink* a = connect();
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 2));
  // a is not the one shown: its flag closes nobody, older or newer.
  TEST_ASSERT_TRUE(showNative(a, 1, 0, false, true));
  TEST_ASSERT_EQUAL_UINT32(0, server->stats().closed_by_other);
  TEST_ASSERT_TRUE(showNative(oldest, 9));
  TEST_ASSERT_TRUE(showNative(b, 3));
  TEST_ASSERT_EQUAL_UINT8(3, rec.last.rgb[0]);
  // When a is the one shown, the same flag is acted on.
  b->closed(0);
  TEST_ASSERT_TRUE(showNative(a, 4, 0, false, true));
  TEST_ASSERT_EQUAL_UINT8(4, rec.last.rgb[0]);
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_by_other);
  TEST_ASSERT_FALSE(showNative(oldest, 9));
}

static void test_disconnect_others_spares_newer_connections() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  StreamSink* k = connect();
  StreamSink* n = connect();  // accepted after k, silent so far
  TEST_ASSERT_TRUE(showNative(k, 2, 0, false, true));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_by_other);  // a only
  TEST_ASSERT_FALSE(showNative(a, 3));

  // k repeating the flag closes nobody: n is newer than k.
  TEST_ASSERT_TRUE(showNative(k, 4, 0, false, true));
  TEST_ASSERT_TRUE(showNative(n, 5));
  TEST_ASSERT_EQUAL_UINT8(5, rec.last.rgb[0]);
  TEST_ASSERT_TRUE(showNative(k, 6, 0, false, true));  // paused now
  TEST_ASSERT_TRUE(showNative(n, 7));
  TEST_ASSERT_EQUAL_UINT8(7, rec.last.rgb[0]);
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_by_other);
}

static void test_disconnect_others_on_a_frame_that_is_not_shown() {
  // The flag belongs to the connection, not to the picture: it is acted on
  // even when the frame carrying it has a size that is dropped.
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  StreamSink* k = connect();
  std::uint8_t hdr[dmdstream::kHeaderBytes];
  putHeader(hdr, 2, 0, 0, 0, Order::Big, false, true);
  TEST_ASSERT_TRUE(k->feed(hdr, sizeof(hdr), 0));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().closed_by_other);
  TEST_ASSERT_FALSE(showNative(a, 2));
}

// ------------------------------------------------------------------- pool ---

static void test_pool_is_fixed_and_slots_are_reused() {
  StreamSink* c[DmdStreamServer::kMaxConnections];
  for (int i = 0; i < DmdStreamServer::kMaxConnections; ++i) {
    c[i] = connect();
    for (int j = 0; j < i; ++j) TEST_ASSERT_TRUE(c[i] != c[j]);
  }
  TEST_ASSERT_EQUAL_INT(DmdStreamServer::kMaxConnections,
                        server->connections());
  TEST_ASSERT_NULL(server->accept(peer, 0));
  TEST_ASSERT_NULL(server->accept(peer, 0));
  TEST_ASSERT_EQUAL_UINT32(2, server->stats().refused_full);
  TEST_ASSERT_EQUAL_UINT32(4, server->stats().accepted);

  // The newest still wins with the pool full.
  TEST_ASSERT_TRUE(showNative(c[0], 1));
  TEST_ASSERT_TRUE(showNative(c[3], 4));
  TEST_ASSERT_TRUE(showNative(c[0], 5));
  TEST_ASSERT_EQUAL_UINT8(4, rec.last.rgb[0]);

  c[1]->closed(0);
  TEST_ASSERT_EQUAL_INT(3, server->connections());
  StreamSink* again = connect();
  TEST_ASSERT_EQUAL_PTR(c[1], again);  // the freed slot
  // The reused slot is the newest connection now.
  TEST_ASSERT_TRUE(showNative(again, 9));
  TEST_ASSERT_EQUAL_UINT8(9, rec.last.rgb[0]);
  TEST_ASSERT_TRUE(showNative(c[3], 10));
  TEST_ASSERT_EQUAL_UINT8(9, rec.last.rgb[0]);
}

static void test_many_connections_one_after_another() {
  for (int i = 0; i < 50; ++i) {
    StreamSink* c = connect();
    TEST_ASSERT_TRUE(showNative(c, static_cast<std::uint8_t>(i + 1)));
    c->closed(0);
  }
  TEST_ASSERT_EQUAL_INT(50, rec.submits);
  TEST_ASSERT_EQUAL_INT(50, rec.releases);
  TEST_ASSERT_EQUAL_INT(0, server->connections());
  TEST_ASSERT_EQUAL_UINT32(50, server->stats().accepted);
}

// --------------------------------------------------- release and buffered ---

static void test_release_when_the_last_connection_closes() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1, 100));
  a->closed(500);
  TEST_ASSERT_EQUAL_STRING("SR", rec.log);
  TEST_ASSERT_TRUE(rec.last_src == Source::Stream);
  TEST_ASSERT_EQUAL_UINT32(500, rec.last_release_ms);
}

static void test_no_release_when_nothing_was_shown() {
  // Connected and left without a frame: the display was never taken, and a
  // release here would cut off a DDP sender sharing the Stream source.
  StreamSink* a = connect();
  a->closed(0);
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(b->feed(kReadmeExample, sizeof(kReadmeExample), 0));
  b->closed(0);
  StreamSink* c = connect();
  const std::size_t n = putNative24(wire, 1);
  TEST_ASSERT_TRUE(c->feed(wire, n - 1, 0));  // all but the last byte
  c->closed(0);
  TEST_ASSERT_EQUAL_INT(0, rec.releases);
  TEST_ASSERT_EQUAL_INT(0, rec.submits);

  // After a release, a second closing connection does not release again.
  StreamSink* d = connect();
  TEST_ASSERT_TRUE(showNative(d, 1));
  d->closed(0);
  StreamSink* e = connect();
  e->closed(0);
  TEST_ASSERT_EQUAL_STRING("SR", rec.log);
}

static void test_buffered_frame_is_not_released_on_close() {
  // buffered = 1: the frame stays after the peer has gone. netdmd does not
  // release, so it stays until the compositor's stream timeout.
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1, 0, true));
  a->closed(10);
  TEST_ASSERT_EQUAL_STRING("S", rec.log);

  // Either byte order, and any non-zero value counts.
  StreamSink* b = connect();
  std::size_t n = putNative24(wire, 2, Order::Big, true);
  wire[19] = 0x80;
  TEST_ASSERT_TRUE(b->feed(wire, n, 0));
  b->closed(20);
  TEST_ASSERT_EQUAL_STRING("SS", rec.log);
}

static void test_buffered_applies_to_the_last_frame_shown() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1, 0, true));
  TEST_ASSERT_TRUE(showNative(a, 2, 0, false));
  a->closed(0);
  TEST_ASSERT_EQUAL_STRING("SSR", rec.log);

  rec.reset();
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 1, 0, false));
  TEST_ASSERT_TRUE(showNative(b, 2, 0, true));
  // A later frame that is never shown (wrong size) does not change that:
  // the buffered frame is still what is on the display.
  std::uint8_t hdr[dmdstream::kHeaderBytes];
  putHeader(hdr, 2, 0, 0, 0, Order::Little, false);
  TEST_ASSERT_TRUE(b->feed(hdr, sizeof(hdr), 0));
  b->closed(0);
  TEST_ASSERT_EQUAL_STRING("SS", rec.log);
}

static void test_buffered_frame_is_not_brought_back_later() {
  // dmdserver would show a's buffered frame again when b leaves. netdmd
  // keeps no copy: b's close gives the display back.
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1, 0, true));
  a->closed(0);
  StreamSink* b = connect();
  TEST_ASSERT_TRUE(showNative(b, 2, 0, false));
  b->closed(0);
  TEST_ASSERT_EQUAL_STRING("SSR", rec.log);
}

static void test_stats_reset() {
  StreamSink* a = connect();
  TEST_ASSERT_TRUE(showNative(a, 1));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().accepted);
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_shown);
  server->resetStats();
  TEST_ASSERT_EQUAL_UINT32(0, server->stats().accepted);
  TEST_ASSERT_EQUAL_UINT32(0, server->stats().frames_shown);
  TEST_ASSERT_TRUE(showNative(a, 2));
  TEST_ASSERT_EQUAL_UINT32(1, server->stats().frames_shown);
}

static int runAll() {
  UNITY_BEGIN();
  RUN_TEST(test_readme_example_header);
  RUN_TEST(test_readme_example_stream_is_read_and_dropped);
  RUN_TEST(test_readme_example_one_byte_at_a_time);
  RUN_TEST(test_header_both_byte_orders);
  RUN_TEST(test_header_errors);
  RUN_TEST(test_native_rgb24_in_one_buffer);
  RUN_TEST(test_one_byte_at_a_time);
  RUN_TEST(test_several_frames_in_one_buffer);
  RUN_TEST(test_frame_boundary_inside_a_chunk);
  RUN_TEST(test_mixed_stream_in_ragged_chunks);
  RUN_TEST(test_empty_feed_is_harmless);
  RUN_TEST(test_rgb565_known_values);
  RUN_TEST(test_rgb565_native_byte_at_a_time);
  RUN_TEST(test_big_endian_rgb24);
  RUN_TEST(test_256x64_rgb24_is_halved_with_a_box_filter);
  RUN_TEST(test_256x64_box_filter_rounding);
  RUN_TEST(test_256x64_rgb565);
  RUN_TEST(test_128x16_is_centred_vertically);
  RUN_TEST(test_128x16_rgb565);
  RUN_TEST(test_other_sizes_are_read_and_dropped_in_sync);
  RUN_TEST(test_large_unsupported_frame_is_skipped);
  RUN_TEST(test_mode_1_is_refused);
  RUN_TEST(test_bad_magic_closes_at_the_first_wrong_byte);
  RUN_TEST(test_bad_version_closes_at_its_byte);
  RUN_TEST(test_bad_mode_closes);
  RUN_TEST(test_bad_length_closes);
  RUN_TEST(test_bad_header_after_good_frames_closes_and_releases);
  RUN_TEST(test_newest_connection_is_shown_and_older_resumes);
  RUN_TEST(test_three_connections_resume_in_reverse_order);
  RUN_TEST(test_older_connection_closing_changes_nothing);
  RUN_TEST(test_recency_is_by_connection_not_by_last_frame);
  RUN_TEST(test_silent_connection_does_not_take_the_display);
  RUN_TEST(test_garbage_connection_does_not_disturb_the_stream);
  RUN_TEST(test_frame_interrupted_by_a_newer_connection_is_not_shown);
  RUN_TEST(test_bytes_received_while_paused_are_not_shown);
  RUN_TEST(test_untouched_frame_survives_a_brief_newcomer);
  RUN_TEST(test_connection_closing_inside_a_frame);
  RUN_TEST(test_slot_reuse_forgets_a_partial_header);
  RUN_TEST(test_slot_reuse_starts_silent);
  RUN_TEST(test_abandoned_rgb565_frame_leaves_no_residue);
  RUN_TEST(test_abandoned_256x64_frame_leaves_no_residue);
  RUN_TEST(test_disconnect_others_closes_older_connections);
  RUN_TEST(test_disconnect_others_release_does_not_wait_for_zombies);
  RUN_TEST(test_disconnect_others_from_a_paused_connection_is_ignored);
  RUN_TEST(test_disconnect_others_spares_newer_connections);
  RUN_TEST(test_disconnect_others_on_a_frame_that_is_not_shown);
  RUN_TEST(test_pool_is_fixed_and_slots_are_reused);
  RUN_TEST(test_many_connections_one_after_another);
  RUN_TEST(test_release_when_the_last_connection_closes);
  RUN_TEST(test_no_release_when_nothing_was_shown);
  RUN_TEST(test_buffered_frame_is_not_released_on_close);
  RUN_TEST(test_buffered_applies_to_the_last_frame_shown);
  RUN_TEST(test_buffered_frame_is_not_brought_back_later);
  RUN_TEST(test_stats_reset);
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
