// Framing, queueing, message encoding and baud planning of the netif_esp
// link. Pure logic; no hardware.
#include <unity.h>

#include <cstring>
#include <vector>

#include "netif_esp/baud.h"
#include "netif_esp/cobs.h"
#include "netif_esp/crc16.h"
#include "netif_esp/frame.h"
#include "netif_esp/protocol.h"

using namespace netif_esp;

void setUp() {}
void tearDown() {}

namespace {

struct Collected {
  MsgType type;
  std::vector<std::uint8_t> payload;
};

struct Collector : FrameHandler {
  std::vector<Collected> frames;
  void on_frame(MsgType type, const std::uint8_t* payload,
                std::size_t len) override {
    frames.push_back({type, std::vector<std::uint8_t>(payload, payload + len)});
  }
};

std::vector<std::uint8_t> pattern(std::size_t n, int kind) {
  std::vector<std::uint8_t> v(n);
  std::uint32_t s = 12345u + static_cast<std::uint32_t>(kind) * 977u;
  for (std::size_t i = 0; i < n; ++i) {
    switch (kind) {
      case 0: v[i] = 0x00; break;                           // worst case for COBS
      case 1: v[i] = 0xC0; break;                           // worst case for SLIP
      case 2: v[i] = 0xFF; break;
      case 3: v[i] = static_cast<std::uint8_t>(i); break;   // a zero every 256
      case 4: v[i] = static_cast<std::uint8_t>(i % 255 + 1); break;  // no zeros
      default:
        s = s * 1664525u + 1013904223u;
        v[i] = static_cast<std::uint8_t>(s >> 24);
    }
  }
  return v;
}

// Everything queued in the ring, as one buffer.
std::vector<std::uint8_t> drain(ByteRing& ring) {
  std::vector<std::uint8_t> out;
  for (;;) {
    const std::uint8_t* p = nullptr;
    const std::size_t n = ring.peek(&p);
    if (n == 0) break;
    out.insert(out.end(), p, p + n);
    ring.consume(n);
  }
  return out;
}

}  // namespace

static void test_crc16_check_value() {
  const char* s = "123456789";
  TEST_ASSERT_EQUAL_HEX16(
      0x29B1, crc16_update(kCrc16Init,
                           reinterpret_cast<const std::uint8_t*>(s), 9));
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, crc16_update(kCrc16Init, nullptr, 0));
}

static void test_cobs_known_vectors() {
  // From the examples in the COBS paper and its common test set.
  std::uint8_t out[16];
  const std::uint8_t a[] = {0x00};
  TEST_ASSERT_EQUAL(2, static_cast<int>(cobs_encode(a, 1, out, sizeof(out))));
  TEST_ASSERT_EQUAL_HEX8(0x01, out[0]);
  TEST_ASSERT_EQUAL_HEX8(0x01, out[1]);
  const std::uint8_t b[] = {0x11, 0x22, 0x00, 0x33};
  const std::uint8_t b_enc[] = {0x03, 0x11, 0x22, 0x02, 0x33};
  TEST_ASSERT_EQUAL(5, static_cast<int>(cobs_encode(b, 4, out, sizeof(out))));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(b_enc, out, 5);
  const std::uint8_t c[] = {0x11, 0x00, 0x00, 0x00};
  const std::uint8_t c_enc[] = {0x02, 0x11, 0x01, 0x01, 0x01};
  TEST_ASSERT_EQUAL(5, static_cast<int>(cobs_encode(c, 4, out, sizeof(out))));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(c_enc, out, 5);
  TEST_ASSERT_EQUAL(1, static_cast<int>(cobs_encode(nullptr, 0, out, sizeof(out))));
  TEST_ASSERT_EQUAL_HEX8(0x01, out[0]);
}

static void test_cobs_round_trip_and_bound() {
  const std::size_t sizes[] = {0, 1, 2, 253, 254, 255, 256, 507, 508, 509, 1517};
  static std::uint8_t enc[2048];
  static std::uint8_t dec[2048];
  for (int kind = 0; kind < 6; ++kind) {
    for (std::size_t n : sizes) {
      const std::vector<std::uint8_t> in = pattern(n, kind);
      const std::size_t e = cobs_encode(in.data(), n, enc, sizeof(enc));
      TEST_ASSERT_TRUE(e != kCobsBad);
      TEST_ASSERT_TRUE(e <= cobs_max_encoded(n));
      for (std::size_t i = 0; i < e; ++i) TEST_ASSERT_TRUE(enc[i] != 0);
      const std::size_t d = cobs_decode(enc, e, dec);
      TEST_ASSERT_EQUAL(static_cast<int>(n), static_cast<int>(d));
      if (n) TEST_ASSERT_EQUAL_MEMORY(in.data(), dec, n);
      // Decoding in place gives the same bytes.
      const std::size_t d2 = cobs_decode(enc, e, enc);
      TEST_ASSERT_EQUAL(static_cast<int>(n), static_cast<int>(d2));
      if (n) TEST_ASSERT_EQUAL_MEMORY(in.data(), enc, n);
    }
  }
}

static void test_cobs_rejects_malformed() {
  std::uint8_t out[16];
  const std::uint8_t zero_inside[] = {0x03, 0x11, 0x00};
  TEST_ASSERT_TRUE(cobs_decode(zero_inside, 3, out) == kCobsBad);
  const std::uint8_t runs_past_end[] = {0x05, 0x11, 0x22};
  TEST_ASSERT_TRUE(cobs_decode(runs_past_end, 3, out) == kCobsBad);
  const std::uint8_t zero_code[] = {0x00, 0x11};
  TEST_ASSERT_TRUE(cobs_decode(zero_code, 2, out) == kCobsBad);
  std::uint8_t small[2];
  const std::uint8_t in[] = {1, 2, 3};
  TEST_ASSERT_TRUE(cobs_encode(in, 3, small, sizeof(small)) == kCobsBad);
}

static void test_wire_size_bound() {
  // No pixel content can make a frame longer than this.
  TEST_ASSERT_EQUAL(1517, static_cast<int>(kMaxDecoded));
  TEST_ASSERT_EQUAL(1524, static_cast<int>(kMaxWire));
  static std::uint8_t store[4096];
  for (int kind = 0; kind < 6; ++kind) {
    ByteRing ring(store, sizeof(store));
    FrameWriter w(ring);
    const std::vector<std::uint8_t> p = pattern(kMaxPayload, kind);
    TEST_ASSERT_TRUE(w.send(MsgType::Ethernet, p.data(), p.size()));
    TEST_ASSERT_TRUE(ring.size() <= kMaxWire);
  }
}

static void test_frames_round_trip_in_any_chunking() {
  static std::uint8_t store[8192];
  ByteRing ring(store, sizeof(store));
  FrameWriter w(ring);
  std::vector<std::vector<std::uint8_t>> sent;
  const std::size_t sizes[] = {0, 1, 14, 60, 254, 1514};
  int kind = 0;
  for (std::size_t n : sizes) {
    sent.push_back(pattern(n, kind++));
    TEST_ASSERT_TRUE(w.send(MsgType::Ethernet, sent.back().data(), n));
  }
  const std::vector<std::uint8_t> wire = drain(ring);
  TEST_ASSERT_EQUAL_HEX8(0x00, wire.back());

  const std::size_t chunkings[] = {1, 2, 7, 64, 255, 256, 4096};
  for (std::size_t chunk : chunkings) {
    static FrameReceiver rx;
    rx = FrameReceiver();
    Collector got;
    for (std::size_t at = 0; at < wire.size(); at += chunk) {
      const std::size_t n = wire.size() - at < chunk ? wire.size() - at : chunk;
      rx.feed(wire.data() + at, n, got);
    }
    TEST_ASSERT_EQUAL(static_cast<int>(sent.size()), static_cast<int>(got.frames.size()));
    TEST_ASSERT_EQUAL(0, static_cast<int>(rx.errors()));
    for (std::size_t i = 0; i < sent.size(); ++i) {
      TEST_ASSERT_TRUE(got.frames[i].type == MsgType::Ethernet);
      TEST_ASSERT_EQUAL(static_cast<int>(sent[i].size()),
                        static_cast<int>(got.frames[i].payload.size()));
      if (!sent[i].empty()) {
        TEST_ASSERT_EQUAL_MEMORY(sent[i].data(), got.frames[i].payload.data(),
                                 sent[i].size());
      }
    }
  }
}

static void test_receiver_drops_damage_and_resyncs() {
  static std::uint8_t store[4096];
  ByteRing ring(store, sizeof(store));
  FrameWriter w(ring);
  const std::vector<std::uint8_t> p = pattern(200, 5);
  TEST_ASSERT_TRUE(w.send(MsgType::Ethernet, p.data(), p.size()));
  const std::vector<std::uint8_t> good = drain(ring);

  static FrameReceiver rx;
  rx = FrameReceiver();
  Collector got;

  // The ROM's boot text and other noise before the first frame.
  const std::uint8_t noise[] = {0x72, 0x6c, 0x00, 0x8c, 0xe2, 0x9e, 0x00, 0xff};
  rx.feed(noise, sizeof(noise), got);
  TEST_ASSERT_EQUAL(0, static_cast<int>(got.frames.size()));

  // One flipped bit anywhere fails the CRC or the stuffing.
  for (std::size_t i = 0; i + 1 < good.size(); i += 13) {
    std::vector<std::uint8_t> bad = good;
    bad[i] ^= 0x10;
    rx.feed(bad.data(), bad.size(), got);
  }
  TEST_ASSERT_EQUAL(0, static_cast<int>(got.frames.size()));
  TEST_ASSERT_TRUE(rx.errors() > 0);

  // Half a frame, then a whole one: the half is dropped, the whole arrives.
  rx.feed(good.data(), good.size() / 2, got);
  const std::uint8_t zero = 0;
  rx.feed(&zero, 1, got);
  rx.feed(good.data(), good.size(), got);
  TEST_ASSERT_EQUAL(1, static_cast<int>(got.frames.size()));
  TEST_ASSERT_EQUAL_MEMORY(p.data(), got.frames[0].payload.data(), p.size());

  // A run with no terminator longer than any frame is dropped as one error,
  // and does not disturb what follows.
  const std::uint32_t before = rx.errors();
  const std::vector<std::uint8_t> flood(5000, 0x55);
  rx.feed(flood.data(), flood.size(), got);
  rx.feed(&zero, 1, got);
  TEST_ASSERT_EQUAL(before + 1, rx.errors());
  rx.feed(good.data(), good.size(), got);
  TEST_ASSERT_EQUAL(2, static_cast<int>(got.frames.size()));

  // Terminators alone are an idle line, not errors.
  const std::uint32_t idle_before = rx.errors();
  const std::uint8_t zeros[4] = {0, 0, 0, 0};
  rx.feed(zeros, sizeof(zeros), got);
  TEST_ASSERT_EQUAL(idle_before, rx.errors());
}

static void test_ring_wraps_and_rolls_back() {
  std::uint8_t store[64];
  ByteRing ring(store, sizeof(store));
  FrameWriter w(ring);
  static FrameReceiver rx;
  rx = FrameReceiver();
  Collector got;
  // Many small frames through a small ring: every position wraps.
  for (int i = 0; i < 200; ++i) {
    const std::vector<std::uint8_t> p = pattern(static_cast<std::size_t>(i % 20), i % 6);
    TEST_ASSERT_TRUE(w.send(MsgType::Log, p.data(), p.size()));
    const std::vector<std::uint8_t> wire = drain(ring);
    rx.feed(wire.data(), wire.size(), got);
    TEST_ASSERT_EQUAL(i + 1, static_cast<int>(got.frames.size()));
    TEST_ASSERT_EQUAL(static_cast<int>(p.size()),
                      static_cast<int>(got.frames.back().payload.size()));
  }
  TEST_ASSERT_EQUAL(0, static_cast<int>(rx.errors()));

  // A frame that does not fit leaves the queue exactly as it was.
  const std::vector<std::uint8_t> small = pattern(10, 5);
  const std::vector<std::uint8_t> big = pattern(100, 5);
  TEST_ASSERT_TRUE(w.send(MsgType::Log, small.data(), small.size()));
  const std::size_t held = ring.size();
  TEST_ASSERT_FALSE(w.send(MsgType::Log, big.data(), big.size()));
  TEST_ASSERT_EQUAL(static_cast<int>(held), static_cast<int>(ring.size()));
  TEST_ASSERT_TRUE(w.send(MsgType::Log, small.data(), small.size()));
  const std::vector<std::uint8_t> wire = drain(ring);
  got.frames.clear();
  rx.feed(wire.data(), wire.size(), got);
  TEST_ASSERT_EQUAL(2, static_cast<int>(got.frames.size()));
  TEST_ASSERT_EQUAL(0, static_cast<int>(rx.errors()));
}

static void test_status_round_trip() {
  ModuleStatus in;
  in.proto = kProtoVersion;
  in.state = ModuleState::Connected;
  in.flags = status_flag::kHasCredentials | status_flag::kImageOk;
  in.rssi = -61;
  in.channel = 11;
  in.last_reason = 8;
  const std::uint8_t mac[6] = {0x5c, 0xcf, 0x7f, 0xaa, 0xbb, 0xcc};
  std::memcpy(in.mac, mac, 6);
  in.fw_build = 0xDEADBEEF;
  in.uptime_ms = 123456789;
  in.dropped_to_host = 7;
  in.dropped_to_air = 65535;
  in.rx_errors = 3;
  in.ssid_len = 9;
  std::memcpy(in.ssid, "test-ssid", 10);

  std::uint8_t buf[kStatusMaxLen];
  const std::size_t n = encode_status(in, buf, sizeof(buf));
  TEST_ASSERT_EQUAL(static_cast<int>(kStatusFixedLen + 9), static_cast<int>(n));
  ModuleStatus out;
  TEST_ASSERT_TRUE(decode_status(buf, n, &out));
  TEST_ASSERT_TRUE(out.state == ModuleState::Connected);
  TEST_ASSERT_EQUAL(-61, out.rssi);
  TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, out.fw_build);
  TEST_ASSERT_EQUAL_UINT32(123456789, out.uptime_ms);
  TEST_ASSERT_EQUAL_UINT16(65535, out.dropped_to_air);
  TEST_ASSERT_EQUAL_MEMORY(mac, out.mac, 6);
  TEST_ASSERT_EQUAL_STRING("test-ssid", out.ssid);

  // A later version may append fields; a truncated or invalid one is refused.
  std::uint8_t longer[kStatusMaxLen + 8] = {};
  std::memcpy(longer, buf, n);
  TEST_ASSERT_TRUE(decode_status(longer, n + 8, &out));
  TEST_ASSERT_FALSE(decode_status(buf, n - 1, &out));
  TEST_ASSERT_FALSE(decode_status(buf, kStatusFixedLen - 1, &out));
  buf[1] = 99;  // no such state
  TEST_ASSERT_FALSE(decode_status(buf, n, &out));
}

static void test_credentials_validation_and_round_trip() {
  Credentials c;
  TEST_ASSERT_TRUE(make_credentials("net", "password", true, &c));
  std::uint8_t buf[kCredentialsMaxLen];
  const std::size_t n = encode_credentials(c, buf, sizeof(buf));
  TEST_ASSERT_EQUAL(3 + 3 + 8, static_cast<int>(n));
  Credentials d;
  TEST_ASSERT_TRUE(decode_credentials(buf, n, &d));
  TEST_ASSERT_TRUE(d.persist);
  TEST_ASSERT_EQUAL_STRING("net", d.ssid);
  TEST_ASSERT_EQUAL_STRING("password", d.pass);
  TEST_ASSERT_FALSE(decode_credentials(buf, n - 1, &d));

  TEST_ASSERT_TRUE(make_credentials("open-network", "", false, &c));
  TEST_ASSERT_FALSE(make_credentials("", "password", true, &c));
  TEST_ASSERT_FALSE(make_credentials("net", "short", true, &c));
  const char* ssid33 = "123456789012345678901234567890123";
  TEST_ASSERT_FALSE(make_credentials(ssid33, "password", true, &c));
  const char* pass64 =
      "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  TEST_ASSERT_TRUE(make_credentials("net", pass64, true, &c));
  TEST_ASSERT_EQUAL(static_cast<int>(kCredentialsMaxLen - 32 + 3),
                    static_cast<int>(encode_credentials(c, buf, sizeof(buf))));
  char pass65[66];
  std::memset(pass65, 'a', 65);
  pass65[65] = '\0';
  TEST_ASSERT_FALSE(make_credentials("net", pass65, true, &c));
}

static void test_baud_plan_nominal_clock() {
  // 45 MHz / 18 and 80 MHz / 32 are both exactly 2.5 Mbaud.
  BaudPlan p = plan_baud(45000000, 2500000);
  TEST_ASSERT_EQUAL_UINT32(18, p.host_divider);
  TEST_ASSERT_EQUAL_UINT32(32, p.module_divider);
  TEST_ASSERT_EQUAL_UINT32(2500000, p.baud);
  TEST_ASSERT_EQUAL_INT32(0, p.error_ppm);

  // The fastest pair under the module's documented maximum: 45/13 against
  // 80/23, 0.48 percent apart.
  p = plan_baud(45000000, 99999999);
  TEST_ASSERT_EQUAL_UINT32(13, p.host_divider);
  TEST_ASSERT_EQUAL_UINT32(23, p.module_divider);
  TEST_ASSERT_EQUAL_UINT32(3478260, p.baud);
  TEST_ASSERT_INT32_WITHIN(100, -4808, p.error_ppm);

  p = plan_baud(45000000, 1000000);
  TEST_ASSERT_EQUAL_UINT32(45, p.host_divider);
  TEST_ASSERT_EQUAL_UINT32(80, p.module_divider);

  // Asking for the base rate or less gives the base plan.
  p = plan_baud(45000000, 115200);
  TEST_ASSERT_EQUAL_UINT32(kModuleBaseDivider, p.module_divider);
  TEST_ASSERT_EQUAL_UINT32(694, p.module_divider);  // 80 MHz / 694 = 115274
  TEST_ASSERT_EQUAL_UINT32(390, p.host_divider);    // 45 MHz / 390 = 115385
  TEST_ASSERT_TRUE(p.error_ppm > -5000 && p.error_ppm < 5000);
}

static void test_baud_plan_any_clock_error() {
  // Whatever the board's oscillator does within 6 percent, there is a pair
  // within tolerance at a megabaud or more, and never above the limit.
  for (int ppm = -60000; ppm <= 60000; ppm += 500) {
    const std::uint32_t clock = apply_ppm(45000000, ppm);
    const BaudPlan p = plan_baud(clock, 2500000);
    TEST_ASSERT_TRUE(p.baud <= 2500000);
    TEST_ASSERT_TRUE(p.baud >= 1000000);
    TEST_ASSERT_TRUE(p.host_divider >= kHostMinDivider);
    TEST_ASSERT_TRUE(p.error_ppm >= -5000 && p.error_ppm <= 5000);
    // The reported error is the real one.
    const double host = static_cast<double>(clock) / p.host_divider;
    const double module = 80e6 / p.module_divider;
    const std::int32_t real_ppm =
        static_cast<std::int32_t>((host / module - 1.0) * 1e6);
    TEST_ASSERT_INT32_WITHIN(2, real_ppm, p.error_ppm);
  }
  // Other bus clocks work the same way (168 MHz system clock: 42 MHz).
  const BaudPlan p = plan_baud(42000000, 2500000);
  TEST_ASSERT_TRUE(p.baud > 2000000 && p.baud <= 2500000);
  TEST_ASSERT_TRUE(p.error_ppm >= -5000 && p.error_ppm <= 5000);
}

static void test_clock_ratio() {
  ClockRatio r;
  TEST_ASSERT_FALSE(r.valid());
  // Board clock 2 percent fast: it counts 1020 ms per real second.
  for (int i = 0; i <= 10; ++i) {
    r.add(7000 + static_cast<std::uint32_t>(i) * 204, 300 + static_cast<std::uint32_t>(i) * 200);
    if (i * 200 < static_cast<int>(kClockRatioMinSpanMs)) TEST_ASSERT_FALSE(r.valid());
  }
  TEST_ASSERT_TRUE(r.valid());
  TEST_ASSERT_INT32_WITHIN(50, 20000, r.ppm());

  // Counters that wrap between samples.
  r.reset();
  r.add(0xFFFFFF00u, 0xFFFFFE00u);
  r.add(0xFFFFFF00u + 1980, 0xFFFFFE00u + 2000);
  TEST_ASSERT_TRUE(r.valid());
  TEST_ASSERT_INT32_WITHIN(50, -10000, r.ppm());

  // The module restarted: its clock went back. The estimate starts over.
  r.reset();
  r.add(50000, 60000);
  r.add(52000, 62000);
  TEST_ASSERT_TRUE(r.valid());
  r.add(100000, 50);
  TEST_ASSERT_FALSE(r.valid());
  r.add(102000, 2050);
  TEST_ASSERT_TRUE(r.valid());
  TEST_ASSERT_INT32_WITHIN(50, 0, r.ppm());

  // A nonsense ratio is not an estimate.
  r.reset();
  r.add(0, 0);
  r.add(4000, 2000);
  TEST_ASSERT_FALSE(r.valid());
}

static void test_clock_ratio_ignores_late_samples() {
  // Samples every 200 ms, board clock 1 percent fast, one millisecond of
  // rounding either way. A late sample has "host minus module" too large.
  struct Case {
    int late_at[3];
    int late_by;
  };
  const Case cases[] = {
      {{0, -1, -1}, 100},   // the first: stamped before a 100 ms call
      {{5, -1, -1}, 131},   // one in the middle: behind a 1514-byte frame
      {{10, -1, -1}, 40},   // the last: the main loop came round late
      {{0, 4, 9}, 60},      // three of eleven
      {{1, 2, 3}, 250},
  };
  for (const Case& c : cases) {
    ClockRatio r;
    for (int i = 0; i <= 10; ++i) {
      std::uint32_t host = 9000 + static_cast<std::uint32_t>(i) * 202 + (i % 3 == 1 ? 1 : 0);
      const std::uint32_t module = 400 + static_cast<std::uint32_t>(i) * 200;
      for (int late : c.late_at) {
        if (late == i) host += static_cast<std::uint32_t>(c.late_by);
      }
      r.add(host, module);
    }
    TEST_ASSERT_TRUE(r.valid());
    TEST_ASSERT_INT32_WITHIN(1500, 10000, r.ppm());
  }
  // With every second sample late there are still good ones far apart.
  ClockRatio r;
  for (int i = 0; i <= 10; ++i) {
    r.add(100 + static_cast<std::uint32_t>(i) * 198 + ((i & 1) ? 77 : 0),
          50 + static_cast<std::uint32_t>(i) * 200);
  }
  TEST_ASSERT_TRUE(r.valid());
  TEST_ASSERT_INT32_WITHIN(1500, -10000, r.ppm());
  // More samples than it keeps: the oldest drop out, the estimate holds.
  ClockRatio q;
  for (int i = 0; i < 60; ++i) {
    q.add(static_cast<std::uint32_t>(i) * 203, static_cast<std::uint32_t>(i) * 200);
  }
  TEST_ASSERT_TRUE(q.valid());
  TEST_ASSERT_INT32_WITHIN(600, 15000, q.ppm());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_crc16_check_value);
  RUN_TEST(test_cobs_known_vectors);
  RUN_TEST(test_cobs_round_trip_and_bound);
  RUN_TEST(test_cobs_rejects_malformed);
  RUN_TEST(test_wire_size_bound);
  RUN_TEST(test_frames_round_trip_in_any_chunking);
  RUN_TEST(test_receiver_drops_damage_and_resyncs);
  RUN_TEST(test_ring_wraps_and_rolls_back);
  RUN_TEST(test_status_round_trip);
  RUN_TEST(test_credentials_validation_and_round_trip);
  RUN_TEST(test_baud_plan_nominal_clock);
  RUN_TEST(test_baud_plan_any_clock_error);
  RUN_TEST(test_clock_ratio);
  RUN_TEST(test_clock_ratio_ignores_late_samples);
  return UNITY_END();
}
