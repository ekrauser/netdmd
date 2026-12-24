// Bench firmware for the board: the ST-Link's virtual COM port becomes the
// module's serial port, with the module held in its ROM loader. esptool on
// the PC can then identify the module, read its whole flash out and write
// it. Not part of any build environment; docs/wifi.md, "Bench checklist",
// says how it is used.
//
// MENU held at power-up: start the module's own firmware instead and show
// what it prints (the ROM's boot line is at 74880 baud and shows as noise).
#include <Arduino.h>

#include "netif_esp/esp_bridge.h"

void setup() {
  // Nothing scans the panel here: keep its LEDs off, or the lines it last
  // latched would stay lit.
  digitalWrite(PC7, HIGH);
  pinMode(PC7, OUTPUT);
  pinMode(PD3, INPUT_PULLDOWN);  // MENU: the button connects it to 3.3 V
  delay(10);
#ifdef NETIF_ESP_BRIDGE_RUN
  const bool run_firmware = true;
#else
  const bool run_firmware = digitalRead(PD3) == HIGH;
#endif
  pinMode(LED_BLUE, OUTPUT);
  digitalWrite(LED_BLUE, run_firmware ? LOW : HIGH);  // lit: ROM loader
#ifndef NETIF_ESP_BRIDGE_BAUD
#define NETIF_ESP_BRIDGE_BAUD 115200
#endif
  Serial.begin(NETIF_ESP_BRIDGE_BAUD);
  netif_esp::esp_bridge_run(Serial, NETIF_ESP_BRIDGE_BAUD, !run_firmware);
}

void loop() {}
