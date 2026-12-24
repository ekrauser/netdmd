// Clock set-up of the bring-up firmware. See clock.cpp.
#pragma once

#include <cstdint>

namespace bringup {

// 0 if the 168 MHz clock came up. 1: the PLL did not lock, 2: the switch to
// it failed. In both cases the chip is still running, from the bare 16 MHz
// internal oscillator.
std::uint8_t clockFault();

// What the system clock runs from right now, read from the RCC registers.
const char* clockSourceName();

}  // namespace bringup
