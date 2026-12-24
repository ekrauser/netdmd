#include "netif_esp/frame.h"

#include <cstring>

#include "netif_esp/cobs.h"
#include "netif_esp/crc16.h"

namespace netif_esp {

void ByteRing::clear() {
  head_ = 0;
  count_ = 0;
  pending_ = 0;
  overflow_ = false;
}

std::size_t ByteRing::peek(const std::uint8_t** data) const {
  *data = buf_ + head_;
  const std::size_t to_end = cap_ - head_;
  return count_ < to_end ? count_ : to_end;
}

void ByteRing::consume(std::size_t n) {
  if (n > count_) n = count_;
  head_ += n;
  if (head_ >= cap_) head_ -= cap_;
  count_ -= n;
  if (count_ == 0 && pending_ == 0) head_ = 0;
}

void ByteRing::put(std::uint8_t b) {
  if (count_ + pending_ >= cap_) {
    overflow_ = true;
    return;
  }
  std::size_t at = head_ + count_ + pending_;
  if (at >= cap_) at -= cap_;
  buf_[at] = b;
  ++pending_;
}

void ByteRing::patch(std::size_t index, std::uint8_t b) {
  if (index >= pending_) return;
  std::size_t at = head_ + count_ + index;
  if (at >= cap_) at -= cap_;
  buf_[at] = b;
}

bool ByteRing::commit() {
  const bool ok = !overflow_;
  if (ok) count_ += pending_;
  pending_ = 0;
  overflow_ = false;
  return ok;
}

void ByteRing::rollback() {
  pending_ = 0;
  overflow_ = false;
}

void FrameWriter::begin(MsgType type) {
  ring_.rollback();
  crc_ = kCrc16Init;
  code_at_ = ring_.pending();
  ring_.put(0);
  code_ = 1;
  const std::uint8_t t = static_cast<std::uint8_t>(type);
  crc_ = crc16_update(crc_, t);
  stuff(t);
}

void FrameWriter::write(const std::uint8_t* data, std::size_t len) {
  for (std::size_t i = 0; i < len; ++i) {
    crc_ = crc16_update(crc_, data[i]);
    stuff(data[i]);
  }
}

bool FrameWriter::end() {
  const std::uint16_t crc = crc_;
  stuff(static_cast<std::uint8_t>(crc >> 8));
  stuff(static_cast<std::uint8_t>(crc));
  ring_.patch(code_at_, code_);
  ring_.put(0);
  return ring_.commit();
}

// COBS, one byte at a time. code_at_ is the place of the current group's
// length byte, written once the group is complete.
void FrameWriter::stuff(std::uint8_t b) {
  if (b == 0) {
    ring_.patch(code_at_, code_);
    code_at_ = ring_.pending();
    ring_.put(0);
    code_ = 1;
    return;
  }
  ring_.put(b);
  if (++code_ == 0xFF) {
    ring_.patch(code_at_, code_);
    code_at_ = ring_.pending();
    ring_.put(0);
    code_ = 1;
  }
}

void FrameReceiver::reset() {
  len_ = 0;
  overflow_ = false;
}

void FrameReceiver::feed(const std::uint8_t* data, std::size_t len,
                         FrameHandler& handler) {
  const std::uint8_t* p = data;
  std::size_t left = len;
  while (left > 0) {
    const std::uint8_t* zero =
        static_cast<const std::uint8_t*>(std::memchr(p, 0, left));
    const std::size_t n = zero ? static_cast<std::size_t>(zero - p) : left;
    if (!overflow_) {
      if (n > sizeof(buf_) - len_) {
        overflow_ = true;
      } else {
        std::memcpy(buf_ + len_, p, n);
        len_ += n;
      }
    }
    p += n;
    left -= n;
    if (zero) {
      finish(handler);
      ++p;
      --left;
    }
  }
}

void FrameReceiver::finish(FrameHandler& handler) {
  const std::size_t raw = len_;
  const bool overflow = overflow_;
  len_ = 0;
  overflow_ = false;
  if (overflow) {
    ++errors_;
    return;
  }
  if (raw == 0) return;  // two terminators in a row: an idle line, not an error
  const std::size_t n = cobs_decode(buf_, raw, buf_);
  if (n == kCobsBad || n < 3 || n > kMaxDecoded) {
    ++errors_;
    return;
  }
  const std::uint16_t want =
      static_cast<std::uint16_t>((buf_[n - 2] << 8) | buf_[n - 1]);
  if (crc16_update(kCrc16Init, buf_, n - 2) != want) {
    ++errors_;
    return;
  }
  ++frames_;
  handler.on_frame(static_cast<MsgType>(buf_[0]), buf_ + 1, n - 3);
}

}  // namespace netif_esp
