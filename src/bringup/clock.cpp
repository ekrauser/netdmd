// System clock of the bring-up firmware: 168 MHz from the internal 16 MHz
// oscillator (HSI) through the PLL.
//
// The MCU has no crystal. Its external clock input is fed by the ST-Link
// half of the board, and that signal may be absent on 5 V alone
// (docs/hardware.md). The Arduino core's default set-up for this board asks
// for it. This one replaces the default (which is a weak symbol) and never
// touches the external input, so the firmware starts the same way with and
// without a USB cable.
//
// 168 MHz, not 180: 180 needs the over-drive mode, which the first silicon
// revisions do not have (ES0206 Rev 24, 2.2.12), and the board's revision
// has not been read.
#include "clock.h"

#include <Arduino.h>

#include "hub75_stm32/hub75_panel.h"

namespace {
std::uint8_t g_fault = 0;
}

namespace bringup {

std::uint8_t clockFault() { return g_fault; }

const char* clockSourceName() {
  const std::uint32_t sws = RCC->CFGR & RCC_CFGR_SWS;
  if (sws == RCC_CFGR_SWS_HSI) return "HSI 16 MHz, no PLL";
  if (sws == RCC_CFGR_SWS_HSE) return "external clock, no PLL";
  if (sws == RCC_CFGR_SWS_PLL) {
    return (RCC->PLLCFGR & RCC_PLLCFGR_PLLSRC) ? "PLL from the external clock"
                                                : "PLL from HSI";
  }
  return "unknown";
}

}  // namespace bringup

// Called by the core at start-up, before setup() and before static
// constructors.
extern "C" void SystemClock_Config(void) {
  // The earliest point this firmware controls: LEDs off. Output enable has
  // no pull resistor on the shield and floats from reset until here.
  netdmd::Hub75Panel::blankEarly();

  RCC_OscInitTypeDef osc = {};
  RCC_ClkInitTypeDef clk = {};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  osc.HSIState = RCC_HSI_ON;
  osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  osc.PLL.PLLState = RCC_PLL_ON;
  osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  osc.PLL.PLLM = 8;              // 16 MHz / 8 = 2 MHz into the PLL
  osc.PLL.PLLN = 168;            // * 168 = 336 MHz
  osc.PLL.PLLP = RCC_PLLP_DIV2;  // / 2 = 168 MHz system clock
  osc.PLL.PLLQ = 7;              // / 7 = 48 MHz; nothing here uses it
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
    g_fault = 1;
    return;
  }

  clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                  RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  clk.AHBCLKDivider = RCC_SYSCLK_DIV1;   // HCLK 168 MHz
  clk.APB1CLKDivider = RCC_HCLK_DIV4;    // 42 MHz, its timers 84 MHz
  clk.APB2CLKDivider = RCC_HCLK_DIV2;    // 84 MHz, its timers 168 MHz
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) != HAL_OK) g_fault = 2;
}
