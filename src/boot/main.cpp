// The bootloader: starts one of the two firmware slots, and goes back to the
// other one when an update does not hold. docs/updates.md.
//
// It runs on the reset clock, uses no interrupt and no library, and is never
// updated over the network. What it decides is lib/slots, which has the tests.
#include <stm32f4xx.h>

#include "netdmd/slots/boot_log.h"
#include "netdmd/slots/layout.h"
#include "netdmd/slots/stm32_flash.h"

using namespace netdmd::slots;

namespace {

const SlotHeader& headerOf(int slot) {
  return *reinterpret_cast<const SlotHeader*>(slotAddress(slot));
}

class ByCrc final : public SlotCheck {
 public:
  bool usable(int slot) override {
    const SlotHeader& h = headerOf(slot);
    return headerFits(h, slot) && crcUnit(slotAddress(slot) + kHeaderBytes, h.size) == h.crc;
  }
};

// The panel's output enable floats from reset on, and the panel would light
// whatever it holds: PC7 high keeps it dark (docs/hardware.md).
void blankPanel() {
  RCC->AHB1ENR |= RCC_AHB1ENR_GPIOCEN;
  (void)RCC->AHB1ENR;
  GPIOC->BSRR = GPIO_BSRR_BS7;
  GPIOC->MODER = (GPIOC->MODER & ~GPIO_MODER_MODER7) | GPIO_MODER_MODER7_0;
}

// Nothing the firmware does stops it again, so a version that hangs before
// it starts its own watchdog is restarted too. 32 s nominal; the firmware
// sets its own times.
void startWatchdog() {
  IWDG->KR = 0xCCCC;
  IWDG->KR = 0x5555;
  IWDG->PR = 6;       // divide by 256
  IWDG->RLR = 0xFFF;
  IWDG->KR = 0xAAAA;
}

[[noreturn]] void start(int slot) {
  const std::uint32_t vectors = slotAddress(slot) + kHeaderBytes;
  const std::uint32_t* v = reinterpret_cast<const std::uint32_t*>(vectors);
  SCB->VTOR = vectors;
  __DSB();
  __ISB();
  __asm volatile(
      "msr msp, %0\n"
      "bx %1\n"
      :
      : "r"(v[0]), "r"(v[1]));
  __builtin_unreachable();
}

// Neither slot holds a firmware: the red LED blinks fast until the watchdog
// tries again.
[[noreturn]] void nothingToStart() {
  RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
  (void)RCC->AHB1ENR;
  GPIOB->MODER = (GPIOB->MODER & ~GPIO_MODER_MODER14) | GPIO_MODER_MODER14_0;
  for (;;) {
    GPIOB->ODR ^= GPIO_ODR_OD14;
    for (volatile std::uint32_t i = 0; i < 200000; ++i) {
    }
  }
}

void markWord(const std::uint32_t* word, std::uint32_t value) {
  const std::uint8_t bytes[4] = {
      static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
      static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
  flashProgram(reinterpret_cast<std::uint32_t>(word), bytes, sizeof(bytes));
}

[[noreturn]] void run() {
  blankPanel();
  startWatchdog();
  ByCrc check;
  const BootRecord* log = reinterpret_cast<const BootRecord*>(kBootLogAddress);
  const Decision d = decide(log, kBootLogBytes / sizeof(BootRecord), check);
  if (d.record != nullptr) {
    if (d.reject) markWord(&d.record->outcome, kRejected);
    if (d.attempt >= 0) markWord(&d.record->attempt[d.attempt], kAttemptMade);
  }
  if (d.slot < 0) nothingToStart();
  start(d.slot);
}

}  // namespace

extern "C" {

extern std::uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _estack;

// What virtual functions refer to. Nothing is ever deleted, and the library's
// own versions would bring in its start-up code.
[[noreturn]] void __cxa_pure_virtual() { NVIC_SystemReset(); }
void operator delete(void*) noexcept {}
void operator delete(void*, unsigned int) noexcept {}

[[noreturn]] void resetHandler() {
  SCB->CPACR |= 0xFu << 20;  // the compiler may use floating-point registers
  __DSB();
  __ISB();
  const std::uint32_t* from = &_sidata;
  for (std::uint32_t* to = &_sdata; to < &_edata;) *to++ = *from++;
  for (std::uint32_t* to = &_sbss; to < &_ebss;) *to++ = 0;
  run();
}

[[noreturn]] void faultHandler() { NVIC_SystemReset(); }

__attribute__((section(".vectors"), used)) void (*const g_vectors[16])() = {
    reinterpret_cast<void (*)()>(&_estack),
    resetHandler,
    faultHandler, faultHandler, faultHandler, faultHandler, faultHandler,
    nullptr, nullptr, nullptr, nullptr,
    faultHandler, faultHandler, nullptr, faultHandler, faultHandler,
};

}  // extern "C"
