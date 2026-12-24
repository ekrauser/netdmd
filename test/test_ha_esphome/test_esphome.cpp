// The ESPHome native API server, fed bytes directly. The real client library
// is tools/ha/check_esphome.py's job; these tests cover what a well-behaved
// client never does (odd chunking, malformed frames, silence) and what needs
// a clock (frame rate, uptime, keepalive).
#include <unity.h>

#include <cstring>

#include "netdmd/ha/esphome/pb.h"
#include "netdmd/ha/esphome/server.h"

using namespace netdmd;
using namespace netdmd::ha;

namespace {

// Message ids used by the tests (aioesphomeapi api.proto, "option (id)").
enum : std::uint32_t {
  kHelloRequest = 1, kHelloResponse = 2, kAuthRequest = 3, kDisconnectRequest = 5,
  kDisconnectResponse = 6, kPingRequest = 7, kPingResponse = 8, kDeviceInfoRequest = 9,
  kDeviceInfoResponse = 10, kListEntitiesRequest = 11, kListBinarySensor = 12, kListLight = 15,
  kListSensor = 16, kListTextSensor = 18, kListDone = 19, kSubscribeStates = 20,
  kBinarySensorState = 21, kLightState = 24, kSensorState = 25, kTextSensorState = 27,
  kLightCommand = 32, kListServices = 41, kExecuteService = 42, kListSelect = 52,
  kSelectState = 53, kSelectCommand = 54, kListButton = 61, kButtonCommand = 62, kListText = 97,
  kTextState = 98, kTextCommand = 99, kCapabilitiesRequest = 149, kCapabilitiesResponse = 150,
};

class FakeDevice final : public Device {
 public:
  Status st;
  bool accept_messages = true;
  bool messages = true;      // canShowMessages()
  std::uint8_t screens = 3;  // idleScreenCount()
  int power_calls = 0, brightness_calls = 0, screen_calls = 0, message_calls = 0, restarts = 0;
  char text[kMaxMessageBytes + 1] = {0};
  std::size_t text_len = 0;
  Rgb colour = {0, 0, 0};
  std::uint16_t seconds = 0;
  // What was called first after reset(): 'b' brightness, 'p' power.
  char first = 0;

  void status(Status& out, std::uint32_t) override { out = st; }
  std::uint8_t idleScreenCount() const override { return screens; }
  const char* idleScreenName(std::uint8_t i) const override {
    static const char* const kNames[] = {"Clock", "Status", "Blank"};
    return i < screens ? kNames[i] : nullptr;
  }
  bool canShowMessages() const override { return messages; }
  void setPower(bool on) override {
    st.on = on;
    ++power_calls;
    if (first == 0) first = 'p';
  }
  void setBrightness(std::uint8_t level) override {
    st.brightness = level;
    ++brightness_calls;
    if (first == 0) first = 'b';
  }
  bool setIdleScreen(std::uint8_t i) override {
    if (i >= 3) return false;
    st.idle_screen = i;
    ++screen_calls;
    return true;
  }
  bool showMessage(const Message& m) override {
    ++message_calls;
    TEST_ASSERT_TRUE(m.len <= kMaxMessageBytes);
    if (m.len != 0) std::memcpy(text, m.text, m.len);
    text[m.len] = 0;
    text_len = m.len;
    colour = m.colour;
    seconds = m.seconds;
    return accept_messages;
  }
  void restart() override { ++restarts; }
};

// What the server wrote to one client.
class Peer final : public ByteWriter {
 public:
  std::uint8_t buf[16384];
  std::size_t len = 0;
  bool refuse = false;
  int writes = 0;
  bool write(const std::uint8_t* data, std::size_t n) override {
    if (refuse) return false;
    TEST_ASSERT_TRUE(len + n <= sizeof(buf));
    std::memcpy(buf + len, data, n);
    len += n;
    ++writes;
    return true;
  }
  void clear() { len = 0; }
};

struct Msg {
  std::uint32_t type;
  const std::uint8_t* data;
  std::size_t len;
};

// Splits a byte stream into frames. Fails the test on a malformed stream.
int parseFrames(const std::uint8_t* p, std::size_t n, Msg* out, int max) {
  int count = 0;
  std::size_t i = 0;
  while (i < n) {
    TEST_ASSERT_EQUAL_HEX8(0x00, p[i]);
    ++i;
    std::uint32_t v[2] = {0, 0};
    for (std::uint32_t& value : v) {
      for (int shift = 0;; shift += 7) {
        TEST_ASSERT_TRUE(i < n);
        const std::uint8_t b = p[i++];
        value |= static_cast<std::uint32_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) break;
      }
    }
    TEST_ASSERT_TRUE(i + v[0] <= n);
    TEST_ASSERT_TRUE(count < max);
    out[count++] = {v[1], p + i, v[0]};
    i += v[0];
  }
  return count;
}

Msg g_frames[64];
int frames(const Peer& peer) { return parseFrames(peer.buf, peer.len, g_frames, 64); }

const Msg* find(int count, std::uint32_t type, int nth = 0) {
  for (int i = 0; i < count; ++i) {
    if (g_frames[i].type == type && nth-- == 0) return &g_frames[i];
  }
  return nullptr;
}

// Reads one field out of a message.
bool field(const Msg& f, std::uint32_t number, pb::Reader& out) {
  pb::Reader r(f.data, f.len);
  while (r.next()) {
    if (r.field() == number) {
      out = r;
      return true;
    }
  }
  return false;
}
std::uint32_t keyOf(const Msg& f, std::uint32_t number) {
  pb::Reader r(nullptr, 0);
  return field(f, number, r) ? r.fixed32() : 0;
}
bool boolOf(const Msg& f, std::uint32_t number) {
  pb::Reader r(nullptr, 0);
  return field(f, number, r) && r.boolean();
}
float floatOf(const Msg& f, std::uint32_t number) {
  pb::Reader r(nullptr, 0);
  return field(f, number, r) ? r.float32() : 0.0f;
}
std::uint32_t uintOf(const Msg& f, std::uint32_t number) {
  pb::Reader r(nullptr, 0);
  return field(f, number, r) ? static_cast<std::uint32_t>(r.varint()) : 0;
}
bool stringIs(const Msg& f, std::uint32_t number, const char* want) {
  pb::Reader r(nullptr, 0);
  if (!field(f, number, r)) return want[0] == 0;
  return r.length() == std::strlen(want) && std::memcmp(r.bytes(), want, r.length()) == 0;
}

// The state message of one entity among the parsed frames, newest first.
const Msg* stateOf(int count, EsphomeServer::Entity e) {
  const std::uint32_t k = EsphomeServer::key(e);
  for (int i = count - 1; i >= 0; --i) {
    const std::uint32_t t = g_frames[i].type;
    const bool is_state = t == kBinarySensorState || t == kLightState || t == kSensorState ||
                          t == kTextSensorState || t == kSelectState || t == kTextState;
    if (is_state && keyOf(g_frames[i], 1) == k) return &g_frames[i];
  }
  return nullptr;
}

// A request under construction.
struct Request {
  std::uint8_t body[1400];
  pb::Writer w{body, sizeof(body)};
  std::uint8_t wire[1408];
  std::size_t wire_len = 0;
  // Frames the message into wire.
  void frame(std::uint32_t type) {
    TEST_ASSERT_TRUE(w.ok());
    std::size_t n = 0;
    wire[n++] = 0x00;
    n += pb::putVarint(wire + n, w.size());
    n += pb::putVarint(wire + n, type);
    std::memcpy(wire + n, body, w.size());
    wire_len = n + w.size();
  }
  bool feedTo(StreamSink* sink, std::uint32_t type, std::uint32_t now = 0) {
    frame(type);
    return sink->feed(wire, wire_len, now);
  }
  // Appends the framed message to out; returns its length.
  std::size_t copyTo(std::uint8_t* out, std::uint32_t type) {
    frame(type);
    std::memcpy(out, wire, wire_len);
    return wire_len;
  }
};

struct Fixture {
  Identity id;
  FakeDevice device;
  Peer peer;
  EsphomeServer server;
  StreamSink* sink = nullptr;

  explicit Fixture(const EsphomeServer::Config& cfg = EsphomeServer::Config{})
      : id(makeIdentity()), server(id, device, cfg) {
    device.st.ip[0] = 192;
    device.st.ip[1] = 168;
    device.st.ip[2] = 1;
    device.st.ip[3] = 50;
  }
  static Identity makeIdentity() {
    Identity i;
    i.name = "netdmd";
    i.friendly_name = "Dot matrix";
    const std::uint8_t mac[6] = {0xAC, 0xBC, 0x32, 0x89, 0x0E, 0xA9};
    std::memcpy(i.mac, mac, 6);
    i.version = "1.2.3";
    i.manufacturer = "netdmd";
    i.model = "128x32 DMD";
    return i;
  }
  void connect(std::uint32_t now = 0) {
    sink = server.accept(peer, now);
    TEST_ASSERT_NOT_NULL(sink);
  }
  bool send(std::uint32_t type, std::uint32_t now = 0) {
    Request r;
    return r.feedTo(sink, type, now);
  }
  bool send(Request& r, std::uint32_t type, std::uint32_t now = 0) {
    return r.feedTo(sink, type, now);
  }
  // Connected, greeted and subscribed, with the output so far thrown away.
  void ready(std::uint32_t now = 0) {
    connect(now);
    TEST_ASSERT_TRUE(send(kHelloRequest, now));
    TEST_ASSERT_TRUE(send(kSubscribeStates, now));
    peer.clear();
  }
};

}  // namespace

void setUp() {}
void tearDown() {}

// ---- handshake and description -----------------------------------------

static void test_hello() {
  Fixture f;
  f.connect();
  Request r;
  r.w.string(1, "Home Assistant 2026.12.3");
  r.w.uint32(2, 1);
  r.w.uint32(3, 21);
  TEST_ASSERT_TRUE(f.send(r, kHelloRequest));
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  const Msg& hello = g_frames[0];
  TEST_ASSERT_EQUAL_UINT32(kHelloResponse, hello.type);
  TEST_ASSERT_EQUAL_UINT32(1, uintOf(hello, 1));
  TEST_ASSERT_EQUAL_UINT32(14, uintOf(hello, 2));
  TEST_ASSERT_TRUE(stringIs(hello, 3, "netdmd 1.2.3"));
  TEST_ASSERT_TRUE(stringIs(hello, 4, "netdmd"));
  TEST_ASSERT_EQUAL(1, f.server.clients());
  TEST_ASSERT_FALSE(f.server.subscribed());
}

static void test_reported_api_version_is_configurable() {
  EsphomeServer::Config cfg;
  cfg.api_version_minor = 21;
  Fixture f(cfg);
  f.connect();
  f.send(kHelloRequest);
  frames(f.peer);
  TEST_ASSERT_EQUAL_UINT32(21, uintOf(g_frames[0], 2));
}

static void test_login_request_is_ignored() {
  // Home Assistant sends hello and an empty login in one packet and does not
  // wait for an answer to the login.
  Fixture f;
  f.connect();
  Request hello, login;
  std::uint8_t both[64];
  std::size_t n = hello.copyTo(both, kHelloRequest);
  n += login.copyTo(both + n, kAuthRequest);
  TEST_ASSERT_TRUE(f.sink->feed(both, n, 0));
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  TEST_ASSERT_EQUAL_UINT32(kHelloResponse, g_frames[0].type);
}

static void test_device_info() {
  Fixture f;
  f.connect();
  f.send(kHelloRequest);
  f.peer.clear();
  TEST_ASSERT_TRUE(f.send(kDeviceInfoRequest));
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  const Msg& info = g_frames[0];
  TEST_ASSERT_EQUAL_UINT32(kDeviceInfoResponse, info.type);
  TEST_ASSERT_FALSE(boolOf(info, 1));                       // uses_password
  TEST_ASSERT_TRUE(stringIs(info, 2, "netdmd"));            // name
  TEST_ASSERT_TRUE(stringIs(info, 3, "AC:BC:32:89:0E:A9")); // mac_address
  TEST_ASSERT_TRUE(stringIs(info, 4, "2026.12.2"));         // esphome_version
  TEST_ASSERT_TRUE(stringIs(info, 6, "128x32 DMD"));        // model
  TEST_ASSERT_TRUE(stringIs(info, 8, "netdmd.128x32 DMD")); // project_name
  TEST_ASSERT_TRUE(stringIs(info, 9, "1.2.3"));             // project_version
  TEST_ASSERT_TRUE(stringIs(info, 12, "netdmd"));           // manufacturer
  TEST_ASSERT_TRUE(stringIs(info, 13, "Dot matrix"));       // friendly_name
  TEST_ASSERT_FALSE(boolOf(info, 19));                      // api_encryption_supported
}

static void test_longest_identity_strings_fit_and_are_cut() {
  // One character more than the protocol allows in every string. The device
  // description must still go out: without it Home Assistant cannot add the
  // device at all.
  static char name[40], friendly[130], model[140], version[140], maker[30];
  std::memset(name, 'n', sizeof(name) - 1);
  std::memset(friendly, 'F', sizeof(friendly) - 1);
  std::memset(model, 'M', sizeof(model) - 1);
  std::memset(version, 'V', sizeof(version) - 1);
  std::memset(maker, 'K', sizeof(maker) - 1);
  Identity id = Fixture::makeIdentity();
  id.name = name;
  id.friendly_name = friendly;
  id.model = model;
  id.version = version;
  id.manufacturer = maker;
  FakeDevice device;
  Peer peer;
  EsphomeServer server(id, device);
  StreamSink* sink = server.accept(peer, 0);
  Request hello, info;
  TEST_ASSERT_TRUE(hello.feedTo(sink, kHelloRequest));
  TEST_ASSERT_TRUE(info.feedTo(sink, kDeviceInfoRequest));
  TEST_ASSERT_EQUAL(2, frames(peer));
  TEST_ASSERT_EQUAL_UINT32(kHelloResponse, g_frames[0].type);
  const Msg& d = g_frames[1];
  TEST_ASSERT_EQUAL_UINT32(kDeviceInfoResponse, d.type);
  TEST_ASSERT_TRUE(d.len <= EsphomeServer::kTxBytes);
  const std::uint32_t fields[] = {2, 6, 8, 9, 12, 13};
  const std::size_t lengths[] = {31, 127, 20 + 1 + 127, 127, 20, 120};
  for (int i = 0; i < 6; ++i) {
    pb::Reader r(nullptr, 0);
    TEST_ASSERT_TRUE(field(d, fields[i], r));
    TEST_ASSERT_EQUAL(lengths[i], r.length());
  }
}

// A display with as many idle screens, with names as long, as allowed.
class ManyScreens final : public Device {
 public:
  char names[kMaxIdleScreens + 4][40];
  ManyScreens() {
    for (int i = 0; i < kMaxIdleScreens + 4; ++i) {
      std::memset(names[i], 'a' + i, 39);
      names[i][39] = 0;
    }
  }
  void status(Status& out, std::uint32_t) override { out = Status{}; }
  std::uint8_t idleScreenCount() const override { return kMaxIdleScreens + 4; }
  const char* idleScreenName(std::uint8_t i) const override { return names[i]; }
  bool canShowMessages() const override { return true; }
  void setPower(bool) override {}
  void setBrightness(std::uint8_t) override {}
  bool setIdleScreen(std::uint8_t) override { return true; }
  bool showMessage(const Message&) override { return true; }
  void restart() override {}
};

static void test_longest_idle_screen_list_fits() {
  static ManyScreens device;
  const Identity id = Fixture::makeIdentity();
  Peer peer;
  EsphomeServer server(id, device);
  StreamSink* sink = server.accept(peer, 0);
  Request hello, list;
  hello.feedTo(sink, kHelloRequest);
  peer.clear();
  TEST_ASSERT_TRUE(list.feedTo(sink, kListEntitiesRequest));
  const int n = frames(peer);
  TEST_ASSERT_EQUAL(EsphomeServer::kEntityCount + 2, n);  // nothing was dropped
  const Msg* select = find(n, kListSelect);
  TEST_ASSERT_NOT_NULL(select);
  int options = 0;
  pb::Reader r(select->data, select->len);
  while (r.next()) {
    if (r.field() != 6) continue;
    TEST_ASSERT_EQUAL(32, r.length());  // cut to 32 characters
    ++options;
  }
  TEST_ASSERT_EQUAL(kMaxIdleScreens, options);  // and to 16 screens
}

static void buildAction(Request& r, const char* text, int red, int green, int blue, int seconds,
                        bool legacy_ints = false);

static void test_entities_follow_what_the_display_can_do() {
  // A firmware with no message renderer and no choice of idle screen: Home
  // Assistant is shown neither, instead of controls that do nothing.
  Fixture f;
  f.device.messages = false;
  f.device.screens = 0;
  f.connect();
  f.send(kHelloRequest);
  f.peer.clear();
  TEST_ASSERT_TRUE(f.send(kListEntitiesRequest));
  int n = frames(f.peer);
  TEST_ASSERT_EQUAL(EsphomeServer::kEntityCount - 2 + 1, n);  // eight entities and the end marker
  TEST_ASSERT_NULL(find(n, kListSelect));
  TEST_ASSERT_NULL(find(n, kListText));
  TEST_ASSERT_NULL(find(n, kListServices));
  TEST_ASSERT_NOT_NULL(find(n, kListLight));
  TEST_ASSERT_EQUAL_UINT32(kListDone, g_frames[n - 1].type);

  f.peer.clear();
  TEST_ASSERT_TRUE(f.send(kSubscribeStates));
  n = frames(f.peer);
  TEST_ASSERT_EQUAL(EsphomeServer::kEntityCount - 3, n);  // no button, select or text
  TEST_ASSERT_NULL(stateOf(n, EsphomeServer::kIdleScreen));
  TEST_ASSERT_NULL(stateOf(n, EsphomeServer::kMessage));

  // Commands for what was never listed do nothing and say nothing.
  f.peer.clear();
  Request text;
  text.w.fixed32(1, EsphomeServer::key(EsphomeServer::kMessage));
  text.w.string(2, "nobody draws this");
  TEST_ASSERT_TRUE(f.send(text, kTextCommand));
  Request action;
  buildAction(action, "nor this", 1, 2, 3, 4);
  TEST_ASSERT_TRUE(f.send(action, kExecuteService));
  Request select;
  select.w.fixed32(1, EsphomeServer::key(EsphomeServer::kIdleScreen));
  select.w.string(2, "Clock");
  TEST_ASSERT_TRUE(f.send(select, kSelectCommand));
  TEST_ASSERT_EQUAL(0, f.device.message_calls);
  TEST_ASSERT_EQUAL(0, f.device.screen_calls);
  TEST_ASSERT_EQUAL(0, f.peer.len);

  // One without the other.
  Fixture g;
  g.device.messages = false;
  g.connect();
  g.send(kHelloRequest);
  g.peer.clear();
  g.send(kListEntitiesRequest);
  n = frames(g.peer);
  TEST_ASSERT_NOT_NULL(find(n, kListSelect));
  TEST_ASSERT_NULL(find(n, kListText));
  TEST_ASSERT_NULL(find(n, kListServices));
}

static void test_capabilities_request_gets_an_empty_answer() {
  Fixture f;
  f.connect();
  f.send(kHelloRequest);
  f.peer.clear();
  TEST_ASSERT_TRUE(f.send(kCapabilitiesRequest));
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  TEST_ASSERT_EQUAL_UINT32(kCapabilitiesResponse, g_frames[0].type);
  TEST_ASSERT_EQUAL(0, g_frames[0].len);
}

static void test_list_entities() {
  Fixture f;
  f.connect();
  f.send(kHelloRequest);
  f.peer.clear();
  TEST_ASSERT_TRUE(f.send(kListEntitiesRequest));
  const int n = frames(f.peer);
  TEST_ASSERT_EQUAL(EsphomeServer::kEntityCount + 2, n);

  const std::uint32_t types[] = {kListLight, kListSelect, kListText, kListTextSensor,
                                 kListBinarySensor, kListSensor, kListSensor, kListTextSensor,
                                 kListTextSensor, kListButton, kListServices, kListDone};
  const char* const ids[] = {"display", "idle_screen", "message", "source", "pinball_active",
                             "frame_rate", "uptime", "ip_address", "firmware_version", "restart"};
  for (int i = 0; i < n; ++i) TEST_ASSERT_EQUAL_UINT32(types[i], g_frames[i].type);
  for (int i = 0; i < EsphomeServer::kEntityCount; ++i) {
    const auto e = static_cast<EsphomeServer::Entity>(i);
    TEST_ASSERT_TRUE(stringIs(g_frames[i], 1, ids[i]));
    TEST_ASSERT_EQUAL_HEX32(EsphomeServer::key(e), keyOf(g_frames[i], 2));
    for (int j = 0; j < i; ++j) {
      TEST_ASSERT_TRUE(EsphomeServer::key(e) != EsphomeServer::key(static_cast<EsphomeServer::Entity>(j)));
    }
  }
  // The light: brightness as its only colour mode, as a packed list.
  pb::Reader modes(nullptr, 0);
  TEST_ASSERT_TRUE(field(g_frames[0], 12, modes));
  TEST_ASSERT_EQUAL(1, modes.length());
  TEST_ASSERT_EQUAL_UINT8(3, modes.bytes()[0]);
  // The select: one option per idle screen, in order.
  pb::Reader r(g_frames[1].data, g_frames[1].len);
  const char* const want[] = {"Clock", "Status", "Blank"};
  int options = 0;
  while (r.next()) {
    if (r.field() != 6) continue;
    TEST_ASSERT_TRUE(options < 3);
    TEST_ASSERT_EQUAL(std::strlen(want[options]), r.length());
    TEST_ASSERT_EQUAL_MEMORY(want[options], r.bytes(), r.length());
    ++options;
  }
  TEST_ASSERT_EQUAL(3, options);
  // The text entity takes kMaxMessageChars characters.
  TEST_ASSERT_EQUAL_UINT32(kMaxMessageChars, uintOf(g_frames[2], 9));
  // Diagnostic and config categories.
  TEST_ASSERT_EQUAL_UINT32(2, uintOf(g_frames[5], 13));
  TEST_ASSERT_EQUAL_UINT32(1, uintOf(g_frames[9], 7));
  // The action: name, key, five arguments.
  const Msg& action = g_frames[10];
  TEST_ASSERT_TRUE(stringIs(action, 1, "show_message"));
  TEST_ASSERT_EQUAL_HEX32(EsphomeServer::showMessageKey(), keyOf(action, 2));
  pb::Reader a(action.data, action.len);
  const char* const args[] = {"text", "red", "green", "blue", "seconds"};
  const std::uint32_t arg_types[] = {3, 1, 1, 1, 1};
  int count = 0;
  while (a.next()) {
    if (a.field() != 3) continue;
    TEST_ASSERT_TRUE(count < 5);
    const Msg nested = {0, a.bytes(), a.length()};
    TEST_ASSERT_TRUE(stringIs(nested, 1, args[count]));
    TEST_ASSERT_EQUAL_UINT32(arg_types[count], uintOf(nested, 2));
    ++count;
  }
  TEST_ASSERT_EQUAL(5, count);
}

static void test_subscribe_sends_every_state() {
  Fixture f;
  f.device.st.brightness = 51;
  f.device.st.idle_screen = 1;
  f.connect();
  f.send(kHelloRequest);
  f.peer.clear();
  TEST_ASSERT_TRUE(f.send(kSubscribeStates));
  const int n = frames(f.peer);
  TEST_ASSERT_EQUAL(EsphomeServer::kEntityCount - 1, n);  // all but the button
  TEST_ASSERT_TRUE(f.server.subscribed());

  const Msg* light = stateOf(n, EsphomeServer::kDisplay);
  TEST_ASSERT_NOT_NULL(light);
  TEST_ASSERT_TRUE(boolOf(*light, 2));
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.2f, floatOf(*light, 3));
  TEST_ASSERT_EQUAL_UINT32(3, uintOf(*light, 11));
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kIdleScreen), 2, "Status"));
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kMessage), 2, ""));
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kSource), 2, "idle"));
  TEST_ASSERT_FALSE(boolOf(*stateOf(n, EsphomeServer::kPinballActive), 2));
  TEST_ASSERT_TRUE(boolOf(*stateOf(n, EsphomeServer::kFrameRate), 3));  // not known yet
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kIpAddress), 2, "192.168.1.50"));
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kVersion), 2, "1.2.3"));
  TEST_ASSERT_NULL(stateOf(n, EsphomeServer::kRestart));
}

static void test_no_address_is_reported_as_unknown() {
  Fixture f;
  std::memset(f.device.st.ip, 0, 4);
  f.connect();
  f.send(kHelloRequest);
  f.send(kSubscribeStates);
  const Msg* ip = stateOf(frames(f.peer), EsphomeServer::kIpAddress);
  TEST_ASSERT_NOT_NULL(ip);
  TEST_ASSERT_TRUE(boolOf(*ip, 3));  // missing_state
}

// ---- commands ----------------------------------------------------------

static void test_light_command() {
  Fixture f;
  f.ready();
  Request on;
  on.w.fixed32(1, EsphomeServer::key(EsphomeServer::kDisplay));
  on.w.boolean(2, true);
  on.w.boolean(3, true);
  on.w.boolean(4, true);
  on.w.float32(5, 0.5f);
  on.w.boolean(14, true);  // has_transition_length: accepted and ignored
  on.w.uint32(15, 2000);
  f.device.first = 0;
  TEST_ASSERT_TRUE(f.send(on, kLightCommand));
  TEST_ASSERT_EQUAL_UINT8(128, f.device.st.brightness);
  TEST_ASSERT_TRUE(f.device.st.on);
  TEST_ASSERT_EQUAL_CHAR('b', f.device.first);  // level before power
  const Msg* light = stateOf(frames(f.peer), EsphomeServer::kDisplay);
  TEST_ASSERT_NOT_NULL(light);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 128.0f / 255.0f, floatOf(*light, 3));

  // Off: only has_state is set; state false is left out on the wire.
  f.peer.clear();
  Request off;
  off.w.fixed32(1, EsphomeServer::key(EsphomeServer::kDisplay));
  off.w.boolean(2, true);
  TEST_ASSERT_TRUE(f.send(off, kLightCommand));
  TEST_ASSERT_FALSE(f.device.st.on);
  TEST_ASSERT_EQUAL_UINT8(128, f.device.st.brightness);
  light = stateOf(frames(f.peer), EsphomeServer::kDisplay);
  TEST_ASSERT_NOT_NULL(light);
  TEST_ASSERT_FALSE(boolOf(*light, 2));
}

static void test_light_brightness_is_clamped() {
  Fixture f;
  f.ready();
  const float values[] = {0.0f, 0.001f, 1.0f, 7.5f, -3.0f};
  const std::uint8_t want[] = {1, 1, 255, 255, 1};
  for (int i = 0; i < 5; ++i) {
    Request r;
    r.w.fixed32(1, EsphomeServer::key(EsphomeServer::kDisplay));
    r.w.boolean(4, true);
    r.w.fixed32(5, 0);  // placeholder so the float is always present
    std::memcpy(r.body + r.w.size() - 4, &values[i], 4);
    TEST_ASSERT_TRUE(f.send(r, kLightCommand));
    TEST_ASSERT_EQUAL_UINT8(want[i], f.device.st.brightness);
  }
  TEST_ASSERT_EQUAL(0, f.device.power_calls);  // brightness alone never switches
}

static void test_command_for_another_key_is_ignored() {
  Fixture f;
  f.ready();
  Request r;
  r.w.fixed32(1, 0x12345678);
  r.w.boolean(2, true);
  TEST_ASSERT_TRUE(f.send(r, kLightCommand));
  Request b;
  b.w.fixed32(1, EsphomeServer::key(EsphomeServer::kDisplay));  // a light key on a button
  TEST_ASSERT_TRUE(f.send(b, kButtonCommand));
  TEST_ASSERT_EQUAL(0, f.device.power_calls);
  TEST_ASSERT_EQUAL(0, f.device.restarts);
}

static void test_select_command() {
  Fixture f;
  f.ready();
  Request r;
  r.w.fixed32(1, EsphomeServer::key(EsphomeServer::kIdleScreen));
  r.w.string(2, "Blank");
  TEST_ASSERT_TRUE(f.send(r, kSelectCommand));
  TEST_ASSERT_EQUAL_UINT8(2, f.device.st.idle_screen);
  TEST_ASSERT_TRUE(stringIs(*stateOf(frames(f.peer), EsphomeServer::kIdleScreen), 2, "Blank"));

  Request bad;
  bad.w.fixed32(1, EsphomeServer::key(EsphomeServer::kIdleScreen));
  bad.w.string(2, "Blan");  // a prefix is not a match
  TEST_ASSERT_TRUE(f.send(bad, kSelectCommand));
  TEST_ASSERT_EQUAL(1, f.device.screen_calls);
}

static void test_text_command_uses_the_default_colour() {
  EsphomeServer::Config cfg;
  cfg.message_colour = {10, 20, 30};
  cfg.message_seconds = 7;
  Fixture f(cfg);
  f.ready();
  Request r;
  r.w.fixed32(1, EsphomeServer::key(EsphomeServer::kMessage));
  r.w.string(2, "Door open");
  TEST_ASSERT_TRUE(f.send(r, kTextCommand));
  TEST_ASSERT_EQUAL_STRING("Door open", f.device.text);
  TEST_ASSERT_EQUAL_UINT8(10, f.device.colour.r);
  TEST_ASSERT_EQUAL_UINT8(20, f.device.colour.g);
  TEST_ASSERT_EQUAL_UINT8(30, f.device.colour.b);
  TEST_ASSERT_EQUAL_UINT16(7, f.device.seconds);
  TEST_ASSERT_TRUE(stringIs(*stateOf(frames(f.peer), EsphomeServer::kMessage), 2, "Door open"));
}

// Builds a show_message call. Zero and empty values are sent the way the
// client sends them: as an empty nested message.
static void buildAction(Request& r, const char* text, int red, int green, int blue, int seconds,
                        bool legacy_ints) {
  r.w.fixed32(1, EsphomeServer::showMessageKey());
  // The text argument can be longer than Writer's nested messages allow, so
  // it is built on the side and added as bytes.
  static std::uint8_t arg[1200];
  pb::Writer a(arg, sizeof(arg));
  a.string(4, text);
  std::size_t m = 0;
  if (a.size() != 0) {
    r.w.bytes(2, arg, a.size());
  } else {
    m = r.w.begin(2);
    r.w.end(m);
  }
  const int ints[] = {red, green, blue, seconds};
  for (const int v : ints) {
    m = r.w.begin(2);
    if (legacy_ints) r.w.uint32(2, static_cast<std::uint32_t>(v));
    else r.w.sint32(5, v);
    r.w.end(m);
  }
}

static void test_action_show_message() {
  Fixture f;
  f.ready();
  Request r;
  buildAction(r, "Laundry done", 0, 255, 64, 20);
  TEST_ASSERT_TRUE(f.send(r, kExecuteService));
  TEST_ASSERT_EQUAL(1, f.device.message_calls);
  TEST_ASSERT_EQUAL_STRING("Laundry done", f.device.text);
  TEST_ASSERT_EQUAL_UINT8(0, f.device.colour.r);
  TEST_ASSERT_EQUAL_UINT8(255, f.device.colour.g);
  TEST_ASSERT_EQUAL_UINT8(64, f.device.colour.b);
  TEST_ASSERT_EQUAL_UINT16(20, f.device.seconds);
  TEST_ASSERT_TRUE(stringIs(*stateOf(frames(f.peer), EsphomeServer::kMessage), 2, "Laundry done"));
}

static void test_action_clamps_and_accepts_legacy_ints() {
  Fixture f;
  f.ready();
  Request r;
  buildAction(r, "x", 999, -5, 255, -1);
  TEST_ASSERT_TRUE(f.send(r, kExecuteService));
  TEST_ASSERT_EQUAL_UINT8(255, f.device.colour.r);
  TEST_ASSERT_EQUAL_UINT8(0, f.device.colour.g);
  TEST_ASSERT_EQUAL_UINT8(255, f.device.colour.b);
  TEST_ASSERT_EQUAL_UINT16(0, f.device.seconds);

  Request old;
  buildAction(old, "y", 1, 2, 3, 70000, true);
  TEST_ASSERT_TRUE(f.send(old, kExecuteService));
  TEST_ASSERT_EQUAL_UINT8(1, f.device.colour.r);
  TEST_ASSERT_EQUAL_UINT8(3, f.device.colour.b);
  TEST_ASSERT_EQUAL_UINT16(65535, f.device.seconds);
}

static void test_action_with_wrong_arguments_is_ignored() {
  Fixture f;
  f.ready();
  Request few;
  few.w.fixed32(1, EsphomeServer::showMessageKey());
  std::size_t m = few.w.begin(2);
  few.w.string(4, "only text");
  few.w.end(m);
  TEST_ASSERT_TRUE(f.send(few, kExecuteService));

  Request many;
  buildAction(many, "six", 1, 2, 3, 4);
  m = many.w.begin(2);
  many.w.sint32(5, 9);
  many.w.end(m);
  TEST_ASSERT_TRUE(f.send(many, kExecuteService));

  Request other;
  buildAction(other, "other action", 1, 2, 3, 4);
  other.body[1] ^= 0xFF;  // a different key
  TEST_ASSERT_TRUE(f.send(other, kExecuteService));
  TEST_ASSERT_EQUAL(0, f.device.message_calls);
}

static void test_long_message_is_cut_on_a_character_boundary() {
  Fixture f;
  f.ready();
  // 130 times U+1F3B3 (4 bytes): 520 bytes, the limit is 480.
  static char text[521];
  for (int i = 0; i < 130; ++i) std::memcpy(text + 4 * i, "\xF0\x9F\x8E\xB3", 4);
  text[520] = 0;
  Request r;
  buildAction(r, text, 1, 2, 3, 4);
  TEST_ASSERT_TRUE(f.send(r, kExecuteService));
  TEST_ASSERT_EQUAL(480, f.device.text_len);

  // 2-byte characters with one byte in front: the limit falls inside one.
  static char odd[600];
  odd[0] = 'a';
  for (int i = 0; i < 250; ++i) std::memcpy(odd + 1 + 2 * i, "\xC3\xA9", 2);
  odd[501] = 0;
  Request r2;
  buildAction(r2, odd, 1, 2, 3, 4);
  TEST_ASSERT_TRUE(f.send(r2, kExecuteService));
  TEST_ASSERT_EQUAL(479, f.device.text_len);
  TEST_ASSERT_EQUAL_HEX8(0xA9, static_cast<std::uint8_t>(f.device.text[478]));
}

static void test_refused_message_keeps_the_old_state() {
  Fixture f;
  f.ready();
  Request a;
  a.w.fixed32(1, EsphomeServer::key(EsphomeServer::kMessage));
  a.w.string(2, "first");
  f.send(a, kTextCommand);
  f.peer.clear();
  f.device.accept_messages = false;
  Request b;
  b.w.fixed32(1, EsphomeServer::key(EsphomeServer::kMessage));
  b.w.string(2, "second");
  TEST_ASSERT_TRUE(f.send(b, kTextCommand));
  const Msg* text = stateOf(frames(f.peer), EsphomeServer::kMessage);
  TEST_ASSERT_NOT_NULL(text);  // sent again, to correct Home Assistant
  TEST_ASSERT_TRUE(stringIs(*text, 2, "first"));
}

static void test_restart_button() {
  Fixture f;
  f.ready();
  Request r;
  r.w.fixed32(1, EsphomeServer::key(EsphomeServer::kRestart));
  TEST_ASSERT_TRUE(f.send(r, kButtonCommand));
  TEST_ASSERT_EQUAL(1, f.device.restarts);
  TEST_ASSERT_EQUAL(0, f.peer.len);  // a button has no state
}

// ---- framing -----------------------------------------------------------

// A whole session: hello, device info, list, subscribe, a light command and
// a show_message call.
static std::size_t buildSession(std::uint8_t* out) {
  std::size_t n = 0;
  const std::uint32_t simple[] = {kHelloRequest, kAuthRequest, kDeviceInfoRequest,
                                  kListEntitiesRequest, kSubscribeStates, kPingRequest};
  for (const std::uint32_t t : simple) {
    Request r;
    n += r.copyTo(out + n, t);
  }
  Request light;
  light.w.fixed32(1, EsphomeServer::key(EsphomeServer::kDisplay));
  light.w.boolean(4, true);
  light.w.float32(5, 0.25f);
  n += light.copyTo(out + n, kLightCommand);
  Request action;
  buildAction(action, "chunked", 9, 8, 7, 6);
  n += action.copyTo(out + n, kExecuteService);
  return n;
}

static void test_any_chunking_gives_the_same_output() {
  static std::uint8_t session[1024];
  const std::size_t n = buildSession(session);

  static Fixture whole;
  whole.connect();
  TEST_ASSERT_TRUE(whole.sink->feed(session, n, 0));
  TEST_ASSERT_EQUAL_STRING("chunked", whole.device.text);

  const std::size_t chunks[] = {1, 2, 3, 7, 64};
  for (const std::size_t chunk : chunks) {
    Fixture f;
    f.connect();
    for (std::size_t i = 0; i < n; i += chunk) {
      const std::size_t len = (n - i < chunk) ? n - i : chunk;
      TEST_ASSERT_TRUE(f.sink->feed(session + i, len, 0));
    }
    TEST_ASSERT_EQUAL(whole.peer.len, f.peer.len);
    TEST_ASSERT_EQUAL_MEMORY(whole.peer.buf, f.peer.buf, f.peer.len);
    TEST_ASSERT_EQUAL_STRING("chunked", f.device.text);
    TEST_ASSERT_EQUAL_UINT8(64, f.device.st.brightness);
  }
}

static void test_unknown_message_is_ignored() {
  Fixture f;
  f.ready();
  Request r;
  r.w.string(1, "from the future");
  TEST_ASSERT_TRUE(f.send(r, 9999));  // a two-byte type
  TEST_ASSERT_EQUAL(0, f.peer.len);
  TEST_ASSERT_TRUE(f.send(kPingRequest));
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  TEST_ASSERT_EQUAL_UINT32(kPingResponse, g_frames[0].type);
}

static void test_oversized_frame_is_skipped() {
  Fixture f;
  f.ready();
  // A text command four times the receive buffer, then a ping.
  static std::uint8_t big[4096];
  std::size_t n = 0;
  const std::size_t payload = EsphomeServer::kRxBytes * 4;
  big[n++] = 0x00;
  n += pb::putVarint(big + n, payload);
  n += pb::putVarint(big + n, kTextCommand);
  std::memset(big + n, 'z', payload);
  n += payload;
  Request ping;
  n += ping.copyTo(big + n, kPingRequest);
  for (std::size_t i = 0; i < n; i += 100) {
    TEST_ASSERT_TRUE(f.sink->feed(big + i, (n - i < 100) ? n - i : 100, 0));
  }
  TEST_ASSERT_EQUAL(0, f.device.message_calls);
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  TEST_ASSERT_EQUAL_UINT32(kPingResponse, g_frames[0].type);
}

static void test_largest_accepted_frame() {
  Fixture f;
  f.ready();
  // A payload of exactly kRxBytes is taken.
  static std::uint8_t wire[EsphomeServer::kRxBytes + 16];
  std::size_t n = 0;
  wire[n++] = 0x00;
  n += pb::putVarint(wire + n, EsphomeServer::kRxBytes);
  n += pb::putVarint(wire + n, kTextCommand);
  pb::Writer w(wire + n, EsphomeServer::kRxBytes);
  w.fixed32(1, EsphomeServer::key(EsphomeServer::kMessage));
  static char text[EsphomeServer::kRxBytes];
  const std::size_t text_len = EsphomeServer::kRxBytes - 5 - 3;  // key, then tag and 2-byte length
  std::memset(text, 'q', text_len);
  w.bytes(2, text, text_len);
  TEST_ASSERT_TRUE(w.ok());
  TEST_ASSERT_EQUAL(EsphomeServer::kRxBytes, w.size());
  TEST_ASSERT_TRUE(f.sink->feed(wire, n + w.size(), 0));
  TEST_ASSERT_EQUAL(1, f.device.message_calls);
  TEST_ASSERT_EQUAL(kMaxMessageBytes, f.device.text_len);
  // And it comes back whole as state: the send buffer holds it.
  const Msg* text_state = stateOf(frames(f.peer), EsphomeServer::kMessage);
  TEST_ASSERT_NOT_NULL(text_state);
  pb::Reader r(nullptr, 0);
  TEST_ASSERT_TRUE(field(*text_state, 2, r));
  TEST_ASSERT_EQUAL(kMaxMessageBytes, r.length());
}

static void test_malformed_command_is_ignored() {
  Fixture f;
  f.ready();
  // A light command whose last field is cut short.
  const std::uint8_t bad[] = {0x00, 0x07, kLightCommand, 0x0d, 1, 2, 3, 4, 0x10, 0x96};
  TEST_ASSERT_TRUE(f.sink->feed(bad, sizeof(bad), 0));
  TEST_ASSERT_EQUAL(0, f.device.power_calls);
  TEST_ASSERT_TRUE(f.send(kPingRequest));  // still in step
  TEST_ASSERT_EQUAL_UINT32(kPingResponse, g_frames[frames(f.peer) - 1].type);
}

static void test_protocol_errors_close_the_connection() {
  {
    Fixture f;  // not the zero byte
    f.connect();
    const std::uint8_t b[] = {0x47, 0x45, 0x54};  // "GET"
    TEST_ASSERT_FALSE(f.sink->feed(b, sizeof(b), 0));
    TEST_ASSERT_EQUAL(0, f.peer.len);
  }
  {
    Fixture f;  // a length that never ends
    f.connect();
    const std::uint8_t b[] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
    TEST_ASSERT_FALSE(f.sink->feed(b, sizeof(b), 0));
  }
  {
    Fixture f;  // a request before the hello
    f.connect();
    TEST_ASSERT_FALSE(f.send(kDeviceInfoRequest));
    TEST_ASSERT_EQUAL(0, f.peer.len);
  }
  {
    Fixture f;  // garbage in the middle of a session
    f.ready();
    const std::uint8_t b[] = {0x05};
    TEST_ASSERT_FALSE(f.sink->feed(b, sizeof(b), 0));
  }
}

static void test_encrypted_client_is_told_plaintext() {
  Fixture f;
  f.connect();
  // The first frame of a Noise client starts with 0x01.
  const std::uint8_t noise[] = {0x01, 0x00, 0x00};
  TEST_ASSERT_FALSE(f.sink->feed(noise, sizeof(noise), 0));
  // Three bytes in plaintext framing: the client reads them as "this device
  // does not encrypt".
  TEST_ASSERT_EQUAL(3, f.peer.len);
  TEST_ASSERT_EQUAL_HEX8(0x00, f.peer.buf[0]);
}

static void test_ping_before_hello_and_disconnect() {
  Fixture f;
  f.connect();
  TEST_ASSERT_TRUE(f.send(kPingRequest));
  TEST_ASSERT_EQUAL_UINT32(kPingResponse, g_frames[frames(f.peer) - 1].type);
  f.peer.clear();
  TEST_ASSERT_FALSE(f.send(kDisconnectRequest));  // false asks the transport to close
  TEST_ASSERT_EQUAL(1, frames(f.peer));
  TEST_ASSERT_EQUAL_UINT32(kDisconnectResponse, g_frames[0].type);
}

// ---- back-pressure, connections, time ----------------------------------

static void test_nothing_is_lost_when_the_transport_is_full() {
  static Fixture reference;
  reference.connect();
  reference.send(kHelloRequest);
  reference.send(kDeviceInfoRequest);
  reference.send(kListEntitiesRequest);
  reference.send(kSubscribeStates);

  Fixture f;
  f.connect();
  f.peer.refuse = true;
  TEST_ASSERT_TRUE(f.send(kHelloRequest));
  TEST_ASSERT_TRUE(f.send(kDeviceInfoRequest));
  TEST_ASSERT_TRUE(f.send(kListEntitiesRequest));
  TEST_ASSERT_TRUE(f.send(kSubscribeStates));
  f.server.poll(10);
  TEST_ASSERT_EQUAL(0, f.peer.len);
  f.peer.refuse = false;
  f.server.poll(20);
  TEST_ASSERT_EQUAL(reference.peer.len, f.peer.len);
  TEST_ASSERT_EQUAL_MEMORY(reference.peer.buf, f.peer.buf, f.peer.len);
}

static void test_every_message_is_one_write() {
  // The transport takes a message whole or not at all, so a message must
  // never be split over two writes.
  Fixture f;
  f.connect();
  f.send(kHelloRequest);
  f.send(kDeviceInfoRequest);
  f.send(kListEntitiesRequest);
  f.send(kSubscribeStates);
  TEST_ASSERT_EQUAL(frames(f.peer), f.peer.writes);
}

static void test_connection_pool() {
  Fixture f;
  Peer peers[EsphomeServer::kMaxConnections + 1];
  StreamSink* sinks[EsphomeServer::kMaxConnections];
  for (int i = 0; i < EsphomeServer::kMaxConnections; ++i) {
    sinks[i] = f.server.accept(peers[i], 0);
    TEST_ASSERT_NOT_NULL(sinks[i]);
  }
  TEST_ASSERT_NULL(f.server.accept(peers[EsphomeServer::kMaxConnections], 0));
  sinks[1]->closed(0);
  StreamSink* again = f.server.accept(peers[EsphomeServer::kMaxConnections], 0);
  TEST_ASSERT_EQUAL_PTR(sinks[1], again);
  // The reused slot starts clean: a request before the hello is an error.
  Request r;
  TEST_ASSERT_FALSE(r.feedTo(again, kDeviceInfoRequest));
}

static void test_state_changes_reach_every_subscriber() {
  Fixture f;
  f.ready();
  Peer second;
  StreamSink* s2 = f.server.accept(second, 0);
  Request hello, sub;
  hello.feedTo(s2, kHelloRequest);
  sub.feedTo(s2, kSubscribeStates);
  second.clear();
  // A third client that never subscribed gets nothing.
  Peer third;
  StreamSink* s3 = f.server.accept(third, 0);
  Request hello3;
  hello3.feedTo(s3, kHelloRequest);
  third.clear();

  f.device.st.source = Source::Pinball;
  f.server.poll(300);
  const Peer* subscribers[] = {&f.peer, &second};
  for (const Peer* p : subscribers) {
    const int n = frames(*p);
    TEST_ASSERT_EQUAL(2, n);
    TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kSource), 2, "pinball"));
    TEST_ASSERT_TRUE(boolOf(*stateOf(n, EsphomeServer::kPinballActive), 2));
  }
  TEST_ASSERT_EQUAL(0, third.len);
}

static void test_source_sensor_values() {
  Fixture f;
  f.ready();
  std::uint32_t now = 0;
  f.device.st.source = Source::Stream;
  f.server.poll(now += 300);
  int n = frames(f.peer);
  TEST_ASSERT_EQUAL(1, n);  // stream is not pinball: the binary sensor stays quiet
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kSource), 2, "stream"));

  f.peer.clear();
  f.device.st.source = Source::Pinball;
  f.device.st.blank = true;  // pinball slot last shown, but nothing is live
  f.server.poll(now += 300);
  n = frames(f.peer);
  TEST_ASSERT_TRUE(stringIs(*stateOf(n, EsphomeServer::kSource), 2, "none"));
  TEST_ASSERT_NULL(stateOf(n, EsphomeServer::kPinballActive));
}

static void test_unchanged_state_is_not_sent_again() {
  Fixture f;
  f.ready();
  for (std::uint32_t t = 0; t < 50000; t += 100) f.server.poll(t);
  // 50 s: frame rate becomes known once (0 fps); uptime is due at 60 s.
  const int n = frames(f.peer);
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_NOT_NULL(stateOf(n, EsphomeServer::kFrameRate));
}

static void test_frame_rate() {
  EsphomeServer::Config cfg;
  cfg.fps_window_ms = 1000;
  cfg.uptime_interval_ms = 0;  // off, to keep the output to frame rate
  cfg.keepalive_ms = 0x7FFFFFFF;
  Fixture f(cfg);
  f.ready();
  std::uint32_t now = 0;
  // 30 frames a second for 3 s.
  for (int i = 0; i < 30; ++i) {
    now += 100;
    f.device.st.frames_shown += 3;
    f.server.poll(now);
  }
  int n = frames(f.peer);
  TEST_ASSERT_EQUAL(1, n);  // 30 fps, said once
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 30.0f, floatOf(*stateOf(n, EsphomeServer::kFrameRate), 2));

  // One frame more in one window: a wobble of less than one frame per
  // second, not worth a row in the recorder.
  f.peer.clear();
  for (int i = 0; i < 20; ++i) {
    now += 100;
    f.device.st.frames_shown += 3;
    if (i == 5) ++f.device.st.frames_shown;
    f.server.poll(now);
  }
  TEST_ASSERT_EQUAL(0, f.peer.len);

  // The stream stops: the rate falls and ends at zero, which is always
  // reported however small the last step was.
  for (int i = 0; i < 40; ++i) f.server.poll(now += 100);
  n = frames(f.peer);
  TEST_ASSERT_TRUE(n >= 1);
  const Msg* fps = stateOf(n, EsphomeServer::kFrameRate);
  TEST_ASSERT_NOT_NULL(fps);
  TEST_ASSERT_FALSE(boolOf(*fps, 3));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, floatOf(*fps, 2));
  // And zero is not repeated.
  f.peer.clear();
  for (int i = 0; i < 40; ++i) f.server.poll(now += 100);
  TEST_ASSERT_EQUAL(0, f.peer.len);
}

static void test_frame_rate_survives_counter_and_clock_wrap() {
  EsphomeServer::Config cfg;
  cfg.fps_window_ms = 1000;
  cfg.uptime_interval_ms = 0;
  cfg.keepalive_ms = 0x7FFFFFFF;
  Fixture f(cfg);
  std::uint32_t now = 0xFFFFFC00u;  // about a second before the clock wraps
  f.device.st.frames_shown = 0xFFFFFFF0u;
  f.ready(now);
  for (int i = 0; i < 20; ++i) {
    now += 100;
    f.device.st.frames_shown += 6;
    f.server.poll(now);
  }
  const int n = frames(f.peer);
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 60.0f, floatOf(*stateOf(n, EsphomeServer::kFrameRate), 2));
}

static void test_uptime() {
  EsphomeServer::Config cfg;
  cfg.fps_window_ms = 0x7FFFFFFF;
  cfg.keepalive_ms = 0x7FFFFFFF;
  Fixture f(cfg);
  std::uint32_t now = 0xFFFF0000u;  // the clock wraps during the test
  f.server.poll(now);
  f.ready(now);
  for (int i = 0; i < 1500; ++i) f.server.poll(now += 100);  // 150 s
  const int n = frames(f.peer);
  TEST_ASSERT_EQUAL(2, n);  // at 60 s and at 120 s
  TEST_ASSERT_FLOAT_WITHIN(0.5f, 60.0f, floatOf(g_frames[0], 2));
  TEST_ASSERT_FLOAT_WITHIN(0.5f, 120.0f, floatOf(g_frames[1], 2));
}

static void test_keepalive() {
  Fixture f;  // 60 s
  f.ready(1000);
  f.server.poll(1000);
  f.peer.clear();
  f.server.poll(60999);
  TEST_ASSERT_NULL(find(frames(f.peer), kPingRequest));
  f.server.poll(61000);
  f.server.poll(62000);
  TEST_ASSERT_NOT_NULL(find(frames(f.peer), kPingRequest));
  TEST_ASSERT_NULL(find(frames(f.peer), kPingRequest, 1));  // one ping, not one per poll

  // The client answers: alive again, and the cycle starts over.
  TEST_ASSERT_TRUE(f.send(kPingResponse, 62500));
  f.peer.clear();
  f.server.poll(122499);
  TEST_ASSERT_NULL(find(frames(f.peer), kPingRequest));
  f.server.poll(122500);
  TEST_ASSERT_NOT_NULL(find(frames(f.peer), kPingRequest));
  TEST_ASSERT_EQUAL(1, f.server.clients());

  // No answer for half an interval more: given up on.
  f.peer.clear();
  f.device.st.source = Source::Pinball;
  f.server.poll(152500);
  f.server.poll(160000);
  TEST_ASSERT_EQUAL(0, f.server.clients());
  TEST_ASSERT_FALSE(f.server.subscribed());
  TEST_ASSERT_EQUAL(0, f.peer.len);  // nothing more is sent to it
  // Its slot is still the transport's until closed(); speaking again closes.
  TEST_ASSERT_FALSE(f.send(kPingRequest, 160001));
  f.sink->closed(160002);
  Peer fresh;
  TEST_ASSERT_EQUAL_PTR(f.sink, f.server.accept(fresh, 160003));
}

static void test_keepalive_can_be_switched_off() {
  EsphomeServer::Config cfg;
  cfg.keepalive_ms = 0;
  cfg.uptime_interval_ms = 0;
  Fixture f(cfg);
  f.ready();
  for (std::uint32_t t = 0; t < 600000; t += 1000) f.server.poll(t);  // ten silent minutes
  TEST_ASSERT_EQUAL(1, f.server.clients());
  TEST_ASSERT_NULL(find(frames(f.peer), kPingRequest));
  f.peer.clear();
  f.device.st.idle_screen = 2;
  f.server.poll(600300);
  TEST_ASSERT_NOT_NULL(stateOf(frames(f.peer), EsphomeServer::kIdleScreen));  // still served
}

static void test_command_state_goes_out_at_once() {
  // Home Assistant waits for the state after a command; it must not have to
  // wait for the next status poll.
  Fixture f;
  f.ready();
  f.server.poll(0);
  Request r;
  r.w.fixed32(1, EsphomeServer::key(EsphomeServer::kDisplay));
  r.w.boolean(2, true);
  TEST_ASSERT_TRUE(f.send(r, kLightCommand, 1));  // 1 ms later, no poll in between
  TEST_ASSERT_NOT_NULL(stateOf(frames(f.peer), EsphomeServer::kDisplay));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_hello);
  RUN_TEST(test_reported_api_version_is_configurable);
  RUN_TEST(test_login_request_is_ignored);
  RUN_TEST(test_device_info);
  RUN_TEST(test_longest_identity_strings_fit_and_are_cut);
  RUN_TEST(test_longest_idle_screen_list_fits);
  RUN_TEST(test_entities_follow_what_the_display_can_do);
  RUN_TEST(test_capabilities_request_gets_an_empty_answer);
  RUN_TEST(test_list_entities);
  RUN_TEST(test_subscribe_sends_every_state);
  RUN_TEST(test_no_address_is_reported_as_unknown);
  RUN_TEST(test_light_command);
  RUN_TEST(test_light_brightness_is_clamped);
  RUN_TEST(test_command_for_another_key_is_ignored);
  RUN_TEST(test_select_command);
  RUN_TEST(test_text_command_uses_the_default_colour);
  RUN_TEST(test_action_show_message);
  RUN_TEST(test_action_clamps_and_accepts_legacy_ints);
  RUN_TEST(test_action_with_wrong_arguments_is_ignored);
  RUN_TEST(test_long_message_is_cut_on_a_character_boundary);
  RUN_TEST(test_refused_message_keeps_the_old_state);
  RUN_TEST(test_restart_button);
  RUN_TEST(test_any_chunking_gives_the_same_output);
  RUN_TEST(test_unknown_message_is_ignored);
  RUN_TEST(test_oversized_frame_is_skipped);
  RUN_TEST(test_largest_accepted_frame);
  RUN_TEST(test_malformed_command_is_ignored);
  RUN_TEST(test_protocol_errors_close_the_connection);
  RUN_TEST(test_encrypted_client_is_told_plaintext);
  RUN_TEST(test_ping_before_hello_and_disconnect);
  RUN_TEST(test_nothing_is_lost_when_the_transport_is_full);
  RUN_TEST(test_every_message_is_one_write);
  RUN_TEST(test_connection_pool);
  RUN_TEST(test_state_changes_reach_every_subscriber);
  RUN_TEST(test_source_sensor_values);
  RUN_TEST(test_unchanged_state_is_not_sent_again);
  RUN_TEST(test_frame_rate);
  RUN_TEST(test_frame_rate_survives_counter_and_clock_wrap);
  RUN_TEST(test_uptime);
  RUN_TEST(test_keepalive);
  RUN_TEST(test_keepalive_can_be_switched_off);
  RUN_TEST(test_command_state_goes_out_at_once);
  return UNITY_END();
}
