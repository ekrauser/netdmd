// Server side of the ESPHome native API, plaintext and encrypted transport.
//
// Sources, all MIT: aioesphomeapi v46.35.1, aioesphomeapi/api.proto (message
// ids and field numbers; the frame layout is described at lines 89 to 95)
// and aioesphomeapi/_frame_helper/plain_text.py and noise.py (how the client
// frames and bounds what it sends). docs/home-assistant.md lists what was
// read.
#include "netdmd/ha/esphome/server.h"

#include <cstring>

#include "monocypher.h"
#include "netdmd/ha/esphome/pb.h"

namespace netdmd {
namespace ha {

namespace {

// Message ids, api.proto "option (id)".
enum Msg : std::uint32_t {
  kHelloRequest = 1,
  kHelloResponse = 2,
  kDisconnectRequest = 5,
  kDisconnectResponse = 6,
  kPingRequest = 7,
  kPingResponse = 8,
  kDeviceInfoRequest = 9,
  kDeviceInfoResponse = 10,
  kListEntitiesRequest = 11,
  kListEntitiesBinarySensorResponse = 12,
  kListEntitiesLightResponse = 15,
  kListEntitiesSensorResponse = 16,
  kListEntitiesTextSensorResponse = 18,
  kListEntitiesDoneResponse = 19,
  kSubscribeStatesRequest = 20,
  kBinarySensorStateResponse = 21,
  kLightStateResponse = 24,
  kSensorStateResponse = 25,
  kTextSensorStateResponse = 27,
  kLightCommandRequest = 32,
  kListEntitiesServicesResponse = 41,
  kExecuteServiceRequest = 42,
  kListEntitiesSelectResponse = 52,
  kSelectStateResponse = 53,
  kSelectCommandRequest = 54,
  kListEntitiesButtonResponse = 61,
  kButtonCommandRequest = 62,
  kListEntitiesTextResponse = 97,
  kTextStateResponse = 98,
  kTextCommandRequest = 99,
  kNoiseEncryptionSetKeyRequest = 124,
  kNoiseEncryptionSetKeyResponse = 125,
  kDeviceCapabilitiesRequest = 149,
  kDeviceCapabilitiesResponse = 150,
};

// The ESPHome release whose api.proto this server was written against. It is
// sent where the protocol asks for "the ESPHome version": clients use that
// field to judge how old a device's protocol is, so it states the protocol's
// vintage. The firmware's own version goes out as the project version.
const char kProtocolRelease[] = "2026.12.2";

// api.proto enum values.
constexpr std::uint32_t kColorModeBrightness = 3;
constexpr std::uint32_t kStateClassMeasurement = 1;
constexpr std::uint32_t kStateClassTotalIncreasing = 2;
constexpr std::uint32_t kCategoryNone = 0;
constexpr std::uint32_t kCategoryConfig = 1;
constexpr std::uint32_t kCategoryDiagnostic = 2;
constexpr std::uint32_t kArgInt = 1;
constexpr std::uint32_t kArgString = 3;

enum class Kind : std::uint8_t { Light, Select, Text, Sensor, TextSensor, BinarySensor, Button };

struct EntityDef {
  Kind kind;
  // object_id and name identify the entity to Home Assistant. Changing
  // either makes Home Assistant create a new entity and orphan the old one.
  const char* object_id;
  const char* name;
  const char* icon;
  const char* device_class;
  const char* unit;
  std::uint32_t category;
  std::uint32_t state_class;
  std::uint32_t decimals;
};

const EntityDef kEntities[EsphomeServer::kEntityCount] = {
    {Kind::Light, "display", "Display", "mdi:monitor", "", "", kCategoryNone, 0, 0},
    {Kind::Select, "idle_screen", "Idle screen", "mdi:monitor-dashboard", "", "", kCategoryNone, 0, 0},
    {Kind::Text, "message", "Message", "mdi:message-text", "", "", kCategoryNone, 0, 0},
    {Kind::TextSensor, "source", "Source", "mdi:import", "", "", kCategoryNone, 0, 0},
    {Kind::BinarySensor, "pinball_active", "Pinball active", "", "running", "", kCategoryNone, 0, 0},
    {Kind::Sensor, "frame_rate", "Frame rate", "mdi:speedometer", "", "fps", kCategoryDiagnostic,
     kStateClassMeasurement, 1},
    {Kind::Sensor, "uptime", "Uptime", "mdi:timer-outline", "duration", "s", kCategoryDiagnostic,
     kStateClassTotalIncreasing, 0},
    {Kind::TextSensor, "ip_address", "IP address", "mdi:ip-network", "", "", kCategoryDiagnostic, 0, 0},
    {Kind::TextSensor, "firmware_version", "Firmware version", "mdi:chip", "", "",
     kCategoryDiagnostic, 0, 0},
    {Kind::Button, "restart", "Restart", "", "restart", "", kCategoryConfig, 0, 0},
};

// The show_message action: its arguments, in the order they are sent.
const char kActionName[] = "show_message";
struct ArgDef {
  const char* name;
  std::uint32_t type;
};
const ArgDef kActionArgs[] = {
    {"text", kArgString}, {"red", kArgInt}, {"green", kArgInt}, {"blue", kArgInt}, {"seconds", kArgInt}};
constexpr std::size_t kActionArgCount = sizeof(kActionArgs) / sizeof(kActionArgs[0]);

// Every entity except the button has a state to report.
constexpr std::uint32_t kStatefulMask =
    ((1u << EsphomeServer::kEntityCount) - 1) & ~(1u << EsphomeServer::kRestart);

constexpr std::uint32_t bit(EsphomeServer::Entity e) { return 1u << e; }

// 32-bit FNV-1a. Any stable, distinct number would do as a key.
std::uint32_t fnv1a(const char* s) {
  std::uint32_t h = 2166136261u;
  for (; *s != 0; ++s) {
    h ^= static_cast<std::uint8_t>(*s);
    h *= 16777619u;
  }
  return h;
}

char* putDecimal(char* p, std::uint32_t v) {
  char tmp[10];
  int n = 0;
  do {
    tmp[n++] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v != 0);
  while (n > 0) *p++ = tmp[--n];
  return p;
}

// "192.168.1.50", terminated. out holds 16 bytes.
void formatIp(const std::uint8_t ip[4], char* out) {
  char* p = out;
  for (int i = 0; i < 4; ++i) {
    if (i != 0) *p++ = '.';
    p = putDecimal(p, ip[i]);
  }
  *p = 0;
}

// The first byte of a frame says which transport it belongs to.
constexpr std::uint8_t kPlainMarker = 0x00;
constexpr std::uint8_t kNoiseMarker = 0x01;
// The first byte inside a handshake frame from the server.
constexpr std::uint8_t kHandshakeOk = 0x00;
constexpr std::uint8_t kHandshakeFailed = 0x01;
// The client reports "invalid encryption key" for exactly this text
// (aioesphomeapi/_frame_helper/noise.py, _error_on_incorrect_preamble).
const char kBadKeyText[] = "Handshake MAC failure";

// "AC:BC:32:89:0E:A9", terminated. out holds 18 bytes.
void formatMac(const std::uint8_t mac[6], char* out) {
  static const char kHex[] = "0123456789ABCDEF";
  char* p = out;
  for (int i = 0; i < 6; ++i) {
    if (i != 0) *p++ = ':';
    *p++ = kHex[mac[i] >> 4];
    *p++ = kHex[mac[i] & 15];
  }
  *p = 0;
}

// String lengths the protocol allows (api.proto, "max_data_length"). Longer
// values are cut, so a message built from them always fits its buffer.
constexpr std::size_t kMaxName = 31;
constexpr std::size_t kMaxFriendlyName = 120;
constexpr std::size_t kMaxManufacturer = 20;
constexpr std::size_t kMaxModel = 127;
constexpr std::size_t kMaxVersion = 127;
constexpr std::size_t kMaxOption = 32;

// Copies at most max bytes of src to dst, cut to fit, always terminated.
// Returns the new end.
char* append(char* dst, const char* end, const char* src, std::size_t max) {
  while (*src != 0 && max != 0 && dst < end - 1) {
    *dst++ = *src++;
    --max;
  }
  *dst = 0;
  return dst;
}

// The longest prefix of at most max bytes that does not end inside a UTF-8
// character.
std::size_t clipUtf8(const std::uint8_t* text, std::size_t len, std::size_t max) {
  if (len <= max) return len;
  std::size_t n = max;
  while (n > 0 && (text[n] & 0xC0) == 0x80) --n;
  return n;
}

std::uint8_t clampByte(std::int32_t v) {
  return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

const char* sourceName(const Status& s) {
  if (s.blank) return "none";
  switch (s.source) {
    case Source::Pinball:
      return "pinball";
    case Source::Stream:
      return "stream";
    case Source::Idle:
    default:
      return "idle";
  }
}

bool pinballActive(const Status& s) { return !s.blank && s.source == Source::Pinball; }

}  // namespace

EsphomeServer::EsphomeServer(const Identity& identity, Device& device)
    : EsphomeServer(identity, device, Config{}) {}

EsphomeServer::EsphomeServer(const Identity& identity, Device& device, const Config& config)
    : id_(identity), device_(device), cfg_(config) {
  message_[0] = 0;
  for (Connection& c : conns_) c.server = this;
}

void EsphomeServer::enableEncryption(KeyStore& keys, Random& random) {
  keys_ = &keys;
  random_ = &random;
  have_key_ = keys.load(key_) && !noise::isZero(key_);
  if (!have_key_) std::memset(key_, 0, sizeof(key_));
}

// Stores a new key, or clears it for null. On success it is in force at once
// for new connections, and the ones there are will be asked to leave.
bool EsphomeServer::setKey(const std::uint8_t* key) {
  if (keys_ == nullptr) return false;
  if (!(key != nullptr ? keys_->save(key) : keys_->erase())) {
    ++stats_.key_failures;
    return false;
  }
  have_key_ = key != nullptr;
  if (have_key_) std::memcpy(key_, key, sizeof(key_));
  else crypto_wipe(key_, sizeof(key_));
  ++key_generation_;
  ++stats_.key_changes;
  rekey_pending_ = true;
  rekey_timed_ = false;  // poll() starts the clock
  return true;
}

bool EsphomeServer::forgetKey() { return setKey(nullptr); }

std::uint32_t EsphomeServer::key(Entity entity) { return fnv1a(kEntities[entity].object_id); }

std::uint32_t EsphomeServer::showMessageKey() { return fnv1a(kActionName); }

// Whether the display has what an entity stands for. An entity that is not
// present is not listed, has no state and takes no command.
bool EsphomeServer::present(Entity entity) const {
  switch (entity) {
    case kIdleScreen:
      return device_.idleScreenCount() != 0;
    case kMessage:
      return device_.canShowMessages();
    default:
      return true;
  }
}

int EsphomeServer::clients() const {
  int n = 0;
  for (const Connection& c : conns_) {
    if (c.in_use && c.hello && !c.dead) ++n;
  }
  return n;
}

bool EsphomeServer::subscribed() const {
  for (const Connection& c : conns_) {
    if (c.in_use && !c.dead && c.want_states) return true;
  }
  return false;
}

StreamSink* EsphomeServer::accept(ByteWriter& peer, std::uint32_t now_ms) {
  for (Connection& c : conns_) {
    if (c.in_use) continue;
    c.peer = &peer;
    c.in_use = true;
    c.dead = false;
    c.hello = false;
    c.want_states = false;
    c.ping_sent = false;
    c.parse = Connection::Parse::Preamble;
    c.mode = Connection::Mode::Unknown;
    c.key_generation = key_generation_;
    c.replies = 0;
    c.list_next = 0;
    c.dirty = 0;
    c.last_rx_ms = now_ms;
    return &c;
  }
  return nullptr;
}

void EsphomeServer::Connection::closed(std::uint32_t /*now_ms*/) {
  crypto_wipe(&from_client, sizeof(from_client));
  crypto_wipe(&to_client, sizeof(to_client));
  crypto_wipe(rx, sizeof(rx));  // may have held a key
  in_use = false;
  peer = nullptr;
}

bool EsphomeServer::Connection::feed(const std::uint8_t* data, std::size_t len,
                                     std::uint32_t now_ms) {
  if (!in_use || dead) return false;
  EsphomeServer& s = *server;
  last_rx_ms = now_ms;
  ping_sent = false;

  std::size_t i = 0;
  while (i < len) {
    switch (parse) {
      case Parse::Preamble: {
        const std::uint8_t b = data[i++];
        if (b == kNoiseMarker && mode != Mode::Plain) {
          if (!s.encryptionEnabled()) {
            // A client that expects encryption. Answer in plaintext framing
            // (a disconnect request) so that it reports "device is not
            // encrypted" instead of a timeout, then close.
            static const std::uint8_t kPlain[3] = {kPlainMarker, 0x00, kDisconnectRequest};
            peer->write(kPlain, sizeof(kPlain));
            return false;
          }
          if (mode == Mode::Unknown) mode = Mode::NoiseHello;
          parse = Parse::NoiseLength;
          varint_bytes = 0;
          frame_len = 0;
          break;
        }
        if (b != kPlainMarker) return false;
        if (mode == Mode::Unknown) {
          if (s.hasKey()) {
            // The same the other way round: an empty encrypted frame makes
            // the client report "connection requires encryption".
            static const std::uint8_t kSecure[3] = {kNoiseMarker, 0x00, 0x00};
            peer->write(kSecure, sizeof(kSecure));
            ++s.stats_.plaintext_refused;
            return false;
          }
          mode = Mode::Plain;
        }
        if (mode != Mode::Plain) return false;
        parse = Parse::Length;
        varint_bytes = 0;
        varint_value = 0;
        break;
      }
      case Parse::Length:
      case Parse::Type: {
        const std::uint8_t b = data[i++];
        varint_value |= static_cast<std::uint32_t>(b & 0x7F) << (7 * varint_bytes);
        ++varint_bytes;
        if ((b & 0x80) != 0) {
          // The client never sends more than 4 bytes for either number.
          if (varint_bytes >= 4) return false;
          break;
        }
        if (parse == Parse::Length) {
          frame_len = varint_value;
          parse = Parse::Type;
          varint_bytes = 0;
          varint_value = 0;
          break;
        }
        frame_type = varint_value;
        frame_got = 0;
        if (frame_len == 0) {
          parse = Parse::Preamble;
          if (!s.onFrame(*this, frame_type, rx, 0, now_ms)) return false;
          s.pump(*this);
        } else {
          parse = frame_len <= kRxBytes ? Parse::Payload : Parse::Skip;
        }
        break;
      }
      case Parse::Payload: {
        std::size_t n = frame_len - frame_got;
        if (n > len - i) n = len - i;
        std::memcpy(rx + frame_got, data + i, n);
        i += n;
        frame_got += static_cast<std::uint32_t>(n);
        if (frame_got == frame_len) {
          parse = Parse::Preamble;
          if (!s.onFrame(*this, frame_type, rx, frame_len, now_ms)) return false;
          s.pump(*this);
        }
        break;
      }
      case Parse::Skip: {
        // Longer than anything this device understands: let it pass.
        std::size_t n = frame_len - frame_got;
        if (n > len - i) n = len - i;
        i += n;
        frame_got += static_cast<std::uint32_t>(n);
        if (frame_got == frame_len) parse = Parse::Preamble;
        break;
      }
      case Parse::NoiseLength: {
        frame_len = frame_len << 8 | data[i++];
        if (++varint_bytes < 2) break;
        // Not skipped, unlike a long plaintext message: its tag could not be
        // checked, and then a message could be made to vanish unnoticed.
        if (frame_len > sizeof(rx)) return false;
        frame_got = 0;
        parse = Parse::NoiseFrame;
        if (frame_len != 0) break;
        parse = Parse::Preamble;
        if (!s.onNoiseFrame(*this, 0, now_ms)) return false;
        break;
      }
      case Parse::NoiseFrame: {
        std::size_t n = frame_len - frame_got;
        if (n > len - i) n = len - i;
        std::memcpy(rx + frame_got, data + i, n);
        i += n;
        frame_got += static_cast<std::uint32_t>(n);
        if (frame_got == frame_len) {
          parse = Parse::Preamble;
          if (!s.onNoiseFrame(*this, frame_len, now_ms)) return false;
        }
        break;
      }
    }
  }
  return true;
}

// One whole frame of the encrypted transport, in c.rx.
// aioesphomeapi/_frame_helper/noise.py has the client's side.
bool EsphomeServer::onNoiseFrame(Connection& c, std::size_t len, std::uint32_t now_ms) {
  switch (c.mode) {
    case Connection::Mode::NoiseHello: {
      noise::begin(c.rx, len, c.from_client.key);
      // The answer: the protocol chosen (there is one), then the name and the
      // MAC address, both terminated.
      std::uint8_t* p = tx_ + 3;
      *p++ = 0x01;
      const std::size_t name = strnlen(id_.name, kMaxName);
      std::memcpy(p, id_.name, name);
      p += name;
      *p++ = 0;
      static const char kHex[] = "0123456789abcdef";
      for (std::uint8_t b : id_.mac) {
        *p++ = static_cast<std::uint8_t>(kHex[b >> 4]);
        *p++ = static_cast<std::uint8_t>(kHex[b & 15]);
      }
      *p++ = 0;
      const std::size_t n = static_cast<std::size_t>(p - tx_);
      tx_[0] = kNoiseMarker;
      tx_[1] = 0;
      tx_[2] = static_cast<std::uint8_t>(n - 3);
      c.mode = Connection::Mode::NoiseHandshake;
      return c.peer->write(tx_, n);
    }

    case Connection::Mode::NoiseHandshake: {
      // A zero byte, then the client's handshake message.
      if (len != 1 + noise::kHandshakeBytes || c.rx[0] != 0) return false;
      std::uint8_t h[noise::kHashBytes];
      std::memcpy(h, c.from_client.key, sizeof(h));
      // key_ is all zero without a key, which is the key such a device
      // answers to.
      const noise::Result result = noise::respond(h, key_, c.rx + 1, *random_, tx_ + 4,
                                                  c.from_client, c.to_client);
      tx_[0] = kNoiseMarker;
      tx_[1] = 0;
      if (result != noise::Result::Ok) {
        ++(result == noise::Result::BadKey ? stats_.bad_keys : stats_.no_random);
        const char* text = result == noise::Result::BadKey ? kBadKeyText : "No random numbers";
        const std::size_t n = std::strlen(text);
        tx_[2] = static_cast<std::uint8_t>(1 + n);
        tx_[3] = kHandshakeFailed;
        std::memcpy(tx_ + 4, text, n);
        c.peer->write(tx_, 4 + n);
        return false;
      }
      tx_[2] = static_cast<std::uint8_t>(1 + noise::kHandshakeBytes);
      tx_[3] = kHandshakeOk;
      if (!c.peer->write(tx_, 4 + noise::kHandshakeBytes)) return false;
      c.mode = Connection::Mode::Noise;
      c.key_generation = key_generation_;
      ++stats_.handshakes;
      return true;
    }

    case Connection::Mode::Noise: {
      // Type and length, two bytes each, high first, then the message. The
      // length is not needed: the frame has one, and the tag covers it.
      if (len < kNoiseOverhead) return false;
      const std::size_t plain = len - noise::kTagBytes;
      if (!noise::open(c.from_client.key, c.from_client.n, nullptr, 0, c.rx, plain, c.rx + plain)) {
        return false;
      }
      ++c.from_client.n;
      const std::uint32_t type = static_cast<std::uint32_t>(c.rx[0]) << 8 | c.rx[1];
      if (!onFrame(c, type, c.rx + 4, plain - 4, now_ms)) return false;
      pump(c);
      return true;
    }

    default:
      return false;
  }
}

bool EsphomeServer::onFrame(Connection& c, std::uint32_t type, const std::uint8_t* data,
                            std::size_t len, std::uint32_t now_ms) {
  // Allowed at any time, before the hello too.
  switch (type) {
    case kHelloRequest:
      c.hello = true;
      c.replies |= kReplyHello;
      return true;
    case kPingRequest:
      c.replies |= kReplyPong;
      return true;
    case kPingResponse:
      return true;
    case kDisconnectRequest:
      send(c, kDisconnectResponse, 0);
      return false;
    case kDisconnectResponse:
      return false;
    default:
      break;
  }
  // Everything else needs the hello first.
  if (!c.hello) return false;

  switch (type) {
    case kDeviceInfoRequest:
      c.replies |= kReplyDeviceInfo;
      break;
    case kDeviceCapabilitiesRequest:
      c.replies |= kReplyCapabilities;
      break;
    case kListEntitiesRequest:
      c.list_next = 0;
      c.replies |= kReplyList;
      break;
    case kSubscribeStatesRequest:
      refresh(now_ms);
      c.want_states = true;
      c.dirty = kStatefulMask;
      break;
    case kLightCommandRequest:
      onLightCommand(data, len);
      refresh(now_ms);
      markDirty(bit(kDisplay));
      break;
    case kSelectCommandRequest:
      onSelectCommand(data, len);
      refresh(now_ms);
      markDirty(bit(kIdleScreen));
      break;
    case kTextCommandRequest:
      onTextCommand(data, len);
      refresh(now_ms);
      break;
    case kExecuteServiceRequest:
      onExecuteService(data, len);
      refresh(now_ms);
      break;
    case kButtonCommandRequest:
      onButtonCommand(data, len);
      break;
    case kNoiseEncryptionSetKeyRequest:
      onSetKey(c, data, len, now_ms);
      break;
    default:
      // Not for this device, or newer than it. The protocol's rule is that a
      // device ignores what it does not know (api.proto, lines 458 to 460).
      break;
  }
  return true;
}

// ---- commands ----------------------------------------------------------

void EsphomeServer::onLightCommand(const std::uint8_t* data, std::size_t len) {
  std::uint32_t k = 0;
  bool has_state = false, state = false, has_brightness = false;
  float brightness = 0;
  pb::Reader r(data, len);
  while (r.next()) {
    switch (r.field()) {
      case 1: k = r.fixed32(); break;
      case 2: has_state = r.boolean(); break;
      case 3: state = r.boolean(); break;
      case 4: has_brightness = r.boolean(); break;
      case 5: brightness = r.float32(); break;
      default: break;  // colour, transition, flash, effect: not a feature here
    }
  }
  if (r.failed() || k != key(kDisplay)) return;
  // Brightness first, so that "on at 20 %" never flashes at the old level.
  if (has_brightness) {
    std::int32_t level = 0;
    if (brightness > 0) level = static_cast<std::int32_t>(brightness * 255.0f + 0.5f);
    if (level < 1) level = 1;
    if (level > 255) level = 255;
    device_.setBrightness(static_cast<std::uint8_t>(level));
  }
  if (has_state) device_.setPower(state);
}

void EsphomeServer::onSelectCommand(const std::uint8_t* data, std::size_t len) {
  std::uint32_t k = 0;
  const std::uint8_t* name = nullptr;
  std::size_t name_len = 0;
  pb::Reader r(data, len);
  while (r.next()) {
    if (r.field() == 1) k = r.fixed32();
    if (r.field() == 2) {
      name = r.bytes();
      name_len = r.length();
    }
  }
  if (r.failed() || k != key(kIdleScreen) || name == nullptr) return;
  const std::uint8_t count = device_.idleScreenCount();
  for (std::uint8_t i = 0; i < count; ++i) {
    const char* option = device_.idleScreenName(i);
    if (option != nullptr && std::strlen(option) == name_len &&
        std::memcmp(option, name, name_len) == 0) {
      device_.setIdleScreen(i);
      return;
    }
  }
}

void EsphomeServer::onTextCommand(const std::uint8_t* data, std::size_t len) {
  std::uint32_t k = 0;
  const std::uint8_t* text = nullptr;
  std::size_t text_len = 0;
  pb::Reader r(data, len);
  while (r.next()) {
    if (r.field() == 1) k = r.fixed32();
    if (r.field() == 2) {
      text = r.bytes();
      text_len = r.length();
    }
  }
  if (r.failed() || k != key(kMessage)) return;
  showMessage(text, text_len, cfg_.message_colour, cfg_.message_seconds);
}

void EsphomeServer::onButtonCommand(const std::uint8_t* data, std::size_t len) {
  std::uint32_t k = 0;
  pb::Reader r(data, len);
  while (r.next()) {
    if (r.field() == 1) k = r.fixed32();
  }
  if (r.failed() || k != key(kRestart)) return;
  device_.restart();
}

// A new key, in base64, or none to clear it. Taken over an encrypted
// connection only: before there is a key that is one with the all-zero key,
// which keeps the new one from being read off the network.
void EsphomeServer::onSetKey(Connection& c, const std::uint8_t* data, std::size_t len,
                             std::uint32_t /*now_ms*/) {
  const std::uint8_t* text = nullptr;
  std::size_t text_len = 0;
  pb::Reader r(data, len);
  while (r.next()) {
    if (r.field() == 1) {
      text = r.bytes();
      text_len = r.length();
    }
  }
  bool done = false;
  if (!r.failed() && c.mode == Connection::Mode::Noise && c.key_generation == key_generation_) {
    std::uint8_t key[noise::kKeyBytes] = {0};
    if (text_len == 0) {
      done = !have_key_ || setKey(nullptr);
    } else if (noise::decodeKey(text, text_len, key) && !noise::isZero(key)) {
      done = (have_key_ && crypto_verify32(key, key_) == 0) || setKey(key);
    }
    crypto_wipe(key, sizeof(key));
  }
  c.replies |= done ? kReplyKeySet : kReplyKeyRefused;
}

void EsphomeServer::onExecuteService(const std::uint8_t* data, std::size_t len) {
  std::uint32_t k = 0;
  const std::uint8_t* text = nullptr;
  std::size_t text_len = 0;
  std::int32_t ints[kActionArgCount] = {};
  std::size_t arg = 0;
  pb::Reader r(data, len);
  while (r.next()) {
    if (r.field() == 1) k = r.fixed32();
    if (r.field() != 2 || r.wire() != pb::kBytes) continue;
    // Arguments come in declaration order, one nested message each. A zero
    // or empty value is an empty nested message, which still counts.
    if (arg < kActionArgCount) {
      pb::Reader a(r.bytes(), r.length());
      while (a.next()) {
        switch (a.field()) {
          case 2: ints[arg] = static_cast<std::int32_t>(a.varint()); break;  // legacy_int
          case 5: ints[arg] = a.sint32(); break;                              // int_
          case 4:                                                             // string_
            if (kActionArgs[arg].type == kArgString) {
              text = a.bytes();
              text_len = a.length();
            }
            break;
          default: break;
        }
      }
      if (a.failed()) return;
    }
    ++arg;
  }
  if (r.failed() || k != showMessageKey() || arg != kActionArgCount) return;
  const Rgb colour = {clampByte(ints[1]), clampByte(ints[2]), clampByte(ints[3])};
  std::int32_t seconds = ints[4];
  if (seconds < 0) seconds = 0;
  if (seconds > 65535) seconds = 65535;
  showMessage(text, text_len, colour, static_cast<std::uint16_t>(seconds));
}

void EsphomeServer::showMessage(const std::uint8_t* text, std::size_t len, Rgb colour,
                                std::uint16_t seconds) {
  if (!present(kMessage)) return;  // a command for an entity that was never listed
  if (text == nullptr) len = 0;
  len = clipUtf8(text, len, kMaxMessageBytes);
  Message m;
  m.text = reinterpret_cast<const char*>(text);
  m.len = len;
  m.colour = colour;
  m.seconds = seconds;
  if (device_.showMessage(m)) {
    if (len != 0) std::memcpy(message_, text, len);
    message_[len] = 0;
    message_len_ = len;
  }
  // Sent either way: after a refusal it puts the text entity in Home
  // Assistant back to the message that is really on the display.
  markDirty(bit(kMessage));
}

// ---- state tracking ----------------------------------------------------

void EsphomeServer::markDirty(std::uint32_t entity_bits) {
  for (Connection& c : conns_) {
    if (c.in_use && !c.dead && c.want_states) c.dirty |= entity_bits & kStatefulMask;
  }
}

void EsphomeServer::refresh(std::uint32_t now_ms) {
  Status s;
  device_.status(s, now_ms);
  std::uint32_t changed = 0;
  if (have_status_) {
    if (s.on != status_.on || s.brightness != status_.brightness) changed |= bit(kDisplay);
    if (s.idle_screen != status_.idle_screen) changed |= bit(kIdleScreen);
    if (std::strcmp(sourceName(s), sourceName(status_)) != 0) changed |= bit(kSource);
    if (pinballActive(s) != pinballActive(status_)) changed |= bit(kPinballActive);
    if (std::memcmp(s.ip, status_.ip, sizeof(s.ip)) != 0) changed |= bit(kIpAddress);
  } else {
    fps_mark_ms_ = now_ms;
    fps_mark_frames_ = s.frames_shown;
  }

  // Frames per second over the window; unsigned arithmetic survives a wrap
  // of either counter.
  const std::uint32_t elapsed = now_ms - fps_mark_ms_;
  if (elapsed >= cfg_.fps_window_ms && elapsed != 0) {
    const std::uint32_t frames = s.frames_shown - fps_mark_frames_;
    std::uint64_t x10 = (static_cast<std::uint64_t>(frames) * 10000u + elapsed / 2) / elapsed;
    if (x10 > 65535) x10 = 65535;
    const std::uint16_t fps = static_cast<std::uint16_t>(x10);
    const std::uint16_t moved = fps > fps_x10_ ? fps - fps_x10_ : fps_x10_ - fps;
    if (!have_fps_ || moved >= 10 || (fps == 0) != (fps_x10_ == 0)) {
      fps_x10_ = fps;
      have_fps_ = true;
      changed |= bit(kFrameRate);
    }
    fps_mark_ms_ = now_ms;
    fps_mark_frames_ = s.frames_shown;
  }

  status_ = s;
  have_status_ = true;
  last_status_ms_ = now_ms;
  if (changed != 0) markDirty(changed);
}

void EsphomeServer::poll(std::uint32_t now_ms) {
  if (have_now_) uptime_ms_ += static_cast<std::uint32_t>(now_ms - now_ms_);
  now_ms_ = now_ms;
  have_now_ = true;

  if (!have_status_ || static_cast<std::uint32_t>(now_ms - last_status_ms_) >= cfg_.status_interval_ms) {
    refresh(now_ms);
  }

  if (cfg_.uptime_interval_ms != 0) {
    const std::uint32_t step = static_cast<std::uint32_t>(uptime_ms_ / cfg_.uptime_interval_ms);
    if (step != uptime_step_) {
      uptime_step_ = step;
      markDirty(bit(kUptime));
    }
  }

  if (rekey_pending_) {
    if (!rekey_timed_) {
      rekey_timed_ = true;
      rekey_at_ms_ = now_ms;
    } else if (static_cast<std::uint32_t>(now_ms - rekey_at_ms_) >= cfg_.rekey_delay_ms) {
      rekey_pending_ = false;
      for (Connection& c : conns_) {
        if (!c.in_use || c.dead) continue;
        if (c.key_generation == key_generation_) continue;  // came after the change
        // The client answers this, or closes; either ends the connection.
        if (c.hello) send(c, kDisconnectRequest, 0);
        c.dead = true;
      }
    }
  }

  for (Connection& c : conns_) {
    if (!c.in_use || c.dead) continue;
    if (cfg_.keepalive_ms == 0) {  // keepalive switched off
      pump(c);
      continue;
    }
    const std::uint32_t idle = now_ms - c.last_rx_ms;
    if (idle >= cfg_.keepalive_ms + cfg_.keepalive_ms / 2) {
      // Nothing for one and a half intervals, the ping included. The
      // transport learns of it when the peer speaks again (feed() then
      // returns false) or when its own TCP timers give up.
      c.dead = true;
      continue;
    }
    if (idle >= cfg_.keepalive_ms && !c.ping_sent) {
      c.ping_sent = true;
      c.replies |= kReplyPing;
    }
    pump(c);
  }
}

// ---- output ------------------------------------------------------------

// Sends the payload_len bytes waiting at tx_ + kHeaderRoom as one message.
bool EsphomeServer::send(Connection& c, std::uint32_t type, std::size_t payload_len) {
  if (c.peer == nullptr) return false;
  if (c.mode == Connection::Mode::Noise) {
    const std::size_t inner = 4 + payload_len;
    const std::size_t outer = inner + noise::kTagBytes;
    tx_[0] = kNoiseMarker;
    tx_[1] = static_cast<std::uint8_t>(outer >> 8);
    tx_[2] = static_cast<std::uint8_t>(outer);
    tx_[3] = static_cast<std::uint8_t>(type >> 8);
    tx_[4] = static_cast<std::uint8_t>(type);
    tx_[5] = static_cast<std::uint8_t>(payload_len >> 8);
    tx_[6] = static_cast<std::uint8_t>(payload_len);
    static_assert(kHeaderRoom == 7, "the payload follows the header");
    noise::seal(c.to_client.key, c.to_client.n, nullptr, 0, tx_ + 3, inner, tx_ + 3 + inner);
    // A refused write left nothing on the wire, so its number is still
    // unused and the message is built and sealed again later.
    if (!c.peer->write(tx_, 3 + outer)) return false;
    ++c.to_client.n;
    return true;
  }
  std::uint8_t header[kHeaderRoom];
  std::size_t n = 0;
  header[n++] = 0x00;
  n += pb::putVarint(header + n, payload_len);
  n += pb::putVarint(header + n, type);
  std::uint8_t* start = tx_ + kHeaderRoom - n;
  std::memcpy(start, header, n);
  return c.peer->write(start, n + payload_len);
}

void EsphomeServer::pump(Connection& c) {
  if (!c.in_use || c.dead || c.peer == nullptr) return;

  if ((c.replies & kReplyHello) != 0) {
    if (!sendHello(c)) return;
    c.replies &= static_cast<std::uint16_t>(~kReplyHello);
  }
  if ((c.replies & kReplyPong) != 0) {
    if (!send(c, kPingResponse, 0)) return;
    c.replies &= static_cast<std::uint16_t>(~kReplyPong);
  }
  if ((c.replies & kReplyDeviceInfo) != 0) {
    if (!sendDeviceInfo(c)) return;
    c.replies &= static_cast<std::uint16_t>(~kReplyDeviceInfo);
  }
  if ((c.replies & kReplyCapabilities) != 0) {
    // No optional feature: every capability at its default, an empty message.
    if (!send(c, kDeviceCapabilitiesResponse, 0)) return;
    c.replies &= static_cast<std::uint16_t>(~kReplyCapabilities);
  }
  if ((c.replies & (kReplyKeySet | kReplyKeyRefused)) != 0) {
    pb::Writer w(tx_ + kHeaderRoom, kTxBytes);
    w.boolean(1, (c.replies & kReplyKeySet) != 0);
    if (!send(c, kNoiseEncryptionSetKeyResponse, w.size())) return;
    c.replies &= static_cast<std::uint16_t>(~(kReplyKeySet | kReplyKeyRefused));
  }
  if ((c.replies & kReplyList) != 0) {
    // The entities, then the action, then the end marker.
    while (c.list_next <= kEntityCount) {
      if (!sendListEntry(c, c.list_next)) return;
      ++c.list_next;
    }
    if (!send(c, kListEntitiesDoneResponse, 0)) return;
    c.replies &= static_cast<std::uint16_t>(~kReplyList);
  }
  if (c.want_states) {
    for (int e = 0; e < kEntityCount && c.dirty != 0; ++e) {
      const std::uint32_t b = 1u << e;
      if ((c.dirty & b) == 0) continue;
      if (!sendState(c, static_cast<Entity>(e))) return;
      c.dirty &= ~b;
    }
  }
  if ((c.replies & kReplyPing) != 0) {
    if (!send(c, kPingRequest, 0)) return;
    c.replies &= static_cast<std::uint16_t>(~kReplyPing);
  }
}

bool EsphomeServer::sendHello(Connection& c) {
  char info[33];  // server_info holds 32 characters
  char* p = append(info, info + sizeof(info), "netdmd ", 7);
  append(p, info + sizeof(info), id_.version, 25);
  pb::Writer w(tx_ + kHeaderRoom, kTxBytes);
  w.uint32(1, 1);                       // api_version_major
  w.uint32(2, cfg_.api_version_minor);  // api_version_minor
  w.string(3, info);                    // server_info, for the client's log
  w.string(4, id_.name, kMaxName);      // name
  return !w.ok() || send(c, kHelloResponse, w.size());
}

bool EsphomeServer::sendDeviceInfo(Connection& c) {
  char mac[18];
  formatMac(id_.mac, mac);
  // "manufacturer.model": Home Assistant splits the project name at the
  // first dot to fill in both on the device page.
  char project[kMaxManufacturer + 1 + kMaxModel + 1];
  char* p = append(project, project + sizeof(project), id_.manufacturer, kMaxManufacturer);
  p = append(p, project + sizeof(project), ".", 1);
  append(p, project + sizeof(project), id_.model, kMaxModel);

  pb::Writer w(tx_ + kHeaderRoom, kTxBytes);
  w.string(2, id_.name, kMaxName);
  w.string(3, mac);
  w.string(4, kProtocolRelease);  // esphome_version, see kProtocolRelease
  w.string(6, id_.model, kMaxModel);
  w.string(8, project);
  w.string(9, id_.version, kMaxVersion);  // project_version: the firmware version
  w.string(12, id_.manufacturer, kMaxManufacturer);
  w.string(13, id_.friendly_name, kMaxFriendlyName);
  // api_encryption_supported: Home Assistant sets a key by itself if there is
  // none. api_encryption_provisionable: over the all-zero key, not in clear.
  w.boolean(19, encryptionEnabled());
  w.boolean(26, encryptionEnabled() && !have_key_);
  return !w.ok() || send(c, kDeviceInfoResponse, w.size());
}

bool EsphomeServer::sendListEntry(Connection& c, std::uint16_t index) {
  pb::Writer w(tx_ + kHeaderRoom, kTxBytes);

  if (index == kEntityCount) {
    if (!present(kMessage)) return true;  // no messages, no action
    w.string(1, kActionName);
    w.fixed32(2, showMessageKey());
    for (const ArgDef& a : kActionArgs) {
      const std::size_t mark = w.begin(3);
      w.string(1, a.name);
      w.uint32(2, a.type);
      w.end(mark);
    }
    return !w.ok() || send(c, kListEntitiesServicesResponse, w.size());
  }

  const Entity e = static_cast<Entity>(index);
  if (!present(e)) return true;
  const EntityDef& d = kEntities[index];
  // Fields 1 to 3 are the same in every entity message.
  w.string(1, d.object_id);
  w.fixed32(2, key(e));
  w.string(3, d.name);

  std::uint32_t type = 0;
  switch (d.kind) {
    case Kind::Light: {
      type = kListEntitiesLightResponse;
      const std::uint8_t modes[1] = {static_cast<std::uint8_t>(kColorModeBrightness)};
      w.bytes(12, modes, sizeof(modes));  // supported_color_modes, packed
      w.string(14, d.icon);
      w.uint32(15, d.category);
      break;
    }
    case Kind::Select: {
      type = kListEntitiesSelectResponse;
      w.string(5, d.icon);
      std::uint8_t count = device_.idleScreenCount();
      if (count > kMaxIdleScreens) count = kMaxIdleScreens;
      for (std::uint8_t i = 0; i < count; ++i) w.string(6, device_.idleScreenName(i), kMaxOption);
      w.uint32(8, d.category);
      break;
    }
    case Kind::Text:
      type = kListEntitiesTextResponse;
      w.string(5, d.icon);
      w.uint32(7, d.category);
      w.uint32(9, kMaxMessageChars);  // max_length; min_length 0, mode text
      break;
    case Kind::Sensor:
      type = kListEntitiesSensorResponse;
      w.string(5, d.icon);
      w.string(6, d.unit);
      w.uint32(7, d.decimals);
      w.string(9, d.device_class);
      w.uint32(10, d.state_class);
      w.uint32(13, d.category);
      break;
    case Kind::TextSensor:
      type = kListEntitiesTextSensorResponse;
      w.string(5, d.icon);
      w.uint32(7, d.category);
      w.string(8, d.device_class);
      break;
    case Kind::BinarySensor:
      type = kListEntitiesBinarySensorResponse;
      w.string(5, d.device_class);
      w.string(8, d.icon);
      w.uint32(9, d.category);
      break;
    case Kind::Button:
      type = kListEntitiesButtonResponse;
      w.string(5, d.icon);
      w.uint32(7, d.category);
      w.string(8, d.device_class);
      break;
  }
  // A message that does not fit is dropped, not retried for ever.
  return !w.ok() || send(c, type, w.size());
}

bool EsphomeServer::sendState(Connection& c, Entity entity) {
  if (entity < kEntityCount && !present(entity)) return true;
  pb::Writer w(tx_ + kHeaderRoom, kTxBytes);
  w.fixed32(1, key(entity));
  std::uint32_t type = 0;
  switch (entity) {
    case kDisplay:
      type = kLightStateResponse;
      w.boolean(2, status_.on);
      w.float32(3, static_cast<float>(status_.brightness) / 255.0f);
      w.uint32(11, kColorModeBrightness);
      break;
    case kIdleScreen: {
      type = kSelectStateResponse;
      const char* name = status_.idle_screen < device_.idleScreenCount()
                             ? device_.idleScreenName(status_.idle_screen)
                             : nullptr;
      if (name != nullptr) w.string(2, name);
      else w.boolean(3, true);  // missing_state
      break;
    }
    case kMessage:
      type = kTextStateResponse;
      w.bytes(2, message_, message_len_);
      break;
    case kSource:
      type = kTextSensorStateResponse;
      w.string(2, sourceName(status_));
      break;
    case kPinballActive:
      type = kBinarySensorStateResponse;
      w.boolean(2, pinballActive(status_));
      break;
    case kFrameRate:
      type = kSensorStateResponse;
      if (have_fps_) w.float32(2, static_cast<float>(fps_x10_) / 10.0f);
      else w.boolean(3, true);
      break;
    case kUptime:
      type = kSensorStateResponse;
      w.float32(2, static_cast<float>(uptime_ms_ / 1000u));
      break;
    case kIpAddress: {
      type = kTextSensorStateResponse;
      static const std::uint8_t kNone[4] = {0, 0, 0, 0};
      if (std::memcmp(status_.ip, kNone, 4) == 0) {
        w.boolean(3, true);
      } else {
        char ip[16];
        formatIp(status_.ip, ip);
        w.string(2, ip);
      }
      break;
    }
    case kVersion:
      type = kTextSensorStateResponse;
      w.string(2, id_.version);
      break;
    case kRestart:
    case kEntityCount:
      return true;  // no state
  }
  return !w.ok() || send(c, type, w.size());
}

}  // namespace ha
}  // namespace netdmd
