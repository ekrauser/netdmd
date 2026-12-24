// The SNTP request and the checks on its answer (RFC 4330).
// No Arduino, STM32 or LwIP headers: this compiles on the host.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace netdmd {
namespace platform {
namespace sntp {

constexpr std::size_t kPacketBytes = 48;
constexpr std::uint16_t kPort = 123;

// Seconds from 1900-01-01 (the NTP epoch) to 1970-01-01.
constexpr std::uint64_t kNtpToUnixSeconds = 2208988800ULL;
// An answer dated before this is a server that does not know the time.
constexpr std::int64_t kEarliestPlausibleUnixMs = 1735689600LL * 1000;  // 2025-01-01

enum class Verdict : std::uint8_t {
  Ok,
  TooShort,
  NotAServerReply,  // wrong mode or version
  NotOurRequest,    // the originate timestamp is not the cookie we sent
  Unsynchronised,   // leap indicator 3, or stratum outside 1 to 15
  KissOfDeath,      // stratum 0: the server asks us to back off
  Implausible,      // no transmit time, or a date before 2025
};

struct Reply {
  std::int64_t server_tx_unix_ms = 0;  // when the server sent the answer
  std::uint32_t server_hold_ms = 0;    // how long the server held the request
  std::uint8_t stratum = 0;
};

inline std::uint32_t be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

inline void putBe32(std::uint8_t* p, std::uint32_t v) {
  p[0] = static_cast<std::uint8_t>(v >> 24);
  p[1] = static_cast<std::uint8_t>(v >> 16);
  p[2] = static_cast<std::uint8_t>(v >> 8);
  p[3] = static_cast<std::uint8_t>(v);
}

// An NTP timestamp (seconds since 1900 and a binary fraction) in milliseconds
// since 1970. The 32-bit seconds wrap in February 2036: a value with the top
// bit clear is taken to be after the wrap, which is right until 2104.
inline std::int64_t ntpToUnixMs(std::uint32_t seconds, std::uint32_t fraction) {
  std::uint64_t s = seconds;
  if ((seconds & 0x80000000u) == 0) s += 0x100000000ULL;
  const std::int64_t unix_s = static_cast<std::int64_t>(s - kNtpToUnixSeconds);
  const std::uint32_t ms =
      static_cast<std::uint32_t>((static_cast<std::uint64_t>(fraction) * 1000) >> 32);
  return unix_s * 1000 + ms;
}

// A client request. The cookie goes out as the transmit timestamp; the server
// copies it into the originate field of its answer, which ties the answer to
// this request. It need not be the time, and before the first answer there is
// no time to send.
inline void buildRequest(std::uint8_t out[kPacketBytes], std::uint32_t cookie_hi,
                         std::uint32_t cookie_lo) {
  std::memset(out, 0, kPacketBytes);
  out[0] = 0x23;  // no leap warning, version 4, mode 3 (client)
  putBe32(out + 40, cookie_hi);
  putBe32(out + 44, cookie_lo);
}

inline Verdict parseReply(const std::uint8_t* in, std::size_t len, std::uint32_t cookie_hi,
                          std::uint32_t cookie_lo, Reply& out) {
  if (len < kPacketBytes) return Verdict::TooShort;
  const std::uint8_t leap = in[0] >> 6;
  const std::uint8_t version = (in[0] >> 3) & 0x07;
  const std::uint8_t mode = in[0] & 0x07;
  if (mode != 4 || version < 3 || version > 4) return Verdict::NotAServerReply;
  if (be32(in + 24) != cookie_hi || be32(in + 28) != cookie_lo) return Verdict::NotOurRequest;
  const std::uint8_t stratum = in[1];
  if (stratum == 0) return Verdict::KissOfDeath;
  if (leap == 3 || stratum > 15) return Verdict::Unsynchronised;

  const std::uint32_t rx_s = be32(in + 32);
  const std::uint32_t rx_f = be32(in + 36);
  const std::uint32_t tx_s = be32(in + 40);
  const std::uint32_t tx_f = be32(in + 44);
  if (tx_s == 0 && tx_f == 0) return Verdict::Implausible;

  const std::int64_t tx_ms = ntpToUnixMs(tx_s, tx_f);
  if (tx_ms < kEarliestPlausibleUnixMs) return Verdict::Implausible;
  const std::int64_t rx_ms = ntpToUnixMs(rx_s, rx_f);
  const std::int64_t hold = tx_ms - rx_ms;

  out.server_tx_unix_ms = tx_ms;
  // A hold outside 0 to 10 s is a server with a broken receive stamp: ignore it.
  out.server_hold_ms = (hold >= 0 && hold <= 10000) ? static_cast<std::uint32_t>(hold) : 0;
  out.stratum = stratum;
  return Verdict::Ok;
}

// UTC at the instant the answer arrived: the server's transmit time plus half
// of the time the two packets spent on the network.
inline std::int64_t utcAtArrival(const Reply& r, std::uint32_t round_trip_ms) {
  const std::uint32_t on_wire =
      round_trip_ms > r.server_hold_ms ? round_trip_ms - r.server_hold_ms : 0;
  return r.server_tx_unix_ms + on_wire / 2;
}

}  // namespace sntp
}  // namespace platform
}  // namespace netdmd
