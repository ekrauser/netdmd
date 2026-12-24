// The board firmware's view of the optional WiFi: one object, begin() once,
// poll() every pass of the main loop. docs/wifi.md, "Adding it to the board
// firmware", has the lines to add and what the platform has to provide.
//
// Everything here returns at once. With the module missing, unconfigured or
// dead, poll() costs microseconds and the wired display is untouched.
#pragma once

#if !defined(ARDUINO_ARCH_STM32)
#error "netif_esp/esp_wifi.h is the board side: include it from the STM32 firmware only"
#endif

#include <cstddef>
#include <cstdint>

#include "lwip/netif.h"
#include "netif_esp/controller.h"
#include "netif_esp/failover.h"
#include "netif_esp/rom_loader.h"

namespace netif_esp {

class Usart2Port;

struct EspWifiConfig {
  // Upper limit for the link's baud rate. The rate used is the fastest pair
  // of dividers at or below it that both chips can produce.
  std::uint32_t max_baud = 2500000;
  // Lets a module with no network stored open its setup access point.
  bool portal_allowed = true;
  // The module's firmware, in memory that stays valid. Null: the board cannot
  // program the module.
  const std::uint8_t* image = nullptr;
  std::uint32_t image_size = 0;
  std::uint32_t image_build = 0;
  // Program the module unasked when it does not answer or runs another
  // build. Leave false until the first programming has been done by hand.
  bool auto_update = false;
  // DHCP host name on the wireless network. Must stay valid.
  const char* hostname = "netdmd";
  // The wired interface, when its MAC inserts checksums in hardware, as
  // STM32Ethernet's always does (pass &gnetif). LwIP has to be built with
  // software checksums for the wireless interface, and that MAC then needs
  // them switched off again for its own interface: it produces a wrong ICMP
  // checksum when the field is not zero (RM0090, "Transmit checksum
  // offload"). poll() keeps them off.
  struct netif* wired_netif = nullptr;
  // Receives the lines of text the module firmware sends (its build, free
  // memory and reset cause when the link comes up). Not NUL terminated.
  void (*module_log)(const char* text, std::size_t len) = nullptr;
  // Called around every use of LwIP and of the link's queue. Needed when
  // LwIP runs in another context than the caller of poll(), as it does with
  // STM32Ethernet's timer-driven scheduler. Null: the caller guarantees it.
  void (*lwip_lock)() = nullptr;
  void (*lwip_unlock)() = nullptr;
};

struct EspWifiInfo {
  bool wanted = false;        // the wired link is down, so WiFi is in use
  LinkState link = LinkState::Disabled;
  LinkFault fault = LinkFault::None;
  ModuleState radio = ModuleState::RadioOff;
  UpdateState update = UpdateState::None;
  CheckState check = CheckState::None;
  LoaderFault loader_fault = LoaderFault::None;
  bool carrier = false;       // associated: the interface's link is up
  std::uint32_t ip = 0;       // IPv4 address in network byte order, 0 if none
  std::int8_t rssi = 0;
  std::uint8_t channel = 0;
  std::uint8_t mac[6] = {};
  char ssid[kMaxSsid + 1] = {};
  std::uint32_t baud = 0;
  std::int32_t clock_ppm = 0;      // measured error of the board's clock
  std::uint32_t fw_build = 0;      // what the module runs
  bool build_mismatch = false;     // and it is not the linked image
  std::uint32_t rx_errors = 0;     // damaged frames from the module
  std::uint32_t rx_dropped = 0;    // frames LwIP had no buffer for
  std::uint16_t module_dropped = 0;  // frames the module could not queue
  std::uint32_t update_blocks_done = 0;
  std::uint32_t update_blocks_total = 0;
};

class EspWifi : private LinkListener {
 public:
  EspWifi();

  // Call once, after LwIP is initialised (after STM32Ethernet's begin).
  // Takes USART2, two DMA streams and the module's pins, holds the module in
  // reset, and adds a second network interface to LwIP.
  void begin(const EspWifiConfig& cfg);

  // Call on every pass of the main loop. wired_link_up is the Ethernet
  // link's state: WiFi runs only while the cable has been out for five
  // seconds, and the module is held in reset otherwise.
  void poll(std::uint32_t now_ms, bool wired_link_up);

  // false keeps WiFi off whatever the cable does. Default true.
  void set_enabled(bool enabled) { enabled_ = enabled; }

  // Gives the module a network to join; it stores it in its own flash.
  // False if the SSID is empty or longer than 32 bytes, or the passphrase is
  // neither empty nor 8 to 64 characters. Takes effect at the next poll().
  bool set_credentials(const char* ssid, const char* passphrase);
  void forget_credentials();

  // Programs the module with the linked image now. Takes about a minute,
  // in the background. False if no image is linked or one is being written.
  bool start_update(std::uint32_t now_ms);

  // The board's clock has changed its rate: chooses the link's rate anew.
  void clock_changed(std::uint32_t now_ms);

  // Brings the module to the linked image if it runs anything else, cable or
  // not (Controller::start_check). info() has the state.
  bool start_check(std::uint32_t now_ms);

  void info(EspWifiInfo* out) const;
  struct netif* netif() { return &netif_; }

 private:
  void on_ethernet(const std::uint8_t* frame, std::size_t len) override;
  void on_module_log(const char* text, std::size_t len) override;
  static err_t init_cb(struct netif* nif);
  static err_t linkoutput_cb(struct netif* nif, struct pbuf* p);
  void lock() const {
    if (cfg_.lwip_lock) cfg_.lwip_lock();
  }
  void unlock() const {
    if (cfg_.lwip_unlock) cfg_.lwip_unlock();
  }

  // Two full frames and change. The board sends little over WiFi: replies,
  // acknowledgements, DHCP, ARP. No DMA reads it, so this object may live in
  // memory that DMA cannot reach.
  std::uint8_t tx_[4096];
  EspWifiConfig cfg_;
  Usart2Port* port_;
  Controller ctl_;
  MemoryImage image_;
  Failover failover_;
  struct netif netif_;
  struct netif* previous_default_ = nullptr;
  bool begun_ = false;
  bool enabled_ = true;
  bool carrier_ = false;
  bool dhcp_started_ = false;
  std::uint32_t rx_dropped_ = 0;
};

}  // namespace netif_esp
