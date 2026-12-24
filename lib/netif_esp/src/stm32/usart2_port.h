// The board's end of the link: USART2 on PD5 (TX) and PD6 (RX) with DMA both
// ways, and the module's control pins. No interrupt is used: reception runs
// into a ring by itself and both directions are polled.
//
// Resources: USART2, DMA1 Stream 5 (USART2_RX, channel 4) and DMA1 Stream 6
// (USART2_TX, channel 4), pins PD5 PD6 PA0 PA3 PA4 PC0. docs/wifi.md.
#pragma once

#if defined(ARDUINO_ARCH_STM32)

#include <cstddef>
#include <cstdint>

#include "netif_esp/port.h"

namespace netif_esp {

class Usart2Port : public HostPort {
 public:
  // Takes the pins and the peripherals. The module is left held in reset.
  void begin();
  // The clock that feeds USART2's divider (PCLK1), as the core configured it.
  std::uint32_t clock_hz() const;

  std::size_t read(std::uint8_t* buf, std::size_t cap) override;
  std::size_t write(const std::uint8_t* data, std::size_t len) override;
  bool tx_idle() override;
  void set_divider(std::uint32_t divider) override;
  void set_reset(bool asserted) override;
  void set_boot_select(bool rom_loader) override;
  void set_flow_control(bool enabled) override { flow_control_ = enabled; }

  // 8 KB is 32 ms of line at 2.5 Mbaud: the main loop has to come round at
  // least that often, or frames are lost (and caught by their CRC).
  static constexpr std::size_t kRxRing = 8192;
  // One DMA transfer. The module raises RTS with 64 bytes of FIFO to spare,
  // and the board looks at RTS before each transfer, so a transfer that has
  // just started when RTS rises still fits.
  static constexpr std::size_t kTxChunk = 64;

 private:
  std::uint8_t rx_ring_[kRxRing];
  std::size_t rx_tail_ = 0;
  std::uint8_t tx_chunk_[kTxChunk];
  bool flow_control_ = true;
};

}  // namespace netif_esp

#endif  // ARDUINO_ARCH_STM32
