// Bench tool, board side: connects a PC serial port to the module's UART, so
// that esptool on the PC can identify, read out and write the module through
// the board. docs/wifi.md, "Bench checklist".
#pragma once

#if !defined(ARDUINO_ARCH_STM32)
#error "netif_esp/esp_bridge.h is the board side: include it from the STM32 firmware only"
#endif

#include <Arduino.h>

#include <cstdint>

namespace netif_esp {

// Resets the module, into its ROM loader if rom_loader is true and into its
// firmware otherwise, and then copies bytes both ways between pc and the
// module at baud, for ever. pc must already be open at the same rate.
[[noreturn]] void esp_bridge_run(Stream& pc, std::uint32_t baud,
                                 bool rom_loader);

}  // namespace netif_esp
