#include "netif_esp/protocol.h"

#include <cstring>

namespace netif_esp {

namespace {

void put16(std::uint8_t* p, std::uint16_t v) {
  p[0] = static_cast<std::uint8_t>(v);
  p[1] = static_cast<std::uint8_t>(v >> 8);
}

void put32(std::uint8_t* p, std::uint32_t v) {
  p[0] = static_cast<std::uint8_t>(v);
  p[1] = static_cast<std::uint8_t>(v >> 8);
  p[2] = static_cast<std::uint8_t>(v >> 16);
  p[3] = static_cast<std::uint8_t>(v >> 24);
}

std::uint16_t get16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t get32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

bool passphrase_len_ok(std::size_t n) {
  return n == 0 || (n >= 8 && n <= kMaxPassphrase);
}

}  // namespace

std::size_t encode_hello(const Hello& in, std::uint8_t* out, std::size_t cap) {
  if (cap < kHelloLen) return 0;
  out[0] = in.proto;
  out[1] = in.flags;
  return kHelloLen;
}

bool decode_hello(const std::uint8_t* in, std::size_t len, Hello* out) {
  if (len < kHelloLen) return false;
  out->proto = in[0];
  out->flags = in[1];
  return true;
}

// Status layout:
//   0 proto   1 state   2 flags   3 rssi   4 channel   5 last_reason
//   6..11 mac   12..15 fw_build   16..19 uptime_ms
//   20..21 dropped_to_host   22..23 dropped_to_air   24..25 rx_errors
//   26 ssid_len   27.. ssid
std::size_t encode_status(const ModuleStatus& in, std::uint8_t* out,
                          std::size_t cap) {
  if (in.ssid_len > kMaxSsid) return 0;
  const std::size_t total = kStatusFixedLen + in.ssid_len;
  if (cap < total) return 0;
  out[0] = in.proto;
  out[1] = static_cast<std::uint8_t>(in.state);
  out[2] = in.flags;
  out[3] = static_cast<std::uint8_t>(in.rssi);
  out[4] = in.channel;
  out[5] = in.last_reason;
  std::memcpy(out + 6, in.mac, 6);
  put32(out + 12, in.fw_build);
  put32(out + 16, in.uptime_ms);
  put16(out + 20, in.dropped_to_host);
  put16(out + 22, in.dropped_to_air);
  put16(out + 24, in.rx_errors);
  out[26] = in.ssid_len;
  std::memcpy(out + kStatusFixedLen, in.ssid, in.ssid_len);
  return total;
}

bool decode_status(const std::uint8_t* in, std::size_t len, ModuleStatus* out) {
  if (len < kStatusFixedLen) return false;
  const std::uint8_t ssid_len = in[26];
  if (ssid_len > kMaxSsid || len < kStatusFixedLen + ssid_len) return false;
  if (in[1] > static_cast<std::uint8_t>(ModuleState::Portal)) return false;
  out->proto = in[0];
  out->state = static_cast<ModuleState>(in[1]);
  out->flags = in[2];
  out->rssi = static_cast<std::int8_t>(in[3]);
  out->channel = in[4];
  out->last_reason = in[5];
  std::memcpy(out->mac, in + 6, 6);
  out->fw_build = get32(in + 12);
  out->uptime_ms = get32(in + 16);
  out->dropped_to_host = get16(in + 20);
  out->dropped_to_air = get16(in + 22);
  out->rx_errors = get16(in + 24);
  out->ssid_len = ssid_len;
  std::memcpy(out->ssid, in + kStatusFixedLen, ssid_len);
  out->ssid[ssid_len] = '\0';
  return true;
}

// Credentials layout: 0 flags (bit 0 persist)   1 ssid_len   ssid
//                     then pass_len   passphrase
std::size_t encode_credentials(const Credentials& in, std::uint8_t* out,
                               std::size_t cap) {
  if (in.ssid_len == 0 || in.ssid_len > kMaxSsid) return 0;
  if (!passphrase_len_ok(in.pass_len)) return 0;
  const std::size_t total = 3u + in.ssid_len + in.pass_len;
  if (cap < total) return 0;
  out[0] = in.persist ? 1 : 0;
  out[1] = in.ssid_len;
  std::memcpy(out + 2, in.ssid, in.ssid_len);
  out[2 + in.ssid_len] = in.pass_len;
  std::memcpy(out + 3 + in.ssid_len, in.pass, in.pass_len);
  return total;
}

bool decode_credentials(const std::uint8_t* in, std::size_t len,
                        Credentials* out) {
  if (len < 3) return false;
  const std::uint8_t ssid_len = in[1];
  if (ssid_len == 0 || ssid_len > kMaxSsid) return false;
  if (len < 3u + ssid_len) return false;
  const std::uint8_t pass_len = in[2 + ssid_len];
  if (!passphrase_len_ok(pass_len)) return false;
  if (len < 3u + ssid_len + pass_len) return false;
  out->persist = (in[0] & 1) != 0;
  out->ssid_len = ssid_len;
  std::memcpy(out->ssid, in + 2, ssid_len);
  out->ssid[ssid_len] = '\0';
  out->pass_len = pass_len;
  std::memcpy(out->pass, in + 3 + ssid_len, pass_len);
  out->pass[pass_len] = '\0';
  return true;
}

bool make_credentials(const char* ssid, const char* passphrase, bool persist,
                      Credentials* out) {
  if (ssid == nullptr) return false;
  if (passphrase == nullptr) passphrase = "";
  const std::size_t ssid_len = std::strlen(ssid);
  const std::size_t pass_len = std::strlen(passphrase);
  if (ssid_len == 0 || ssid_len > kMaxSsid) return false;
  if (!passphrase_len_ok(pass_len)) return false;
  out->persist = persist;
  out->ssid_len = static_cast<std::uint8_t>(ssid_len);
  std::memcpy(out->ssid, ssid, ssid_len + 1);
  out->pass_len = static_cast<std::uint8_t>(pass_len);
  std::memcpy(out->pass, passphrase, pass_len + 1);
  return true;
}

std::size_t encode_u32(std::uint32_t v, std::uint8_t* out, std::size_t cap) {
  if (cap < 4) return 0;
  put32(out, v);
  return 4;
}

bool decode_u32(const std::uint8_t* in, std::size_t len, std::uint32_t* out) {
  if (len < 4) return false;
  *out = get32(in);
  return true;
}

}  // namespace netif_esp
