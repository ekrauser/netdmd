// The USB port as a network adapter (CDC-NCM), with TinyUSB. docs/usb.md.
//
// TinyUSB's interrupt moves bytes between the USB block and its buffers and
// queues events. Everything else, LwIP included, runs in usbService().
#include "usb.h"

#include <Arduino.h>

#include <cstdio>
#include <cstring>

#include "lwip/etharp.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"
#include "tusb.h"

#include "board.h"
#include "clock.h"
#include "net.h"
#include "netdmd/dhcp_server.h"
#include "settings.h"

namespace netdmd {
namespace platform {
namespace {

constexpr std::uint8_t kPort = 0;  // the full-speed USB block
// Below the panel's scan (0), above the console (14).
constexpr std::uint32_t kIrqPriority = 8;

constexpr std::uint8_t kAddress[4] = NETDMD_USB_ADDRESS;
static_assert(kAddress[3] >= 1 && kAddress[3] <= 254, "NETDMD_USB_ADDRESS: last number is 1 to 254");
// The PC gets the neighbouring address.
constexpr dhcp::Config kDhcp = {
    {kAddress[0], kAddress[1], kAddress[2], kAddress[3]},
    {kAddress[0], kAddress[1], kAddress[2],
     static_cast<std::uint8_t>(kAddress[3] == 254 ? 253 : kAddress[3] + 1)},
    {255, 255, 255, 0},
    24u * 60u * 60u};

struct netif g_netif;
bool g_added = false;
bool g_started = false;   // the USB block is running
bool g_attached = false;  // the PC can see us
bool g_ready = false;

struct Counters {
  std::uint32_t rx_frames = 0;
  std::uint32_t rx_dropped = 0;  // no buffer free
  std::uint32_t tx_frames = 0;
  std::uint32_t tx_dropped = 0;  // both send buffers full
  std::uint32_t leases = 0;
  std::uint32_t connects = 0;
} g_counters;

// ---- LwIP's side ----

err_t sendFrame(struct netif*, struct pbuf* p) {
  if (!tud_ready()) return ERR_IF;
  if (p->tot_len > CFG_TUD_NET_MTU || !tud_network_can_xmit(p->tot_len)) {
    ++g_counters.tx_dropped;
    return ERR_MEM;  // TCP sends it again
  }
  tud_network_xmit(p, 0);
  ++g_counters.tx_frames;
  return ERR_OK;
}

err_t setUpInterface(struct netif* nif) {
  nif->name[0] = 'u';
  nif->name[1] = 's';
  nif->mtu = CFG_TUD_NET_MTU - SIZEOF_ETH_HDR;
  nif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
  nif->output = etharp_output;
  nif->linkoutput = sendFrame;
  nif->hwaddr_len = 6;
  netMacAddress(nif->hwaddr);
  nif->hwaddr[5] ^= 0x01;  // the wired port has the address itself
  return ERR_OK;
}

// The PC asks for an address.
void onDhcp(void*, struct udp_pcb* pcb, struct pbuf* p, const ip_addr_t*, u16_t) {
  struct pbuf* const out = pbuf_alloc(PBUF_TRANSPORT, dhcp::kReplyBytes, PBUF_RAM);
  if (out != nullptr) {
    dhcp::Reply reply;
    if (p->next == nullptr) {  // always: a frame fits one buffer
      reply = dhcp::answer(kDhcp, static_cast<const std::uint8_t*>(p->payload), p->len,
                           static_cast<std::uint8_t*>(out->payload));
    }
    if (reply.to != dhcp::SendTo::Nobody) {
      ip_addr_t to = *IP_ADDR_BROADCAST;
      if (reply.to == dhcp::SendTo::Client) {
        IP_ADDR4(&to, kDhcp.client[0], kDhcp.client[1], kDhcp.client[2], kDhcp.client[3]);
      }
      if (udp_sendto_if(pcb, out, &to, dhcp::kClientPort, &g_netif) == ERR_OK) ++g_counters.leases;
    }
    pbuf_free(out);
  }
  pbuf_free(p);
}

// ---- the port ----

void start() {
  __HAL_RCC_GPIOA_CLK_ENABLE();
  GPIO_InitTypeDef pin = {};
  pin.Pin = GPIO_PIN_11 | GPIO_PIN_12;  // D-, D+
  pin.Mode = GPIO_MODE_AF_PP;
  pin.Pull = GPIO_NOPULL;
  pin.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  pin.Alternate = GPIO_AF10_OTG_FS;
  HAL_GPIO_Init(GPIOA, &pin);
  pin = {};
  pin.Pin = GPIO_PIN_9;  // the PC's 5 V: is a cable in?
  pin.Mode = GPIO_MODE_INPUT;
  pin.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &pin);
  __HAL_RCC_USB_OTG_FS_CLK_ENABLE();
  HAL_NVIC_SetPriority(OTG_FS_IRQn, kIrqPriority, 0);

  // The board has its own supply, so it must not signal on a dead cable.
  tud_configure_dwc2_t dwc2 = CFG_TUD_CONFIGURE_DWC2_DEFAULT;
  dwc2.vbus_sensing = true;
  tud_configure(kPort, TUD_CFGID_DWC2, &dwc2);

  tusb_rhport_init_t init = {};
  init.role = TUSB_ROLE_DEVICE;
  init.speed = TUSB_SPEED_FULL;
  g_started = tusb_init(kPort, &init);
  g_attached = g_started;
  logLine("usb: %s", g_started ? "port on" : "the port did NOT start");
  if (!g_started) raiseFault("the USB port did not start");
}

const char* stateText() {
  if (!g_started) return "off";
  if (!g_attached) return "waiting-for-clock";
  return g_ready ? "up" : "no-pc";
}

}  // namespace

void usbBegin(const char* hostname) {
  ip4_addr_t address;
  ip4_addr_t mask;
  ip4_addr_t none;
  IP4_ADDR(&address, kDhcp.server[0], kDhcp.server[1], kDhcp.server[2], kDhcp.server[3]);
  IP4_ADDR(&mask, kDhcp.mask[0], kDhcp.mask[1], kDhcp.mask[2], kDhcp.mask[3]);
  ip4_addr_set_zero(&none);
  // Never the default interface: only this link's own addresses go here.
  g_added = netif_add(&g_netif, &address, &mask, &none, nullptr, setUpInterface, ethernet_input) !=
            nullptr;
  if (!g_added) return;
  netif_set_hostname(&g_netif, hostname);
  netif_set_up(&g_netif);

  struct udp_pcb* const pcb = udp_new();
  if (pcb == nullptr || udp_bind(pcb, IP_ANY_TYPE, dhcp::kServerPort) != ERR_OK) {
    logLine("usb: cannot give out addresses");
    raiseFault("no room for the USB address server");
    return;
  }
  udp_bind_netif(pcb, &g_netif);  // never on the house's network
  udp_recv(pcb, onDhcp, nullptr);
}

void usbService(std::uint32_t) {
  if (!g_added) return;
  // USB allows 0.25 % of clock error, which the internal oscillator misses by
  // far. The external clock can come seconds after power-on, and can stop.
  const bool clock_good = clockSource() == ClockSource::External;
  if (!g_started) {
    static bool tried = false;
    if (!clock_good || tried) return;
    tried = true;
    start();
    if (!g_started) return;
  }
  if (clock_good != g_attached) {
    g_attached = clock_good;
    if (clock_good) {
      tud_connect();
    } else {
      tud_disconnect();
    }
  }
  tud_task();

  const bool ready = g_attached && tud_ready();
  if (ready != g_ready) {
    g_ready = ready;
    if (ready) {
      ++g_counters.connects;
      netif_set_link_up(&g_netif);
    } else {
      netif_set_link_down(&g_netif);
    }
    logLine("usb: %s", ready ? "a PC is connected" : "no PC");
  }
}

bool usbReady() { return g_ready; }

void usbAddress(std::uint8_t out[4]) { std::memcpy(out, kDhcp.server, 4); }

void usbLogStatus() {
  logLine("usb: %s, address %u.%u.%u.%u, connected %lu times, %lu address answers", stateText(),
          kDhcp.server[0], kDhcp.server[1], kDhcp.server[2], kDhcp.server[3],
          static_cast<unsigned long>(g_counters.connects),
          static_cast<unsigned long>(g_counters.leases));
  logLine("usb: received %lu frames (dropped %lu), sent %lu (dropped %lu)",
          static_cast<unsigned long>(g_counters.rx_frames),
          static_cast<unsigned long>(g_counters.rx_dropped),
          static_cast<unsigned long>(g_counters.tx_frames),
          static_cast<unsigned long>(g_counters.tx_dropped));
}

void usbDescribe(char* out, std::size_t cap) {
  std::snprintf(out, cap, " usb=%s usb_dropped=%lu", stateText(),
                static_cast<unsigned long>(g_counters.rx_dropped + g_counters.tx_dropped));
}

}  // namespace platform
}  // namespace netdmd

// ---- what TinyUSB calls ----------------------------------------------------

using netdmd::platform::g_counters;
using netdmd::platform::g_netif;

extern "C" {

void OTG_FS_IRQHandler(void) { tusb_int_handler(0, true); }

std::uint32_t tusb_time_millis_api(void) { return millis(); }

// A frame from the PC. From tud_task(), so in the main loop.
bool tud_network_recv_cb(const std::uint8_t* src, std::uint16_t size) {
  struct pbuf* const p = pbuf_alloc(PBUF_RAW, size, PBUF_POOL);
  if (p != nullptr && pbuf_take(p, src, size) == ERR_OK) {
    ++g_counters.rx_frames;
    if (g_netif.input(p, &g_netif) != ERR_OK) pbuf_free(p);
  } else {
    if (p != nullptr) pbuf_free(p);
    ++g_counters.rx_dropped;  // TCP and the next picture make up for it
  }
  tud_network_recv_renew();
  return true;
}

std::uint16_t tud_network_xmit_cb(std::uint8_t* dst, void* ref, std::uint16_t) {
  const struct pbuf* const p = static_cast<const struct pbuf*>(ref);
  return pbuf_copy_partial(p, dst, p->tot_len, 0);
}

// ---- descriptors: what the PC is told the device is ----

namespace {

// pid.codes' identifier for tests. See docs/usb.md, "Identifier".
constexpr std::uint16_t kVendor = 0x1209;
constexpr std::uint16_t kProduct = 0x0001;

enum : std::uint8_t { kStrLanguage, kStrMaker, kStrProduct, kStrSerial, kStrInterface, kStrMac };
enum : std::uint8_t { kItfControl, kItfData, kItfCount };

constexpr std::uint8_t kEpNotify = 0x81;
constexpr std::uint8_t kEpOut = 0x02;
constexpr std::uint8_t kEpIn = 0x82;

constexpr std::uint8_t kVendorRequest = 1;

const tusb_desc_device_t kDevice = {
    sizeof(tusb_desc_device_t),
    TUSB_DESC_DEVICE,
    0x0201,  // 2.1: has a BOS descriptor
    TUSB_CLASS_MISC,
    MISC_SUBCLASS_COMMON,
    MISC_PROTOCOL_IAD,
    CFG_TUD_ENDPOINT0_SIZE,
    kVendor,
    kProduct,
    0x0100,
    kStrMaker,
    kStrProduct,
    kStrSerial,
    1,
};

constexpr std::uint16_t kConfigBytes = TUD_CONFIG_DESC_LEN + TUD_CDC_NCM_DESC_LEN;
const std::uint8_t kConfiguration[] = {
    // Powers itself; draws nothing to speak of from the PC.
    TUD_CONFIG_DESCRIPTOR(1, kItfCount, 0, kConfigBytes, TUSB_DESC_CONFIG_ATT_SELF_POWERED, 2),
    TUD_CDC_NCM_DESCRIPTOR(kItfControl, kStrInterface, kStrMac, kEpNotify, 64, kEpOut, kEpIn, 64,
                           CFG_TUD_NET_MTU, 50,
                           NCM_NETWORK_CAPS_ETH_FILTER | NCM_NETWORK_CAPS_NTB_INPUT_SIZE),
};
static_assert(sizeof(kConfiguration) == kConfigBytes, "configuration descriptor length");

// Tells Windows to use its own network driver without asking: compatible ID
// WINNCM in a Microsoft OS 2.0 descriptor.
constexpr std::uint16_t kMsBytes = 0x0A + 0x08 + 0x08 + 0x14;
const std::uint8_t kMicrosoft[] = {
    U16_TO_U8S_LE(0x000A), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR),
    U32_TO_U8S_LE(0x06030000), U16_TO_U8S_LE(kMsBytes),
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION), 0, 0,
    U16_TO_U8S_LE(kMsBytes - 0x0A),
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION), kItfControl, 0,
    U16_TO_U8S_LE(kMsBytes - 0x0A - 0x08),
    U16_TO_U8S_LE(0x0014), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID),
    'W', 'I', 'N', 'N', 'C', 'M', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static_assert(sizeof(kMicrosoft) == kMsBytes, "Microsoft descriptor length");

const std::uint8_t kBos[] = {
    TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(kMsBytes, kVendorRequest)};

}  // namespace

const std::uint8_t* tud_descriptor_device_cb(void) {
  return reinterpret_cast<const std::uint8_t*>(&kDevice);
}

const std::uint8_t* tud_descriptor_configuration_cb(std::uint8_t) { return kConfiguration; }

const std::uint8_t* tud_descriptor_bos_cb(void) { return kBos; }

const std::uint16_t* tud_descriptor_string_cb(std::uint8_t index, std::uint16_t) {
  static std::uint16_t out[32];
  char text[31] = "";
  switch (index) {
    case kStrLanguage:
      out[0] = static_cast<std::uint16_t>((TUSB_DESC_STRING << 8) | 4);
      out[1] = 0x0409;
      return out;
    case kStrMaker:
      std::strcpy(text, "netdmd");
      break;
    case kStrProduct:
    case kStrInterface:
      std::strcpy(text, "netdmd LED display");
      break;
    case kStrSerial:
    case kStrMac: {
      // The PC's end of the link. The display's end differs in the last bits.
      std::uint8_t mac[6];
      netdmd::platform::netMacAddress(mac);
      mac[5] ^= 0x02;
      std::snprintf(text, sizeof(text), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3],
                    mac[4], mac[5]);
      break;
    }
    default:
      return nullptr;
  }
  const std::size_t n = std::strlen(text);
  for (std::size_t i = 0; i < n; ++i) out[1 + i] = static_cast<std::uint8_t>(text[i]);
  out[0] = static_cast<std::uint16_t>((TUSB_DESC_STRING << 8) | (2 * n + 2));
  return out;
}

bool tud_vendor_control_xfer_cb(std::uint8_t rhport, std::uint8_t stage,
                                const tusb_control_request_t* request) {
  if (stage != CONTROL_STAGE_SETUP) return true;
  if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_VENDOR ||
      request->bRequest != kVendorRequest || request->wIndex != 7) {
    return false;
  }
  return tud_control_xfer(rhport, request, const_cast<std::uint8_t*>(kMicrosoft), kMsBytes);
}

}  // extern "C"
