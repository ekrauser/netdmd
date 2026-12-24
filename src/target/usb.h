// The USB port beside the Ethernet jack: a network adapter for the PC it is
// plugged into, with the display at the other end. Everything that listens on
// the network listens here too. See docs/usb.md.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace platform {

// Adds the interface to LwIP. After netBegin(). The port itself starts in
// usbService(), once the board runs on its accurate clock.
void usbBegin(const char* hostname);
// Call on every pass of the main loop.
void usbService(std::uint32_t now_ms);
// A PC has set the adapter up and is awake.
bool usbReady();
// The display's address on this link, first octet first.
void usbAddress(std::uint8_t out[4]);
void usbLogStatus();
// Adds " usb=..." for the network status.
void usbDescribe(char* out, std::size_t cap);

}  // namespace platform
}  // namespace netdmd
