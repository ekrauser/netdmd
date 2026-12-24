#include "wifi.h"

#include <Arduino.h>

#include <cstdio>
#include <cstring>

#include "board.h"
#include "ccm.h"
#include "net.h"
#include "netif_esp/esp_wifi.h"
#include "usb.h"

namespace netdmd {
namespace platform {

namespace {

netif_esp::EspWifi* g_wifi = nullptr;
netif_esp::LinkState g_link = netif_esp::LinkState::Disabled;
netif_esp::ModuleState g_radio = netif_esp::ModuleState::RadioOff;
std::uint32_t g_ip = 0;
bool g_programming = false;

const char* linkText(netif_esp::LinkState s) {
  using netif_esp::LinkState;
  switch (s) {
    case LinkState::Disabled: return "off";
    case LinkState::Absent: return "the module does not answer";
    case LinkState::Up: return "module up";
    default: return "starting the module";
  }
}

const char* radioText(netif_esp::ModuleState s) {
  using netif_esp::ModuleState;
  switch (s) {
    case ModuleState::RadioOff: return "radio off";
    case ModuleState::NoCredentials: return "no network stored";
    case ModuleState::Portal: return "setup page open";
    case ModuleState::Connecting: return "connecting";
    case ModuleState::Connected: return "connected";
    default: return "unknown";
  }
}

void onModuleLog(const char* text, std::size_t len) {
  logLine("wifi module: %.*s", static_cast<int>(len), text);
}

void octets(std::uint32_t ip, std::uint8_t out[4]) { std::memcpy(out, &ip, 4); }

}  // namespace

bool wifiBegin(const char* hostname, const std::uint8_t* image, std::uint32_t size,
               std::uint32_t build) {
  g_wifi = ccmNew<netif_esp::EspWifi>();
  if (g_wifi == nullptr) return false;
  netif_esp::EspWifiConfig cfg;
  cfg.wired_netif = netInterface();
  cfg.hostname = hostname;
  cfg.image = image;
  cfg.image_size = size;
  cfg.image_build = build;
  cfg.module_log = onModuleLog;
  // 4,210,526 with this board's clocks. The default, 2.1 Mbaud, carries 16
  // full frames a second and the weather face is 20.
  cfg.max_baud = 4300000;
  g_wifi->begin(cfg);
  return true;
}

void wifiPoll(std::uint32_t now_ms) {
  if (g_wifi == nullptr) return;
  g_wifi->poll(now_ms, netLinkUp());

  netif_esp::EspWifiInfo info;
  g_wifi->info(&info);
  g_programming = info.update == netif_esp::UpdateState::Running;
  if (info.link != g_link || info.radio != g_radio) {
    const bool text_changed = std::strcmp(linkText(info.link), linkText(g_link)) != 0 ||
                              info.radio != g_radio;
    g_link = info.link;
    g_radio = info.radio;
    if (text_changed) {
      logLine("wifi: %s, %s", linkText(info.link), radioText(info.radio));
    }
  }
  if (info.ip != g_ip) {
    g_ip = info.ip;
    std::uint8_t a[4];
    octets(g_ip, a);
    logLine("wifi: address %u.%u.%u.%u", a[0], a[1], a[2], a[3]);
  }
}

bool wifiReady() { return g_ip != 0; }

void wifiClockChanged(std::uint32_t now_ms) {
  if (g_wifi != nullptr) g_wifi->clock_changed(now_ms);
}

bool wifiProgramming() { return g_programming; }

bool wifiStartCheck(std::uint32_t now_ms) {
  return g_wifi != nullptr && g_wifi->start_check(now_ms);
}

update::Module wifiModule() {
  if (g_wifi == nullptr) return update::Module::Absent;
  netif_esp::EspWifiInfo i;
  g_wifi->info(&i);
  switch (i.check) {
    case netif_esp::CheckState::Matches: return update::Module::Matches;
    case netif_esp::CheckState::Absent: return update::Module::Absent;
    case netif_esp::CheckState::Failed: return update::Module::Failed;
    default: return update::Module::Checking;
  }
}

bool wifiModuleIsOff() {
  if (g_wifi == nullptr) return false;
  netif_esp::EspWifiInfo i;
  g_wifi->info(&i);
  return i.wanted && (i.build_mismatch || i.link == netif_esp::LinkState::Absent);
}

void wifiLogStatus() {
  if (g_wifi == nullptr) return;
  netif_esp::EspWifiInfo i;
  g_wifi->info(&i);
  if (!i.wanted) {
    logLine("wifi: off, the cable is in");
    return;
  }
  logLine("wifi: %s (last fault %d), %s, signal %d dBm, channel %u", linkText(i.link),
          static_cast<int>(i.fault), radioText(i.radio), static_cast<int>(i.rssi),
          static_cast<unsigned>(i.channel));
  std::uint8_t a[4];
  octets(i.ip, a);
  logLine("wifi: address %u.%u.%u.%u, link %lu baud, clock error %ld ppm, build %08lx", a[0],
          a[1], a[2], a[3], static_cast<unsigned long>(i.baud), static_cast<long>(i.clock_ppm),
          static_cast<unsigned long>(i.fw_build));
  logLine("wifi: damaged %lu, dropped here %lu, dropped by the module %u",
          static_cast<unsigned long>(i.rx_errors), static_cast<unsigned long>(i.rx_dropped),
          static_cast<unsigned>(i.module_dropped));
}

void wifiDescribe(char* out, std::size_t cap) {
  if (cap == 0) return;
  out[0] = '\0';
  if (g_wifi == nullptr) return;
  netif_esp::EspWifiInfo i;
  g_wifi->info(&i);
  if (!i.wanted) return;
  std::snprintf(out, cap, " wifi_dbm=%d link_baud=%lu clock_ppm=%ld damaged=%lu dropped=%u",
                static_cast<int>(i.rssi), static_cast<unsigned long>(i.baud),
                static_cast<long>(i.clock_ppm), static_cast<unsigned long>(i.rx_errors),
                static_cast<unsigned>(i.module_dropped));
}

bool onNetwork() { return netReady() || wifiReady(); }

bool boardAddress(std::uint8_t out[4]) {
  if (!netReady() && wifiReady()) {
    octets(g_ip, out);
    return true;
  }
  if (netAddressOctets(out)) return true;
  if (!usbReady()) return false;
  usbAddress(out);
  return true;
}

}  // namespace platform
}  // namespace netdmd
