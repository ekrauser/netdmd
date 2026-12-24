// Compile check for the board. Not the firmware and never flashed: it only
// proves that the Home Assistant libraries build with the board's toolchain
// (arm-none-eabi, Arduino core for STM32) and lets board_build.sh measure
// what they cost in flash and RAM. The real wiring is in
// src/target; docs/home-assistant.md says what it has to provide.
//
// Built twice by board_build.sh: with NETDMD_HA_BASELINE defined it is an
// empty sketch, without it the libraries are linked in and kept alive.
#include <Arduino.h>

#ifndef NETDMD_HA_BASELINE
#include "netdmd/frame.h"
#include "netdmd/ha/device.h"
#include "netdmd/ha/esphome/server.h"
#include "netdmd/ha/mdns.h"

namespace {

class StubDevice final : public netdmd::ha::Device {
 public:
  netdmd::ha::Status st;
  void status(netdmd::ha::Status& out, std::uint32_t) override { out = st; }
  std::uint8_t idleScreenCount() const override { return 2; }
  const char* idleScreenName(std::uint8_t i) const override { return i == 0 ? "Clock" : "Status"; }
  bool canShowMessages() const override { return true; }
  void setPower(bool on) override { st.on = on; }
  void setBrightness(std::uint8_t level) override { st.brightness = level; }
  bool setIdleScreen(std::uint8_t i) override {
    st.idle_screen = i;
    return true;
  }
  bool showMessage(const netdmd::ha::Message& m) override { return m.len < 400; }
  void restart() override {}
};

// Stands in for a TCP connection and for the mDNS socket.
class SerialWriter final : public netdmd::ByteWriter {
 public:
  bool write(const std::uint8_t* data, std::size_t len) override {
    return Serial.write(data, len) == len;
  }
};

netdmd::ha::Identity identity;
StubDevice device;
netdmd::ha::EsphomeServer server(identity, device);
netdmd::ha::MdnsResponder mdns(identity, device);
SerialWriter writer;
netdmd::StreamSink* sink = nullptr;

}  // namespace

void setup() {
  Serial.begin(115200);
  identity.version = netdmd::version();
  sink = server.accept(writer, millis());
}

void loop() {
  std::uint8_t buf[64];
  const std::size_t n = Serial.readBytes(buf, sizeof(buf));
  const std::uint32_t now = millis();
  if (sink != nullptr && n != 0 && !sink->feed(buf, n, now)) {
    sink->closed(now);
    sink = server.accept(writer, now);
  }
  mdns.datagram(buf, n, &writer, now);
  server.poll(now);
  mdns.poll(now, writer);
}

#else

void setup() { Serial.begin(115200); }
void loop() {
  uint8_t buf[64];
  Serial.write(buf, Serial.readBytes(buf, sizeof(buf)));
}

#endif
