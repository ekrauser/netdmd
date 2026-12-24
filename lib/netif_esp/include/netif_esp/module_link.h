// The module's side of the link, without the WiFi chip: it answers the host,
// switches baud rate when asked, queues frames from the air for the UART, and
// decides when the setup access point may run. The firmware in src/esp
// supplies the UART and the radio; the tests supply fakes.
//
// The module speaks only when spoken to. Until a valid Hello arrives it sends
// nothing and keeps the radio off, so it is inert under a host firmware that
// does not know it.
//
// Calls into the radio can be slow (switching the ESP8266's radio on takes
// 100 ms). They are made at the end of poll(), after the answers of that
// poll have been queued and handed to the UART, so that a Status is never
// stamped before a slow call and sent after it: the host measures its clock
// against those stamps.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netif_esp/baud.h"
#include "netif_esp/frame.h"
#include "netif_esp/port.h"
#include "netif_esp/protocol.h"

namespace netif_esp {

class Radio {
 public:
  virtual ~Radio() = default;
  // Station on or off. On with stored credentials means: join and stay joined.
  virtual void set_enabled(bool on) = 0;
  // The setup access point and its page.
  virtual void set_portal(bool on) = 0;
  virtual void set_credentials(const Credentials& c) = 0;
  virtual void forget_credentials() = 0;
  virtual bool has_credentials() = 0;
  virtual void reboot() = 0;
  // Fills state, flags, rssi, channel, last_reason, mac and ssid.
  virtual void describe(ModuleStatus* st) = 0;
  // One Ethernet frame to the air. False if the radio did not take it.
  virtual bool transmit(const std::uint8_t* frame, std::size_t len) = 0;
};

class ModuleLink : private FrameHandler {
 public:
  ModuleLink(SerialPort& port, Radio& radio, std::uint8_t* tx_storage,
             std::size_t tx_capacity, std::uint32_t fw_build);

  void begin(std::uint32_t now_ms);
  void poll(std::uint32_t now_ms);
  // Moves queued bytes to the UART. True if some remain.
  bool pump_tx();

  // One Ethernet frame from the air. False if it was not queued.
  bool from_air(const std::uint8_t* frame, std::size_t len);
  // The radio's state changed: report it without waiting for the next Hello.
  void radio_changed() { status_due_ = true; }
  // A line of text for the host's log. Dropped if the host is not listening.
  void log(const char* text);

  bool host_alive() const { return host_alive_; }
  std::uint32_t divider() const { return divider_; }

 private:
  enum class Switch : std::uint8_t { Steady, AckQueued, Hold, Unverified };

  void on_frame(MsgType type, const std::uint8_t* payload,
                std::size_t len) override;
  void on_hello(const std::uint8_t* payload, std::size_t len);
  void on_set_baud(const std::uint8_t* payload, std::size_t len);
  void host_lost();
  void revert_base();
  void apply_radio();
  void update_portal();
  void send_status();

  SerialPort& port_;
  Radio& radio_;
  ByteRing tx_;
  FrameWriter writer_;
  FrameReceiver rx_;
  std::uint32_t fw_build_;

  std::uint32_t now_ = 0;
  bool host_alive_ = false;
  std::uint32_t last_hello_ = 0;
  bool radio_on_ = false;       // what the radio was last told
  bool want_radio_on_ = false;  // what the host asked for
  bool forward_ = false;        // the host takes frames from the air
  bool credentials_pending_ = false;
  bool forget_pending_ = false;
  Credentials credentials_;
  bool portal_allowed_ = false;
  bool portal_on_ = false;
  bool portal_expired_ = false;
  std::uint32_t portal_since_ = 0;
  bool status_due_ = false;

  Switch sw_ = Switch::Steady;
  std::uint32_t sw_since_ = 0;
  std::uint32_t divider_ = kModuleBaseDivider;
  std::uint32_t pending_divider_ = 0;

  std::uint16_t dropped_to_host_ = 0;
  std::uint16_t dropped_to_air_ = 0;
};

}  // namespace netif_esp
