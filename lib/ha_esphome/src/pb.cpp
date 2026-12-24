#include "netdmd/ha/esphome/pb.h"

#include <cstring>

namespace netdmd {
namespace ha {
namespace pb {

std::size_t putVarint(std::uint8_t* out, std::uint64_t value) {
  std::size_t n = 0;
  while (value >= 0x80) {
    out[n++] = static_cast<std::uint8_t>(value) | 0x80;
    value >>= 7;
  }
  out[n++] = static_cast<std::uint8_t>(value);
  return n;
}

void Writer::raw(const void* data, std::size_t len) {
  if (!ok_ || len > cap_ - len_) {
    ok_ = false;
    return;
  }
  if (len != 0) std::memcpy(buf_ + len_, data, len);
  len_ += len;
}

void Writer::varint(std::uint64_t value) {
  std::uint8_t tmp[10];
  raw(tmp, putVarint(tmp, value));
}

void Writer::tag(std::uint32_t field, std::uint8_t wire) {
  varint((static_cast<std::uint64_t>(field) << 3) | wire);
}

void Writer::uint32(std::uint32_t field, std::uint32_t value) {
  if (value == 0) return;
  tag(field, kVarint);
  varint(value);
}

void Writer::sint32(std::uint32_t field, std::int32_t value) {
  if (value == 0) return;
  const std::uint32_t u = static_cast<std::uint32_t>(value);
  tag(field, kVarint);
  varint((u << 1) ^ (value < 0 ? 0xFFFFFFFFu : 0u));
}

void Writer::boolean(std::uint32_t field, bool value) {
  if (!value) return;
  tag(field, kVarint);
  varint(1);
}

void Writer::fixed32(std::uint32_t field, std::uint32_t value) {
  const std::uint8_t le[4] = {
      static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
      static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
  tag(field, kFixed32);
  raw(le, sizeof(le));
}

void Writer::float32(std::uint32_t field, float value) {
  std::uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  if (bits == 0) return;  // +0.0 is the default; -0.0 is not
  fixed32(field, bits);
}

void Writer::bytes(std::uint32_t field, const void* data, std::size_t len) {
  if (len == 0) return;
  tag(field, kBytes);
  varint(len);
  raw(data, len);
}

void Writer::string(std::uint32_t field, const char* text) {
  if (text == nullptr) return;
  bytes(field, text, std::strlen(text));
}

void Writer::string(std::uint32_t field, const char* text, std::size_t max_len) {
  if (text == nullptr) return;
  std::size_t len = std::strlen(text);
  if (len > max_len) len = max_len;
  bytes(field, text, len);
}

std::size_t Writer::begin(std::uint32_t field) {
  tag(field, kBytes);
  const std::uint8_t placeholder = 0;
  raw(&placeholder, 1);
  return len_;
}

void Writer::end(std::size_t mark) {
  if (!ok_) return;
  const std::size_t inner = len_ - mark;
  if (inner > 127) {
    ok_ = false;
    return;
  }
  buf_[mark - 1] = static_cast<std::uint8_t>(inner);
}

bool Reader::readVarint(std::uint64_t& out) {
  std::uint64_t value = 0;
  for (unsigned shift = 0; shift < 64; shift += 7) {
    if (p_ == end_) return false;
    const std::uint8_t b = *p_++;
    value |= static_cast<std::uint64_t>(b & 0x7F) << shift;
    if ((b & 0x80) == 0) {
      out = value;
      return true;
    }
  }
  return false;  // more than 10 bytes
}

bool Reader::next() {
  if (failed_ || p_ == end_) return false;
  std::uint64_t key = 0;
  if (!readVarint(key) || (key >> 3) == 0 || (key >> 3) > 0x1FFFFFFFu) {
    failed_ = true;
    return false;
  }
  field_ = static_cast<std::uint32_t>(key >> 3);
  wire_ = static_cast<std::uint8_t>(key & 7);
  bytes_ = nullptr;
  value_ = 0;
  const std::size_t left = static_cast<std::size_t>(end_ - p_);
  switch (wire_) {
    case kVarint:
      if (!readVarint(value_)) failed_ = true;
      break;
    case kFixed64:
      if (left < 8) {
        failed_ = true;
      } else {
        for (int i = 7; i >= 0; --i) value_ = (value_ << 8) | p_[i];
        p_ += 8;
      }
      break;
    case kFixed32:
      if (left < 4) {
        failed_ = true;
      } else {
        for (int i = 3; i >= 0; --i) value_ = (value_ << 8) | p_[i];
        p_ += 4;
      }
      break;
    case kBytes:
      if (!readVarint(value_) || value_ > static_cast<std::uint64_t>(end_ - p_)) {
        failed_ = true;
      } else {
        bytes_ = p_;
        p_ += static_cast<std::size_t>(value_);
      }
      break;
    default:  // groups (3, 4) are not used by this protocol
      failed_ = true;
      break;
  }
  return !failed_;
}

std::int32_t Reader::sint32() const {
  const std::uint32_t u = static_cast<std::uint32_t>(varint());
  return static_cast<std::int32_t>((u >> 1) ^ (~(u & 1) + 1));
}

float Reader::float32() const {
  const std::uint32_t bits = fixed32();
  float f;
  std::memcpy(&f, &bits, sizeof(f));
  return f;
}

}  // namespace pb
}  // namespace ha
}  // namespace netdmd
