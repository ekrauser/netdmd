// Encryption of the Home Assistant connection: the primitives and the
// handshake against published and independent vectors, the key's storage
// through power cuts, and the server's rules about who gets in. The real
// client library is tools/ha/check_esphome.py's job.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "monocypher.h"
#include "netdmd/ha/esphome/key_log.h"
#include "netdmd/ha/esphome/noise.h"
#include "netdmd/ha/esphome/pb.h"
#include "netdmd/ha/esphome/server.h"

using namespace netdmd;
using namespace netdmd::ha;

namespace {

std::size_t unhex(const char* text, std::uint8_t* out) {
  std::size_t n = 0;
  for (; text[0] != 0; text += 2) {
    unsigned v = 0;
    TEST_ASSERT_EQUAL(1, std::sscanf(text, "%2x", &v));
    out[n++] = static_cast<std::uint8_t>(v);
  }
  return n;
}

void assertHex(const char* want, const std::uint8_t* got, std::size_t len) {
  std::uint8_t w[256];
  TEST_ASSERT_EQUAL(len, unhex(want, w));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(w, got, len);
}

class FixedRandom final : public Random {
 public:
  std::uint8_t next = 0x80;
  bool works = true;
  int calls = 0;
  bool fill(std::uint8_t* out, std::size_t len) override {
    ++calls;
    if (!works) return false;
    for (std::size_t i = 0; i < len; ++i) out[i] = static_cast<std::uint8_t>(next + i);
    return true;
  }
};

class MemoryKeys final : public KeyStore {
 public:
  std::uint8_t key[32] = {0};
  bool have = false;
  bool works = true;
  bool load(std::uint8_t out[32]) override {
    if (have) std::memcpy(out, key, 32);
    return have;
  }
  bool save(const std::uint8_t k[32]) override {
    if (!works) return false;
    std::memcpy(key, k, 32);
    have = true;
    return true;
  }
  bool erase() override {
    if (!works) return false;
    have = false;
    return true;
  }
};

// ---- the client's side of the handshake, for the server tests ----------

class Initiator {
 public:
  std::uint8_t ck[32], h[32], k[32], secret[32];
  noise::CipherState out, in;

  static void hkdf(const std::uint8_t* key, const std::uint8_t* data, std::size_t len,
                   std::uint8_t* a, std::uint8_t* b, std::uint8_t* c) {
    std::uint8_t t[32], x[33];
    noise::hmacSha256(key, 32, data, len, t);
    x[0] = 1;
    noise::hmacSha256(t, 32, x, 1, a);
    std::memcpy(x, a, 32);
    x[32] = 2;
    noise::hmacSha256(t, 32, x, 33, b);
    std::memcpy(x, b, 32);
    x[32] = 3;
    if (c != nullptr) noise::hmacSha256(t, 32, x, 33, c);
  }
  void mix(const std::uint8_t* data, std::size_t len) {
    noise::Sha256 s;
    s.update(h, 32);
    s.update(data, len);
    s.finish(h);
  }
  void start(const std::uint8_t psk[32], std::uint8_t message[48]) {
    noise::Sha256 name;
    name.update(noise::kProtocolName, 36);
    name.finish(ck);
    std::memcpy(h, ck, 32);
    mix(reinterpret_cast<const std::uint8_t*>("NoiseAPIInit\0\0"), 14);
    std::uint8_t t[32], c[32];
    hkdf(ck, psk, 32, c, t, k);
    std::memcpy(ck, c, 32);
    mix(t, 32);
    for (int i = 0; i < 32; ++i) secret[i] = static_cast<std::uint8_t>(0x40 + i);
    crypto_x25519_public_key(message, secret);
    mix(message, 32);
    hkdf(ck, message, 32, c, k, nullptr);
    std::memcpy(ck, c, 32);
    noise::seal(k, 0, h, 32, nullptr, 0, message + 32);
    mix(message + 32, 16);
  }
  bool finish(const std::uint8_t reply[48]) {
    std::uint8_t c[32], dh[32];
    mix(reply, 32);
    hkdf(ck, reply, 32, c, k, nullptr);
    std::memcpy(ck, c, 32);
    crypto_x25519(dh, secret, reply);
    hkdf(ck, dh, 32, c, k, nullptr);
    std::memcpy(ck, c, 32);
    if (!noise::open(k, 0, h, 32, nullptr, 0, reply + 32)) return false;
    hkdf(ck, nullptr, 0, out.key, in.key, nullptr);
    out.n = in.n = 0;
    return true;
  }
};

// ---- the server under test ----------------------------------------------

class FakeDevice final : public Device {
 public:
  Status st;
  int restarts = 0;
  void status(Status& out, std::uint32_t) override { out = st; }
  std::uint8_t idleScreenCount() const override { return 0; }
  const char* idleScreenName(std::uint8_t) const override { return nullptr; }
  bool canShowMessages() const override { return false; }
  void setPower(bool on) override { st.on = on; }
  void setBrightness(std::uint8_t level) override { st.brightness = level; }
  bool setIdleScreen(std::uint8_t) override { return false; }
  bool showMessage(const Message&) override { return false; }
  void restart() override { ++restarts; }
};

class Peer final : public ByteWriter {
 public:
  std::uint8_t buf[8192];
  std::size_t len = 0;
  bool refuse = false;
  bool write(const std::uint8_t* data, std::size_t n) override {
    if (refuse) return false;
    TEST_ASSERT_TRUE(len + n <= sizeof(buf));
    std::memcpy(buf + len, data, n);
    len += n;
    return true;
  }
};

const std::uint8_t kZero[32] = {0};
const char kKeyText[] = "AQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyA=";  // 1 to 32
std::uint8_t g_key[32];

// One encrypted client. The server's messages are opened as they are read.
class Client {
 public:
  Peer peer;
  StreamSink* sink = nullptr;
  Initiator noise_side;
  std::size_t read = 0;
  std::uint8_t body[1024];
  std::size_t body_len = 0;

  // Hello and handshake in one packet, as the real client sends them.
  bool connect(EsphomeServer& server, const std::uint8_t psk[32], std::size_t chunk = 1000) {
    sink = server.accept(peer, 0);
    TEST_ASSERT_NOT_NULL(sink);
    std::uint8_t wire[3 + 3 + 1 + 48] = {1, 0, 0, 1, 0, 49, 0};
    noise_side.start(psk, wire + 7);
    for (std::size_t i = 0; i < sizeof(wire); i += chunk) {
      const std::size_t n = sizeof(wire) - i < chunk ? sizeof(wire) - i : chunk;
      if (!sink->feed(wire + i, n, 0)) return false;
    }
    // Server hello: protocol 1, name, MAC address.
    static const char kHello[] = "\x01\x00\x15\x01netdmd\0acbc32890ea9";
    TEST_ASSERT_EQUAL_HEX8_ARRAY(kHello, peer.buf, 24);
    TEST_ASSERT_EQUAL_HEX8(1, peer.buf[24]);
    TEST_ASSERT_EQUAL_HEX8(0, peer.buf[25]);
    TEST_ASSERT_EQUAL_HEX8(49, peer.buf[26]);
    TEST_ASSERT_EQUAL_HEX8(0, peer.buf[27]);
    TEST_ASSERT_TRUE(noise_side.finish(peer.buf + 28));
    read = 28 + 48;
    return true;
  }
  bool send(std::uint32_t type, const std::uint8_t* data = nullptr, std::size_t len = 0) {
    std::uint8_t wire[700];
    const std::size_t outer = 4 + len + 16;
    wire[0] = 1;
    wire[1] = static_cast<std::uint8_t>(outer >> 8);
    wire[2] = static_cast<std::uint8_t>(outer);
    wire[3] = static_cast<std::uint8_t>(type >> 8);
    wire[4] = static_cast<std::uint8_t>(type);
    wire[5] = static_cast<std::uint8_t>(len >> 8);
    wire[6] = static_cast<std::uint8_t>(len);
    if (len != 0) std::memcpy(wire + 7, data, len);
    noise::seal(noise_side.out.key, noise_side.out.n++, nullptr, 0, wire + 3, 4 + len,
                wire + 7 + len);
    return sink->feed(wire, 3 + outer, 0);
  }
  // The type of the next message, its content in body; 0 if there is none.
  std::uint32_t next() {
    if (read == peer.len) return 0;
    TEST_ASSERT_EQUAL_HEX8(1, peer.buf[read]);
    const std::size_t outer = static_cast<std::size_t>(peer.buf[read + 1] << 8 | peer.buf[read + 2]);
    std::uint8_t* p = peer.buf + read + 3;
    TEST_ASSERT_TRUE(noise::open(noise_side.in.key, noise_side.in.n++, nullptr, 0, p, outer - 16,
                                 p + outer - 16));
    read += 3 + outer;
    body_len = outer - 20;
    TEST_ASSERT_EQUAL(body_len, p[2] << 8 | p[3]);
    std::memcpy(body, p + 4, body_len);
    return static_cast<std::uint32_t>(p[0] << 8 | p[1]);
  }
  bool flag(std::uint32_t field) const {
    pb::Reader r(body, body_len);
    while (r.next()) {
      if (r.field() == field) return r.boolean();
    }
    return false;
  }
  // Asks for a key to be stored. True if the server says it did.
  bool setKey(const char* text) {
    std::uint8_t m[80];
    pb::Writer w(m, sizeof(m));
    w.string(1, text);
    TEST_ASSERT_TRUE(send(124, m, w.size()));
    TEST_ASSERT_EQUAL_UINT32(125, next());
    return flag(1);
  }
  void hello() {
    TEST_ASSERT_TRUE(send(1));
    TEST_ASSERT_EQUAL_UINT32(2, next());
  }
};

struct Fixture {
  FakeDevice device;
  Identity id;
  MemoryKeys keys;
  FixedRandom random;
  EsphomeServer server;
  Fixture() : server(id, device) {
    const std::uint8_t mac[6] = {0xAC, 0xBC, 0x32, 0x89, 0x0E, 0xA9};
    std::memcpy(id.mac, mac, 6);
    id.version = "1.2.3";
  }
  void begin(bool with_key) {
    if (with_key) keys.save(g_key);
    server.enableEncryption(keys, random);
  }
  // A plaintext hello. True if the server took it.
  bool plain(Peer& peer, StreamSink*& sink) {
    sink = server.accept(peer, 0);
    TEST_ASSERT_NOT_NULL(sink);
    const std::uint8_t hello[3] = {0, 0, 1};
    const bool ok = sink->feed(hello, 3, 0);
    if (!ok) sink->closed(0);
    return ok;
  }
};

// Flash that can lose power: after `budget` programmed bytes or on an erase,
// nothing works until power is back.
class FakeFlash final : public FlashSector {
 public:
  std::uint8_t mem[480];  // ten records
  long budget = -1;       // -1: unlimited
  bool stuck = false;     // writes fail, power or not
  int erases = 0;
  FakeFlash() { std::memset(mem, 0xFF, sizeof(mem)); }
  const std::uint8_t* data() const override { return mem; }
  std::size_t size() const override { return sizeof(mem); }
  bool program(std::size_t offset, const std::uint8_t* d, std::size_t len) override {
    TEST_ASSERT_EQUAL(0, offset % 4);
    TEST_ASSERT_EQUAL(0, len % 4);
    TEST_ASSERT_TRUE(offset + len <= sizeof(mem));
    if (stuck) return false;
    for (std::size_t i = 0; i < len; ++i) {
      if (budget == 0) return false;
      if (budget > 0) --budget;
      mem[offset + i] &= d[i];
    }
    return true;
  }
  bool erase() override {
    if (stuck || budget == 0) return false;
    ++erases;
    std::memset(mem, 0xFF, sizeof(mem));
    return true;
  }
};

void makeKey(std::uint8_t key[32], int n) {
  for (int i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>(n * 7 + i + 1);
}
bool holds(FakeFlash& f, int n) {
  std::uint8_t want[32], got[32];
  makeKey(want, n);
  KeyLog log(f);
  return log.load(got) && std::memcmp(want, got, 32) == 0;
}

}  // namespace

void setUp() {
  for (int i = 0; i < 32; ++i) g_key[i] = static_cast<std::uint8_t>(i + 1);
}
void tearDown() {}

// ---- primitives -----------------------------------------------------------

static void test_sha256() {
  // FIPS 180-4 examples, and the lengths around the padding's edge, checked
  // with Python's hashlib.
  std::uint8_t d[32];
  noise::Sha256 a;
  a.update("abc", 3);
  a.finish(d);
  assertHex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", d, 32);
  noise::Sha256 e;
  e.finish(d);
  assertHex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", d, 32);
  static const char k56[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  noise::Sha256 b;
  for (int i = 0; i < 56; ++i) b.update(k56 + i, 1);
  b.finish(d);
  assertHex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", d, 32);
  noise::Sha256 m;
  static std::uint8_t as[1000];
  std::memset(as, 'a', sizeof(as));
  for (int i = 0; i < 1000; ++i) m.update(as, sizeof(as));
  m.finish(d);
  assertHex("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", d, 32);
}

static void test_hmac() {
  // RFC 4231, cases 2 and 6 (a key longer than a block).
  std::uint8_t d[32];
  noise::hmacSha256(reinterpret_cast<const std::uint8_t*>("Jefe"), 4,
                    reinterpret_cast<const std::uint8_t*>("what do ya want for nothing?"), 28, d);
  assertHex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", d, 32);
  std::uint8_t key[131];
  std::memset(key, 0xaa, sizeof(key));
  static const char kText[] = "Test Using Larger Than Block-Size Key - Hash Key First";
  noise::hmacSha256(key, sizeof(key), reinterpret_cast<const std::uint8_t*>(kText), 54, d);
  assertHex("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54", d, 32);
}

static void test_open_rejects_any_change() {
  std::uint8_t data[40], tag[16];
  const std::uint8_t ad[3] = {1, 2, 3};
  for (int i = 0; i < 40; ++i) data[i] = static_cast<std::uint8_t>(i);
  noise::seal(g_key, 7, ad, 3, data, 40, tag);
  std::uint8_t sealed[40];
  std::memcpy(sealed, data, 40);
  for (int bit = 0; bit < 40 * 8; bit += 13) {
    data[bit / 8] ^= static_cast<std::uint8_t>(1 << (bit % 8));
    TEST_ASSERT_FALSE(noise::open(g_key, 7, ad, 3, data, 40, tag));
    data[bit / 8] ^= static_cast<std::uint8_t>(1 << (bit % 8));
  }
  TEST_ASSERT_EQUAL_HEX8_ARRAY(sealed, data, 40);  // left alone on failure
  TEST_ASSERT_FALSE(noise::open(g_key, 8, ad, 3, data, 40, tag));
  TEST_ASSERT_FALSE(noise::open(g_key, 7, ad, 2, data, 40, tag));
  TEST_ASSERT_FALSE(noise::open(g_key, 7, ad, 3, data, 39, tag));
  TEST_ASSERT_TRUE(noise::open(g_key, 7, ad, 3, data, 40, tag));
  for (int i = 0; i < 40; ++i) TEST_ASSERT_EQUAL_HEX8(i, data[i]);
}

static void test_handshake_matches_the_python_library() {
  // From the "noiseprotocol" package 0.3.1, which Home Assistant's client
  // uses: PSK 01..20, prologue "NoiseAPIInit" 00 00, ephemeral secrets
  // 40..5f (client) and 80..9f (device).
  std::uint8_t m1[48], reply[48], h[32];
  unhex("79a631eede1bf9c98f12032cdeadd0e7a079398fc786b88cc846ec89af85a51a"
        "9c4af141800644d3d49d1aa3744b28ae", m1);
  FixedRandom random;
  noise::CipherState from, to;
  noise::begin(nullptr, 0, h);
  TEST_ASSERT_TRUE(noise::respond(h, g_key, m1, random, reply, from, to) == noise::Result::Ok);
  assertHex("493e82fc74464a59268817623d2053c5eb8e2cc4a988b4fee179ec6b010d531d"
            "43249e40904b91a4ea8ac011adff9205", reply, 48);
  std::uint8_t c[32];
  unhex("c23783a39bd508a0629d37dc069d6733bc8853f80b", c);
  TEST_ASSERT_TRUE(noise::open(from.key, 0, nullptr, 0, c, 5, c + 5));
  TEST_ASSERT_EQUAL_STRING_LEN("first", c, 5);
  unhex("57a19d705b947c7647932846e4c1139fab1a9d2d36ef", c);
  TEST_ASSERT_TRUE(noise::open(from.key, 1, nullptr, 0, c, 6, c + 6));
  TEST_ASSERT_EQUAL_STRING_LEN("second", c, 6);
  std::memcpy(c, "reply", 5);
  noise::seal(to.key, 0, nullptr, 0, c, 5, c + 5);
  assertHex("9696c9b78cf514ca7fae869171be7d947d1d14b45b", c, 21);
  noise::seal(to.key, 1, nullptr, 0, c, 0, c);
  assertHex("36657de7fee4465bb07ff3224dddf5df", c, 16);
}

static void test_a_wrong_key_costs_no_curve_arithmetic() {
  Initiator client;
  std::uint8_t m1[48], reply[48], h[32], other[32];
  client.start(g_key, m1);
  std::memcpy(other, g_key, 32);
  other[31] ^= 1;
  FixedRandom random;
  noise::CipherState from, to;
  noise::begin(nullptr, 0, h);
  TEST_ASSERT_TRUE(noise::respond(h, other, m1, random, reply, from, to) == noise::Result::BadKey);
  // The secret for the curve is drawn after the check, so it never ran.
  TEST_ASSERT_EQUAL(0, random.calls);
  // Another prologue is another conversation.
  noise::begin(reinterpret_cast<const std::uint8_t*>("x"), 1, h);
  TEST_ASSERT_TRUE(noise::respond(h, g_key, m1, random, reply, from, to) == noise::Result::BadKey);
}

static void test_key_text() {
  std::uint8_t key[32];
  const auto* text = reinterpret_cast<const std::uint8_t*>(kKeyText);
  TEST_ASSERT_TRUE(noise::decodeKey(text, 44, key));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(g_key, key, 32);
  TEST_ASSERT_FALSE(noise::decodeKey(text, 43, key));
  TEST_ASSERT_FALSE(noise::decodeKey(nullptr, 0, key));
  std::uint8_t bad[44];
  for (const char* c = "*=- \n_"; *c != 0; ++c) {
    std::memcpy(bad, kKeyText, 44);
    bad[10] = static_cast<std::uint8_t>(*c);
    TEST_ASSERT_FALSE(noise::decodeKey(bad, 44, key));
  }
  std::memcpy(bad, kKeyText, 44);
  bad[42] = 'B';  // bits beyond the 256
  TEST_ASSERT_FALSE(noise::decodeKey(bad, 44, key));
}

// ---- the key in flash -----------------------------------------------------

static void test_log_keeps_the_newest_key() {
  FakeFlash f;
  std::uint8_t key[32];
  {
    KeyLog log(f);
    TEST_ASSERT_FALSE(log.load(key));
    TEST_ASSERT_TRUE(log.erase());  // nothing to forget: nothing written
    TEST_ASSERT_EQUAL_HEX8(0xFF, f.mem[0]);
  }
  for (int n = 0; n < 35; ++n) {  // through the end of the sector three times
    makeKey(key, n);
    KeyLog log(f);
    TEST_ASSERT_TRUE(log.save(key));
    TEST_ASSERT_TRUE(holds(f, n));
  }
  TEST_ASSERT_EQUAL(3, f.erases);
  KeyLog log(f);
  TEST_ASSERT_TRUE(log.erase());
  TEST_ASSERT_FALSE(log.load(key));
  TEST_ASSERT_TRUE(log.save(key));
  TEST_ASSERT_TRUE(log.load(key));
}

static void test_log_leaves_no_old_key_behind() {
  FakeFlash f;
  std::uint8_t key[32];
  KeyLog log(f);
  makeKey(key, 1);
  log.save(key);
  log.erase();
  for (std::size_t i = 0; i + 32 <= sizeof(f.mem); ++i) {
    TEST_ASSERT_TRUE(std::memcmp(f.mem + i, key, 32) != 0);
  }
}

static void test_log_survives_a_power_cut_anywhere() {
  std::uint8_t key[32];
  for (long cut = 0; cut <= 2 * 48; ++cut) {
    FakeFlash f;
    makeKey(key, 1);
    TEST_ASSERT_TRUE(KeyLog(f).save(key));
    makeKey(key, 2);
    f.budget = cut;
    KeyLog(f).save(key);
    f.budget = -1;  // power is back
    TEST_ASSERT_TRUE_MESSAGE(holds(f, cut < 48 ? 1 : 2), "neither the old key nor the new one");
    makeKey(key, 3);
    TEST_ASSERT_TRUE(KeyLog(f).save(key));
    TEST_ASSERT_TRUE(holds(f, 3));
  }
}

static void test_log_takes_over_a_sector_with_something_else_in_it() {
  FakeFlash f;
  std::memset(f.mem, 0x5A, sizeof(f.mem));
  std::uint8_t key[32];
  TEST_ASSERT_FALSE(KeyLog(f).load(key));
  makeKey(key, 1);
  TEST_ASSERT_TRUE(KeyLog(f).save(key));
  TEST_ASSERT_TRUE(holds(f, 1));
  TEST_ASSERT_EQUAL(1, f.erases);
  f.stuck = true;
  makeKey(key, 2);
  TEST_ASSERT_FALSE(KeyLog(f).save(key));
  TEST_ASSERT_TRUE(holds(f, 1));
}

// ---- who gets in ------------------------------------------------------------

static void test_encrypted_session() {
  for (std::size_t chunk : {std::size_t{1}, std::size_t{5}, std::size_t{1000}}) {
    Fixture f;
    f.begin(true);
    Client c;
    TEST_ASSERT_TRUE(c.connect(f.server, g_key, chunk));
    c.hello();
    TEST_ASSERT_TRUE(c.send(9));
    TEST_ASSERT_EQUAL_UINT32(10, c.next());
    TEST_ASSERT_TRUE(c.flag(19));   // encryption is supported
    TEST_ASSERT_FALSE(c.flag(26));  // and a key is set
    TEST_ASSERT_TRUE(c.send(11));
    int entities = 0;
    std::uint32_t type;
    while ((type = c.next()) != 19) {
      TEST_ASSERT_TRUE(type != 0);
      ++entities;
    }
    TEST_ASSERT_EQUAL(8, entities);
    TEST_ASSERT_EQUAL(1, f.server.clients());
    TEST_ASSERT_EQUAL_UINT32(1, f.server.encryptionStats().handshakes);
  }
}

static void test_wrong_key_is_told_so() {
  Fixture f;
  f.begin(true);
  Client c;
  TEST_ASSERT_FALSE(c.connect(f.server, kZero));
  static const char kWant[] = "\x01\x00\x16\x01Handshake MAC failure";
  TEST_ASSERT_EQUAL(24 + 25, c.peer.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(kWant, c.peer.buf + 24, 25);
  TEST_ASSERT_EQUAL_UINT32(1, f.server.encryptionStats().bad_keys);
  TEST_ASSERT_EQUAL(0, f.server.clients());
}

static void test_no_random_numbers_no_connection() {
  Fixture f;
  f.begin(true);
  f.random.works = false;
  Client c;
  TEST_ASSERT_FALSE(c.connect(f.server, g_key));
  TEST_ASSERT_EQUAL_UINT32(1, f.server.encryptionStats().no_random);
}

static void test_plaintext_only_without_a_key() {
  Peer peer;
  StreamSink* sink = nullptr;
  Fixture open_door;
  open_door.begin(false);
  TEST_ASSERT_TRUE(open_door.plain(peer, sink));
  // One transport for the life of a connection.
  const std::uint8_t noise_hello[3] = {1, 0, 0};
  TEST_ASSERT_FALSE(sink->feed(noise_hello, 3, 0));

  Fixture f;
  f.begin(true);
  peer.len = 0;
  TEST_ASSERT_FALSE(f.plain(peer, sink));
  TEST_ASSERT_EQUAL(3, peer.len);
  TEST_ASSERT_EQUAL_HEX8(1, peer.buf[0]);
  TEST_ASSERT_EQUAL_UINT32(1, f.server.encryptionStats().plaintext_refused);
  Client c;
  TEST_ASSERT_TRUE(c.connect(f.server, g_key));
  const std::uint8_t plain_restart[3] = {0, 0, 62};
  TEST_ASSERT_FALSE(c.sink->feed(plain_restart, 3, 0));
}

static void test_altered_repeated_and_oversized_messages_end_the_session() {
  for (int what = 0; what < 5; ++what) {
    Fixture f;
    f.begin(true);
    Client c;
    TEST_ASSERT_TRUE(c.connect(f.server, g_key));
    c.hello();
    std::uint8_t wire[3 + 20] = {1, 0, 20, 0, 7, 0, 0};  // a ping
    noise::seal(c.noise_side.out.key, c.noise_side.out.n, nullptr, 0, wire + 3, 4, wire + 7);
    bool ok = true;
    if (what == 0) {
      wire[10] ^= 1;
      ok = c.sink->feed(wire, sizeof(wire), 0);
    } else if (what == 1) {
      TEST_ASSERT_TRUE(c.sink->feed(wire, sizeof(wire), 0));
      ok = c.sink->feed(wire, sizeof(wire), 0);  // the same again
    } else if (what == 2) {
      const std::uint8_t huge[3] = {1, 0xFF, 0xFF};
      ok = c.sink->feed(huge, sizeof(huge), 0);
    } else if (what == 3) {
      const std::uint8_t tiny[3 + 19] = {1, 0, 19};
      ok = c.sink->feed(tiny, sizeof(tiny), 0);
    } else {
      const std::uint8_t none[3] = {1, 0, 0};
      ok = c.sink->feed(none, sizeof(none), 0);
    }
    TEST_ASSERT_FALSE(ok);
  }
}

static void test_a_refused_write_is_sealed_again_under_the_same_number() {
  Fixture f;
  f.begin(true);
  Client c;
  TEST_ASSERT_TRUE(c.connect(f.server, g_key));
  c.hello();
  c.peer.refuse = true;
  TEST_ASSERT_TRUE(c.send(9));
  TEST_ASSERT_TRUE(c.send(7));
  f.server.poll(1);
  f.server.poll(2);
  c.peer.refuse = false;
  f.server.poll(3);
  TEST_ASSERT_EQUAL_UINT32(8, c.next());  // next() checks the numbering
  TEST_ASSERT_EQUAL_UINT32(10, c.next());
  TEST_ASSERT_EQUAL_UINT32(0, c.next());
}

// ---- the first key, and later ones ------------------------------------------

static void test_home_assistant_sets_the_key() {
  // What Home Assistant does: a plaintext session, then a second one with
  // the all-zero key that brings the real key.
  Fixture f;
  f.begin(false);
  static Peer plain_peer;
  plain_peer.len = 0;
  StreamSink* plain_sink = nullptr;
  TEST_ASSERT_TRUE(f.plain(plain_peer, plain_sink));
  f.server.poll(1000);
  plain_peer.len = 0;

  Client c;
  TEST_ASSERT_TRUE(c.connect(f.server, kZero));
  c.hello();
  TEST_ASSERT_TRUE(c.send(9));
  TEST_ASSERT_EQUAL_UINT32(10, c.next());
  TEST_ASSERT_TRUE(c.flag(19));
  TEST_ASSERT_TRUE(c.flag(26));  // no key yet
  TEST_ASSERT_TRUE(c.setKey(kKeyText));
  TEST_ASSERT_TRUE(f.server.hasKey());
  TEST_ASSERT_TRUE(f.keys.have);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(g_key, f.keys.key, 32);
  // The session that brought it may not bring another.
  TEST_ASSERT_FALSE(c.setKey("/////////////////////////////////////////w8="));

  // New connections need the key at once.
  Client late;
  TEST_ASSERT_FALSE(late.connect(f.server, kZero));
  late.sink->closed(0);
  Client good;
  TEST_ASSERT_TRUE(good.connect(f.server, g_key));
  good.hello();

  // The old ones are asked to leave, after a second.
  f.server.poll(1100);
  f.server.poll(2099);
  TEST_ASSERT_EQUAL(0, plain_peer.len);
  f.server.poll(2100);
  const std::uint8_t bye[3] = {0, 0, 5};
  TEST_ASSERT_EQUAL(3, plain_peer.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(bye, plain_peer.buf, 3);
  TEST_ASSERT_FALSE(plain_sink->feed(bye, 3, 2200));
  TEST_ASSERT_EQUAL_UINT32(5, c.next());
  TEST_ASSERT_EQUAL_UINT32(0, good.next());
  TEST_ASSERT_TRUE(good.send(7));
  TEST_ASSERT_EQUAL_UINT32(8, good.next());
  TEST_ASSERT_EQUAL_UINT32(1, f.server.encryptionStats().key_changes);
}

static void test_a_key_is_never_taken_in_clear() {
  Fixture f;
  f.begin(false);
  Peer peer;
  StreamSink* sink = nullptr;
  TEST_ASSERT_TRUE(f.plain(peer, sink));
  peer.len = 0;
  std::uint8_t m[3 + 46] = {0, 46, 124, 0x0A, 44};
  std::memcpy(m + 5, kKeyText, 44);
  TEST_ASSERT_TRUE(sink->feed(m, sizeof(m), 0));
  const std::uint8_t refused[3] = {0, 0, 125};  // success is left out: false
  TEST_ASSERT_EQUAL(3, peer.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(refused, peer.buf, 3);
  TEST_ASSERT_FALSE(f.server.hasKey());
}

static void test_change_and_clear() {
  Fixture f;
  f.begin(true);
  Client c;
  TEST_ASSERT_TRUE(c.connect(f.server, g_key));
  c.hello();
  TEST_ASSERT_TRUE(c.setKey(kKeyText));  // the one it has
  TEST_ASSERT_EQUAL_UINT32(0, f.server.encryptionStats().key_changes);
  TEST_ASSERT_FALSE(c.setKey("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="));
  TEST_ASSERT_FALSE(c.setKey("short"));
  f.keys.works = false;
  TEST_ASSERT_FALSE(c.setKey("/////////////////////////////////////////w8="));
  TEST_ASSERT_FALSE(c.setKey(""));
  TEST_ASSERT_TRUE(f.server.hasKey());
  TEST_ASSERT_EQUAL_UINT32(2, f.server.encryptionStats().key_failures);
  f.keys.works = true;
  // Home Assistant clears it when the device is removed there.
  TEST_ASSERT_TRUE(c.setKey(""));
  TEST_ASSERT_FALSE(f.server.hasKey());
  TEST_ASSERT_FALSE(f.keys.have);
  // Open again, and a client that comes now is not swept out with the old.
  Peer peer;
  StreamSink* sink = nullptr;
  TEST_ASSERT_TRUE(f.plain(peer, sink));
  peer.len = 0;
  f.server.poll(10);
  f.server.poll(2000);
  TEST_ASSERT_EQUAL_UINT32(5, c.next());
  TEST_ASSERT_EQUAL(0, peer.len);
}

static void test_the_button_forgets_the_key() {
  Fixture f;
  f.begin(true);
  Client c;
  TEST_ASSERT_TRUE(c.connect(f.server, g_key));
  c.hello();
  TEST_ASSERT_TRUE(f.server.forgetKey());
  TEST_ASSERT_FALSE(f.server.hasKey());
  TEST_ASSERT_FALSE(f.keys.have);
  f.server.poll(0);
  f.server.poll(1000);
  TEST_ASSERT_EQUAL_UINT32(5, c.next());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_sha256);
  RUN_TEST(test_hmac);
  RUN_TEST(test_open_rejects_any_change);
  RUN_TEST(test_handshake_matches_the_python_library);
  RUN_TEST(test_a_wrong_key_costs_no_curve_arithmetic);
  RUN_TEST(test_key_text);
  RUN_TEST(test_log_keeps_the_newest_key);
  RUN_TEST(test_log_leaves_no_old_key_behind);
  RUN_TEST(test_log_survives_a_power_cut_anywhere);
  RUN_TEST(test_log_takes_over_a_sector_with_something_else_in_it);
  RUN_TEST(test_encrypted_session);
  RUN_TEST(test_wrong_key_is_told_so);
  RUN_TEST(test_no_random_numbers_no_connection);
  RUN_TEST(test_plaintext_only_without_a_key);
  RUN_TEST(test_altered_repeated_and_oversized_messages_end_the_session);
  RUN_TEST(test_a_refused_write_is_sealed_again_under_the_same_number);
  RUN_TEST(test_home_assistant_sets_the_key);
  RUN_TEST(test_a_key_is_never_taken_in_clear);
  RUN_TEST(test_change_and_clear);
  RUN_TEST(test_the_button_forgets_the_key);
  return UNITY_END();
}
