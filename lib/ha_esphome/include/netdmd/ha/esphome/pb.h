// Protocol Buffers wire format, the small part the ESPHome native API needs.
//
// Written from the encoding specification
// (https://protobuf.dev/programming-guides/encoding/). No generated code, no
// heap: Writer fills a caller-owned buffer, Reader walks a caller-owned one.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace ha {
namespace pb {

constexpr std::uint8_t kVarint = 0;
constexpr std::uint8_t kFixed64 = 1;
constexpr std::uint8_t kBytes = 2;
constexpr std::uint8_t kFixed32 = 5;

// Encodes value as a varint into out (at most 10 bytes). Returns the count.
std::size_t putVarint(std::uint8_t* out, std::uint64_t value);

// Serialises one message. Fields with the proto3 default value (0, false,
// empty) are left out unless the method says otherwise. If the buffer is too
// small, ok() turns false and stays false; nothing is written past the end.
class Writer {
 public:
  Writer(std::uint8_t* buf, std::size_t cap) : buf_(buf), cap_(cap) {}

  bool ok() const { return ok_; }
  std::size_t size() const { return len_; }
  const std::uint8_t* data() const { return buf_; }

  void uint32(std::uint32_t field, std::uint32_t value);
  void sint32(std::uint32_t field, std::int32_t value);  // zigzag
  void boolean(std::uint32_t field, bool value);
  void float32(std::uint32_t field, float value);
  // Always written, zero included: entity keys.
  void fixed32(std::uint32_t field, std::uint32_t value);
  void string(std::uint32_t field, const char* text);
  // The same, cut to max_len bytes: the protocol caps most strings.
  void string(std::uint32_t field, const char* text, std::size_t max_len);
  void bytes(std::uint32_t field, const void* data, std::size_t len);

  // A nested message of at most 127 bytes. begin() returns a mark to hand to
  // end() once the nested fields are written.
  std::size_t begin(std::uint32_t field);
  void end(std::size_t mark);

 private:
  void tag(std::uint32_t field, std::uint8_t wire);
  void varint(std::uint64_t value);
  void raw(const void* data, std::size_t len);

  std::uint8_t* buf_;
  std::size_t cap_;
  std::size_t len_ = 0;
  bool ok_ = true;
};

// Walks the fields of one message. Unknown fields are the caller's to
// ignore, which is what keeps old firmware working with a newer peer.
//
//   pb::Reader r(data, len);
//   while (r.next()) {
//     switch (r.field()) { case 1: key = r.fixed32(); break; ... }
//   }
//   if (r.failed()) ...  // malformed input
class Reader {
 public:
  Reader(const std::uint8_t* data, std::size_t len) : p_(data), end_(data + len) {}

  // Advances to the next field. False at the end and on malformed input.
  bool next();
  bool failed() const { return failed_; }

  std::uint32_t field() const { return field_; }
  std::uint8_t wire() const { return wire_; }

  // The value of the current field. Each returns zero or empty if the field
  // has another wire type than the one asked for.
  std::uint64_t varint() const { return wire_ == kVarint ? value_ : 0; }
  bool boolean() const { return varint() != 0; }
  std::int32_t sint32() const;
  std::uint32_t fixed32() const { return wire_ == kFixed32 ? static_cast<std::uint32_t>(value_) : 0; }
  float float32() const;
  const std::uint8_t* bytes() const { return wire_ == kBytes ? bytes_ : nullptr; }
  std::size_t length() const { return wire_ == kBytes ? static_cast<std::size_t>(value_) : 0; }

 private:
  bool readVarint(std::uint64_t& out);

  const std::uint8_t* p_;
  const std::uint8_t* end_;
  const std::uint8_t* bytes_ = nullptr;
  std::uint64_t value_ = 0;
  std::uint32_t field_ = 0;
  std::uint8_t wire_ = 0;
  bool failed_ = false;
};

}  // namespace pb
}  // namespace ha
}  // namespace netdmd
