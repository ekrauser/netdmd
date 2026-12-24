// The link protocol between the board (host) and the ESP-12 (module), version 1.
// docs/wifi.md has the description; this file is the definition.
//
// On the wire a frame is  COBS( type | payload | CRC-16 big-endian )  0x00.
// Multi-byte fields inside payloads are little-endian.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netif_esp {

constexpr std::uint8_t kProtoVersion = 1;

// One Ethernet II frame without its FCS: 14 header bytes, at most 1500 more.
constexpr std::size_t kMinEthFrame = 14;
constexpr std::size_t kMaxEthFrame = 1514;
constexpr std::size_t kMaxPayload = kMaxEthFrame;
// type + payload + CRC.
constexpr std::size_t kMaxDecoded = 1 + kMaxPayload + 2;
// COBS of that plus the terminating zero.
constexpr std::size_t kMaxWire = kMaxDecoded + kMaxDecoded / 254 + 1 + 1;

enum class MsgType : std::uint8_t {
  Ethernet = 0x01,        // both ways: one Ethernet II frame, no FCS
  Hello = 0x10,           // host to module: I am alive, and what I want
  SetBaud = 0x11,         // host to module: switch your UART divider
  SetCredentials = 0x12,  // host to module
  Command = 0x13,         // host to module
  Status = 0x20,          // module to host: answer to every Hello, and on change
  BaudAck = 0x21,         // module to host: sent at the old rate, then it switches
  Log = 0x22,             // module to host: one line of text
};

enum class ModuleState : std::uint8_t {
  RadioOff = 0,       // the host has not asked for the radio
  NoCredentials = 1,  // asked, but there is no network to join
  Connecting = 2,
  Connected = 3,      // associated: Ethernet frames flow
  Portal = 4,         // serving the setup access point
};

namespace hello_flag {
constexpr std::uint8_t kRadioOn = 0x01;
// The module may open its setup access point while it has no credentials.
constexpr std::uint8_t kPortalAllowed = 0x02;
// The board is ready for Ethernet frames from the air. Clear while the link
// is being brought up: the module then queues nothing but its answers, so
// that they are neither delayed nor crowded out.
constexpr std::uint8_t kForward = 0x04;
}  // namespace hello_flag

namespace status_flag {
constexpr std::uint8_t kHasCredentials = 0x01;
constexpr std::uint8_t kPortalActive = 0x02;
// The module has checked the CRC of its own flash image, and the result.
constexpr std::uint8_t kImageChecked = 0x04;
constexpr std::uint8_t kImageOk = 0x08;
}  // namespace status_flag

enum class Command : std::uint8_t {
  ForgetCredentials = 1,
  Reboot = 2,
};

constexpr std::size_t kMaxSsid = 32;
constexpr std::size_t kMaxPassphrase = 64;  // 8 to 63 characters, or 64 hex digits

struct Hello {
  std::uint8_t proto = kProtoVersion;
  std::uint8_t flags = 0;
};

struct ModuleStatus {
  std::uint8_t proto = 0;
  ModuleState state = ModuleState::RadioOff;
  std::uint8_t flags = 0;
  std::int8_t rssi = 0;             // dBm, 0 when not connected
  std::uint8_t channel = 0;
  std::uint8_t last_reason = 0;     // 802.11 reason code of the last disconnect
  std::uint8_t mac[6] = {};         // station MAC address
  std::uint32_t fw_build = 0;       // identifies the module firmware build
  std::uint32_t uptime_ms = 0;      // module clock, crystal accurate
  std::uint16_t dropped_to_host = 0;  // frames from the air that did not fit the UART queue
  std::uint16_t dropped_to_air = 0;   // frames from the host the radio did not take
  std::uint16_t rx_errors = 0;        // bad frames the module saw on the UART
  std::uint8_t ssid_len = 0;
  char ssid[kMaxSsid + 1] = {};     // the network joined or being joined, NUL terminated
};

struct Credentials {
  bool persist = true;  // false: keep in the module's RAM only
  std::uint8_t ssid_len = 0;
  char ssid[kMaxSsid + 1] = {};
  std::uint8_t pass_len = 0;
  char pass[kMaxPassphrase + 1] = {};
};

constexpr std::size_t kHelloLen = 2;
constexpr std::size_t kStatusFixedLen = 27;
constexpr std::size_t kStatusMaxLen = kStatusFixedLen + kMaxSsid;
constexpr std::size_t kCredentialsMaxLen = 3 + kMaxSsid + kMaxPassphrase;
constexpr std::size_t kMaxControlPayload = kCredentialsMaxLen;

// Encoders return the payload length, or 0 if cap is too small or the value is
// not valid. Decoders return false on a payload that is too short or not valid;
// trailing bytes they do not know are ignored, so a later version can add
// fields.
std::size_t encode_hello(const Hello& in, std::uint8_t* out, std::size_t cap);
bool decode_hello(const std::uint8_t* in, std::size_t len, Hello* out);

std::size_t encode_status(const ModuleStatus& in, std::uint8_t* out,
                          std::size_t cap);
bool decode_status(const std::uint8_t* in, std::size_t len, ModuleStatus* out);

std::size_t encode_credentials(const Credentials& in, std::uint8_t* out,
                               std::size_t cap);
bool decode_credentials(const std::uint8_t* in, std::size_t len,
                        Credentials* out);

// Fills a Credentials from C strings. False if the SSID is empty or too long,
// or the passphrase is neither empty (open network) nor 8 to 64 characters.
bool make_credentials(const char* ssid, const char* passphrase, bool persist,
                      Credentials* out);

std::size_t encode_u32(std::uint32_t v, std::uint8_t* out, std::size_t cap);
bool decode_u32(const std::uint8_t* in, std::size_t len, std::uint32_t* out);

}  // namespace netif_esp
