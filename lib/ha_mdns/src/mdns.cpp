// mDNS / DNS-SD responder for one service. Written from RFC 1035 (message
// format, name compression), RFC 6762 (multicast DNS) and RFC 6763 (service
// discovery). Section numbers in the comments refer to RFC 6762 unless they
// say otherwise.
#include "netdmd/ha/mdns.h"

#include <cstring>

namespace netdmd {
namespace ha {

namespace {

constexpr std::uint16_t kTypeA = 1;
constexpr std::uint16_t kTypePtr = 12;
constexpr std::uint16_t kTypeTxt = 16;
constexpr std::uint16_t kTypeSrv = 33;
constexpr std::uint16_t kTypeAny = 255;
constexpr std::uint16_t kClassIn = 1;
constexpr std::uint16_t kClassAny = 255;
// Top bit of the class in a response: "this is the whole record set, drop
// what you cached" (10.2). For the records only this host owns.
constexpr std::uint16_t kCacheFlush = 0x8000;

std::uint16_t u16(const std::uint8_t* p) { return static_cast<std::uint16_t>((p[0] << 8) | p[1]); }
std::uint32_t u32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

// A name is a list of labels.
struct Name {
  const char* label[4];
  int count;
};

// Compares the name at data[off] with want, following compression pointers
// (RFC 1035, 4.1.4). Returns 1 if equal, 0 if not, -1 if the packet is
// malformed. next is set to the offset just behind the name where it stands.
int matchName(const std::uint8_t* data, std::size_t len, std::size_t off, const Name& want,
              std::size_t* next) {
  std::size_t pos = off;
  bool jumped = false;
  bool equal = true;
  int index = 0;
  int hops = 0;
  for (;;) {
    if (pos >= len) return -1;
    const std::uint8_t b = data[pos];
    if (b == 0) {
      if (!jumped) *next = pos + 1;
      break;
    }
    if ((b & 0xC0) == 0xC0) {
      if (pos + 1 >= len) return -1;
      if (!jumped) *next = pos + 2;
      jumped = true;
      if (++hops > 16) return -1;  // a pointer loop
      pos = (static_cast<std::size_t>(b & 0x3F) << 8) | data[pos + 1];
      continue;
    }
    if ((b & 0xC0) != 0 || pos + 1 + b > len) return -1;
    if (equal) {
      if (index >= want.count || std::strlen(want.label[index]) != b) {
        equal = false;
      } else {
        for (std::size_t i = 0; i < b; ++i) {
          if (lower(static_cast<char>(data[pos + 1 + i])) != lower(want.label[index][i])) {
            equal = false;
            break;
          }
        }
      }
    }
    ++index;
    pos += 1u + b;
  }
  return (equal && index == want.count) ? 1 : 0;
}

// Appends to a fixed buffer; too much turns ok false and writes nothing more.
class Out {
 public:
  Out(std::uint8_t* buf, std::size_t cap) : buf_(buf), cap_(cap) {}
  bool ok() const { return ok_; }
  std::size_t size() const { return len_; }

  void raw(const void* data, std::size_t n) {
    if (!ok_ || n > cap_ - len_) {
      ok_ = false;
      return;
    }
    if (n != 0) std::memcpy(buf_ + len_, data, n);
    len_ += n;
  }
  void u8(std::uint8_t v) { raw(&v, 1); }
  void be16(std::uint16_t v) {
    const std::uint8_t b[2] = {static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)};
    raw(b, 2);
  }
  void be32(std::uint32_t v) {
    be16(static_cast<std::uint16_t>(v >> 16));
    be16(static_cast<std::uint16_t>(v));
  }
  void name(const Name& n) {
    for (int i = 0; i < n.count; ++i) {
      std::size_t l = std::strlen(n.label[i]);
      if (l > 63) l = 63;  // RFC 1035, 2.3.4
      u8(static_cast<std::uint8_t>(l));
      raw(n.label[i], l);
    }
    u8(0);
  }
  // One "key=value" string of a TXT record. The value is up to three parts,
  // each cut to its own limit; the whole to the 255 bytes a string may hold.
  struct Part {
    const char* text;
    std::size_t max;
  };
  void txt(const char* key, Part a, Part b = {nullptr, 0}, Part c = {nullptr, 0}) {
    const Part parts[4] = {{key, 255}, a, b, c};
    const std::size_t at = len_;
    u8(0);
    std::size_t total = 0;
    for (const Part& p : parts) {
      if (p.text == nullptr) continue;
      std::size_t l = std::strlen(p.text);
      if (l > p.max) l = p.max;
      if (l > 255 - total) l = 255 - total;
      raw(p.text, l);
      total += l;
    }
    if (ok_) buf_[at] = static_cast<std::uint8_t>(total);
  }
  // Record header up to the data length, which end() fills in.
  std::size_t begin(const Name& owner, std::uint16_t type, std::uint16_t cls, std::uint32_t ttl) {
    name(owner);
    be16(type);
    be16(cls);
    be32(ttl);
    be16(0);
    return len_;
  }
  void end(std::size_t mark) {
    if (!ok_) return;
    const std::size_t n = len_ - mark;
    buf_[mark - 2] = static_cast<std::uint8_t>(n >> 8);
    buf_[mark - 1] = static_cast<std::uint8_t>(n);
  }

 private:
  std::uint8_t* buf_;
  std::size_t cap_;
  std::size_t len_ = 0;
  bool ok_ = true;
};

int countBits(std::uint8_t v) {
  int n = 0;
  for (; v != 0; v &= static_cast<std::uint8_t>(v - 1)) ++n;
  return n;
}

// Signing off and coming back while no client is connected: mdns.h, poll().
constexpr std::uint8_t kReturns = 12;
constexpr std::uint32_t kFirstReturnMs = 5000;
constexpr std::uint32_t kLongestReturnMs = 60000;
constexpr std::uint32_t kAwayMs = 2000;

}  // namespace

MdnsResponder::MdnsResponder(const Identity& identity, Device& device)
    : MdnsResponder(identity, device, Service{}) {}

MdnsResponder::MdnsResponder(const Identity& identity, Device& device, const Service& service)
    : id_(identity), device_(device), svc_(service) {}

bool MdnsResponder::haveAddress() const { return (ip_[0] | ip_[1] | ip_[2] | ip_[3]) != 0; }

void MdnsResponder::readAddress(std::uint32_t now_ms) {
  if (have_read_ && static_cast<std::uint32_t>(now_ms - last_read_ms_) < 250) return;
  Status s;
  device_.status(s, now_ms);
  have_read_ = true;
  last_read_ms_ = now_ms;
  if (std::memcmp(s.ip, ip_, 4) == 0) return;
  std::memcpy(ip_, s.ip, 4);
  alone_ = false;  // the times start over
  if (haveAddress()) {
    // A new address: tell the network twice, one second apart (8.3).
    announce_left_ = 2;
    announce_at_ms_ = now_ms;
  } else {
    announce_left_ = 0;
  }
}

bool MdnsResponder::allowReply(std::uint32_t now_ms) {
  if (!have_window_ || static_cast<std::uint32_t>(now_ms - window_start_ms_) >= 1000) {
    have_window_ = true;
    window_start_ms_ = now_ms;
    window_replies_ = 0;
  }
  if (window_replies_ >= svc_.max_replies_per_s) return false;
  ++window_replies_;
  return true;
}

std::size_t MdnsResponder::build(std::uint8_t answers, std::uint8_t additionals,
                                 bool goodbye) {
  const Name services = {{"_services", "_dns-sd", "_udp", "local"}, 4};
  const Name type = {{svc_.type, svc_.protocol, "local", nullptr}, 3};
  const Name instance = {{id_.name, svc_.type, svc_.protocol, "local"}, 4};
  const Name host = {{id_.name, "local", nullptr, nullptr}, 2};

  Out o(tx_, sizeof(tx_));
  o.be16(0);       // id: zero in multicast responses (18.1)
  o.be16(0x8400);  // response, authoritative
  o.be16(0);       // questions
  o.be16(static_cast<std::uint16_t>(countBits(answers)));
  o.be16(0);       // authority
  o.be16(static_cast<std::uint16_t>(countBits(additionals)));

  const std::uint8_t sections[2] = {answers, additionals};
  for (const std::uint8_t set : sections) {
    if ((set & kPtrServices) != 0) {
      const std::size_t m = o.begin(services, kTypePtr, kClassIn, svc_.other_ttl_s);
      o.name(type);
      o.end(m);
    }
    if ((set & kPtrType) != 0) {
      const std::size_t m =
          o.begin(type, kTypePtr, kClassIn, goodbye ? 0 : svc_.other_ttl_s);
      o.name(instance);
      o.end(m);
    }
    if ((set & kSrv) != 0) {
      const std::size_t m = o.begin(instance, kTypeSrv, kClassIn | kCacheFlush, svc_.host_ttl_s);
      o.be16(0);  // priority
      o.be16(0);  // weight
      o.be16(svc_.port);
      o.name(host);
      o.end(m);
    }
    if ((set & kTxt) != 0) {
      static const char kHex[] = "0123456789abcdef";
      char mac[13];
      for (int i = 0; i < 6; ++i) {
        mac[2 * i] = kHex[id_.mac[i] >> 4];
        mac[2 * i + 1] = kHex[id_.mac[i] & 15];
      }
      mac[12] = 0;
      const std::size_t m = o.begin(instance, kTypeTxt, kClassIn | kCacheFlush, svc_.other_ttl_s);
      // "mac" is the one Home Assistant cannot do without: it is the unique
      // id of the device, and the discovery is dropped when it is missing.
      // The limits are the ones the ESPHome protocol puts on these strings.
      o.txt("mac=", {mac, 12});
      o.txt("friendly_name=", {id_.friendly_name, 120});
      o.txt("version=", {svc_.version, 32});
      o.txt("project_name=", {id_.manufacturer, 20}, {".", 1}, {id_.model, 127});
      o.txt("project_version=", {id_.version, 127});
      static const char kNoise[] = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";
      if (encryption_ == Encryption::Required) o.txt("api_encryption=", {kNoise, 36});
      if (encryption_ == Encryption::Supported) o.txt("api_encryption_supported=", {kNoise, 36});
      o.end(m);
    }
    if ((set & kA) != 0) {
      const std::size_t m = o.begin(host, kTypeA, kClassIn | kCacheFlush, svc_.host_ttl_s);
      o.raw(ip_, 4);
      o.end(m);
    }
    if ((set & kAliasA) != 0 && svc_.alias != nullptr) {
      const Name alias = {{svc_.alias, "local", nullptr, nullptr}, 2};
      const std::size_t m = o.begin(alias, kTypeA, kClassIn | kCacheFlush, svc_.host_ttl_s);
      o.raw(ip_, 4);
      o.end(m);
    }
  }
  return o.ok() ? o.size() : 0;
}

void MdnsResponder::datagram(const std::uint8_t* data, std::size_t len, ByteWriter* reply,
                             std::uint32_t now_ms) {
  if (reply == nullptr || len < 12) return;
  const std::uint16_t flags = u16(data + 2);
  if ((flags & 0x8000) != 0) return;  // a response, ours included
  if ((flags & 0x7800) != 0) return;  // not a standard query
  readAddress(now_ms);
  if (!haveAddress()) return;

  const Name services = {{"_services", "_dns-sd", "_udp", "local"}, 4};
  const Name type = {{svc_.type, svc_.protocol, "local", nullptr}, 3};
  const Name instance = {{id_.name, svc_.type, svc_.protocol, "local"}, 4};
  const Name host = {{id_.name, "local", nullptr, nullptr}, 2};

  const unsigned questions = u16(data + 4);
  const unsigned known = u16(data + 6);
  std::size_t off = 12;
  std::uint8_t answers = 0;
  // A browser can ask for a hundred service types in one datagram. If the
  // transport cut it short, the questions that did arrive are still answered.
  bool cut = false;

  for (unsigned q = 0; q < questions; ++q) {
    std::size_t next = 0;
    const int is_services = matchName(data, len, off, services, &next);
    if (is_services < 0 || next + 4 > len) {
      cut = true;
      break;
    }
    const bool is_type = matchName(data, len, off, type, &next) == 1;
    const bool is_instance = matchName(data, len, off, instance, &next) == 1;
    const bool is_host = matchName(data, len, off, host, &next) == 1;
    bool is_alias = false;
    if (svc_.alias != nullptr) {
      const Name alias = {{svc_.alias, "local", nullptr, nullptr}, 2};
      is_alias = matchName(data, len, off, alias, &next) == 1;
    }
    const std::uint16_t qtype = u16(data + next);
    // The top bit asks for a unicast answer (5.4); answering to the group is
    // always allowed, and that is what this responder does.
    const std::uint16_t qclass = u16(data + next + 2) & 0x7FFF;
    off = next + 4;
    if (qclass != kClassIn && qclass != kClassAny) continue;
    const bool any = qtype == kTypeAny;
    if (is_services == 1 && (any || qtype == kTypePtr)) answers |= kPtrServices;
    if (is_type && (any || qtype == kTypePtr)) answers |= kPtrType;
    if (is_instance && (any || qtype == kTypeSrv)) answers |= kSrv;
    if (is_instance && (any || qtype == kTypeTxt)) answers |= kTxt;
    if (is_host && (any || qtype == kTypeA)) answers |= kA;
    if (is_alias && (any || qtype == kTypeA)) answers |= kAliasA;
  }
  if (answers == 0) return;

  // Known-answer suppression (7.1): the asker lists what it already holds;
  // an answer it has, with at least half its lifetime left, is not repeated.
  for (unsigned k = 0; k < known && !cut; ++k) {
    std::size_t next = 0;
    const int owner_is_type = matchName(data, len, off, type, &next);
    if (owner_is_type < 0 || next + 10 > len) break;
    const bool owner_is_services = matchName(data, len, off, services, &next) == 1;
    const std::uint16_t rtype = u16(data + next);
    const std::uint32_t ttl = u32(data + next + 4);
    const std::size_t rdlen = u16(data + next + 8);
    const std::size_t rdata = next + 10;
    if (rdata + rdlen > len) break;
    if (rtype == kTypePtr && ttl >= svc_.other_ttl_s / 2) {
      std::size_t ignored = 0;
      if (owner_is_type == 1 && matchName(data, len, rdata, instance, &ignored) == 1) {
        answers &= static_cast<std::uint8_t>(~kPtrType);
      }
      if (owner_is_services && matchName(data, len, rdata, type, &ignored) == 1) {
        answers &= static_cast<std::uint8_t>(~kPtrServices);
      }
    }
    off = rdata + rdlen;
  }
  if (answers == 0) return;

  // What the asker will want next goes along as additional records, so that
  // one reply is enough to connect (RFC 6763, 12).
  std::uint8_t additionals = 0;
  if ((answers & kPtrType) != 0) additionals |= kSrv | kTxt | kA;
  if ((answers & kSrv) != 0) additionals |= kA;
  additionals &= static_cast<std::uint8_t>(~answers);

  if (!allowReply(now_ms)) return;
  const std::size_t n = build(answers, additionals);
  if (n != 0) reply->write(tx_, n);
}

void MdnsResponder::setEncryption(Encryption encryption) {
  if (encryption == encryption_) return;
  encryption_ = encryption;
  announce_left_ = 2;
  announce_at_ms_ = last_read_ms_;  // due at the next poll()
}

void MdnsResponder::poll(std::uint32_t now_ms, ByteWriter& group, bool client_connected) {
  readAddress(now_ms);
  if (!haveAddress()) return;

  if (client_connected) {
    alone_ = false;
  } else if (!alone_) {
    alone_ = true;
    return_left_ = kReturns;
    return_wait_ms_ = kFirstReturnMs;
    return_at_ms_ = now_ms + return_wait_ms_;
  }

  if (announce_left_ != 0) {
    if (static_cast<std::int32_t>(now_ms - announce_at_ms_) < 0) return;
    std::uint8_t all = kPtrServices | kPtrType | kSrv | kTxt | kA;
    if (svc_.alias != nullptr) all |= kAliasA;
    const std::size_t n = build(all, 0);
    if (n != 0 && group.write(tx_, n)) {
      --announce_left_;
      announce_at_ms_ = now_ms + 1000;
    }
    return;
  }

  if (!alone_ || return_left_ == 0) return;
  if (static_cast<std::int32_t>(now_ms - return_at_ms_) < 0) return;
  const std::size_t n = build(kPtrType, 0, true);
  if (n == 0 || !group.write(tx_, n)) return;
  --return_left_;
  return_wait_ms_ = return_wait_ms_ * 2 < kLongestReturnMs ? return_wait_ms_ * 2 : kLongestReturnMs;
  return_at_ms_ = now_ms + return_wait_ms_;
  // Listeners drop the service one second after a goodbye (10.1). Then it is
  // new to them.
  announce_left_ = 1;
  announce_at_ms_ = now_ms + kAwayMs;
}

}  // namespace ha
}  // namespace netdmd
