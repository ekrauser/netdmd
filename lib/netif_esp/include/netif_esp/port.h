// The hardware under the link, as the portable code sees it. The board
// implements HostPort on USART2 and three pins; the module implements
// SerialPort on its UART0; the tests implement both over a simulated wire.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netif_esp {

class SerialPort {
 public:
  virtual ~SerialPort() = default;

  // Copies out bytes received since the last call, at most cap. Never blocks.
  virtual std::size_t read(std::uint8_t* buf, std::size_t cap) = 0;

  // Takes up to len bytes for transmission and returns how many it took: 0
  // while the transmitter is busy or the peer's flow control says wait. Never
  // blocks.
  virtual std::size_t write(const std::uint8_t* data, std::size_t len) = 0;

  // True once every byte write() took has left the wire.
  virtual bool tx_idle() = 0;

  // Baud rate = the UART's clock / divider.
  virtual void set_divider(std::uint32_t divider) = 0;
};

class HostPort : public SerialPort {
 public:
  // true holds the module in reset.
  virtual void set_reset(bool asserted) = 0;

  // true pulls the module's GPIO0 low, so that it starts its ROM loader
  // instead of its firmware when reset is released.
  virtual void set_boot_select(bool rom_loader) = 0;

  // Whether write() waits for the module's RTS. On for the module's
  // firmware, which drives that pin; off for the ROM loader, which does not
  // know it.
  virtual void set_flow_control(bool enabled) = 0;
};

}  // namespace netif_esp
