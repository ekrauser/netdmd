// netdmd module firmware: the shield's ESP-12 as a WiFi network card for the
// board. docs/wifi.md.
//
// The board's LwIP owns the IP address. This firmware associates with the
// access point and moves Ethernet frames between the air and UART0, framed
// and paced by the netif_esp library. It keeps quiet and keeps the radio off
// until the board speaks first.
#include <Arduino.h>
#include <ESP8266WiFi.h>

extern "C" {
#include <user_interface.h>
}

#include "netif_esp/baud.h"
#include "netif_esp/module_link.h"
#include "netif_esp/port.h"
#include "portal.h"
#include "radio.h"

extern "C" {
// The CRC of this image, which the core's build tooling writes into it
// (tools/elf2bin.py). It serves as the build number: the board reads the same
// four bytes out of the image file it carries.
extern uint32_t __crc_val;
// The core's packet-capture hook (tools/sdk/lwip2/include/gluedebug.h),
// called for every frame the station interface receives or sends. The core's
// Netdump library uses it the same way.
extern void (*phy_capture)(int netif_idx, const char* data, size_t len, int out,
                           int success);
}

namespace {

constexpr int kPinLed = 2;        // the module's blue LED, lit when low
constexpr int kPinRts = 15;       // U0RTS: high tells the board to wait
// The board checks RTS before each 64-byte transfer, so RTS has to rise
// while 64 bytes and a few in flight still fit in the 128-byte FIFO.
constexpr uint32_t kRtsThreshold = 56;
// The UART interrupt empties the FIFO into the driver's buffer from here on,
// well before RTS would rise.
constexpr uint32_t kRxIrqThreshold = 32;

// The UART interrupt refills the transmit FIFO when this few bytes are left:
// 95 us of sending at 4.2 Mbaud.
constexpr uint32_t kTxIrqThreshold = 40;

// A ring each way between the UART's interrupt and the main loop. The core's
// driver has none for sending: its write goes straight into the 128-byte FIFO,
// which is empty again after 0.3 ms at 4.2 Mbaud, long before the main loop
// comes round. The counters run freely; sizes are powers of two.
constexpr uint32_t kTxRing = 2048;
constexpr uint32_t kRxRing = 4096;
uint8_t tx_ring[kTxRing];
uint8_t rx_ring[kRxRing];
volatile uint32_t tx_head = 0;
volatile uint32_t tx_tail = 0;
volatile uint32_t rx_head = 0;
volatile uint32_t rx_tail = 0;

inline __attribute__((always_inline)) void barrier() {
  asm volatile("" ::: "memory");
}

// Both run in the interrupt, or with it disabled.
void IRAM_ATTR rx_from_fifo() {
  uint32_t head = rx_head;
  const uint32_t tail = rx_tail;
  while (((USS(0) >> USRXC) & 0xFF) != 0) {
    if (head - tail >= kRxRing) {
      // Full: leave the rest in the FIFO, where RTS stops the board. read()
      // turns the interrupt on again.
      USIE(0) &= ~(1 << UIFF);
      break;
    }
    rx_ring[head & (kRxRing - 1)] = static_cast<uint8_t>(USF(0));
    ++head;
  }
  barrier();
  rx_head = head;
}

void IRAM_ATTR tx_to_fifo() {
  uint32_t tail = tx_tail;
  const uint32_t head = tx_head;
  int room = 0x7F - static_cast<int>((USS(0) >> USTXC) & 0xFF);
  while (room > 0 && tail != head) {
    USF(0) = tx_ring[tail & (kTxRing - 1)];
    ++tail;
    --room;
  }
  barrier();
  tx_tail = tail;
  if (tail == head) USIE(0) &= ~(1 << UIFE);
}

void IRAM_ATTR on_uart_irq(void*, void*) {
  const uint32_t status = USIS(0);
  if (status & (1 << UIFF)) rx_from_fifo();
  if (status & (1 << UIFE)) tx_to_fifo();
  USIC(0) = status;
}

// UART0 on GPIO1 (TX) and GPIO3 (RX). Never blocks and never yields.
class UartPort : public netif_esp::SerialPort {
 public:
  void begin() {
    // The core sets up the pins and the frame format; the interrupt is taken
    // over from it below, and Serial is not used after that.
    Serial.setRxBufferSize(128);
    Serial.begin(netif_esp::kBaseBaud);
    Serial.setDebugOutput(false);
    USD(0) = netif_esp::kModuleBaseDivider;
    ETS_UART_INTR_DISABLE();
    // Hardware flow control toward the board. The core has no call for it,
    // so the registers are set directly (ESP8266 Technical Reference, UART
    // chapter: UART_CONF1 rx_flow_en and rx_flow_thrhd; MTDO function 4 is
    // U0RTS).
    pinMode(kPinRts, FUNCTION_4);
    // No receive timeout (UCTOE): read() takes what is in the FIFO anyway.
    // With the core's handler, which did not clear it, the timeout stopped
    // the module during the flash check in setup() until its watchdog reset
    // it (bench, 2026-12-23).
    USC1(0) = (kRxIrqThreshold << UCFFT) | (kTxIrqThreshold << UCFET) |
              (kRtsThreshold << UCRXHFT) | (1 << UCRXHFE);
    USIC(0) = 0xFFFF;
    USIE(0) = 1 << UIFF;
    ETS_UART_INTR_ATTACH(on_uart_irq, nullptr);
    ETS_UART_INTR_ENABLE();
  }
  size_t read(uint8_t* buf, size_t cap) override {
    ETS_UART_INTR_DISABLE();
    rx_from_fifo();
    ETS_UART_INTR_ENABLE();
    const uint32_t head = rx_head;
    uint32_t tail = rx_tail;
    barrier();
    size_t n = 0;
    while (n < cap && tail != head) buf[n++] = rx_ring[tail++ & (kRxRing - 1)];
    barrier();
    rx_tail = tail;
    if (n != 0) enable(1 << UIFF);
    return n;
  }
  size_t write(const uint8_t* data, size_t len) override {
    uint32_t head = tx_head;
    const uint32_t room = kTxRing - (head - tx_tail);
    const size_t n = len < room ? len : room;
    for (size_t i = 0; i < n; ++i) tx_ring[head++ & (kTxRing - 1)] = data[i];
    barrier();
    tx_head = head;
    if (n != 0) enable(1 << UIFE);
    return n;
  }
  bool tx_idle() override {
    return tx_head == tx_tail && ((USS(0) >> USTXC) & 0xFF) == 0;
  }
  void set_divider(uint32_t divider) override { USD(0) = divider; }

 private:
  void enable(uint32_t bits) {
    ETS_UART_INTR_DISABLE();
    USIE(0) |= bits;
    ETS_UART_INTR_ENABLE();
  }
};

UartPort port;
EspRadio radio;
Portal portal(radio);
// One DDP display frame is nine full Ethernet frames, 13.7 KB on the wire.
uint8_t tx_storage[16384];
netif_esp::ModuleLink* link = nullptr;

constexpr uint16_t kEtherTypeIpv4 = 0x0800;
constexpr uint16_t kEtherTypeArp = 0x0806;

// Every frame the station receives is copied to the board. The module's own
// stack sees it too and drops it: nothing is addressed to its link-local
// address. Only ARP and IPv4 go on; the board's LwIP has no IPv6.
void on_capture(int netif_idx, const char* data, size_t len, int out, int) {
  if (out != 0 || netif_idx != STATION_IF || link == nullptr) return;
  if (len < netif_esp::kMinEthFrame) return;
  const uint8_t* frame = reinterpret_cast<const uint8_t*>(data);
  const uint16_t type = static_cast<uint16_t>((frame[12] << 8) | frame[13]);
  if (type != kEtherTypeIpv4 && type != kEtherTypeArp) return;
  // Start it on its way now: the next frames of a burst follow before the
  // main loop runs.
  if (link->from_air(frame, len)) link->pump_tx();
}

}  // namespace

void setup() {
  // The lines that share the module's strap and SPI pins with the board:
  // inputs, pulled up, so that nothing floats and nothing is driven.
  pinMode(0, INPUT_PULLUP);
  pinMode(12, INPUT_PULLUP);
  pinMode(13, INPUT_PULLUP);
  pinMode(14, INPUT_PULLUP);
  pinMode(kPinLed, OUTPUT);
  digitalWrite(kPinLed, HIGH);

  port.begin();
  radio.begin();
  radio.set_image_ok(ESP.checkFlashCRC());

  static netif_esp::ModuleLink the_link(port, radio, tx_storage,
                                        sizeof(tx_storage), __crc_val);
  link = &the_link;
  link->begin(millis());
  phy_capture = on_capture;
}

void loop() {
  // The link first, with the time as it is now: it stamps its answers with
  // it, and the board measures its clock against those stamps. Everything
  // that can take long comes after.
  const uint32_t now = millis();
  link->poll(now);
  if (radio.poll(millis())) link->radio_changed();
  // One line for the board's log each time the board starts talking.
  static bool greeted = false;
  if (!link->host_alive()) {
    greeted = false;
  } else if (!greeted) {
    greeted = true;
    char line[96];
    snprintf(line, sizeof(line), "esp12 build %08x heap %u reset: %s",
             static_cast<unsigned>(__crc_val),
             static_cast<unsigned>(ESP.getFreeHeap()),
             ESP.getResetReason().c_str());
    link->log(line);
  }
  portal.set_active(radio.portal_wanted());
  portal.poll();
  // Lit: associated. Blinking: the setup network is up.
  const bool lit = portal.active() ? ((now >> 9) & 1) != 0 : radio.connected();
  digitalWrite(kPinLed, lit ? LOW : HIGH);
}
