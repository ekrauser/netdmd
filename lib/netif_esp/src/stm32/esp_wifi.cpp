// Compiled only where LwIP is part of the build: a board firmware that uses
// the bridge tool alone (examples/esp_bridge) has no network stack.
#if defined(ARDUINO_ARCH_STM32) && __has_include("lwip/netif.h")

#include "netif_esp/esp_wifi.h"

#include <Arduino.h>

#include <cstring>

#include "lwip/dhcp.h"
#include "lwip/etharp.h"
#include "lwip/opt.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"
#include "usart2_port.h"

// A frame that leaves through the module passes no Ethernet MAC, so nothing
// fills in or checks its checksums but LwIP itself. STM32Ethernet's default
// options define CHECKSUM_BY_HARDWARE, which compiles LwIP's own checksums
// out: every packet sent over WiFi would then carry a zero checksum and be
// dropped by its receiver. Failing here is better than finding that out on
// the bench. docs/wifi.md, "What the platform has to provide".
#if !CHECKSUM_GEN_IP || !CHECKSUM_GEN_UDP || !CHECKSUM_GEN_TCP || \
    !CHECKSUM_GEN_ICMP || !CHECKSUM_CHECK_IP || !CHECKSUM_CHECK_UDP || \
    !CHECKSUM_CHECK_TCP
#error "netif_esp needs LwIP's software checksums: build without CHECKSUM_BY_HARDWARE (see docs/wifi.md, 'What the platform has to provide')"
#endif
// And with software checksums compiled in, the wired interface has to be
// able to opt out of them (EspWifiConfig::wired_netif).
#if !LWIP_CHECKSUM_CTRL_PER_NETIF
#error "netif_esp needs LWIP_CHECKSUM_CTRL_PER_NETIF 1 (see docs/wifi.md, 'What the platform has to provide')"
#endif
#if !LWIP_IPV4 || !LWIP_ARP || !LWIP_DHCP
#error "netif_esp needs LWIP_IPV4, LWIP_ARP and LWIP_DHCP"
#endif

namespace netif_esp {

namespace {

// One module, one USART2: the hardware state is static.
Usart2Port g_port;

}  // namespace

EspWifi::EspWifi()
    : port_(&g_port), ctl_(g_port, tx_, sizeof(tx_)), image_(nullptr, 0) {
  std::memset(&netif_, 0, sizeof(netif_));
}

err_t EspWifi::init_cb(struct netif* nif) {
  EspWifi* self = static_cast<EspWifi*>(nif->state);
  nif->name[0] = 'w';
  nif->name[1] = 'l';
  nif->mtu = 1500;
  nif->hwaddr_len = ETH_HWADDR_LEN;  // the address comes from the module
  nif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
#if LWIP_IGMP
  nif->flags |= NETIF_FLAG_IGMP;
#endif
  nif->output = etharp_output;
  nif->linkoutput = &EspWifi::linkoutput_cb;
#if LWIP_NETIF_HOSTNAME
  nif->hostname = self->cfg_.hostname;
#else
  (void)self;
#endif
  // With per-interface checksum control this interface does all of them in
  // software, whatever the wired one does.
  NETIF_SET_CHECKSUM_CTRL(nif, NETIF_CHECKSUM_ENABLE_ALL);
  return ERR_OK;
}

// LwIP hands over one Ethernet frame, possibly in several buffers.
err_t EspWifi::linkoutput_cb(struct netif* nif, struct pbuf* p) {
  EspWifi* self = static_cast<EspWifi*>(nif->state);
  HostLink& link = self->ctl_.link();
#if ETH_PAD_SIZE
  pbuf_remove_header(p, ETH_PAD_SIZE);
#endif
  link.eth_begin();
  for (struct pbuf* q = p; q != nullptr; q = q->next) {
    link.eth_write(static_cast<const std::uint8_t*>(q->payload), q->len);
  }
  const bool ok = link.eth_end();
#if ETH_PAD_SIZE
  pbuf_add_header(p, ETH_PAD_SIZE);
#endif
  return ok ? ERR_OK : ERR_BUF;
}

// One Ethernet frame from the air, called from inside poll().
void EspWifi::on_ethernet(const std::uint8_t* frame, std::size_t len) {
  struct pbuf* p = pbuf_alloc(
      PBUF_RAW, static_cast<u16_t>(len + ETH_PAD_SIZE), PBUF_POOL);
  if (p == nullptr) {
    ++rx_dropped_;
    return;
  }
#if ETH_PAD_SIZE
  pbuf_remove_header(p, ETH_PAD_SIZE);
#endif
  pbuf_take(p, frame, static_cast<u16_t>(len));
#if ETH_PAD_SIZE
  pbuf_add_header(p, ETH_PAD_SIZE);
#endif
  if (netif_.input(p, &netif_) != ERR_OK) {
    pbuf_free(p);
    ++rx_dropped_;
  }
}

void EspWifi::on_module_log(const char* text, std::size_t len) {
  if (cfg_.module_log) cfg_.module_log(text, len);
}

void EspWifi::begin(const EspWifiConfig& cfg) {
  if (begun_) return;
  cfg_ = cfg;
  port_->begin();

  ControllerConfig cc;
  cc.link.uart_clock_hz = port_->clock_hz();
  cc.link.max_baud = cfg.max_baud;
  cc.link.portal_allowed = cfg.portal_allowed;
  if (cfg.image != nullptr && cfg.image_size != 0) {
    image_ = MemoryImage(cfg.image, cfg.image_size);
    cc.image = &image_;
    cc.image_build = cfg.image_build;
    cc.auto_update = cfg.auto_update;
  }
  ctl_.configure(cc);
  ctl_.link().set_listener(this);
  ctl_.begin(millis());

  lock();
  if (cfg_.wired_netif != nullptr) {
    NETIF_SET_CHECKSUM_CTRL(cfg_.wired_netif, NETIF_CHECKSUM_DISABLE_ALL);
  }
  netif_add(&netif_, nullptr, nullptr, nullptr, this, &EspWifi::init_cb,
            &ethernet_input);
  // Administratively up, link down: LwIP uses it once the module reports
  // that it is associated.
  netif_set_up(&netif_);
  unlock();
  begun_ = true;
}

void EspWifi::poll(std::uint32_t now_ms, bool wired_link_up) {
  if (!begun_) return;
  lock();
  // netif_add() switches every checksum on, and STM32Ethernet adds its
  // interface again whenever it is reconfigured, so this is repeated.
  if (cfg_.wired_netif != nullptr) {
    NETIF_SET_CHECKSUM_CTRL(cfg_.wired_netif, NETIF_CHECKSUM_DISABLE_ALL);
  }
  const bool want = failover_.update(wired_link_up, now_ms) && enabled_;
  ctl_.set_wanted(want, now_ms);
  ctl_.poll(now_ms);

  const bool carrier = ctl_.link().carrier();
  if (carrier != carrier_) {
    carrier_ = carrier;
    if (carrier) {
      // The module's station address is this interface's address: an access
      // point delivers frames only to the address that associated.
      std::memcpy(netif_.hwaddr, ctl_.link().module().mac, ETH_HWADDR_LEN);
      netif_set_link_up(&netif_);
      if (!dhcp_started_) {
        dhcp_started_ = dhcp_start(&netif_) == ERR_OK;
      }
    } else {
      netif_set_link_down(&netif_);
      if (netif_default == &netif_ && previous_default_ != nullptr) {
        netif_set_default(previous_default_);
      }
    }
  }
  // WiFi runs only while the wired link is down, so while it carries it is
  // the way out. Checked on every pass, not only when the carrier changes:
  // STM32Ethernet makes its own interface the default again whenever it is
  // reconfigured.
  if (carrier_ && netif_default != &netif_) {
    previous_default_ = netif_default;
    netif_set_default(&netif_);
  }
  unlock();
}

bool EspWifi::set_credentials(const char* ssid, const char* passphrase) {
  lock();
  const bool ok = ctl_.link().set_credentials(ssid, passphrase, true);
  unlock();
  return ok;
}

void EspWifi::forget_credentials() {
  lock();
  ctl_.link().forget_credentials();
  unlock();
}

bool EspWifi::start_update(std::uint32_t now_ms) {
  lock();
  const bool ok = ctl_.start_update(now_ms);
  unlock();
  return ok;
}

void EspWifi::clock_changed(std::uint32_t now_ms) {
  lock();
  ctl_.clock_changed(now_ms);
  unlock();
}

bool EspWifi::start_check(std::uint32_t now_ms) {
  lock();
  const bool ok = ctl_.start_check(now_ms);
  unlock();
  return ok;
}

void EspWifi::info(EspWifiInfo* out) const {
  lock();
  const HostLink& link = ctl_.link();
  const ModuleStatus& m = link.module();
  *out = EspWifiInfo{};
  out->wanted = ctl_.wanted();
  out->link = link.state();
  out->fault = link.fault();
  out->update = ctl_.update_state();
  out->check = ctl_.check_state();
  out->loader_fault = ctl_.loader().fault();
  out->carrier = link.carrier();
  out->baud = link.baud();
  out->clock_ppm = link.clock_ppm();
  out->rx_errors = link.rx_errors();
  out->rx_dropped = rx_dropped_;
  out->update_blocks_done = ctl_.loader().blocks_done();
  out->update_blocks_total = ctl_.loader().blocks_total();
  if (link.module_seen()) {
    out->radio = m.state;
    out->rssi = m.rssi;
    out->channel = m.channel;
    std::memcpy(out->mac, m.mac, 6);
    std::memcpy(out->ssid, m.ssid, sizeof(out->ssid));
    out->fw_build = m.fw_build;
    out->build_mismatch = ctl_.build_mismatch();
    out->module_dropped = m.dropped_to_host;
  }
  if (out->carrier) out->ip = ip4_addr_get_u32(netif_ip4_addr(&netif_));
  unlock();
}

}  // namespace netif_esp

#endif  // ARDUINO_ARCH_STM32 with LwIP
