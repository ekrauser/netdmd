#include "netif_esp/rom_loader.h"

#include <cstring>

#include "netif_esp/baud.h"

namespace netif_esp {

using namespace rom;

bool MemoryImage::read(std::uint32_t offset, std::uint8_t* out,
                       std::size_t len) {
  if (offset > size_ || len > size_ - offset) return false;
  std::memcpy(out, data_ + offset, len);
  return true;
}

std::uint32_t rom_erase_size(std::uint32_t offset, std::uint32_t size) {
  const std::uint32_t total = (size + kSectorSize - 1) / kSectorSize;
  const std::uint32_t first = offset / kSectorSize;
  // Sectors from the start up to the next 64 KB boundary.
  std::uint32_t head = kSectorsPerBlock - (first % kSectorsPerBlock);
  if (head > total) head = total;
  // The ROM erases the head sectors on top of what it is asked for, so it is
  // asked for less.
  if (total < 2 * head) return (total + 1) / 2 * kSectorSize;
  return (total - head) * kSectorSize;
}

bool RomLoader::start(ImageSource& image, std::uint32_t flash_offset,
                      std::uint32_t uart_clock_hz, std::uint32_t now_ms) {
  if (busy()) return false;
  now_ = now_ms;
  fault_ = LoaderFault::None;
  const std::uint32_t size = image.size();
  std::uint8_t first = 0;
  if (size == 0 || (flash_offset % kSectorSize) != 0 ||
      !image.read(0, &first, 1) ||
      (flash_offset == 0 && first != kImageMagic)) {
    state_ = LoaderState::Failed;
    fault_ = LoaderFault::BadImage;
    return false;
  }
  image_ = &image;
  offset_ = flash_offset;
  size_ = size;
  blocks_ = (size + kBlockSize - 1) / kBlockSize;
  seq_ = 0;
  entries_ = 0;
  erase_timeout_ms_ = kEraseBaseMs + (size / 1024 + 1) * kEraseMsPerKb;
  // The ROM knows nothing of RTS: its GPIO15 is a strap, not a signal.
  port_.set_flow_control(false);
  // The ROM measures the rate of the sync packet itself, so the base rate
  // only has to be a rate the board produces cleanly.
  port_.set_divider(nearest_divider(uart_clock_hz, kBaseBaud));
  enter_loader();
  return true;
}

void RomLoader::abort() {
  if (!busy()) return;
  fail(LoaderFault::None);
}

void RomLoader::enter_loader() {
  port_.set_boot_select(true);
  port_.set_reset(true);
  tx_len_ = tx_pos_ = 0;
  rx_len_ = 0;
  rx_in_packet_ = rx_escape_ = false;
  phase_ = 0;
  since_ = now_;
  ++entries_;
  state_ = LoaderState::Entering;
}

void RomLoader::fail(LoaderFault why) {
  port_.set_reset(true);
  port_.set_boot_select(false);
  tx_len_ = tx_pos_ = 0;
  fault_ = why;
  state_ = LoaderState::Failed;
}

void RomLoader::packet_put(std::uint8_t b) {
  if (b == kSlipEnd) {
    tx_[tx_len_++] = kSlipEsc;
    tx_[tx_len_++] = kSlipEscEnd;
  } else if (b == kSlipEsc) {
    tx_[tx_len_++] = kSlipEsc;
    tx_[tx_len_++] = kSlipEscEsc;
  } else {
    tx_[tx_len_++] = b;
  }
}

void RomLoader::packet_put32(std::uint32_t v) {
  packet_put(static_cast<std::uint8_t>(v));
  packet_put(static_cast<std::uint8_t>(v >> 8));
  packet_put(static_cast<std::uint8_t>(v >> 16));
  packet_put(static_cast<std::uint8_t>(v >> 24));
}

// Request: 0x00, command, data length (16 bit), checksum (32 bit), data.
void RomLoader::packet_begin(std::uint8_t op, std::uint16_t data_len,
                             std::uint32_t checksum) {
  tx_len_ = 0;
  tx_pos_ = 0;
  tx_[tx_len_++] = kSlipEnd;
  packet_put(0x00);
  packet_put(op);
  packet_put(static_cast<std::uint8_t>(data_len));
  packet_put(static_cast<std::uint8_t>(data_len >> 8));
  packet_put32(checksum);
}

void RomLoader::packet_end() { tx_[tx_len_++] = kSlipEnd; }

void RomLoader::send_sync() {
  packet_begin(kSync, 36, 0);
  packet_put(0x07);
  packet_put(0x07);
  packet_put(0x12);
  packet_put(0x20);
  for (int i = 0; i < 32; ++i) packet_put(0x55);
  packet_end();
  since_ = now_;
}

void RomLoader::send_begin() {
  packet_begin(kFlashBegin, 16, 0);
  packet_put32(rom_erase_size(offset_, size_));
  packet_put32(blocks_);
  packet_put32(kBlockSize);
  packet_put32(offset_);
  packet_end();
  since_ = now_;
}

bool RomLoader::send_block() {
  const std::uint32_t at = seq_ * kBlockSize;
  const std::uint32_t n = size_ - at < kBlockSize ? size_ - at : kBlockSize;
  std::memset(block_, 0xFF, sizeof(block_));
  if (!image_->read(at, block_, n)) return false;
  std::uint8_t sum = kChecksumSeed;
  for (std::uint32_t i = 0; i < kBlockSize; ++i) sum ^= block_[i];
  packet_begin(kFlashData, static_cast<std::uint16_t>(16 + kBlockSize), sum);
  packet_put32(kBlockSize);
  packet_put32(seq_);
  packet_put32(0);
  packet_put32(0);
  for (std::uint32_t i = 0; i < kBlockSize; ++i) packet_put(block_[i]);
  packet_end();
  since_ = now_;
  return true;
}

void RomLoader::pump_tx() {
  while (tx_pos_ < tx_len_) {
    const std::size_t took = port_.write(tx_ + tx_pos_, tx_len_ - tx_pos_);
    if (took == 0) break;
    tx_pos_ += took;
  }
}

void RomLoader::discard_rx() {
  std::uint8_t buf[64];
  for (int i = 0; i < 64; ++i) {
    if (port_.read(buf, sizeof(buf)) == 0) break;
  }
  rx_len_ = 0;
  rx_in_packet_ = rx_escape_ = false;
}

// Response: 0x01, command, data length, value (32 bit), data. On the ESP8266
// ROM the data ends with two status bytes; the first is 0 for success.
bool RomLoader::poll_response(std::uint8_t op, bool* ok) {
  std::uint8_t buf[64];
  for (int pass = 0; pass < 16; ++pass) {
    const std::size_t n = port_.read(buf, sizeof(buf));
    if (n == 0) return false;
    for (std::size_t i = 0; i < n; ++i) {
      std::uint8_t b = buf[i];
      if (b == kSlipEnd) {
        const std::size_t len = rx_len_;
        const bool was_packet = rx_in_packet_;
        rx_len_ = 0;
        rx_escape_ = false;
        rx_in_packet_ = true;  // this byte also opens the next packet
        if (!was_packet || len < 8) continue;
        const std::size_t data_len = rx_[2] | (static_cast<std::size_t>(rx_[3]) << 8);
        if (rx_[0] != 0x01 || rx_[1] != op) continue;
        if (data_len < 2 || len < 8 + data_len) continue;
        *ok = rx_[8 + data_len - 2] == 0;
        // Bytes after this packet in buf belong to later responses, which
        // the caller does not need: each command is answered once, and the
        // sync's repeats are discarded by the settling pause.
        return true;
      }
      if (!rx_in_packet_) continue;
      if (rx_escape_) {
        rx_escape_ = false;
        if (b == kSlipEscEnd) {
          b = kSlipEnd;
        } else if (b == kSlipEscEsc) {
          b = kSlipEsc;
        }
      } else if (b == kSlipEsc) {
        rx_escape_ = true;
        continue;
      }
      if (rx_len_ < sizeof(rx_)) {
        rx_[rx_len_++] = b;
      } else {
        rx_in_packet_ = false;  // too long to be an answer: skip to the next
        rx_len_ = 0;
      }
    }
  }
  return false;
}

void RomLoader::poll(std::uint32_t now_ms) {
  now_ = now_ms;
  bool ok = false;
  switch (state_) {
    case LoaderState::Idle:
    case LoaderState::Done:
    case LoaderState::Failed:
      return;

    case LoaderState::Entering:
      if (phase_ == 0) {
        if (now_ - since_ >= kResetMs) {
          port_.set_reset(false);
          phase_ = 1;
          since_ = now_;
        }
      } else if (now_ - since_ >= kRomBootMs) {
        // The ROM has sampled GPIO0 and printed its banner at 74880 baud.
        port_.set_boot_select(false);
        discard_rx();
        tries_ = 0;
        state_ = LoaderState::Syncing;
        send_sync();
      }
      break;

    case LoaderState::Syncing:
      pump_tx();
      if (poll_response(kSync, &ok)) {
        state_ = LoaderState::Settling;
        since_ = now_;
      } else if (now_ - since_ >= kSyncReplyMs) {
        if (++tries_ < kSyncTries) {
          send_sync();
        } else if (entries_ < kEntries) {
          enter_loader();
        } else {
          fail(LoaderFault::NoSync);
        }
      }
      break;

    case LoaderState::Settling:
      discard_rx();
      if (now_ - since_ >= kSettleMs) {
        send_begin();
        state_ = LoaderState::Erasing;
      }
      break;

    case LoaderState::Erasing:
      pump_tx();
      if (poll_response(kFlashBegin, &ok)) {
        if (!ok) {
          fail(LoaderFault::EraseFailed);
        } else {
          seq_ = 0;
          tries_ = 0;
          if (!send_block()) {
            fail(LoaderFault::BadImage);
          } else {
            state_ = LoaderState::Writing;
          }
        }
      } else if (now_ - since_ >= erase_timeout_ms_) {
        fail(LoaderFault::EraseFailed);
      }
      break;

    case LoaderState::Writing:
      pump_tx();
      if (poll_response(kFlashData, &ok)) {
        if (ok) {
          ++seq_;
          tries_ = 0;
          if (seq_ == blocks_) {
            // Not FLASH_END: the ROM's own restart is a jump, not a reset.
            // The board owns the reset pin and the caller uses it.
            port_.set_reset(true);
            state_ = LoaderState::Done;
            return;
          }
        } else if (++tries_ >= kBlockTries) {
          fail(LoaderFault::WriteFailed);
          return;
        }
        // Next block, or the same one again: the ROM writes each block at
        // offset + sequence * block size, so a repeat lands on itself.
        if (!send_block()) fail(LoaderFault::BadImage);
      } else if (now_ - since_ >= kBlockReplyMs) {
        // No retry on silence. Responses carry no sequence number, so a late
        // answer to the first attempt would be taken for the answer to the
        // second, and every later block would be acknowledged one early.
        fail(LoaderFault::WriteFailed);
      }
      break;
  }
}

}  // namespace netif_esp
