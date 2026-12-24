// System clock: 168 MHz from the internal oscillator, or from the ST-Link's
// 8 MHz output when that is running. Never waits for the external clock, and
// moves to it when it appears later: at a start on 5 V alone the ST-Link is
// not up yet when the board looks for its clock.
// See docs/platform.md, "Clock".
//
// The same PLL output either way (2 MHz into the PLL, x168, /2), so every
// peripheral clock is identical on both sources and equal to the core's stock
// configuration for this board, which the bring-up firmware uses:
//   SYSCLK and HCLK 168 MHz, APB1 42 MHz (timers 84), APB2 84 MHz (timers 168),
//   48 MHz for SDIO and the random number generator.
#include "clock.h"

#include <Arduino.h>

namespace netdmd {
namespace platform {
namespace {

constexpr std::uint32_t kPllN = 168;
constexpr std::uint32_t kPllQ = 7;
constexpr std::uint32_t kPllMInternal = 8;  // 16 MHz / 8
constexpr std::uint32_t kPllMExternal = 4;  //  8 MHz / 4

// Loop counts, not milliseconds: these run before the tick is trustworthy and
// inside the NMI handler. One pass is a register read and a compare, a few
// cycles at 16 MHz, so 20 000 passes are about 10 ms. An external clock that
// is present is reported ready after six of its periods, under a microsecond.
constexpr std::uint32_t kProbeSpins = 20000;
constexpr std::uint32_t kRelockSpins = 100000;

// Written by the NMI handler, read by start-up code and the main loop. Plain
// constant-initialised variables: this file runs before static constructors.
volatile ClockSource g_source = ClockSource::Internal;
ExternalProbe g_probe;
// True while the system runs from the PLL on the external clock with flash
// wait states and voltage in place: the state in which the NMI handler may
// bring the PLL back by itself.
volatile bool g_started = false;
volatile bool g_lost_early = false;  // the external clock stopped before that
volatile bool g_loss_event = false;  // for takeClockLossEvent()
std::uint32_t g_since_ms = 0;        // when the clock in use was taken

// For clockService(): how often it looks, and how many good measurements in a
// row it wants before it moves.
constexpr std::uint32_t kLookMs = 50;
constexpr std::uint32_t kLookAgainMs = 1000;    // when there was nothing
constexpr std::uint32_t kAfterTroubleMs = 10000;
constexpr int kGoodLooks = 4;
std::uint32_t g_look_at_ms = 0;
int g_good_looks = 0;

bool waitSet(volatile std::uint32_t& reg, std::uint32_t mask, std::uint32_t spins) {
  while (spins-- != 0) {
    if ((reg & mask) != 0) return true;
  }
  return false;
}

bool waitClear(volatile std::uint32_t& reg, std::uint32_t mask, std::uint32_t spins) {
  while (spins-- != 0) {
    if ((reg & mask) == 0) return true;
  }
  return false;
}

void stopExternal() {
  RCC->CR &= ~(RCC_CR_CSSON | RCC_CR_HSEON);
  waitClear(RCC->CR, RCC_CR_HSERDY, kProbeSpins);
  RCC->CR &= ~RCC_CR_HSEBYP;  // writable only while the oscillator is off
}

// Is what toggles the external input an 8 MHz clock? The ready flag alone
// says only that six edges were counted, and with the ST-Link unpowered the
// input may be floating. Measure it against the internal oscillator: TIM11's
// input can be switched from its pin to the external clock divided down, an
// arrangement the chip has for this measurement. The timer is used for a
// fraction of a millisecond here, then reset and switched off.
//
// timer_mhz: what the timer counts. 16 on the reset clock tree, 168 later;
// both come from the internal oscillator.
bool measureExternal(std::uint32_t timer_mhz) {
  constexpr std::uint32_t kDivide = 16;      // 8 MHz / 16 = 500 kHz at the timer
  const std::uint32_t nominal = kExternalProbeNominal * timer_mhz / 16;
  const std::uint32_t tolerance = nominal / 10;
  constexpr int kIntervals = 8;
  // Captures come 16 us apart; give each about 1 ms before giving up.
  constexpr std::uint32_t kCaptureSpins = 4000;

  const std::uint32_t saved_cfgr = RCC->CFGR;
  RCC->CFGR = (saved_cfgr & ~RCC_CFGR_RTCPRE) | (kDivide << RCC_CFGR_RTCPRE_Pos);
  RCC->APB2ENR |= RCC_APB2ENR_TIM11EN;
  (void)RCC->APB2ENR;  // the clock enable needs a moment before the first write

  TIM11->OR = TIM_OR_TI1_RMP_1;  // input 1 from the divided external clock
  TIM11->PSC = 0;
  TIM11->ARR = 0xFFFF;
  // Capture on input 1, every 8th rising edge: one capture per 16 us, which
  // is kExternalProbeNominal (256) counts at 16 MHz, 2688 at 168.
  TIM11->CCMR1 = TIM_CCMR1_CC1S_0 | TIM_CCMR1_IC1PSC;
  TIM11->CCER = TIM_CCER_CC1E;
  TIM11->EGR = TIM_EGR_UG;
  TIM11->SR = 0;
  TIM11->CR1 = TIM_CR1_CEN;

  bool good = true;
  std::uint32_t last = 0;
  for (int i = 0; i <= kIntervals; ++i) {
    if (!waitSet(TIM11->SR, TIM_SR_CC1IF, kCaptureSpins)) {
      good = false;
      g_probe.counts = 0;
      break;
    }
    const std::uint32_t at = TIM11->CCR1;  // reading clears the flag
    if (i > 0) {
      const std::uint32_t interval = (at - last) & 0xFFFFu;
      g_probe.counts = static_cast<std::uint16_t>(interval * 16 / timer_mhz);
      if (interval < nominal - tolerance || interval > nominal + tolerance) {
        good = false;
        break;
      }
    }
    last = at;
  }

  TIM11->CR1 = 0;
  RCC->APB2RSTR |= RCC_APB2RSTR_TIM11RST;
  RCC->APB2RSTR &= ~RCC_APB2RSTR_TIM11RST;
  RCC->APB2ENR &= ~RCC_APB2ENR_TIM11EN;
  RCC->CFGR = saved_cfgr;
  return good;
}

// Is an 8 MHz clock arriving on the external input? Bounded: about 10 ms
// when nothing toggles it, a few milliseconds more when something does.
bool probeExternal() {
  RCC->CR &= ~RCC_CR_HSEON;
  waitClear(RCC->CR, RCC_CR_HSERDY, kProbeSpins);
  // Bypass: the pin is driven by the ST-Link's clock output. There is no
  // crystal on this board (docs/hardware.md).
  RCC->CR |= RCC_CR_HSEBYP;
  RCC->CR |= RCC_CR_HSEON;
  g_probe.ready = waitSet(RCC->CR, RCC_CR_HSERDY, kProbeSpins);
  g_probe.accepted = g_probe.ready && measureExternal(16);
  if (g_probe.accepted) return true;
  stopExternal();
  return false;
}

// Lock the PLL on one source and move the system to it, through the HAL so
// flash wait states, SystemCoreClock and the tick are updated in the right
// order. The HAL's own waits are bounded: 2 ms for PLL lock, 5 s for the
// switch, which it reaches only if the PLL stops in the instant between.
bool startPll(bool external) {
  RCC_OscInitTypeDef osc = {};
  osc.OscillatorType = RCC_OSCILLATORTYPE_NONE;  // oscillators are already as wanted
  osc.PLL.PLLState = RCC_PLL_ON;
  osc.PLL.PLLSource = external ? RCC_PLLSOURCE_HSE : RCC_PLLSOURCE_HSI;
  osc.PLL.PLLM = external ? kPllMExternal : kPllMInternal;
  osc.PLL.PLLN = kPllN;
  osc.PLL.PLLP = RCC_PLLP_DIV2;
  osc.PLL.PLLQ = kPllQ;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) return false;

  RCC_ClkInitTypeDef clk = {};
  clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 |
                  RCC_CLOCKTYPE_PCLK2;
  clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
  clk.APB1CLKDivider = RCC_HCLK_DIV4;
  clk.APB2CLKDivider = RCC_HCLK_DIV2;
  return HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) == HAL_OK;
}

// Back to the bare internal oscillator with the PLL off: the state the HAL
// expects before it configures the PLL.
void fallBackToBareInternal() {
  RCC->CFGR &= ~RCC_CFGR_SW;  // 00: internal oscillator
  for (std::uint32_t spins = kRelockSpins; spins != 0; --spins) {
    if ((RCC->CFGR & RCC_CFGR_SWS) == RCC_CFGR_SWS_HSI) break;
  }
  RCC->CR &= ~RCC_CR_PLLON;
  waitClear(RCC->CR, RCC_CR_PLLRDY, kRelockSpins);
  stopExternal();
}

// The PLL off and on again with another source, at the same output frequency,
// while the core runs from the bare 16 MHz oscillator: flash wait states,
// voltage scale and every prescaler stay as they are, so no peripheral
// notices beyond a pause of a few hundred microseconds.
//
// To the internal oscillator when the external clock has stopped: the clock
// security system has then already put the core on the bare oscillator and
// switched the PLL off. To the external clock from clockService().
bool relock(bool external) {
  RCC->CFGR &= ~RCC_CFGR_SW;  // 00: internal oscillator
  for (std::uint32_t spins = kRelockSpins; spins != 0; --spins) {
    if ((RCC->CFGR & RCC_CFGR_SWS) == RCC_CFGR_SWS_HSI) break;
  }
  RCC->CR &= ~(RCC_CR_PLLON | RCC_CR_CSSON);
  if (!waitClear(RCC->CR, RCC_CR_PLLRDY, kRelockSpins)) return false;
  std::uint32_t cfg = RCC->PLLCFGR;
  cfg &= ~(RCC_PLLCFGR_PLLSRC | RCC_PLLCFGR_PLLM);
  cfg |= external ? RCC_PLLCFGR_PLLSRC_HSE | (kPllMExternal << RCC_PLLCFGR_PLLM_Pos)
                  : RCC_PLLCFGR_PLLSRC_HSI | (kPllMInternal << RCC_PLLCFGR_PLLM_Pos);
  RCC->PLLCFGR = cfg;
  RCC->CR |= RCC_CR_PLLON;
  if (!waitSet(RCC->CR, RCC_CR_PLLRDY, kRelockSpins)) return false;
  RCC->CFGR = (RCC->CFGR & ~RCC_CFGR_SW) | RCC_CFGR_SW_PLL;
  for (std::uint32_t spins = kRelockSpins; spins != 0; --spins) {
    if ((RCC->CFGR & RCC_CFGR_SWS) == RCC_CFGR_SWS_PLL) return true;
  }
  return false;
}

}  // namespace

ClockSource clockSource() { return g_source; }

const ExternalProbe& externalProbe() { return g_probe; }

const char* clockSourceText() {
  switch (g_source) {
    case ClockSource::External:
      return "external 8 MHz from the ST-Link";
    case ClockSource::InternalAfterLoss:
      return "internal 16 MHz oscillator (the external clock stopped)";
    case ClockSource::InternalNoPll:
      return "internal 16 MHz oscillator, PLL NOT LOCKED";
    case ClockSource::Internal:
    default:
      return "internal 16 MHz oscillator";
  }
}

std::uint32_t clockSinceMs() { return g_since_ms; }

bool takeClockLossEvent() {
  if (!g_loss_event) return false;
  g_loss_event = false;
  g_since_ms = millis();
  // The ST-Link is restarting, or gone.
  g_good_looks = 0;
  g_look_at_ms = g_since_ms + kAfterTroubleMs;
  return true;
}

bool clockService(std::uint32_t now_ms) {
  if (g_source != ClockSource::Internal && g_source != ClockSource::InternalAfterLoss) return false;
  if (static_cast<std::int32_t>(now_ms - g_look_at_ms) < 0) return false;
  g_look_at_ms = now_ms + kLookMs;

  if ((RCC->CR & RCC_CR_HSEON) == 0) {
    stopExternal();
    RCC->CR |= RCC_CR_HSEBYP;
    RCC->CR |= RCC_CR_HSEON;
    return false;
  }
  if ((RCC->CR & RCC_CR_HSERDY) == 0 || !measureExternal(168)) {
    g_good_looks = 0;
    g_look_at_ms = now_ms + kLookAgainMs;
    return false;
  }
  if (++g_good_looks < kGoodLooks) return false;
  g_good_looks = 0;

  // The NMI handler takes over if the clock stops from here on, also in the
  // middle of the change: it brings the PLL back on the internal oscillator.
  g_started = true;
  __disable_irq();
  const bool ok = relock(true);
  if (ok) {
    g_source = ClockSource::External;
    RCC->CR |= RCC_CR_CSSON;
  } else if (!relock(false)) {
    NVIC_SystemReset();
  }
  __enable_irq();
  if (!ok) {
    g_look_at_ms = now_ms + kAfterTroubleMs;
    return false;
  }
  g_probe.ready = g_probe.accepted = true;
  g_since_ms = millis();
  return true;
}

}  // namespace platform
}  // namespace netdmd

extern "C" {

// Replaces the weak SystemClock_Config() of the board variant.
void SystemClock_Config(void) {
  using namespace netdmd::platform;

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
  // As the stock configuration does: make sure the core-coupled RAM is clocked.
  __HAL_RCC_CCMDATARAMEN_CLK_ENABLE();

  bool lost = false;
  if (probeExternal()) {
    // Watch the external clock from now on. If it stops, the hardware moves
    // the core to the internal oscillator and raises the NMI below.
    RCC->CR |= RCC_CR_CSSON;
    if (startPll(true)) {
      g_source = ClockSource::External;
      g_started = true;  // from here the NMI handler recovers by itself
      if (!g_lost_early) return;
    }
    // The external clock was there and did not last through start-up.
    g_started = false;
    fallBackToBareInternal();
    lost = true;
  }

  g_source = lost ? ClockSource::InternalAfterLoss : ClockSource::Internal;
  if (!startPll(false)) g_source = ClockSource::InternalNoPll;
}

// The only NMI source in use is the clock security system.
void NMI_Handler(void) {
  using namespace netdmd::platform;

  if ((RCC->CIR & RCC_CIR_CSSF) == 0) return;
  RCC->CIR |= RCC_CIR_CSSC;  // the NMI repeats until this is cleared
  if (!g_started) {
    // Start-up is still selecting the clock and wait states may not be set:
    // do not raise the frequency here. Stop the PLL so start-up cannot switch
    // to one without a reference, and let it start again on the internal
    // oscillator.
    RCC->CR &= ~(RCC_CR_PLLON | RCC_CR_CSSON);
    waitClear(RCC->CR, RCC_CR_PLLRDY, kRelockSpins);
    g_lost_early = true;
    return;
  }
  if (!relock(false)) {
    // The PLL will not lock on the internal oscillator either. Start again
    // from reset, where SystemClock_Config() settles for whatever works.
    NVIC_SystemReset();
  }
  g_source = ClockSource::InternalAfterLoss;
  g_loss_event = true;
}

}  // extern "C"
