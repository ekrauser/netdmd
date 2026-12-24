// Frames on the serial link: a transmit queue that frames are encoded into,
// and a receiver that turns a byte stream back into checked frames.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netif_esp/protocol.h"

namespace netif_esp {

// A byte queue over storage the caller provides. Writes are provisional until
// commit(), so a frame that does not fit leaves no trace.
class ByteRing {
 public:
  ByteRing(std::uint8_t* storage, std::size_t capacity)
      : buf_(storage), cap_(capacity) {}

  std::size_t capacity() const { return cap_; }
  std::size_t size() const { return count_; }  // committed bytes
  bool empty() const { return count_ == 0; }
  void clear();

  // The longest run of committed bytes that is contiguous in memory.
  std::size_t peek(const std::uint8_t** data) const;
  void consume(std::size_t n);

  void put(std::uint8_t b);
  std::size_t pending() const { return pending_; }
  // Overwrites the index-th provisional byte.
  void patch(std::size_t index, std::uint8_t b);
  // False, and nothing is kept, if any put() since the last commit did not fit.
  bool commit();
  void rollback();

 private:
  std::uint8_t* buf_;
  std::size_t cap_;
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  std::size_t pending_ = 0;
  bool overflow_ = false;
};

// Encodes one frame at a time into a ByteRing.
class FrameWriter {
 public:
  explicit FrameWriter(ByteRing& ring) : ring_(ring) {}

  void begin(MsgType type);
  void write(const std::uint8_t* data, std::size_t len);
  // Appends the CRC and the terminator. False if the frame did not fit; the
  // queue is then as it was before begin().
  bool end();

  bool send(MsgType type, const std::uint8_t* payload, std::size_t len) {
    begin(type);
    write(payload, len);
    return end();
  }

 private:
  void stuff(std::uint8_t b);

  ByteRing& ring_;
  std::uint16_t crc_ = 0;
  std::size_t code_at_ = 0;
  std::uint8_t code_ = 1;
};

class FrameHandler {
 public:
  virtual ~FrameHandler() = default;
  // payload is valid only during the call.
  virtual void on_frame(MsgType type, const std::uint8_t* payload,
                        std::size_t len) = 0;
};

// Accepts the byte stream in any chunking. Line noise, a wrong baud rate and
// half a frame all end the same way: the bytes up to the next zero are
// dropped and counted.
class FrameReceiver {
 public:
  void feed(const std::uint8_t* data, std::size_t len, FrameHandler& handler);
  void reset();

  std::uint32_t frames() const { return frames_; }
  std::uint32_t errors() const { return errors_; }

 private:
  void finish(FrameHandler& handler);

  std::uint8_t buf_[kMaxWire];
  std::size_t len_ = 0;
  bool overflow_ = false;
  std::uint32_t frames_ = 0;
  std::uint32_t errors_ = 0;
};

}  // namespace netif_esp
