// The setup access point: an open network "netdmd-setup-XXXX" with one page
// that asks for the WiFi network the display should join.
//
// ModuleLink decides when it may run (module_link.cpp, update_portal): only
// while the board allows it, the module has no network stored, and for ten
// minutes at most.
#pragma once

#include <Arduino.h>

class EspRadio;

class Portal {
 public:
  explicit Portal(EspRadio& radio) : radio_(radio) {}
  void set_active(bool on);
  void poll();
  bool active() const { return active_; }

 private:
  void start();
  void stop();
  void handle_root();
  void handle_save();
  void send_page(const String& message);

  EspRadio& radio_;
  bool active_ = false;
  bool routes_set_ = false;
};
