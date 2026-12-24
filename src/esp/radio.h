// The module's WiFi chip behind the interface ModuleLink drives.
#pragma once

#include <Arduino.h>
#include <ESP8266WiFi.h>

#include "netif_esp/module_link.h"

class EspRadio : public netif_esp::Radio {
 public:
  // Reads what is stored. The radio stays off.
  void begin();
  // Call from loop(). Returns true when something changed that the board
  // should hear about.
  bool poll(uint32_t now_ms);
  // Credentials entered on the setup page: applied a moment later, so that
  // the page's answer still reaches the phone.
  void apply_later(const netif_esp::Credentials& c, uint32_t now_ms);
  void set_image_ok(bool ok) { image_ok_ = ok; }
  bool portal_wanted() const { return portal_; }
  bool connected() const { return connected_; }

  void set_enabled(bool on) override;
  void set_portal(bool on) override;
  void set_credentials(const netif_esp::Credentials& c) override;
  void forget_credentials() override;
  bool has_credentials() override { return has_credentials_; }
  void reboot() override;
  void describe(netif_esp::ModuleStatus* st) override;
  bool transmit(const uint8_t* frame, size_t len) override;

 private:
  void start_station();
  void load_stored();

  WiFiEventHandler on_connected_;
  WiFiEventHandler on_disconnected_;
  bool enabled_ = false;
  bool portal_ = false;
  bool has_credentials_ = false;
  bool image_ok_ = false;
  volatile bool connected_ = false;
  volatile bool changed_ = false;
  volatile uint8_t channel_ = 0;
  volatile uint8_t last_reason_ = 0;
  char ssid_[netif_esp::kMaxSsid + 1] = {};
  netif_esp::Credentials later_;
  bool later_pending_ = false;
  uint32_t later_at_ = 0;
};
