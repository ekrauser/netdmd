// DHCP answers for a link with one other machine on it (RFC 2131, 2132): the
// PC at the other end of the USB cable. It always gets the same address.
//
// The answers name no router and no name server, on purpose: a PC that was
// given either would send its internet traffic to the display.
//
// No I/O and no state. The caller receives on UDP port 67 of that link only
// and sends what comes out. docs/usb.md.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace dhcp {

constexpr std::uint16_t kServerPort = 67;
constexpr std::uint16_t kClientPort = 68;
// Room for any answer.
constexpr std::size_t kReplyBytes = 300;

struct Config {
  std::uint8_t server[4];  // this end of the link
  std::uint8_t client[4];  // what the other end gets
  std::uint8_t mask[4];
  std::uint32_t lease_s;
};

enum class SendTo : std::uint8_t {
  Nobody,     // no answer
  Broadcast,  // 255.255.255.255: the client has no address yet
  Client,     // the address the client says it has, always Config::client
};

struct Reply {
  SendTo to = SendTo::Nobody;
  std::size_t bytes = 0;
};

// Answers one datagram. out has room for kReplyBytes and may not overlap
// data. Anything that is not a well-formed request gets no answer.
Reply answer(const Config& cfg, const std::uint8_t* data, std::size_t len, std::uint8_t* out);

}  // namespace dhcp
}  // namespace netdmd
