// See netdmd/dhcp_server.h. Written from RFC 2131 (section numbers below) and
// RFC 2132.
#include "netdmd/dhcp_server.h"

#include <cstring>

namespace netdmd {
namespace dhcp {
namespace {

// The fixed part of a message.
constexpr std::size_t kOp = 0;
constexpr std::size_t kHardwareType = 1;
constexpr std::size_t kHardwareLength = 2;
constexpr std::size_t kTransaction = 4;
constexpr std::size_t kFlags = 10;
constexpr std::size_t kClientAddress = 12;  // ciaddr
constexpr std::size_t kYourAddress = 16;    // yiaddr
constexpr std::size_t kRelayAddress = 24;   // giaddr
constexpr std::size_t kHardwareAddress = 28;
constexpr std::size_t kCookie = 236;
constexpr std::size_t kOptions = 240;

constexpr std::uint8_t kMagic[4] = {99, 130, 83, 99};

enum : std::uint8_t {
  kOptPad = 0,
  kOptMask = 1,
  kOptRequestedAddress = 50,
  kOptLease = 51,
  kOptType = 53,
  kOptServer = 54,
  kOptRenewal = 58,
  kOptRebinding = 59,
  kOptEnd = 255,
};

enum : std::uint8_t {
  kDiscover = 1,
  kOffer = 2,
  kRequest = 3,
  kAck = 5,
  kNak = 6,
  kInform = 8,
};

struct Options {
  std::uint8_t type = 0;
  const std::uint8_t* requested = nullptr;
  const std::uint8_t* server = nullptr;
};

// False if an option runs past the end of the message.
bool read(const std::uint8_t* p, const std::uint8_t* end, Options& out) {
  while (p < end) {
    const std::uint8_t code = *p++;
    if (code == kOptPad) continue;
    if (code == kOptEnd) return true;
    if (p == end) return false;
    const std::size_t n = *p++;
    if (static_cast<std::size_t>(end - p) < n) return false;
    if (code == kOptType && n == 1) out.type = *p;
    if (code == kOptRequestedAddress && n == 4) out.requested = p;
    if (code == kOptServer && n == 4) out.server = p;
    p += n;
  }
  return true;  // no end mark: accepted, everything was in bounds
}

class Writer {
 public:
  explicit Writer(std::uint8_t* at) : at_(at) {}
  void bytes(std::uint8_t code, const std::uint8_t* data, std::uint8_t n) {
    *at_++ = code;
    *at_++ = n;
    std::memcpy(at_, data, n);
    at_ += n;
  }
  void number(std::uint8_t code, std::uint32_t v) {
    const std::uint8_t b[4] = {static_cast<std::uint8_t>(v >> 24),
                               static_cast<std::uint8_t>(v >> 16),
                               static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)};
    bytes(code, b, 4);
  }
  void end() { *at_++ = kOptEnd; }

 private:
  std::uint8_t* at_;
};

bool same(const std::uint8_t* a, const std::uint8_t* b) { return std::memcmp(a, b, 4) == 0; }

bool isZero(const std::uint8_t* a) { return (a[0] | a[1] | a[2] | a[3]) == 0; }

}  // namespace

Reply answer(const Config& cfg, const std::uint8_t* data, std::size_t len, std::uint8_t* out) {
  Reply reply;
  if (data == nullptr || len < kOptions) return reply;
  if (data[kOp] != 1 || data[kHardwareType] != 1 || data[kHardwareLength] != 6) return reply;
  if (!same(data + kCookie, kMagic)) return reply;
  // Relayed from another network: not on a USB cable.
  if (!isZero(data + kRelayAddress)) return reply;
  Options opt;
  if (!read(data + kOptions, data + len, opt)) return reply;

  const std::uint8_t* const has = data + kClientAddress;
  std::uint8_t type = 0;
  switch (opt.type) {
    case kDiscover:
      type = kOffer;
      break;
    case kRequest: {
      // It took another server's offer (4.3.2).
      if (opt.server != nullptr && !same(opt.server, cfg.server)) return reply;
      const std::uint8_t* const wants = opt.requested != nullptr ? opt.requested : has;
      // An address from another network, remembered by the PC: refused, and the
      // client starts over at once instead of when its timer runs out.
      type = same(wants, cfg.client) ? kAck : kNak;
      break;
    }
    case kInform:
      if (!same(has, cfg.client)) return reply;
      type = kAck;
      break;
    default:  // decline, release, and what only a server sends
      return reply;
  }

  std::memset(out, 0, kReplyBytes);
  out[kOp] = 2;
  out[kHardwareType] = 1;
  out[kHardwareLength] = 6;
  std::memcpy(out + kTransaction, data + kTransaction, 4);
  std::memcpy(out + kFlags, data + kFlags, 2);
  std::memcpy(out + kHardwareAddress, data + kHardwareAddress, 16);
  std::memcpy(out + kCookie, kMagic, 4);

  Writer w(out + kOptions);
  w.bytes(kOptType, &type, 1);
  w.bytes(kOptServer, cfg.server, 4);
  if (type != kNak) {
    w.bytes(kOptMask, cfg.mask, 4);
    if (opt.type == kInform) {
      // It has its address already: neither that nor a lease (4.3.5).
      std::memcpy(out + kClientAddress, has, 4);
    } else {
      std::memcpy(out + kYourAddress, cfg.client, 4);
      if (type == kAck) std::memcpy(out + kClientAddress, has, 4);
      w.number(kOptLease, cfg.lease_s);
      w.number(kOptRenewal, cfg.lease_s / 2);
      w.number(kOptRebinding, cfg.lease_s / 8 * 7);
    }
  }
  w.end();

  reply.bytes = kReplyBytes;
  // To the client's own address only if it is using it (4.1).
  reply.to = type == kAck && same(has, cfg.client) ? SendTo::Client : SendTo::Broadcast;
  return reply;
}

}  // namespace dhcp
}  // namespace netdmd
