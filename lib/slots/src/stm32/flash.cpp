#if defined(STM32F439xx)

#include "netdmd/slots/stm32_flash.h"

#include <stm32f4xx.h>

namespace netdmd {
namespace slots {

namespace {

constexpr std::uint32_t kErrors = FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR |
                                  FLASH_SR_PGSERR | FLASH_SR_SOP;
constexpr std::uint32_t kWordAtATime = FLASH_CR_PSIZE_1;  // 2.7 to 3.6 V

void waitIdle() {
  while ((FLASH->SR & FLASH_SR_BSY) != 0) {
  }
}

// The data cache is off from open() to close(). Erratum 2.2.12 of this chip
// (ST ES0206, "Data cache might be corrupted during Flash read-while-write
// operation"): a write to one bank updates the cache, and a fetch from the
// other bank at that moment can leave wrong data in it, which the processor
// then keeps reading. What it hits are the constants of running code. Seen
// here: a register's address came back wrong in the panel's interrupt.
bool g_cache_was_on = false;

void open() {
  waitIdle();
  if ((FLASH->CR & FLASH_CR_LOCK) != 0) {
    g_cache_was_on = (FLASH->ACR & FLASH_ACR_DCEN) != 0;
    FLASH->ACR &= ~FLASH_ACR_DCEN;
    FLASH->KEYR = 0x45670123u;
    FLASH->KEYR = 0xCDEF89ABu;
  }
  FLASH->SR = kErrors | FLASH_SR_EOP;  // written with ones to clear
}

// Resetting the cache is part of ST's workaround, and it makes the next read
// of what was written come from the flash.
void close() {
  FLASH->CR = FLASH_CR_LOCK;
  FLASH->ACR &= ~FLASH_ACR_DCEN;
  FLASH->ACR |= FLASH_ACR_DCRST;
  FLASH->ACR &= ~FLASH_ACR_DCRST;
  if (g_cache_was_on) FLASH->ACR |= FLASH_ACR_DCEN;
}

}  // namespace

bool flashProgram(std::uint32_t address, const std::uint8_t* data, std::size_t bytes) {
  if (address % 4 != 0 || bytes % 4 != 0) return false;
  open();
  FLASH->CR = kWordAtATime | FLASH_CR_PG;
  bool ok = true;
  for (std::size_t i = 0; ok && i < bytes; i += 4) {
    const std::uint32_t word = static_cast<std::uint32_t>(data[i]) |
                               static_cast<std::uint32_t>(data[i + 1]) << 8 |
                               static_cast<std::uint32_t>(data[i + 2]) << 16 |
                               static_cast<std::uint32_t>(data[i + 3]) << 24;
    *reinterpret_cast<volatile std::uint32_t*>(address + i) = word;
    __DSB();
    waitIdle();
    ok = (FLASH->SR & kErrors) == 0;
  }
  close();
  return ok;
}

void flashEraseStart(int sector) {
  open();
  // Sectors 12 to 23 are numbered from 16 in the register (3.9.8).
  const std::uint32_t number = static_cast<std::uint32_t>(sector > 11 ? sector + 4 : sector);
  FLASH->CR = kWordAtATime | FLASH_CR_SER | (number << FLASH_CR_SNB_Pos);
  FLASH->CR |= FLASH_CR_STRT;
  __DSB();
}

EraseState flashErasePoll() {
  if ((FLASH->SR & FLASH_SR_BSY) != 0) return EraseState::Busy;
  const bool ok = (FLASH->SR & kErrors) == 0;
  close();
  return ok ? EraseState::Done : EraseState::Failed;
}

bool flashErase(int sector) {
  flashEraseStart(sector);
  waitIdle();
  return flashErasePoll() == EraseState::Done;
}

std::uint32_t crcUnit(std::uint32_t address, std::size_t bytes) {
  RCC->AHB1ENR |= RCC_AHB1ENR_CRCEN;
  (void)RCC->AHB1ENR;
  CRC->CR = CRC_CR_RESET;
  const volatile std::uint32_t* p = reinterpret_cast<const volatile std::uint32_t*>(address);
  for (std::size_t n = bytes / 4; n != 0; --n) CRC->DR = *p++;
  const std::uint32_t crc = CRC->DR;
  RCC->AHB1ENR &= ~RCC_AHB1ENR_CRCEN;
  return crc;
}

}  // namespace slots
}  // namespace netdmd

#endif  // STM32F439xx
