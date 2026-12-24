// Programs the module's flash through the ESP8266's ROM serial loader, from
// the board. This is how the module gets its firmware without a programmer:
// the board controls the module's reset and GPIO0 and shares a UART with it.
//
// Written from Espressif's documentation of the protocol, not from esptool's
// source (which is GPL):
//   - esptool documentation, "Serial Protocol",
//     https://docs.espressif.com/projects/esptool/en/latest/esp8266/advanced-topics/serial-protocol.html
//   - Espressif application note "ESP8266 Firmware Download Protocol" v1.2
// Only commands the ROM itself implements are used; no stub is uploaded.
//
// Driven by poll(now_ms). Nothing waits. A module that is missing or dead
// ends in Failed after a few seconds, held in reset.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netif_esp/port.h"

namespace netif_esp {

class ImageSource {
 public:
  virtual ~ImageSource() = default;
  virtual std::uint32_t size() const = 0;
  // Copies len bytes starting at offset into out. False on a read error.
  virtual bool read(std::uint32_t offset, std::uint8_t* out,
                    std::size_t len) = 0;
};

// An image held in memory, such as one linked into the board firmware.
class MemoryImage : public ImageSource {
 public:
  MemoryImage(const std::uint8_t* data, std::uint32_t size)
      : data_(data), size_(size) {}
  std::uint32_t size() const override { return size_; }
  bool read(std::uint32_t offset, std::uint8_t* out, std::size_t len) override;

 private:
  const std::uint8_t* data_;
  std::uint32_t size_;
};

namespace rom {
constexpr std::uint32_t kBlockSize = 0x400;   // data bytes per FLASH_DATA
constexpr std::uint32_t kSectorSize = 0x1000;
constexpr std::uint32_t kSectorsPerBlock = 16;
constexpr std::uint8_t kFlashBegin = 0x02;
constexpr std::uint8_t kFlashData = 0x03;
constexpr std::uint8_t kSync = 0x08;
constexpr std::uint8_t kChecksumSeed = 0xEF;
constexpr std::uint8_t kImageMagic = 0xE9;
constexpr std::uint8_t kSlipEnd = 0xC0;
constexpr std::uint8_t kSlipEsc = 0xDB;
constexpr std::uint8_t kSlipEscEnd = 0xDC;
constexpr std::uint8_t kSlipEscEsc = 0xDD;

constexpr std::uint32_t kResetMs = 50;
constexpr std::uint32_t kRomBootMs = 150;
constexpr std::uint32_t kSyncReplyMs = 150;
constexpr int kSyncTries = 16;
constexpr int kEntries = 3;
constexpr std::uint32_t kSettleMs = 200;
constexpr std::uint32_t kBlockReplyMs = 3000;
constexpr int kBlockTries = 3;
// The ROM erases inside FLASH_BEGIN. esptool allows 40 s per megabyte.
constexpr std::uint32_t kEraseBaseMs = 3000;
constexpr std::uint32_t kEraseMsPerKb = 40;
}  // namespace rom

// The "erase size" to send in FLASH_BEGIN so that the ESP8266 ROM erases
// exactly the sectors that cover [offset, offset + size). The ROM's erase
// routine erases more than it is asked to; Espressif documents the fault and
// this correction in the application note, appendix A.2.
std::uint32_t rom_erase_size(std::uint32_t offset, std::uint32_t size);

enum class LoaderState : std::uint8_t {
  Idle,
  Entering,  // resetting the module into its ROM loader
  Syncing,
  Settling,  // letting the ROM finish answering the sync
  Erasing,   // FLASH_BEGIN sent
  Writing,
  Done,      // every block acknowledged; the module is held in reset
  Failed,    // the module is held in reset
};

enum class LoaderFault : std::uint8_t {
  None,
  BadImage,     // empty, unreadable, or not an ESP8266 image
  NoSync,       // the ROM loader did not answer
  EraseFailed,
  WriteFailed,
};

class RomLoader {
 public:
  explicit RomLoader(HostPort& port) : port_(port) {}

  // Starts writing image at flash_offset. uart_clock_hz is the board's UART
  // clock. False, and nothing is touched, if the image is not acceptable.
  // An image for offset 0 must start with the ESP8266 image magic.
  bool start(ImageSource& image, std::uint32_t flash_offset,
             std::uint32_t uart_clock_hz, std::uint32_t now_ms);
  void poll(std::uint32_t now_ms);
  // Stops and leaves the module in reset.
  void abort();

  LoaderState state() const { return state_; }
  LoaderFault fault() const { return fault_; }
  bool busy() const {
    return state_ != LoaderState::Idle && state_ != LoaderState::Done &&
           state_ != LoaderState::Failed;
  }
  std::uint32_t blocks_done() const { return seq_; }
  std::uint32_t blocks_total() const { return blocks_; }

 private:
  void enter_loader();
  void fail(LoaderFault why);
  void packet_begin(std::uint8_t op, std::uint16_t data_len,
                    std::uint32_t checksum);
  void packet_put(std::uint8_t b);
  void packet_put32(std::uint32_t v);
  void packet_end();
  void send_sync();
  void send_begin();
  bool send_block();
  void pump_tx();
  // Returns true when a response to op arrived; *ok is its status.
  bool poll_response(std::uint8_t op, bool* ok);
  void discard_rx();

  HostPort& port_;
  ImageSource* image_ = nullptr;
  LoaderState state_ = LoaderState::Idle;
  LoaderFault fault_ = LoaderFault::None;
  std::uint32_t now_ = 0;
  std::uint32_t since_ = 0;
  std::uint32_t offset_ = 0;
  std::uint32_t size_ = 0;
  std::uint32_t blocks_ = 0;
  std::uint32_t seq_ = 0;
  std::uint32_t erase_timeout_ms_ = 0;
  int phase_ = 0;
  int tries_ = 0;
  int entries_ = 0;

  std::uint8_t block_[rom::kBlockSize];
  std::uint8_t tx_[2 + 2 * (8 + 16 + rom::kBlockSize)];
  std::size_t tx_len_ = 0;
  std::size_t tx_pos_ = 0;
  std::uint8_t rx_[48];
  std::size_t rx_len_ = 0;
  bool rx_in_packet_ = false;
  bool rx_escape_ = false;
};

}  // namespace netif_esp
