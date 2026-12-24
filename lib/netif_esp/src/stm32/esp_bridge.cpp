#if defined(ARDUINO_ARCH_STM32)

#include "netif_esp/esp_bridge.h"

#include "usart2_port.h"

namespace netif_esp {

void esp_bridge_run(Stream& pc, std::uint32_t baud, bool rom_loader) {
  static Usart2Port port;
  port.begin();
  // Whatever runs on the module here (its ROM, esptool's stub, some other
  // firmware) does not drive RTS.
  port.set_flow_control(false);
  port.set_divider((port.clock_hz() + baud / 2) / baud);
  port.set_boot_select(rom_loader);
  delay(50);
  port.set_reset(false);
  delay(100);  // the ROM has read GPIO0 by now
  port.set_boot_select(false);

  std::uint8_t up[Usart2Port::kTxChunk];
  std::size_t held = 0;
  std::size_t sent = 0;
  std::uint8_t down[256];
  for (;;) {
    const std::size_t n = port.read(down, sizeof(down));
    if (n != 0) pc.write(down, n);
    if (sent == held) {
      held = 0;
      sent = 0;
      while (held < sizeof(up) && pc.available() > 0) {
        up[held++] = static_cast<std::uint8_t>(pc.read());
      }
    }
    if (sent < held) sent += port.write(up + sent, held - sent);
  }
}

}  // namespace netif_esp

#endif  // ARDUINO_ARCH_STM32
