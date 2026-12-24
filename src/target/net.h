// The Ethernet interface: LwIP, the Nucleo's MAC and PHY, DHCP.
// See docs/platform.md, "Ethernet".
//
// LwIP is called from the main loop only. Nothing here uses a timer or an
// interrupt: netService() polls the MAC for received frames and runs LwIP's
// timers.
#pragma once

#include <cstddef>
#include <cstdint>

struct netif;

namespace netdmd {
namespace platform {

struct NetCounters {
  std::uint32_t rx_frames = 0;        // frames handed to LwIP
  std::uint32_t rx_ring_full = 0;     // frames the MAC dropped: receive ring full
  std::uint32_t rx_fifo_overflow = 0; // frames the MAC dropped: its FIFO overflowed
  std::uint32_t link_ups = 0;
  std::uint32_t link_downs = 0;
  std::uint32_t rx_burst_max = 0;     // most frames taken in one netService() call
};

// Starts LwIP and the interface and asks for an address in the background.
// Blocks while the vendor driver resets the PHY and waits for a link: about
// 3 s with a cable, about 5.5 s without one. Returns false if the MAC did not
// come up (a hardware fault); the rest of the firmware carries on without a
// network.
bool netBegin(const char* hostname);

// Call on every pass of the main loop.
void netService(std::uint32_t now_ms);

bool netLinkUp();
// Link up and an address bound.
bool netReady();
// The interface address as dotted text, "0.0.0.0" without one.
const char* netAddressText();
// The address, first octet first, as the idle network screen takes it. False
// without one.
bool netAddressOctets(std::uint8_t out[4]);
// The interface's MAC address. Set by netBegin().
void netMacAddress(std::uint8_t out[6]);
const NetCounters& netCounters();
// LwIP's interface for the cable.
struct netif* netInterface();
// Bench aid: acts as if the cable were pulled, by switching the PHY off, so
// that WiFi can be tested without touching the board. Ends by itself after
// ten minutes. Calling it again with true starts the ten minutes anew.
void netCableTest(bool pulled);
bool netCableTestOn();
// LwIP's memory high-water marks and drop counts, on the console.
void netLogStatus();

}  // namespace platform
}  // namespace netdmd
