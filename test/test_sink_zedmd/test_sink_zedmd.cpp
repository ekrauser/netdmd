// Unit tests for the ZeDMD network sink. They show the sink agrees with the
// reading of the protocol in docs/zedmd.md. Agreement with the real host
// library is shown separately, by tools/pinball/run.sh.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "netdmd/sink_zedmd.h"

using netdmd::ByteWriter;
using netdmd::Frame;
using netdmd::FrameTarget;
using netdmd::Source;
using netdmd::StreamSink;
using netdmd::zedmd::Device;
using netdmd::zedmd::Settings;
using netdmd::zedmd::Transport;

namespace {

typedef std::vector<std::uint8_t> Bytes;

class FakeTarget final : public FrameTarget {
 public:
  void submit(Source src, const Frame& frame, std::uint32_t now_ms) override {
    ++submits;
    source = src;
    last = frame;
    last_ms = now_ms;
  }
  void release(Source src, std::uint32_t now_ms) override {
    ++releases;
    released = src;
    release_ms = now_ms;
  }
  void reset() {
    submits = 0;
    releases = 0;
    last.fill(0xEE, 0xEE, 0xEE);
  }

  int submits = 0;
  int releases = 0;
  Source source = Source::Idle;
  Source released = Source::Idle;
  std::uint32_t last_ms = 0;
  std::uint32_t release_ms = 0;
  Frame last;
};

class FakeWriter final : public ByteWriter {
 public:
  bool write(const std::uint8_t* data, std::size_t len) override {
    ++writes;
    text.append(reinterpret_cast<const char*>(data), len);
    return true;
  }
  int writes = 0;
  std::string text;
};

FakeTarget target;
Frame ref;       // what the host wants on the display
Frame expected;  // what the display should then hold

// A fresh Device in static storage for each test: a Device holds frames and
// does not belong on the stack.
alignas(Device) unsigned char device_storage[sizeof(Device)];
Device* dev = nullptr;

Device& makeDevice(const Settings& settings) {
  dev = new (device_storage) Device(target, settings);
  return *dev;
}
Device& makeDevice() { return makeDevice(Settings()); }

Settings udpSettings() {
  Settings s;
  s.transport = Transport::Udp;
  return s;
}

// ---- building what a host sends ------------------------------------------

void append(Bytes& to, const Bytes& from) {
  to.insert(to.end(), from.begin(), from.end());
}

Bytes frameMark() { return Bytes{'F', 'R', 'A', 'M', 'E'}; }

Bytes command(std::uint8_t cmd, const Bytes& payload = Bytes(),
              bool compressed = false) {
  Bytes b{'Z', 'e', 'D', 'M', 'D', cmd,
          static_cast<std::uint8_t>(payload.size() >> 8),
          static_cast<std::uint8_t>(payload.size() & 0xff),
          static_cast<std::uint8_t>(compressed ? 1 : 0)};
  append(b, payload);
  return b;
}

const std::uint8_t kZones888 = 0x04;
const std::uint8_t kZones565 = 0x05;
const std::uint8_t kRender = 0x06;
const std::uint8_t kClear = 0x0a;
const std::uint8_t kKeepAlive = 0x0b;
const std::uint8_t kBrightness = 0x16;
const std::uint8_t kSetWifiSsid = 0x1b;

Bytes keepAlive() {
  Bytes b = frameMark();
  append(b, command(kKeepAlive));
  return b;
}

Bytes clearScreen() {
  Bytes b = frameMark();
  append(b, command(kClear));
  return b;
}

// One zone of f as the host encodes it: index, then 8x4 pixels.
Bytes zone565(const Frame& f, int index) {
  Bytes b{static_cast<std::uint8_t>(index)};
  const int x0 = (index % 16) * 8, y0 = (index / 16) * 4;
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 8; ++x) {
      const std::uint8_t* p = f.px(x0 + x, y0 + y);
      const unsigned v = ((p[0] & 0xF8u) << 8) | ((p[1] & 0xFCu) << 3) | (p[2] >> 3);
      b.push_back(static_cast<std::uint8_t>(v & 0xff));
      b.push_back(static_cast<std::uint8_t>(v >> 8));
    }
  }
  return b;
}

Bytes zone888(const Frame& f, int index) {
  Bytes b{static_cast<std::uint8_t>(index)};
  const int x0 = (index % 16) * 8, y0 = (index / 16) * 4;
  for (int y = 0; y < 4; ++y) {
    const std::uint8_t* p = f.px(x0, y0 + y);
    b.insert(b.end(), p, p + 8 * 3);
  }
  return b;
}

// What a 565 round trip leaves of an 8-bit frame.
void through565(const Frame& in, Frame& out) {
  for (std::size_t i = 0; i < netdmd::kFrameBytes; i += 3) {
    const unsigned r = in.rgb[i] >> 3, g = in.rgb[i + 1] >> 2, b = in.rgb[i + 2] >> 3;
    out.rgb[i] = static_cast<std::uint8_t>((r << 3) | (r >> 2));
    out.rgb[i + 1] = static_cast<std::uint8_t>((g << 2) | (g >> 4));
    out.rgb[i + 2] = static_cast<std::uint8_t>((b << 3) | (b >> 2));
  }
}

void pattern(Frame& f, int seed) {
  for (int y = 0; y < netdmd::kHeight; ++y) {
    for (int x = 0; x < netdmd::kWidth; ++x) {
      f.set(x, y, static_cast<std::uint8_t>(x * 2 + seed),
            static_cast<std::uint8_t>(y * 8 + seed * 3),
            static_cast<std::uint8_t>((x ^ y) * 5 + seed * 7));
    }
  }
}

// A whole picture the way libzedmd sends it: zone commands of at most
// `limit` payload bytes, last chunk first, then RenderFrame.
Bytes fullFrame565(const Frame& f, std::size_t limit = 1040) {
  std::vector<Bytes> chunks;
  Bytes cur;
  for (int i = 0; i < 128; ++i) {
    append(cur, zone565(f, i));
    if (cur.size() > limit - 65) {
      chunks.push_back(cur);
      cur.clear();
    }
  }
  if (!cur.empty()) chunks.push_back(cur);
  Bytes b = frameMark();
  for (std::size_t i = chunks.size(); i > 0; --i) {
    append(b, command(kZones565, chunks[i - 1]));
  }
  append(b, command(kRender));
  return b;
}

Bytes oneZoneFrame(const Frame& f, int index) {
  Bytes b = frameMark();
  append(b, command(kZones565, zone565(f, index)));
  append(b, command(kRender));
  return b;
}

bool feed(StreamSink* sink, const Bytes& b, std::uint32_t now_ms) {
  return sink->feed(b.data(), b.size(), now_ms);
}

void assertFrame(const Frame& want, const Frame& got) {
  TEST_ASSERT_EQUAL_MEMORY(want.rgb, got.rgb, netdmd::kFrameBytes);
}

void assertBlack(const Frame& got) {
  for (std::size_t i = 0; i < netdmd::kFrameBytes; ++i) {
    if (got.rgb[i] != 0) TEST_FAIL_MESSAGE("frame is not black");
  }
}

// ---- HTTP -----------------------------------------------------------------

std::string httpGet(Device& d, const char* path, bool* asked_to_close = nullptr,
                    int* writes = nullptr, std::size_t chunk = 0) {
  FakeWriter peer;
  StreamSink* conn = d.http().accept(peer, 0);
  TEST_ASSERT_NOT_NULL(conn);
  const std::string req = std::string("GET ") + path +
                          " HTTP/1.1\r\nHost: 192.0.2.10\r\nConnection: close\r\n\r\n";
  bool keep = true;
  if (chunk == 0) chunk = req.size();
  for (std::size_t i = 0; i < req.size() && keep; i += chunk) {
    const std::size_t n = (req.size() - i < chunk) ? req.size() - i : chunk;
    keep = conn->feed(reinterpret_cast<const std::uint8_t*>(req.data()) + i, n, 0);
  }
  conn->closed(0);
  if (asked_to_close != nullptr) *asked_to_close = !keep;
  if (writes != nullptr) *writes = peer.writes;
  return peer.text;
}

std::string bodyOf(const std::string& response) {
  const std::size_t at = response.find("\r\n\r\n");
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "no end of headers");
  return response.substr(at + 4);
}

}  // namespace

void setUp() { target.reset(); }
void tearDown() {}

static void test_handshake_tcp() {
  Device& d = makeDevice();
  bool closed = false;
  int writes = 0;
  const std::string r = httpGet(d, "/handshake", &closed, &writes);
  TEST_ASSERT_EQUAL_STRING_LEN("HTTP/1.1 200 OK\r\n", r.c_str(), 17);
  TEST_ASSERT_EQUAL_STRING(
      "128|32|6.1.4|0|TCP|3333|1|512|15|0|0|0|8|2|60|0|ethernet|0|20036|0|0|0",
      bodyOf(r).c_str());
  // Headers and body in one write: the host reads one chunk and stops.
  TEST_ASSERT_EQUAL(1, writes);
  TEST_ASSERT_TRUE(r.size() < 1024);
  TEST_ASSERT_TRUE(closed);
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().handshakes);
}

static void test_handshake_udp_one_byte_at_a_time() {
  Settings s = udpSettings();
  s.stream_port = 4000;
  s.udp_delay_ms = 3;
  s.firmware_version = "5.1.8";
  s.device_id = 0xBEEF;
  Device& d = makeDevice(s);
  int writes = 0;
  const std::string r = httpGet(d, "/handshake", nullptr, &writes, 1);
  TEST_ASSERT_EQUAL_STRING(
      "128|32|5.1.8|0|UDP|4000|3|512|15|0|0|0|8|2|60|0|ethernet|0|48879|0|0|0",
      bodyOf(r).c_str());
  TEST_ASSERT_EQUAL(1, writes);
}

static void test_http_single_values() {
  Device& d = makeDevice();
  TEST_ASSERT_EQUAL_STRING("6.1.4", bodyOf(httpGet(d, "/get_version")).c_str());
  TEST_ASSERT_EQUAL_STRING("128", bodyOf(httpGet(d, "/get_width")).c_str());
  TEST_ASSERT_EQUAL_STRING("32", bodyOf(httpGet(d, "/get_height")).c_str());
  TEST_ASSERT_EQUAL_STRING("0", bodyOf(httpGet(d, "/get_s3")).c_str());
  TEST_ASSERT_EQUAL_STRING("TCP", bodyOf(httpGet(d, "/get_protocol")).c_str());
  TEST_ASSERT_EQUAL_STRING("3333", bodyOf(httpGet(d, "/get_port")).c_str());
  TEST_ASSERT_EQUAL_STRING("1", bodyOf(httpGet(d, "/get_udp_delay")).c_str());
  // A query string is not part of the path.
  TEST_ASSERT_EQUAL_STRING("3333", bodyOf(httpGet(d, "/get_port?x=1")).c_str());
  TEST_ASSERT_TRUE(bodyOf(httpGet(d, "/")).find("netdmd") == 0);
}

static void test_http_not_found_and_wrong_method() {
  Device& d = makeDevice();
  bool closed = false;
  std::string r = httpGet(d, "/save_wifi", &closed);
  TEST_ASSERT_EQUAL_STRING_LEN("HTTP/1.1 404 ", r.c_str(), 13);
  TEST_ASSERT_TRUE(closed);
  // A path longer than the request-line buffer is cut, and so not found.
  r = httpGet(d, (std::string("/") + std::string(300, 'a')).c_str());
  TEST_ASSERT_EQUAL_STRING_LEN("HTTP/1.1 404 ", r.c_str(), 13);

  FakeWriter peer;
  StreamSink* conn = d.http().accept(peer, 0);
  const char post[] = "POST /handshake HTTP/1.1\r\nContent-Length: 3\r\n\r\nabc";
  TEST_ASSERT_FALSE(conn->feed(reinterpret_cast<const std::uint8_t*>(post),
                               sizeof(post) - 1, 0));
  conn->closed(0);
  TEST_ASSERT_EQUAL_STRING_LEN("HTTP/1.1 405 ", peer.text.c_str(), 13);
  TEST_ASSERT_EQUAL(1, peer.writes);
}

static void test_http_probe_connections_and_pool() {
  Device& d = makeDevice();
  FakeWriter peer;
  // The host first connects and closes without sending anything.
  StreamSink* probe = d.http().accept(peer, 0);
  TEST_ASSERT_NOT_NULL(probe);
  probe->closed(0);
  TEST_ASSERT_EQUAL(0, peer.writes);

  StreamSink* held[netdmd::zedmd::kHttpConnections];
  for (StreamSink*& h : held) {
    h = d.http().accept(peer, 0);
    TEST_ASSERT_NOT_NULL(h);
  }
  TEST_ASSERT_NULL(d.http().accept(peer, 0));
  held[0]->closed(0);
  TEST_ASSERT_NOT_NULL(d.http().accept(peer, 0));

  // A request that never ends is cut off.
  Device& d2 = makeDevice();
  StreamSink* conn = d2.http().accept(peer, 0);
  const Bytes junk(4096, 'x');
  TEST_ASSERT_FALSE(feed(conn, junk, 0));
  TEST_ASSERT_EQUAL(0, peer.writes);
}

// ---- the stream -------------------------------------------------------------

static void test_keepalive_alone_shows_nothing() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  TEST_ASSERT_NOT_NULL(c);
  for (int t = 100; t <= 3000; t += 100) {
    TEST_ASSERT_TRUE(feed(c, keepAlive(), t));
  }
  TEST_ASSERT_EQUAL(0, target.submits);
  TEST_ASSERT_FALSE(d.showing());
  TEST_ASSERT_EQUAL_UINT32(30, d.stats().keepalives);
  // Nothing was shown, so nothing is given back.
  c->closed(3100);
  TEST_ASSERT_EQUAL(0, target.releases);
  // The device never answers on the stream port.
  TEST_ASSERT_EQUAL(0, peer.writes);
}

static void test_clear_screen_shows_black_as_pinball() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  TEST_ASSERT_TRUE(feed(c, clearScreen(), 7));
  TEST_ASSERT_EQUAL(1, target.submits);
  TEST_ASSERT_TRUE(target.source == Source::Pinball);
  TEST_ASSERT_EQUAL_UINT32(7, target.last_ms);
  assertBlack(target.last);
  TEST_ASSERT_TRUE(d.showing());
}

static void test_rgb565_zones_then_render() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 1);
  through565(ref, expected);
  TEST_ASSERT_TRUE(feed(c, fullFrame565(ref), 10));
  TEST_ASSERT_EQUAL(1, target.submits);  // only RenderFrame shows
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(128, d.stats().zones);
  // 16 zones of 65 bytes fill one 1040-byte chunk.
  TEST_ASSERT_EQUAL_UINT32(8, d.stats().zone_chunks);
  TEST_ASSERT_EQUAL_UINT32(0, d.stats().bad_chunks);
}

static void test_full_scale_565_is_full_scale_888() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  ref.fill(255, 255, 255);
  TEST_ASSERT_TRUE(feed(c, fullFrame565(ref), 0));
  assertFrame(ref, target.last);
}

static void test_black_zone_marker_and_partial_update() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 2);
  through565(ref, expected);
  feed(c, fullFrame565(ref), 0);

  // Zone 17 goes black (index + 128, no pixels), zone 127 changes.
  Frame& changed = ref;
  for (int y = 28; y < 32; ++y) {
    for (int x = 120; x < 128; ++x) changed.set(x, y, 248, 0, 248);
  }
  Bytes payload{128 + 17};
  append(payload, zone565(changed, 127));
  Bytes msg = frameMark();
  append(msg, command(kZones565, payload));
  append(msg, command(kRender));
  feed(c, msg, 20);

  for (int y = 4; y < 8; ++y) {
    for (int x = 8; x < 16; ++x) expected.set(x, y, 0, 0, 0);
  }
  for (int y = 28; y < 32; ++y) {
    for (int x = 120; x < 128; ++x) expected.set(x, y, 255, 0, 255);
  }
  TEST_ASSERT_EQUAL(2, target.submits);
  assertFrame(expected, target.last);
}

static void test_rgb888_zones() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 3);
  Bytes msg = frameMark();
  Bytes chunk;
  for (int i = 0; i < 128; ++i) {
    append(chunk, zone888(ref, i));
    if (chunk.size() > 1152 - 97) {
      append(msg, command(kZones888, chunk));
      chunk.clear();
    }
  }
  if (!chunk.empty()) append(msg, command(kZones888, chunk));
  append(msg, command(kRender));
  feed(c, msg, 0);
  assertFrame(ref, target.last);  // 8 bits per channel arrive untouched
}

// zlib streams made with Python's zlib from the payloads rawA() and rawB()
// build below. A is one fixed-Huffman block, B one dynamic-Huffman block.
static const std::uint8_t kZlibA[] = {
    0x78, 0x9c, 0x63, 0x60, 0x40, 0x03, 0x1a, 0x68, 0x20, 0x00, 0x0d, 0x54,
    0xa0, 0x01, 0x41, 0x74, 0x60, 0x89, 0x06, 0x12, 0xd1, 0x40, 0x27, 0x1a,
    0x50, 0x42, 0x07, 0x5e, 0x68, 0xa0, 0x08, 0x0d, 0xcc, 0x42, 0x03, 0xf5,
    0xe8, 0x60, 0x39, 0x1a, 0x38, 0x8f, 0x06, 0xbe, 0xa3, 0x81, 0xd6, 0x27,
    0x00, 0x65, 0x48, 0x6a, 0x9c,
};
static const std::uint8_t kZlibB[] = {
    0x78, 0xda, 0x9d, 0x90, 0xa9, 0x92, 0xc3, 0x40, 0x0c, 0x44, 0xa1, 0xa1,
    0xe1, 0xc0, 0xa1, 0xc9, 0xe6, 0xde, 0x1c, 0xff, 0xff, 0x29, 0x03, 0x07,
    0x1a, 0x06, 0x46, 0x4f, 0xea, 0x86, 0x01, 0xbb, 0x55, 0xa9, 0x8e, 0x2d,
    0xbd, 0x6e, 0x75, 0x79, 0x37, 0xd6, 0xf6, 0x5e, 0x66, 0xeb, 0x63, 0xdd,
    0x7a, 0xfc, 0xbf, 0x97, 0xf8, 0xff, 0xcb, 0x6c, 0xef, 0xa1, 0x19, 0xaf,
    0x4d, 0x1b, 0xb4, 0xcf, 0x31, 0x4e, 0xf8, 0xb1, 0xd9, 0x43, 0xd6, 0x06,
    0xb1, 0xd8, 0x0c, 0xed, 0x40, 0x12, 0x7c, 0xe4, 0x50, 0x4c, 0x9a, 0xd3,
    0x52, 0x59, 0x61, 0x4a, 0x5f, 0x06, 0x26, 0xd2, 0x85, 0x6c, 0x42, 0xa6,
    0x90, 0x63, 0x0d, 0x01, 0xd9, 0x40, 0xd7, 0x1a, 0x0b, 0x0c, 0x3e, 0xc0,
    0x6f, 0xdc, 0x29, 0xc1, 0x90, 0x29, 0x69, 0x92, 0x2e, 0x59, 0x24, 0x53,
    0xb2, 0x49, 0xba, 0xe4, 0x1c, 0x63, 0xb2, 0xb9, 0xc2, 0xbd, 0x8c, 0xc1,
    0xc2, 0x3a, 0xee, 0x71, 0x99, 0x0e, 0xb4, 0xc9, 0x68, 0x62, 0xc2, 0x47,
    0x1b, 0x7a, 0xb5, 0x4b, 0x54, 0xc4, 0x52, 0x43, 0x83, 0x36, 0x3b, 0xd0,
    0x47, 0x46, 0x95, 0x9b, 0x32, 0xf3, 0x7a, 0xb5, 0x8f, 0xa3, 0xff, 0x79,
    0xba, 0xf9, 0xd1, 0x45, 0xbc, 0x71, 0x11, 0x83, 0x2e, 0xe2, 0x04, 0x17,
    0xf9, 0xb5, 0xd9, 0x43, 0x02, 0x0d, 0xf2, 0x59, 0x6c, 0xe6, 0xa8, 0x03,
    0xf9, 0x2c, 0x3e, 0x72, 0x2f, 0x9f, 0xa4, 0x49, 0xa6, 0x64, 0x48, 0xba,
    0xa4, 0x49, 0x56, 0xc9, 0xe8, 0xeb, 0xa3, 0x86, 0x65, 0x21, 0x86, 0x7b,
    0x64, 0xd3, 0x8b, 0x0e, 0xdc, 0x03, 0xfc, 0xc6, 0x3d, 0x13, 0x8c, 0x5f,
    0xae, 0x63, 0x93, 0xe6, 0xf0, 0xa5, 0x25, 0xe8, 0x04, 0x0b, 0x19, 0x42,
    0xa6, 0x90, 0x06, 0xf2, 0x82, 0xe1, 0x9d, 0x75, 0x64, 0x73, 0x19, 0x73,
    0x66, 0xe1, 0x23, 0x06, 0x4b, 0xb4, 0xe1, 0x08, 0x81, 0x99, 0x4f, 0x16,
    0xd1, 0x1f, 0xf2, 0x23, 0x8e, 0x91,
};

static Bytes rawA() {
  Bytes b;
  const int ids[] = {0, 17, 34, 127};
  for (int id : ids) {
    b.push_back(static_cast<std::uint8_t>(id));
    for (int k = 0; k < 64; ++k) {
      b.push_back(static_cast<std::uint8_t>(id + (k / 16) * 40));
    }
  }
  b.push_back(128 + 5);
  b.push_back(128 + 100);
  return b;
}

static Bytes rawB() {
  Bytes b;
  for (int id = 40; id < 55; ++id) {
    b.push_back(static_cast<std::uint8_t>(id));
    for (int k = 0; k < 64; ++k) {
      const int v = (((k * 7 + id * 3) % 5) < 2 ? 0xE0 : 0x07) ^ ((k * id) & 0x18);
      b.push_back(static_cast<std::uint8_t>(v));
    }
  }
  return b;
}

// A zlib stream that stores its data uncompressed: header, one stored block,
// Adler-32.
static Bytes zlibStored(const Bytes& raw) {
  Bytes z{0x78, 0x01, 0x01,
          static_cast<std::uint8_t>(raw.size() & 0xff),
          static_cast<std::uint8_t>(raw.size() >> 8),
          static_cast<std::uint8_t>(~raw.size() & 0xff),
          static_cast<std::uint8_t>((~raw.size() >> 8) & 0xff)};
  append(z, raw);
  std::uint32_t a = 1, s = 0;
  for (std::uint8_t v : raw) {
    a = (a + v) % 65521;
    s = (s + a) % 65521;
  }
  z.push_back(static_cast<std::uint8_t>(s >> 8));
  z.push_back(static_cast<std::uint8_t>(s & 0xff));
  z.push_back(static_cast<std::uint8_t>(a >> 8));
  z.push_back(static_cast<std::uint8_t>(a & 0xff));
  return z;
}

static void test_compressed_chunks_match_uncompressed() {
  // The same picture three ways: plain, deflated, stored.
  Bytes plain = frameMark();
  append(plain, command(kZones565, rawA()));
  append(plain, command(kZones565, rawB()));
  append(plain, command(kRender));

  Bytes deflated = frameMark();
  append(deflated, command(kZones565, Bytes(kZlibA, kZlibA + sizeof(kZlibA)), true));
  append(deflated, command(kZones565, Bytes(kZlibB, kZlibB + sizeof(kZlibB)), true));
  append(deflated, command(kRender));

  Bytes stored = frameMark();
  append(stored, command(kZones565, zlibStored(rawA()), true));
  append(stored, command(kZones565, zlibStored(rawB()), true));
  append(stored, command(kRender));

  FakeWriter peer;
  Device& d1 = makeDevice();
  feed(d1.stream().accept(peer, 0), plain, 0);
  expected = target.last;
  TEST_ASSERT_EQUAL(1, target.submits);
  TEST_ASSERT_EQUAL_UINT32(4 + 2 + 15, d1.stats().zones);

  Device& d2 = makeDevice();
  feed(d2.stream().accept(peer, 0), deflated, 0);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(2, d2.stats().compressed_chunks);
  TEST_ASSERT_EQUAL_UINT32(0, d2.stats().bad_chunks);
  TEST_ASSERT_EQUAL_UINT32(4 + 2 + 15, d2.stats().zones);

  Device& d3 = makeDevice();
  feed(d3.stream().accept(peer, 0), stored, 0);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(0, d3.stats().bad_chunks);
}

static void test_damaged_compressed_chunk_is_dropped() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  feed(c, clearScreen(), 0);

  Bytes bad(kZlibB, kZlibB + sizeof(kZlibB));
  bad[100] ^= 0x40;
  Bytes truncated(kZlibA, kZlibA + sizeof(kZlibA) - 6);
  Bytes msg = frameMark();
  append(msg, command(kZones565, bad, true));
  append(msg, command(kZones565, truncated, true));
  append(msg, command(kZones565, Bytes{1, 2, 3}, true));  // not a zlib stream
  append(msg, command(kRender));
  TEST_ASSERT_TRUE(feed(c, msg, 10));
  TEST_ASSERT_EQUAL_UINT32(3, d.stats().bad_chunks);
  TEST_ASSERT_EQUAL(2, target.submits);
  assertBlack(target.last);  // nothing of the damaged chunks was drawn

  // A zone cut short: the zones before it count, the rest is dropped.
  pattern(ref, 4);
  Bytes shortPayload = zone565(ref, 0);
  Bytes z1 = zone565(ref, 1);
  shortPayload.insert(shortPayload.end(), z1.begin(), z1.begin() + 20);
  msg = frameMark();
  append(msg, command(kZones565, shortPayload));
  append(msg, command(kRender));
  feed(c, msg, 20);
  TEST_ASSERT_EQUAL_UINT32(4, d.stats().bad_chunks);
  through565(ref, expected);
  TEST_ASSERT_EQUAL_MEMORY(expected.px(0, 0), target.last.px(0, 0), 8 * 3);
  TEST_ASSERT_EQUAL_UINT8(0, target.last.px(8, 0)[0]);

  // And the stream is still in step.
  feed(c, fullFrame565(ref), 30);
  assertFrame(expected, target.last);
}

static void test_any_chunking_gives_the_same_frames() {
  pattern(ref, 5);
  Bytes all = clearScreen();
  append(all, keepAlive());
  append(all, fullFrame565(ref));
  Frame second;
  pattern(second, 9);
  Bytes deflated = frameMark();
  append(deflated, command(kZones565, Bytes(kZlibB, kZlibB + sizeof(kZlibB)), true));
  append(deflated, command(kRender));
  append(all, deflated);
  append(all, oneZoneFrame(second, 77));

  FakeWriter peer;
  Device& whole = makeDevice();
  feed(whole.stream().accept(peer, 0), all, 0);
  expected = target.last;
  const int submits = target.submits;
  TEST_ASSERT_EQUAL(4, submits);

  const std::size_t sizes[] = {1, 2, 3, 7, 13, 64, 65, 1151, 1400};
  for (std::size_t size : sizes) {
    target.reset();
    Device& d = makeDevice();
    StreamSink* c = d.stream().accept(peer, 0);
    for (std::size_t i = 0; i < all.size(); i += size) {
      const std::size_t n = (all.size() - i < size) ? all.size() - i : size;
      TEST_ASSERT_TRUE(c->feed(all.data() + i, n, 0));
    }
    TEST_ASSERT_EQUAL(submits, target.submits);
    assertFrame(expected, target.last);
    TEST_ASSERT_EQUAL_UINT32(0, d.stats().bad_chunks);
  }
}

static void test_noise_oversize_and_resync() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 6);
  through565(ref, expected);

  Bytes msg{0, 1, 2, 'Z', 'e', 'D', 'M', 'x', 'Z'};  // noise, ends in a lone Z
  append(msg, command(kClear));                      // "ZZeDMD..." still found
  TEST_ASSERT_TRUE(feed(c, msg, 0));
  TEST_ASSERT_EQUAL(1, target.submits);

  // A payload size no host sends. The device looks for the next command.
  Bytes big{'Z', 'e', 'D', 'M', 'D', kZones565, 0x10, 0x00, 0x00};
  big.insert(big.end(), 300, 0x55);
  append(big, fullFrame565(ref));
  TEST_ASSERT_TRUE(feed(c, big, 10));
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().oversize);
  TEST_ASSERT_EQUAL(2, target.submits);
  assertFrame(expected, target.last);
}

static void test_other_commands_are_skipped_with_their_payload() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  feed(c, clearScreen(), 0);

  // A setting whose payload looks like a ClearScreen command. Skipping by
  // size keeps it from being read as one.
  Bytes msg = frameMark();
  append(msg, command(kSetWifiSsid, command(kClear)));
  append(msg, command(0x1f));        // Reset
  append(msg, command(0x0c));        // USB handshake
  append(msg, command(0x17, Bytes{2}));  // RGB order
  append(msg, command(kBrightness, Bytes{6}));
  TEST_ASSERT_TRUE(feed(c, msg, 10));
  TEST_ASSERT_EQUAL(1, target.submits);
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().clears);
  TEST_ASSERT_EQUAL_UINT32(4, d.stats().other_commands);
  TEST_ASSERT_EQUAL_UINT8(6, d.brightness());
  // The handshake reports the brightness the host set.
  TEST_ASSERT_TRUE(bodyOf(httpGet(d, "/handshake")).find("|512|6|0|") !=
                   std::string::npos);
  // Out of range is limited to the scale.
  feed(c, command(kBrightness, Bytes{200}), 20);
  TEST_ASSERT_EQUAL_UINT8(15, d.brightness());
}

static void test_empty_zone_command_then_render() {
  // What the host sends when a frame changed but no zone did.
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 7);
  feed(c, fullFrame565(ref), 0);
  expected = target.last;
  Bytes msg = frameMark();
  append(msg, command(kZones565));
  append(msg, command(kRender));
  feed(c, msg, 10);
  TEST_ASSERT_EQUAL(2, target.submits);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(0, d.stats().bad_chunks);
}

// ---- who owns the display ---------------------------------------------------

static void test_close_gives_the_display_back() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  feed(c, clearScreen(), 5);
  c->closed(900);
  TEST_ASSERT_EQUAL(1, target.releases);
  TEST_ASSERT_TRUE(target.released == Source::Pinball);
  TEST_ASSERT_EQUAL_UINT32(900, target.release_ms);
  TEST_ASSERT_FALSE(d.showing());
  // The next host starts from a black display.
  StreamSink* c2 = d.stream().accept(peer, 1000);
  pattern(ref, 8);
  feed(c2, oneZoneFrame(ref, 0), 1001);
  through565(ref, expected);
  TEST_ASSERT_EQUAL_MEMORY(expected.px(0, 0), target.last.px(0, 0), 8 * 3);
  TEST_ASSERT_EQUAL_UINT8(0, target.last.px(8, 0)[1]);
}

static void test_still_picture_is_kept_alive_by_keepalives() {
  Device& d = makeDevice();  // refresh_ms 2000
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 9);
  feed(c, fullFrame565(ref), 0);
  expected = target.last;
  TEST_ASSERT_EQUAL(1, target.submits);
  for (std::uint32_t t = 100; t <= 10000; t += 100) {
    feed(c, keepAlive(), t);
    d.poll(t);
  }
  // Submitted again at 2000, 4000, 6000, 8000, 10000: often enough for a
  // 10 second compositor timeout, and not on every keep-alive.
  TEST_ASSERT_EQUAL(6, target.submits);
  TEST_ASSERT_EQUAL_UINT32(10000, target.last_ms);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL(0, target.releases);
}

static void test_silent_host_loses_the_display_and_gets_it_back() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* c = d.stream().accept(peer, 0);
  pattern(ref, 10);
  feed(c, fullFrame565(ref), 0);
  expected = target.last;
  d.poll(4999);
  TEST_ASSERT_EQUAL(0, target.releases);
  d.poll(5000);
  TEST_ASSERT_EQUAL(1, target.releases);
  TEST_ASSERT_FALSE(d.showing());
  d.poll(6000);
  TEST_ASSERT_EQUAL(1, target.releases);  // once

  // The host was only stalled. Its next keep-alive brings the picture back.
  target.last.clear();
  feed(c, keepAlive(), 9000);
  TEST_ASSERT_EQUAL(2, target.submits);
  assertFrame(expected, target.last);
  TEST_ASSERT_TRUE(d.showing());
}

static void test_timeout_across_clock_wrap() {
  Device& d = makeDevice();
  FakeWriter peer;
  const std::uint32_t t0 = 0xFFFFF000u;
  StreamSink* c = d.stream().accept(peer, t0);
  feed(c, clearScreen(), t0);
  d.poll(t0 + 4999u);  // has wrapped
  TEST_ASSERT_EQUAL(0, target.releases);
  feed(c, keepAlive(), t0 + 4999u);
  d.poll(t0 + 9000u);
  TEST_ASSERT_EQUAL(0, target.releases);
  d.poll(t0 + 9999u);
  TEST_ASSERT_EQUAL(1, target.releases);
}

static void test_later_host_takes_the_display_and_earlier_one_returns() {
  Device& d = makeDevice();
  FakeWriter peer;
  Frame a565, b565;
  Frame a, b;
  pattern(a, 11);
  pattern(b, 12);
  through565(a, a565);
  through565(b, b565);

  StreamSink* front = d.stream().accept(peer, 0);  // a front-end
  feed(front, fullFrame565(a), 10);
  assertFrame(a565, target.last);

  StreamSink* game = d.stream().accept(peer, 100);  // a game starts
  TEST_ASSERT_NOT_NULL(game);
  feed(game, keepAlive(), 110);
  assertFrame(a565, target.last);  // connecting alone takes nothing
  feed(game, fullFrame565(b), 120);
  assertFrame(b565, target.last);

  // The front-end keeps talking and even redraws: it stays in the background.
  const int before = target.submits;
  feed(front, keepAlive(), 130);
  Frame a2;
  pattern(a2, 13);
  feed(front, fullFrame565(a2), 140);
  TEST_ASSERT_EQUAL(before, target.submits);
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().hidden);
  TEST_ASSERT_TRUE(feed(front, keepAlive(), 150));  // and stays connected

  // The game ends. The front-end's current picture is back at once.
  game->closed(200);
  TEST_ASSERT_EQUAL(0, target.releases);
  through565(a2, expected);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(200, target.last_ms);

  front->closed(300);
  TEST_ASSERT_EQUAL(1, target.releases);
}

static void test_owner_going_silent_hands_over_to_a_live_host() {
  Device& d = makeDevice();
  FakeWriter peer;
  Frame a, b;
  pattern(a, 14);
  pattern(b, 15);
  StreamSink* first = d.stream().accept(peer, 0);
  feed(first, fullFrame565(a), 0);
  StreamSink* second = d.stream().accept(peer, 10);
  feed(second, fullFrame565(b), 10);
  // The second host dies without closing. The first keeps sending keep-alives.
  for (std::uint32_t t = 100; t <= 5100; t += 100) {
    feed(first, keepAlive(), t);
    d.poll(t);
  }
  through565(a, expected);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL(0, target.releases);
}

static void test_later_host_back_from_silence_takes_the_display_again() {
  Device& d = makeDevice();
  FakeWriter peer;
  Frame a, b;
  pattern(a, 25);
  pattern(b, 26);
  StreamSink* first = d.stream().accept(peer, 0);
  feed(first, fullFrame565(a), 0);
  StreamSink* second = d.stream().accept(peer, 10);
  feed(second, fullFrame565(b), 10);
  // The later host stalls for more than 5 s: the earlier one is shown.
  for (std::uint32_t t = 100; t <= 6000; t += 100) {
    feed(first, keepAlive(), t);
    d.poll(t);
  }
  through565(a, expected);
  assertFrame(expected, target.last);
  // It comes back with nothing new to draw. Its still picture is shown again,
  // and the earlier host's keep-alives do not take it away.
  feed(second, keepAlive(), 6100);
  through565(b, expected);
  assertFrame(expected, target.last);
  feed(first, keepAlive(), 6200);
  feed(second, keepAlive(), 6300);
  feed(first, keepAlive(), 6400);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL(0, target.releases);
}

static void test_single_session_later_host_replaces_earlier() {
  Settings s;
  s.sessions = 1;
  Device& d = makeDevice(s);
  FakeWriter peer;
  Frame a, b;
  pattern(a, 16);
  pattern(b, 17);
  StreamSink* first = d.stream().accept(peer, 0);
  feed(first, fullFrame565(a), 0);
  StreamSink* second = d.stream().accept(peer, 100);
  TEST_ASSERT_NOT_NULL(second);
  TEST_ASSERT_EQUAL(1, target.releases);  // nothing to show until it draws
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().replaced);
  // The earlier connection is asked to close the next time it sends.
  TEST_ASSERT_FALSE(feed(first, keepAlive(), 110));
  first->closed(111);
  TEST_ASSERT_EQUAL(1, target.releases);
  feed(second, fullFrame565(b), 120);
  through565(b, expected);
  assertFrame(expected, target.last);
  second->closed(200);
  TEST_ASSERT_EQUAL(2, target.releases);
}

static void test_third_host_replaces_the_one_in_the_background() {
  Device& d = makeDevice();
  FakeWriter peer;
  Frame a, b, c3;
  pattern(a, 18);
  pattern(b, 19);
  pattern(c3, 20);
  StreamSink* first = d.stream().accept(peer, 0);
  feed(first, fullFrame565(a), 0);
  StreamSink* second = d.stream().accept(peer, 10);
  feed(second, fullFrame565(b), 10);
  StreamSink* third = d.stream().accept(peer, 20);
  TEST_ASSERT_NOT_NULL(third);
  TEST_ASSERT_FALSE(feed(first, keepAlive(), 30));  // the background one went
  TEST_ASSERT_TRUE(feed(second, keepAlive(), 30));
  through565(b, expected);
  assertFrame(expected, target.last);
  feed(third, fullFrame565(c3), 40);
  through565(c3, expected);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL(0, target.releases);
}

static void test_connection_limit() {
  Device& d = makeDevice();
  FakeWriter peer;
  StreamSink* held[netdmd::zedmd::kStreamConnections];
  for (StreamSink*& h : held) {
    h = d.stream().accept(peer, 0);
    TEST_ASSERT_NOT_NULL(h);
  }
  TEST_ASSERT_NULL(d.stream().accept(peer, 0));
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().refused);
  held[0]->closed(1);  // a replaced connection frees its place when closed
  StreamSink* again = d.stream().accept(peer, 2);
  TEST_ASSERT_NOT_NULL(again);
  feed(again, clearScreen(), 3);
  TEST_ASSERT_EQUAL(1, target.submits);
}

static void test_wrong_transport_is_refused() {
  FakeWriter peer;
  Device& udp = makeDevice(udpSettings());
  TEST_ASSERT_NULL(udp.stream().accept(peer, 0));

  Device& tcp = makeDevice();
  const Bytes msg = clearScreen();
  tcp.datagrams().datagram(msg.data(), msg.size(), nullptr, 0);
  TEST_ASSERT_EQUAL(0, target.submits);
  TEST_ASSERT_EQUAL_UINT32(1, tcp.stats().ignored_datagrams);
}

// ---- UDP ----------------------------------------------------------------------

static void sendDatagrams(Device& d, const Bytes& msg, std::uint32_t now_ms,
                          int drop = -1) {
  int n = 0;
  for (std::size_t i = 0; i < msg.size(); i += 1400, ++n) {
    const std::size_t len = (msg.size() - i < 1400) ? msg.size() - i : 1400;
    if (n == drop) continue;
    d.datagrams().datagram(msg.data() + i, len, nullptr, now_ms);
  }
}

static void test_udp_message_cut_into_datagrams() {
  Device& d = makeDevice(udpSettings());
  pattern(ref, 21);
  through565(ref, expected);
  const Bytes msg = fullFrame565(ref);
  TEST_ASSERT_TRUE(msg.size() > 5 * 1400);
  sendDatagrams(d, msg, 0);
  TEST_ASSERT_EQUAL(1, target.submits);
  TEST_ASSERT_TRUE(target.source == Source::Pinball);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(0, d.stats().resyncs);
}

static void test_udp_lost_datagram_costs_one_message() {
  Device& d = makeDevice(udpSettings());
  Frame first;
  pattern(first, 22);
  sendDatagrams(d, fullFrame565(first), 0);
  TEST_ASSERT_EQUAL(1, target.submits);

  // Two zone commands and a RenderFrame, 2112 bytes: two datagrams. The
  // second is lost, with the end of a zone command and the RenderFrame in
  // it. Nothing is shown.
  pattern(ref, 23);
  Bytes msg = frameMark();
  for (int first_zone = 16; first_zone >= 0; first_zone -= 16) {
    Bytes chunk;
    for (int i = 0; i < 16; ++i) append(chunk, zone565(ref, first_zone + i));
    append(msg, command(kZones565, chunk));
  }
  append(msg, command(kRender));
  TEST_ASSERT_EQUAL(2112, static_cast<int>(msg.size()));
  sendDatagrams(d, msg, 100, 1);
  TEST_ASSERT_EQUAL(1, target.submits);

  // The next message starts with "FRAME" and is read from its start, not
  // swallowed as the rest of the broken command.
  sendDatagrams(d, keepAlive(), 200);
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().resyncs);
  TEST_ASSERT_EQUAL_UINT32(1, d.stats().keepalives);
  through565(ref, expected);
  sendDatagrams(d, fullFrame565(ref), 300);
  TEST_ASSERT_EQUAL(2, target.submits);
  assertFrame(expected, target.last);
  TEST_ASSERT_EQUAL_UINT32(0, d.stats().bad_chunks);
}

static void test_udp_silence_gives_the_display_back() {
  Device& d = makeDevice(udpSettings());
  pattern(ref, 24);
  sendDatagrams(d, fullFrame565(ref), 0);
  expected = target.last;
  sendDatagrams(d, keepAlive(), 3000);  // the UDP keep-alive interval
  d.poll(7999);
  TEST_ASSERT_EQUAL(0, target.releases);
  TEST_ASSERT_EQUAL(2, target.submits);  // refreshed by the keep-alive
  d.poll(8000);
  TEST_ASSERT_EQUAL(1, target.releases);
  // The same host again, or the next one after its handshake.
  sendDatagrams(d, keepAlive(), 20000);
  TEST_ASSERT_EQUAL(3, target.submits);
  assertFrame(expected, target.last);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_handshake_tcp);
  RUN_TEST(test_handshake_udp_one_byte_at_a_time);
  RUN_TEST(test_http_single_values);
  RUN_TEST(test_http_not_found_and_wrong_method);
  RUN_TEST(test_http_probe_connections_and_pool);
  RUN_TEST(test_keepalive_alone_shows_nothing);
  RUN_TEST(test_clear_screen_shows_black_as_pinball);
  RUN_TEST(test_rgb565_zones_then_render);
  RUN_TEST(test_full_scale_565_is_full_scale_888);
  RUN_TEST(test_black_zone_marker_and_partial_update);
  RUN_TEST(test_rgb888_zones);
  RUN_TEST(test_compressed_chunks_match_uncompressed);
  RUN_TEST(test_damaged_compressed_chunk_is_dropped);
  RUN_TEST(test_any_chunking_gives_the_same_frames);
  RUN_TEST(test_noise_oversize_and_resync);
  RUN_TEST(test_other_commands_are_skipped_with_their_payload);
  RUN_TEST(test_empty_zone_command_then_render);
  RUN_TEST(test_close_gives_the_display_back);
  RUN_TEST(test_still_picture_is_kept_alive_by_keepalives);
  RUN_TEST(test_silent_host_loses_the_display_and_gets_it_back);
  RUN_TEST(test_timeout_across_clock_wrap);
  RUN_TEST(test_later_host_takes_the_display_and_earlier_one_returns);
  RUN_TEST(test_owner_going_silent_hands_over_to_a_live_host);
  RUN_TEST(test_later_host_back_from_silence_takes_the_display_again);
  RUN_TEST(test_single_session_later_host_replaces_earlier);
  RUN_TEST(test_third_host_replaces_the_one_in_the_background);
  RUN_TEST(test_connection_limit);
  RUN_TEST(test_wrong_transport_is_refused);
  RUN_TEST(test_udp_message_cut_into_datagrams);
  RUN_TEST(test_udp_lost_datagram_costs_one_message);
  RUN_TEST(test_udp_silence_gives_the_display_back);
  return UNITY_END();
}
