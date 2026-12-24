#include "keys.h"

#include <Arduino.h>

#include <cstring>

#include "netdmd/slots/stm32_flash.h"

namespace netdmd {
namespace platform {

bool ChipRandom::fill(std::uint8_t* out, std::size_t len) {
  __HAL_RCC_RNG_CLK_ENABLE();
  RNG->SR = 0;  // clears the latched error flags
  RNG->CR = RNG_CR_RNGEN;

  bool ok = true;
  bool first = true;
  std::uint32_t last = 0;
  std::size_t done = 0;
  while (ok && done < len) {
    // A word takes 40 cycles of the 48 MHz clock, under a microsecond.
    std::uint32_t spins = 0;
    while ((RNG->SR & RNG_SR_DRDY) == 0 && ++spins < 20000) {
    }
    const std::uint32_t status = RNG->SR;
    if ((status & RNG_SR_DRDY) == 0 ||
        (status & (RNG_SR_SEIS | RNG_SR_CEIS | RNG_SR_SECS | RNG_SR_CECS)) != 0) {
      ok = false;
      break;
    }
    const std::uint32_t word = RNG->DR;
    // The reference manual's rule (RM0090, 24.3.1, after FIPS 140-2): the
    // first word is only compared with the next, and two equal words in a row
    // are a failure.
    if (!first && word == last) ok = false;
    const bool use = !first;
    first = false;
    last = word;
    if (!ok || !use) continue;
    std::size_t n = len - done;
    if (n > sizeof(word)) n = sizeof(word);
    std::memcpy(out + done, &word, n);
    done += n;
  }

  RNG->CR = 0;
  __HAL_RCC_RNG_CLK_DISABLE();
  if (!ok) std::memset(out, 0, len);
  at_us_ = micros();
  stamped_ = true;
  return ok;
}

bool ChipRandom::takeStamp(std::uint32_t& at_us) {
  if (!stamped_) return false;
  stamped_ = false;
  at_us = at_us_;
  return true;
}

bool KeySector::program(std::size_t offset, const std::uint8_t* data, std::size_t len) {
  if (offset % 4 != 0 || len % 4 != 0 || offset > kBytes || len > kBytes - offset) return false;
  return slots::flashProgram(kAddress + offset, data, len);
}

bool KeySector::erase() { return slots::flashErase(12); }

}  // namespace platform
}  // namespace netdmd
