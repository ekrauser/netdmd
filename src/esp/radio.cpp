#include "radio.h"

extern "C" {
#include <user_interface.h>
}
#include <lwip/netif.h>
#include <lwip/pbuf.h>

using netif_esp::Credentials;
using netif_esp::ModuleState;
using netif_esp::ModuleStatus;

namespace {

bool same_network(const struct station_config& held, const Credentials& c) {
  return strncmp(reinterpret_cast<const char*>(held.ssid), c.ssid,
                 sizeof(held.ssid)) == 0 &&
         strncmp(reinterpret_cast<const char*>(held.password), c.pass,
                 sizeof(held.password)) == 0;
}

// The station interface of the core's LwIP. The core finds its interfaces
// the same way (cores/esp8266/LwipIntf.cpp).
struct netif* station_netif() {
  for (struct netif* n = netif_list; n != nullptr; n = n->next) {
    if (n->num == STATION_IF && (n->flags & NETIF_FLAG_ETHARP)) return n;
  }
  return nullptr;
}

}  // namespace

void EspRadio::begin() {
  // Nothing is written to flash unless a call below says so.
  WiFi.persistent(false);
  on_connected_ = WiFi.onStationModeConnected(
      [this](const WiFiEventStationModeConnected& e) {
        connected_ = true;
        channel_ = e.channel;
        changed_ = true;
      });
  on_disconnected_ = WiFi.onStationModeDisconnected(
      [this](const WiFiEventStationModeDisconnected& e) {
        connected_ = false;
        last_reason_ = static_cast<uint8_t>(e.reason);
        changed_ = true;
      });

  load_stored();
}

// What the SDK keeps in its configuration sectors at the end of the flash.
void EspRadio::load_stored() {
  struct station_config stored;
  memset(&stored, 0, sizeof(stored));
  has_credentials_ =
      wifi_station_get_config_default(&stored) && stored.ssid[0] != 0;
  memset(ssid_, 0, sizeof(ssid_));
  if (has_credentials_) memcpy(ssid_, stored.ssid, netif_esp::kMaxSsid);
  memset(&stored, 0, sizeof(stored));
}

bool EspRadio::poll(uint32_t now_ms) {
  if (later_pending_ && static_cast<int32_t>(now_ms - later_at_) >= 0) {
    Credentials c = later_;
    later_pending_ = false;
    later_ = Credentials{};
    set_credentials(c);  // may put them back if the station is still off
    c = Credentials{};
    changed_ = true;
  }
  const bool changed = changed_;
  changed_ = false;
  return changed;
}

void EspRadio::apply_later(const Credentials& c, uint32_t now_ms) {
  later_ = c;
  later_pending_ = true;
  later_at_ = now_ms + 1500;
}

// The module is a network card: the board's LwIP owns the IP address on the
// wireless network and runs DHCP for it. The module's own stack only needs
// the station to count as configured, so that the SDK brings the interface
// fully up as soon as it is associated. It gets a link-local address made
// from its MAC address, and never uses it.
void EspRadio::start_station() {
  WiFi.mode(portal_ ? WIFI_AP_STA : WIFI_STA);
  // The display is mains powered, and modem sleep would hold frames back at
  // the access point for up to a beacon interval.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(true);
  uint8_t mac[6];
  wifi_get_macaddr(STATION_IF, mac);
  const IPAddress self(169, 254, mac[4] == 0 ? 1 : (mac[4] == 255 ? 254 : mac[4]),
                       mac[5]);
  WiFi.config(self, self, IPAddress(255, 255, 0, 0));
  if (has_credentials_) {
    // Join the stored network: make it the station's working configuration,
    // then connect.
    struct station_config stored;
    memset(&stored, 0, sizeof(stored));
    if (wifi_station_get_config_default(&stored)) {
      wifi_station_set_config_current(&stored);
    }
    memset(&stored, 0, sizeof(stored));
    WiFi.begin();
  }
}

void EspRadio::set_enabled(bool on) {
  if (on == enabled_) return;
  enabled_ = on;
  if (on) {
    start_station();
  } else {
    connected_ = false;
    WiFi.disconnect(false, false);  // leave, and erase nothing
    WiFi.mode(WIFI_OFF);
    // A network that was given for RAM only is gone with the station; the
    // board sees that in the next Status and gives it again.
    load_stored();
  }
  changed_ = true;
}

void EspRadio::set_portal(bool on) {
  // The access point itself is the portal's business (portal.cpp); this is
  // the wish, which main.cpp passes on.
  portal_ = on;
  changed_ = true;
}

void EspRadio::set_credentials(const Credentials& c) {
  if (!enabled_) {
    // No station to give them to: keep them until there is one.
    apply_later(c, millis());
    return;
  }
  // The board repeats itself after a restart. If the station already has
  // this network, and it is in flash if it is meant to be, do not rejoin.
  struct station_config held;
  memset(&held, 0, sizeof(held));
  wifi_station_get_config(&held);
  bool same = has_credentials_ && same_network(held, c);
  if (same && c.persist) {
    memset(&held, 0, sizeof(held));
    same = wifi_station_get_config_default(&held) && same_network(held, c);
  }
  memset(&held, 0, sizeof(held));
  if (same) return;

  connected_ = false;
  WiFi.persistent(c.persist);
  WiFi.begin(c.ssid, c.pass_len != 0 ? c.pass : nullptr);
  WiFi.persistent(false);
  has_credentials_ = true;
  memcpy(ssid_, c.ssid, sizeof(ssid_));
  changed_ = true;
}

void EspRadio::forget_credentials() {
  const bool was_enabled = enabled_;
  if (!was_enabled) WiFi.mode(WIFI_STA);
  WiFi.persistent(true);
  WiFi.disconnect(false, true);  // with persistent set: erases the stored network
  WiFi.persistent(false);
  if (!was_enabled) WiFi.mode(WIFI_OFF);
  connected_ = false;
  has_credentials_ = false;
  later_pending_ = false;
  later_ = Credentials{};
  memset(ssid_, 0, sizeof(ssid_));
  changed_ = true;
}

void EspRadio::reboot() { ESP.restart(); }

void EspRadio::describe(ModuleStatus* st) {
  if (portal_) {
    st->state = ModuleState::Portal;
  } else if (!has_credentials_) {
    st->state = ModuleState::NoCredentials;
  } else {
    st->state = connected_ ? ModuleState::Connected : ModuleState::Connecting;
  }
  st->flags = netif_esp::status_flag::kImageChecked;
  if (image_ok_) st->flags |= netif_esp::status_flag::kImageOk;
  if (has_credentials_) st->flags |= netif_esp::status_flag::kHasCredentials;
  if (portal_) st->flags |= netif_esp::status_flag::kPortalActive;
  const bool up = connected_;
  st->rssi = up ? static_cast<int8_t>(wifi_station_get_rssi()) : 0;
  st->channel = up ? channel_ : 0;
  st->last_reason = last_reason_;
  wifi_get_macaddr(STATION_IF, st->mac);
  st->ssid_len = static_cast<uint8_t>(strnlen(ssid_, netif_esp::kMaxSsid));
  memcpy(st->ssid, ssid_, st->ssid_len);
  st->ssid[st->ssid_len] = '\0';
}

// One Ethernet frame from the board to the air, through the station
// interface's link-level output. PBUF_RAW_TX leaves the room in front of the
// frame that the WiFi driver needs for its own header.
bool EspRadio::transmit(const uint8_t* frame, size_t len) {
  if (!connected_) return false;
  struct netif* sta = station_netif();
  if (sta == nullptr || sta->linkoutput == nullptr) return false;
  struct pbuf* p = pbuf_alloc(PBUF_RAW_TX, static_cast<u16_t>(len), PBUF_RAM);
  if (p == nullptr) return false;
  memcpy(p->payload, frame, len);
  const err_t err = sta->linkoutput(sta, p);
  pbuf_free(p);
  return err == ERR_OK;
}
