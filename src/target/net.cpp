// The Ethernet interface: LwIP, the Nucleo's MAC and PHY, DHCP.
// See docs/platform.md, "Ethernet".
//
// From the STM32Ethernet library this calls one file, utility/ethernetif.cpp:
// the MAC and PHY driver, which ST maintains for this board. It does not use
// the library's Arduino classes or its scheduler (utility/stm32_eth.cpp),
// because that scheduler runs LwIP from a 1 kHz timer interrupt on TIM14 and
// its DHCP wrapper stops asking after four tries. Here LwIP runs in the main
// loop and LwIP's own DHCP client keeps asking for as long as it takes.
//
// One function of stm32_eth.cpp runs all the same. The library is linked
// object by object, and its ethernetif_notify_conn_changed() replaces the
// driver's empty one: it marks the interface down when the link drops.
// onLinkChange() below undoes that.
#include "net.h"

#include <Arduino.h>

#include "lwip/dhcp.h"
#include "lwip/igmp.h"
#include "lwip/init.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/prot/dhcp.h"
#include "lwip/stats.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "utility/ethernetif.h"

#include "board.h"

namespace netdmd {
namespace platform {
namespace {

// The PHY is asked for the link state this often. Each poll is two register
// reads over the management bus, about 80 us in all.
constexpr std::uint32_t kLinkPollMs = 250;
// Frames taken from the MAC per netService() call: one full receive ring.
constexpr int kRxBudget = static_cast<int>(ETH_RXBUFNB);

struct netif g_netif;
struct dhcp g_dhcp;  // given to LwIP so the DHCP client state is not heap-allocated

constexpr std::uint32_t kCableTestMs = 10u * 60u * 1000u;
bool g_cable_test = false;
std::uint32_t g_cable_test_ms = 0;

NetCounters g_counters;
bool g_hw_ok = false;
bool g_link = false;
bool g_ready = false;
bool g_rx_seen = false;
std::uint32_t g_link_poll_ms = 0;
ip4_addr_t g_address = {0};
char g_address_text[IP4ADDR_STRLEN_MAX] = "0.0.0.0";

// LwIP's entry point for a received frame, wrapped so netService() can tell
// whether the driver had one.
err_t onFrame(struct pbuf* p, struct netif* nif) {
  g_rx_seen = true;
  ++g_counters.rx_frames;
  return ethernet_input(p, nif);
}

// The link changed. The driver sets the MAC to what the PHY negotiated, or
// stops it; then its notify hook (see the top of this file) marks the
// interface down if the link is down. LwIP's DHCP client cannot be started on
// an interface that is down, and it restarts itself when a lease runs out or
// a request goes unanswered: with the link away for that long it would end
// up switched off for good. So the interface stays up, whatever the link
// does. LwIP sends nothing on an interface without a link.
void onLinkChange(struct netif* nif) {
  ethernetif_update_config(nif);
  netif_set_up(nif);
}

void readMacDropCounters() {
  // Reading clears the register.
  const std::uint32_t missed = ETH->DMAMFBOCR;
  g_counters.rx_ring_full += missed & ETH_DMAMFBOCR_MFC;
  g_counters.rx_fifo_overflow += (missed & ETH_DMAMFBOCR_MFA) >> ETH_DMAMFBOCR_MFA_Pos;
}

void reportChanges() {
  const bool link = netif_is_link_up(&g_netif) != 0;
  if (link != g_link) {
    g_link = link;
    if (link) {
      ++g_counters.link_ups;
      // The driver has just set the MAC to what the PHY negotiated.
      const std::uint32_t maccr = ETH->MACCR;
      logLine("net: link up, %s Mbit/s %s duplex", (maccr & ETH_MACCR_FES) != 0 ? "100" : "10",
              (maccr & ETH_MACCR_DM) != 0 ? "full" : "half");
    } else {
      ++g_counters.link_downs;
      logLine("net: link down");
    }
  }

  const ip4_addr_t now_addr = *netif_ip4_addr(&g_netif);
  if (!ip4_addr_cmp(&now_addr, &g_address)) {
    g_address = now_addr;
    ip4addr_ntoa_r(&g_address, g_address_text, sizeof(g_address_text));
    if (ip4_addr_isany_val(g_address)) {
      logLine("net: address lost");
    } else {
      char mask[IP4ADDR_STRLEN_MAX];
      char gateway[IP4ADDR_STRLEN_MAX];
      ip4addr_ntoa_r(netif_ip4_netmask(&g_netif), mask, sizeof(mask));
      ip4addr_ntoa_r(netif_ip4_gw(&g_netif), gateway, sizeof(gateway));
      logLine("net: address %s mask %s gateway %s (DHCP)", g_address_text, mask, gateway);
    }
  }
  g_ready = g_link && !ip4_addr_isany_val(g_address);
}

// The interface's MAC address: locally administered (02), then 40 bits hashed
// from the chip's whole 96-bit unique ID. The driver has a chip-based default
// of its own, but the core's stm32f4xx_hal_conf_default.h defines MAC_ADDR0
// to 5 as 02:00:00:00:00:00 and that wins: every board would have the same
// address (found on the board, 2026-12-23).
void setMacFromChipId() {
  const volatile std::uint8_t* id = reinterpret_cast<const volatile std::uint8_t*>(UID_BASE);
  std::uint64_t h = 0xCBF29CE484222325ull;  // FNV-1a, 64 bits
  for (int i = 0; i < 12; ++i) {
    h ^= id[i];
    h *= 0x100000001B3ull;
  }
  h ^= h >> 40;
  std::uint8_t mac[6] = {0x02, 0, 0, 0, 0, 0};
  for (int i = 0; i < 5; ++i) mac[1 + i] = static_cast<std::uint8_t>(h >> (8 * i));
  ethernetif_set_mac_addr(mac);
}

// One PHY register, over the management bus. It works with the PHY off.
void phyWrite(std::uint32_t reg, std::uint16_t value) {
  while ((ETH->MACMIIAR & ETH_MACMIIAR_MB) != 0) {
  }
  ETH->MACMIIDR = value;
  ETH->MACMIIAR = (ETH->MACMIIAR & ETH_MACMIIAR_CR) |
                  (static_cast<std::uint32_t>(LAN8742A_PHY_ADDRESS) << ETH_MACMIIAR_PA_Pos) |
                  (reg << ETH_MACMIIAR_MR_Pos) | ETH_MACMIIAR_MW | ETH_MACMIIAR_MB;
  while ((ETH->MACMIIAR & ETH_MACMIIAR_MB) != 0) {
  }
}

}  // namespace

bool netBegin(const char* hostname) {
  setMacFromChipId();
  lwip_init();

  ip4_addr_t none;
  ip4_addr_set_zero(&none);
  // ethernetif_init() runs inside netif_add() and is where the driver blocks.
  netif_add(&g_netif, &none, &none, &none, nullptr, &ethernetif_init, &onFrame);
  // LwIP's timers were armed by lwip_init() and seconds have passed since.
  sys_restart_timeouts();
  netif_set_default(&g_netif);
  netif_set_hostname(&g_netif, hostname);
  netif_set_link_callback(&g_netif, onLinkChange);
  netif_set_up(&g_netif);

  // The MAC's reset bit clears by itself once the MAC has reset, which needs
  // the 50 MHz reference clock from the PHY. Still set: no clock, no network.
  g_hw_ok = (ETH->DMABMR & ETH_DMABMR_SR) == 0;

  const std::uint8_t* mac = g_netif.hwaddr;
  logLine("net: MAC %02x:%02x:%02x:%02x:%02x:%02x, hostname %s", mac[0], mac[1], mac[2], mac[3],
          mac[4], mac[5], hostname);
  if (!g_hw_ok) return false;

  // Multicast, for listenUdpGroup(). The HAL leaves the MAC filtering
  // multicast frames against its own address, which drops all of them, and
  // nothing in the driver changes that. Let them all through: LwIP then
  // keeps only the groups that were joined. The driver would switch IGMP on
  // at the first link-up; doing it here lets a group be joined before that.
  ETH->MACFFR |= ETH_MACFFR_PAM;
  netif_set_flags(&g_netif, NETIF_FLAG_IGMP);
  igmp_start(&g_netif);

  // DHCP starts now if the link is up and otherwise when it comes up. LwIP
  // retries without limit, and after a link loss it first asks for the same
  // address again.
  dhcp_set_struct(&g_netif, &g_dhcp);
  dhcp_start(&g_netif);

  g_link_poll_ms = millis();
  reportChanges();
  if (!g_link) logLine("net: no link yet");
  return true;
}

void netService(std::uint32_t now_ms) {
  if (!g_hw_ok) return;

  // Received frames: each goes through LwIP and into its sink before the
  // next is taken.
  int taken = 0;
  while (taken < kRxBudget) {
    g_rx_seen = false;
    ethernetif_input(&g_netif);
    if (!g_rx_seen) break;
    ++taken;
  }
  if (static_cast<std::uint32_t>(taken) > g_counters.rx_burst_max) {
    g_counters.rx_burst_max = static_cast<std::uint32_t>(taken);
  }

  // LwIP's timers: TCP, ARP, DHCP, DNS.
  sys_check_timeouts();

  if (static_cast<std::uint32_t>(now_ms - g_link_poll_ms) >= kLinkPollMs) {
    g_link_poll_ms = now_ms;
    if (g_cable_test && static_cast<std::uint32_t>(now_ms - g_cable_test_ms) >= kCableTestMs) {
      netCableTest(false);
    }
    if (!g_cable_test) ethernetif_set_link(&g_netif);
    readMacDropCounters();
    // Nothing in LwIP switches the DHCP client back on once it is off, and
    // its own restart can fail (no socket free). With the link down a start
    // only arms it, so this does not repeat.
    if (g_dhcp.state == DHCP_STATE_OFF && dhcp_start(&g_netif) == ERR_OK) {
      logLine("net: DHCP client restarted");
    }
  }

  reportChanges();
}

struct netif* netInterface() { return &g_netif; }

void netCableTest(bool pulled) {
  if (!g_hw_ok) return;
  g_cable_test_ms = millis();
  if (pulled == g_cable_test) return;
  g_cable_test = pulled;
  logLine("net: cable test %s", pulled ? "on: the wired port is off for 10 minutes" : "over");
  if (pulled) {
    netif_set_link_down(&g_netif);
    phyWrite(PHY_BCR, PHY_POWERDOWN | PHY_AUTONEGOTIATION);
  } else {
    phyWrite(PHY_BCR, PHY_AUTONEGOTIATION | PHY_RESTART_AUTONEGOTIATION);
  }
}

bool netCableTestOn() { return g_cable_test; }

void netMacAddress(std::uint8_t out[6]) { ethernetif_get_mac_addr(out); }

bool netLinkUp() { return g_link; }
bool netReady() { return g_ready; }
const char* netAddressText() { return g_address_text; }

bool netAddressOctets(std::uint8_t out[4]) {
  if (ip4_addr_isany_val(g_address)) return false;
  out[0] = ip4_addr1(&g_address);
  out[1] = ip4_addr2(&g_address);
  out[2] = ip4_addr3(&g_address);
  out[3] = ip4_addr4(&g_address);
  return true;
}
const NetCounters& netCounters() { return g_counters; }

void netLogStatus() {
  logLine("net: %s, address %s, link up %lu down %lu", g_link ? "link up" : "link down",
          g_address_text, static_cast<unsigned long>(g_counters.link_ups),
          static_cast<unsigned long>(g_counters.link_downs));
  logLine("net: rx %lu frames, most in one pass %lu of %d; dropped: ring full %lu, fifo %lu",
          static_cast<unsigned long>(g_counters.rx_frames),
          static_cast<unsigned long>(g_counters.rx_burst_max), kRxBudget,
          static_cast<unsigned long>(g_counters.rx_ring_full),
          static_cast<unsigned long>(g_counters.rx_fifo_overflow));
  const struct stats_mem* pool = lwip_stats.memp[MEMP_PBUF_POOL];
  logLine("lwip: heap max %lu of %lu B (failed %lu); rx pool max %lu of %lu (failed %lu)",
          static_cast<unsigned long>(lwip_stats.mem.max),
          static_cast<unsigned long>(lwip_stats.mem.avail),
          static_cast<unsigned long>(lwip_stats.mem.err), static_cast<unsigned long>(pool->max),
          static_cast<unsigned long>(pool->avail), static_cast<unsigned long>(pool->err));
  logLine("lwip: dropped ip %lu (fragments and options %lu), udp %lu, tcp %lu",
          static_cast<unsigned long>(lwip_stats.ip.drop),
          static_cast<unsigned long>(lwip_stats.ip.opterr),
          static_cast<unsigned long>(lwip_stats.udp.drop),
          static_cast<unsigned long>(lwip_stats.tcp.drop));
}

}  // namespace platform
}  // namespace netdmd
