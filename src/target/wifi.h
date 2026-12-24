// WiFi as a second way onto the network, through the shield's ESP-12.
// docs/wifi.md has the design; lib/netif_esp does
// the work. It runs only while the network cable is out.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/update.h"

namespace netdmd {
namespace platform {

// Call after netBegin() and before anything listens: a multicast group is
// joined on the interfaces there are at that moment. False if there is no
// room for it; the board then works as without WiFi.
//
// image: the module's firmware as this version of the board carries it, or
// null; build: what the module reports when it runs that.
bool wifiBegin(const char* hostname, const std::uint8_t* image, std::uint32_t size,
               std::uint32_t build);
// Call on every pass of the main loop.
void wifiPoll(std::uint32_t now_ms);
// Associated, and an address bound.
bool wifiReady();
// The board's clock has changed its rate: measure it again and choose the
// link's speed anew.
void wifiClockChanged(std::uint32_t now_ms);
// The module is being programmed: no time to change the clock.
bool wifiProgramming();
// Brings the module to that firmware if it runs another or none, cable or
// not. False if it cannot start right now.
bool wifiStartCheck(std::uint32_t now_ms);
// What came of it. Checking until then.
update::Module wifiModule();
// WiFi is in use and the module does not run that firmware, or does not
// answer.
bool wifiModuleIsOff();
void wifiLogStatus();
// The link to the module in a few words, for the update tool's status. Empty
// while WiFi is not in use.
void wifiDescribe(char* out, std::size_t cap);

// The board is on the network, by cable or by WiFi.
bool onNetwork();
// The address it can be reached at right now, first octet first. Without
// any: the one the cable last had, or false.
bool boardAddress(std::uint8_t out[4]);

}  // namespace platform
}  // namespace netdmd
