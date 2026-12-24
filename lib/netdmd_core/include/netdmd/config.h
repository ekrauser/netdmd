// Fixed settings shared by the board build and the simulator. Runtime
// configuration (SD card, flash) comes later and overrides these.
#pragma once

#include <cstdint>

namespace netdmd {
namespace config {

constexpr const char* kHostname = "netdmd";

// DDP, the UDP pixel protocol WLED uses (http://www.3waylabs.com/ddp/).
constexpr std::uint16_t kDdpPort = 4048;
// libdmdutil's dmdserver frame protocol ("DMDStream"), raw TCP.
constexpr std::uint16_t kDmdStreamPort = 6789;
// ZeDMD network transport. The zedmd module owns the exact set of ports.
constexpr std::uint16_t kZeDmdPort = 3333;

// A source that has sent nothing for this long is no longer live.
constexpr std::uint32_t kStreamTimeoutMs = 10000;
constexpr std::uint32_t kPinballTimeoutMs = 10000;

}  // namespace config
}  // namespace netdmd
