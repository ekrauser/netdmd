// When the display uses WiFi: only while the wired link is down. Wired
// Ethernet is the main transport, and one interface at a time keeps LwIP's
// routing unambiguous.
#pragma once

#include <cstdint>

namespace netif_esp {

// The cable has to be out this long before WiFi starts. Longer than Ethernet
// auto-negotiation, so a wired display never touches the radio at power-up.
constexpr std::uint32_t kWiredLossMs = 5000;
// The wired link has to hold this long before WiFi is dropped again.
constexpr std::uint32_t kWiredBackMs = 2000;

class Failover {
 public:
  // Call with the wired link's state; returns whether WiFi should be on.
  bool update(bool wired_up, std::uint32_t now_ms) {
    if (!started_ || wired_up != last_) {
      started_ = true;
      last_ = wired_up;
      since_ = now_ms;
    }
    const std::uint32_t held = now_ms - since_;
    if (wired_up && held >= kWiredBackMs) want_wifi_ = false;
    if (!wired_up && held >= kWiredLossMs) want_wifi_ = true;
    return want_wifi_;
  }

 private:
  bool started_ = false;
  bool last_ = false;
  bool want_wifi_ = false;
  std::uint32_t since_ = 0;
};

}  // namespace netif_esp
