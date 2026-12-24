// Updates over the network, on this board: the two firmware slots, the
// receiver on TCP port 3240, and the trial of a new version, WiFi module
// included. docs/updates.md; lib/slots and
// lib/update do the work.
#pragma once

#include <cstdint>

#include "netdmd/update.h"

namespace netdmd {
namespace platform {

// Makes version() the one in the header of the slot this code runs from.
// First thing in setup().
void updateVersion();
// After ccmBegin().
void updateBegin();
bool updateListen();
// Call on every pass of the main loop, after the network. A restart waits
// while the pinball host is sending.
void updatePoll(std::uint32_t now_ms, bool pinball);
void updateLogStatus();

// The WiFi module's firmware that this version carries, in the running slot.
struct ModuleImage {
  const std::uint8_t* data = nullptr;
  std::uint32_t size = 0;
  std::uint32_t build = 0;
};
ModuleImage moduleImage();

}  // namespace platform
}  // namespace netdmd
