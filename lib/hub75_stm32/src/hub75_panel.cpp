// The scan engine. docs/hub75.md describes the design; the short version:
//
//   TIM8 update event --> DMA2 stream 1 --> one byte to GPIOE's low byte
//
// A line is 258 such bytes, clock edges included. When the last one is out
// the stream raises its transfer-complete interrupt, the only interrupt
// there is. The handler latches that line, starts TIM3 in one-pulse mode to
// hold output enable low for the bit's on-time, and starts the next line.
// So the LEDs are lit by a hardware pulse of exact length, and a late
// handler or a slow DMA only adds dark time.
//
// Sources: RM0090 Rev 23 (8.4 byte access to GPIO registers; table 44 DMA2
// request mapping; 10.3.12 direct mode; 10.3.17 stream configuration;
// 10.3.18 error management; 18.3.10 one-pulse mode; RCC_DCKCFGR TIMPRE),
// AN4031 Rev 3 (2.2.1 only DMA2 reaches AHB peripherals; 4.1 to 4.3 enable
// and disable order; tables 4 and 5 transfer time), ES0206 Rev 24 (2.1.3,
// 2.2.7).
#include "hub75_stm32/hub75_panel.h"

#include <new>

#include <Arduino.h>

#include "hub75/scan.h"

#if !defined(STM32F4xx)
#error "hub75_stm32 is written for the STM32F4: DMA2 stream 1, TIM8, TIM3."
#endif

namespace netdmd {

namespace {

constexpr int kDepth = hub75::tune::kBitDepth;
static_assert(kDepth >= 1 && kDepth <= hub75::kMaxBitDepth,
              "tune::kBitDepth must be 1 to 12");
static_assert(hub75::tune::kGpioSpeed <= 3, "tune::kGpioSpeed is 0 to 3");
static_assert(hub75::tune::kIrqPriority <= 15, "tune::kIrqPriority is 0 to 15");

// ---- pins (docs/hardware.md) -----------------------------------------------
// GPIOE 0..6: R0 G0 B0 R1 G1 B1 CLK, written by the DMA as one byte.
constexpr std::uint32_t kDataPinCount = 7;
constexpr std::uint32_t kDataBits = 0x7Fu;
// GPIOD 10..13: row address A to D. 14: E, held low. 15: latch.
constexpr std::uint32_t kAddrShift = 10;
constexpr std::uint32_t kAddrE = 1u << 14;
constexpr std::uint32_t kLatch = 1u << 15;
constexpr std::uint32_t kPortDFirstPin = 10;
constexpr std::uint32_t kPortDLastPin = 15;
constexpr std::uint32_t kPortDBits = 0xFC00u;
// GPIOC 7: output enable, low = LEDs on. Alternate function 2 is TIM3_CH2.
constexpr std::uint32_t kOePin = 7;
constexpr std::uint32_t kOeAlternate = 2;

constexpr std::uint32_t kModeOutput = 1;
constexpr std::uint32_t kModeAlternate = 2;

// ---- DMA2 stream 1 ---------------------------------------------------------
constexpr std::uint32_t kStreamFlags = DMA_LIFCR_CTCIF1 | DMA_LIFCR_CHTIF1 |
                                       DMA_LIFCR_CTEIF1 | DMA_LIFCR_CDMEIF1 |
                                       DMA_LIFCR_CFEIF1;
// Channel 7 (TIM8_UP), memory to peripheral, bytes on both sides (direct
// mode), memory pointer increments, highest stream priority, interrupt on
// transfer complete and on transfer error.
constexpr std::uint32_t kStreamCr = (7u << DMA_SxCR_CHSEL_Pos) | DMA_SxCR_PL |
                                    DMA_SxCR_MINC | DMA_SxCR_DIR_0 |
                                    DMA_SxCR_TCIE | DMA_SxCR_TEIE;

// Timer registers for one slot, per bit plane.
struct SlotRegs {
  std::uint16_t byte_arr = 0;  // TIM8 auto-reload: ticks per byte, minus one
  std::uint16_t oe_ccr = 0;    // TIM3 compare: ticks from start to LEDs on
  std::uint16_t oe_arr = 0;    // TIM3 auto-reload: 0 means no pulse
};

struct Engine {
  hub75::ScanSequencer seq{kDepth};
  // Two sets, so brightness changes at a frame boundary: the handler uses
  // regs[cur] and moves to regs[next] when a frame starts.
  SlotRegs regs[2][kDepth];
  std::uint8_t cur = 0;
  volatile std::uint8_t next = 0;
  // GPIOD set/reset word for each row address.
  std::uint32_t row_bsrr[hub75::kRowPairs] = {};
  volatile std::uint32_t frames = 0;
  volatile std::uint32_t oe_overruns = 0;
  volatile std::uint32_t dma_errors = 0;
};

Engine g;
hub75::PackTables g_tables;
// The two packed frames. The DMA reads them, so they must be in main RAM:
// the core-coupled memory at 0x10000000 is not on a bus the DMA can reach.
std::uint8_t g_buf[2][hub75::packedBytes(kDepth)];

void configPin(GPIO_TypeDef* port, std::uint32_t pin, std::uint32_t mode,
               std::uint32_t alternate) {
  const std::uint32_t two = 2 * pin;
  port->OTYPER &= ~(1u << pin);  // push-pull
  port->PUPDR &= ~(3u << two);   // no pull
  port->OSPEEDR = (port->OSPEEDR & ~(3u << two)) |
                  (hub75::tune::kGpioSpeed << two);
  const std::uint32_t four = 4 * (pin & 7u);
  port->AFR[pin >> 3] =
      (port->AFR[pin >> 3] & ~(0xFu << four)) | (alternate << four);
  port->MODER = (port->MODER & ~(3u << two)) | (mode << two);
}

// Input clock of the timers on one APB bus, from the clock tree as it is
// (RM0090 figure 16 notes 2 and 3, RCC_DCKCFGR bit 24).
std::uint32_t timerClockHz(bool apb2) {
  const std::uint32_t hclk = HAL_RCC_GetHCLKFreq();
  const std::uint32_t pclk =
      apb2 ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();
  // Prescaler field: 0xx divide by 1, 100 by 2, 101 by 4, 110 by 8, 111 by 16.
  const std::uint32_t ppre =
      apb2 ? (RCC->CFGR & RCC_CFGR_PPRE2) >> RCC_CFGR_PPRE2_Pos
           : (RCC->CFGR & RCC_CFGR_PPRE1) >> RCC_CFGR_PPRE1_Pos;
#if defined(RCC_DCKCFGR_TIMPRE)
  if (RCC->DCKCFGR & RCC_DCKCFGR_TIMPRE) return ppre <= 5 ? hclk : 4 * pclk;
#endif
  return ppre < 4 ? pclk : 2 * pclk;
}

// Stops the stream of bytes and the interrupt. Output enable is the caller's
// business (blankEarly()).
void stopScan() {
  HAL_NVIC_DisableIRQ(DMA2_Stream1_IRQn);
  if (RCC->APB2ENR & RCC_APB2ENR_TIM8EN) TIM8->DIER = 0;
  if (RCC->AHB1ENR & RCC_AHB1ENR_DMA2EN) {
    DMA2_Stream1->CR &= ~DMA_SxCR_EN;
    while (DMA2_Stream1->CR & DMA_SxCR_EN) {
    }
    DMA2->LIFCR = kStreamFlags;
  }
  HAL_NVIC_ClearPendingIRQ(DMA2_Stream1_IRQn);
}

// A line has gone out. Runs about 20000 times a second: no loops, no calls.
inline void lineDone() {
  const std::uint32_t flags = DMA2->LISR;
  DMA2->LIFCR = kStreamFlags;  // all of them, before the stream is enabled again
  TIM8->DIER = 0;              // drops a request raised since the last byte
  if (flags & DMA_LISR_TEIF1) g.dma_errors = g.dma_errors + 1;

  // The pulse of the slot that is ending finished long ago by construction.
  // If it has not, end it: nothing may be lit across a latch.
  if (TIM3->CR1 & TIM_CR1_CEN) {
    TIM3->CR1 = TIM_CR1_OPM;
    TIM3->EGR = TIM_EGR_UG;  // counter to 0: output back to off
    g.oe_overruns = g.oe_overruns + 1;
  }

  // The line just sent belongs to this slot. Latch it; with bit 0 the row
  // address changes in the same write. Output enable is high throughout.
  const hub75::ScanCursor shown = g.seq.lineDone();
  if (shown.bit == 0) {
    if (shown.row == 0) {
      g.cur = g.next;
      g.frames = g.frames + 1;
    }
    GPIOD->BSRR = g.row_bsrr[shown.row] | kLatch;
  } else {
    GPIOD->BSRR = kLatch;
  }
  const SlotRegs& r = g.regs[g.cur][shown.bit];

  // Next line. These writes also set the width of the latch pulse.
  DMA2_Stream1->M0AR = reinterpret_cast<std::uint32_t>(
      g_buf[g.seq.buffer()] + g.seq.sendingOffset());
  DMA2_Stream1->NDTR = hub75::kLineBytes;
  TIM8->ARR = r.byte_arr;  // this slot lasts 258 bytes at this pace
  GPIOD->BSRR = kLatch << 16;

  // LEDs on after the blanking delay, for this bit's time.
  if (r.oe_arr != 0) {
    TIM3->CCR2 = r.oe_ccr;
    TIM3->ARR = r.oe_arr;
    TIM3->CR1 = TIM_CR1_OPM | TIM_CR1_CEN;
  }

  // Stream first, then the request (AN4031 4.3). The counter restarts so the
  // first byte comes one full period from here, also when the new period is
  // shorter than the count already reached.
  DMA2_Stream1->CR = kStreamCr | DMA_SxCR_EN;
  TIM8->CNT = 0;
  TIM8->DIER = TIM_DIER_UDE;
}

}  // namespace

void Hub75Panel::blankEarly() {
  __HAL_RCC_GPIOC_CLK_ENABLE();
  GPIOC->BSRR = 1u << kOePin;
  configPin(GPIOC, kOePin, kModeOutput, 0);
}

bool Hub75Panel::begin() {
  running_ = false;
  blankEarly();
  stopScan();

  // The clocks as they are now, from the registers.
  SystemCoreClockUpdate();
  clocks_.hclk_hz = HAL_RCC_GetHCLKFreq();
  clocks_.pixel_timer_hz = timerClockHz(true);   // TIM8 is on APB2
  clocks_.oe_timer_hz = timerClockHz(false);     // TIM3 is on APB1
  timing_ = hub75::computeScanTiming(clocks_);
  if (!timing_.valid) return false;
  if (reinterpret_cast<std::uintptr_t>(&g_buf[0][0]) < 0x20000000u) {
    return false;  // linked into memory the DMA cannot read
  }

  hub75::buildPackTables(g_tables, kDepth, gamma_);
  hub75::packBlack(kDepth, g_buf[0]);
  hub75::packBlack(kDepth, g_buf[1]);

  new (&g) Engine();
  for (std::uint32_t row = 0; row < hub75::kRowPairs; ++row) {
    const std::uint32_t set = row << kAddrShift;
    const std::uint32_t reset = ((~row & 0xFu) << kAddrShift) | kAddrE;
    g.row_bsrr[row] = set | (reset << 16);
  }
  loadPulses();
  g.cur = g.next;

  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_DMA2_CLK_ENABLE();
  __HAL_RCC_TIM3_CLK_ENABLE();
  __HAL_RCC_TIM8_CLK_ENABLE();

  // Data, clock, address and latch: low, then outputs.
  GPIOE->BSRR = kDataBits << 16;
  for (std::uint32_t pin = 0; pin < kDataPinCount; ++pin) {
    configPin(GPIOE, pin, kModeOutput, 0);
  }
  GPIOD->BSRR = kPortDBits << 16;
  for (std::uint32_t pin = kPortDFirstPin; pin <= kPortDLastPin; ++pin) {
    configPin(GPIOD, pin, kModeOutput, 0);
  }

  // TIM3: one pulse on channel 2. PWM mode 1 without inversion: the pin is
  // high while the count is below the compare value, which includes the
  // stopped state (count 0, compare at least 1), and low from there until
  // the counter passes the auto-reload value and stops (RM0090 18.3.10).
  __HAL_RCC_TIM3_FORCE_RESET();
  __HAL_RCC_TIM3_RELEASE_RESET();
  TIM3->PSC = timing_.oe_prescaler;
  TIM3->ARR = 0xFFFF;
  TIM3->CCR2 = 1;
  TIM3->EGR = TIM_EGR_UG;  // the prescaler is loaded at an update event
  TIM3->SR = 0;
  TIM3->CCMR1 = 6u << TIM_CCMR1_OC2M_Pos;
  TIM3->CCER = TIM_CCER_CC2E;
  TIM3->CR1 = TIM_CR1_OPM;
  configPin(GPIOC, kOePin, kModeAlternate, kOeAlternate);

  // TIM8: free-running, undivided. Only a counter overflow raises a request.
  __HAL_RCC_TIM8_FORCE_RESET();
  __HAL_RCC_TIM8_RELEASE_RESET();
  TIM8->ARR = timing_.byte_ticks_min - 1;
  TIM8->CR1 = TIM_CR1_URS | TIM_CR1_CEN;

  // The stream: from the line buffer to the low byte of GPIOE's output
  // register, direct mode. Bits 8 to 15 of the port are not touched.
  DMA2->LIFCR = kStreamFlags;
  DMA2_Stream1->PAR = reinterpret_cast<std::uint32_t>(&GPIOE->ODR);
  DMA2_Stream1->FCR = 0;
  DMA2_Stream1->CR = kStreamCr;

  HAL_NVIC_SetPriority(DMA2_Stream1_IRQn, hub75::tune::kIrqPriority, 0);
  HAL_NVIC_EnableIRQ(DMA2_Stream1_IRQn);

  // Send the first line. Its interrupt latches it and starts everything else.
  DMA2_Stream1->M0AR = reinterpret_cast<std::uint32_t>(&g_buf[0][0]);
  DMA2_Stream1->NDTR = hub75::kLineBytes;
  DMA2_Stream1->CR = kStreamCr | DMA_SxCR_EN;
  TIM8->CNT = 0;
  TIM8->DIER = TIM_DIER_UDE;

  running_ = true;
  return true;
}

void Hub75Panel::show(const Frame& frame) {
  if (!running_) return;
  hub75::BufferSwap& swap = g.seq.swap();
  const int target = swap.beginPack();
  hub75::packFrame(frame, g_tables, options_, g_buf[target]);
  swap.commit(target);
}

void Hub75Panel::setBrightness(std::uint8_t level) {
  brightness_ = level;
  if (running_) loadPulses();
}

void Hub75Panel::setGamma(float gamma) {
  gamma_ = gamma;
  if (running_) hub75::buildPackTables(g_tables, kDepth, gamma_);
}

Hub75Panel::Stats Hub75Panel::stats() const {
  Stats s;
  s.frames = g.frames;
  s.swaps = g.seq.swap().swaps();
  s.oe_overruns = g.oe_overruns;
  s.dma_errors = g.dma_errors;
  return s;
}

// Writes the register set the handler is not using and points it there. The
// handler picks it up when the next frame starts.
void Hub75Panel::loadPulses() {
  hub75::OePulse pulses[hub75::kMaxBitDepth];
  hub75::computeOePulses(timing_, brightness_, pulses);

  const std::uint32_t primask = __get_PRIMASK();
  __disable_irq();
  const std::uint8_t target = static_cast<std::uint8_t>(1 - g.cur);
  for (int b = 0; b < kDepth; ++b) {
    SlotRegs& r = g.regs[target][b];
    r.byte_arr = static_cast<std::uint16_t>(timing_.byte_ticks[b] - 1);
    r.oe_ccr = pulses[b].ccr;
    r.oe_arr = pulses[b].arr;
  }
  g.next = target;
  if (!primask) __enable_irq();
}

}  // namespace netdmd

extern "C" void DMA2_Stream1_IRQHandler(void) {
  netdmd::lineDone();
  // ES0206 2.1.3: a store to a peripheral must not be the last thing before
  // the exception return.
  __DSB();
}
