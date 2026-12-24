#if defined(ARDUINO_ARCH_STM32)

#include "usart2_port.h"

#include <Arduino.h>

#include <cstring>

namespace netif_esp {

namespace {

// Module pin -> board pin, from the shield schematic (docs/hardware.md).
constexpr std::uint32_t kPinReset = PA0;  // module RST (EXT_RSTB), active low
constexpr std::uint32_t kPinGpio0 = PA3;  // low at reset: ROM loader
constexpr std::uint32_t kPinGpio2 = PC0;  // must be high at reset; the ROM
                                          // drives it in loader mode
constexpr std::uint32_t kPinRts = PA4;    // module GPIO15: strap (10 k to
                                          // ground on the shield), then U0RTS

DMA_Stream_TypeDef* const kRx = DMA1_Stream5;
DMA_Stream_TypeDef* const kTx = DMA1_Stream6;
constexpr std::uint32_t kChannel4 = DMA_SxCR_CHSEL_2;
constexpr std::uint32_t kRxFlags = DMA_HIFCR_CTCIF5 | DMA_HIFCR_CHTIF5 |
                                   DMA_HIFCR_CTEIF5 | DMA_HIFCR_CDMEIF5 |
                                   DMA_HIFCR_CFEIF5;
constexpr std::uint32_t kTxFlags = DMA_HIFCR_CTCIF6 | DMA_HIFCR_CHTIF6 |
                                   DMA_HIFCR_CTEIF6 | DMA_HIFCR_CDMEIF6 |
                                   DMA_HIFCR_CFEIF6;

void stop_stream(DMA_Stream_TypeDef* s) {
  s->CR &= ~DMA_SxCR_EN;
  while (s->CR & DMA_SxCR_EN) {
  }
}

}  // namespace

void Usart2Port::begin() {
  // Reset first, so that nothing below can start the module by accident.
  set_reset(true);
  // The three control lines behave as open drain with a pull-up: the board
  // either pulls a line low or lets it go. The shield has no pull-ups on
  // them, so the board's own are switched on.
  pinMode(kPinGpio0, INPUT_PULLUP);
  pinMode(kPinGpio2, INPUT_PULLUP);
  // Never driven by the board: high at the module's reset would select SDIO
  // boot. The shield's R3 holds it low until the module drives it.
  pinMode(kPinRts, INPUT);

  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_USART2_CLK_ENABLE();
  __HAL_RCC_DMA1_CLK_ENABLE();

  GPIO_InitTypeDef gpio = {};
  gpio.Pin = GPIO_PIN_5 | GPIO_PIN_6;
  gpio.Mode = GPIO_MODE_AF_PP;
  // The pull-up keeps RX idle while the module is in reset and its TXD floats.
  gpio.Pull = GPIO_PULLUP;
  gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  gpio.Alternate = GPIO_AF7_USART2;
  HAL_GPIO_Init(GPIOD, &gpio);

  USART2->CR1 = 0;
  USART2->CR2 = 0;                                // 1 stop bit
  USART2->CR3 = USART_CR3_DMAR | USART_CR3_DMAT;  // no interrupts
  USART2->CR1 = USART_CR1_TE | USART_CR1_RE;      // 8 data bits, no parity
  set_divider(clock_hz() / 115200u);

  // Receive: circular, running for good. The write position is read back
  // from the stream's counter.
  stop_stream(kRx);
  DMA1->HIFCR = kRxFlags;
  kRx->PAR = reinterpret_cast<std::uint32_t>(&USART2->DR);
  kRx->M0AR = reinterpret_cast<std::uint32_t>(rx_ring_);
  kRx->NDTR = kRxRing;
  kRx->FCR = 0;  // direct mode
  kRx->CR = kChannel4 | DMA_SxCR_MINC | DMA_SxCR_CIRC | DMA_SxCR_PL_1;
  kRx->CR |= DMA_SxCR_EN;
  rx_tail_ = 0;

  // Transmit: one chunk at a time, started by write().
  stop_stream(kTx);
  DMA1->HIFCR = kTxFlags;
  kTx->PAR = reinterpret_cast<std::uint32_t>(&USART2->DR);
  kTx->M0AR = reinterpret_cast<std::uint32_t>(tx_chunk_);
  kTx->FCR = 0;
  kTx->CR = kChannel4 | DMA_SxCR_MINC | DMA_SxCR_DIR_0;  // memory to peripheral
}

std::uint32_t Usart2Port::clock_hz() const { return HAL_RCC_GetPCLK1Freq(); }

// Baud rate = PCLK1 / divider. From 16 up the USART oversamples by 16 and the
// divider is BRR as it stands. From 8 to 15 it oversamples by 8, where BRR
// keeps the low three bits in place and the rest shifted up one (RM0090,
// "Fractional baud rate generation").
void Usart2Port::set_divider(std::uint32_t divider) {
  if (divider < 8) divider = 8;
  if (divider > 0xFFFF) divider = 0xFFFF;
  const bool over8 = divider < 16;
  std::uint32_t cr1 = USART2->CR1 & ~(USART_CR1_UE | USART_CR1_OVER8);
  USART2->CR1 = cr1;
  if (over8) {
    cr1 |= USART_CR1_OVER8;
    USART2->BRR = ((divider & ~0x7u) << 1) | (divider & 0x7u);
    // One sample per bit instead of a vote of three: the vote costs clock
    // tolerance, which is what is short at this rate.
    USART2->CR3 |= USART_CR3_ONEBIT;
  } else {
    USART2->BRR = divider;
    USART2->CR3 &= ~USART_CR3_ONEBIT;
  }
  USART2->CR1 = cr1 | USART_CR1_UE;
}

std::size_t Usart2Port::read(std::uint8_t* buf, std::size_t cap) {
  // Reading SR is the first half of clearing a framing, noise or overrun
  // flag; the DMA's next read of DR is the second.
  (void)USART2->SR;
  const std::size_t head = (kRxRing - kRx->NDTR) % kRxRing;
  std::size_t n = 0;
  while (rx_tail_ != head && n < cap) {
    const std::size_t run_end = head > rx_tail_ ? head : kRxRing;
    std::size_t run = run_end - rx_tail_;
    if (run > cap - n) run = cap - n;
    std::memcpy(buf + n, rx_ring_ + rx_tail_, run);
    n += run;
    rx_tail_ += run;
    if (rx_tail_ == kRxRing) rx_tail_ = 0;
  }
  return n;
}

std::size_t Usart2Port::write(const std::uint8_t* data, std::size_t len) {
  if (len == 0) return 0;
  if (kTx->CR & DMA_SxCR_EN) return 0;  // the last chunk is still going out
  if (flow_control_ && digitalRead(kPinRts) == HIGH) return 0;  // module: wait
  const std::size_t n = len < kTxChunk ? len : kTxChunk;
  std::memcpy(tx_chunk_, data, n);
  DMA1->HIFCR = kTxFlags;
  kTx->NDTR = n;
  kTx->CR |= DMA_SxCR_EN;
  return n;
}

bool Usart2Port::tx_idle() {
  return (kTx->CR & DMA_SxCR_EN) == 0 && (USART2->SR & USART_SR_TC) != 0;
}

void Usart2Port::set_reset(bool asserted) {
  if (asserted) {
    digitalWrite(kPinReset, LOW);
    pinMode(kPinReset, OUTPUT);
    digitalWrite(kPinReset, LOW);
  } else {
    pinMode(kPinReset, INPUT_PULLUP);
  }
}

void Usart2Port::set_boot_select(bool rom_loader) {
  if (rom_loader) {
    digitalWrite(kPinGpio0, LOW);
    pinMode(kPinGpio0, OUTPUT);
    digitalWrite(kPinGpio0, LOW);
  } else {
    pinMode(kPinGpio0, INPUT_PULLUP);
  }
}

}  // namespace netif_esp

#endif  // ARDUINO_ARCH_STM32
