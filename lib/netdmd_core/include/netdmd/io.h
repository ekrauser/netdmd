// Interfaces between the portable code and whatever carries bytes or lights
// LEDs. Protocol sinks are "sans-IO": they are fed bytes and never touch a
// socket, so the same code runs on the board, in the simulator and in tests.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/frame.h"

namespace netdmd {

// A way to answer the peer, for protocols that need replies (handshakes).
// The transport glue provides it; a sink may call it from inside feed().
class ByteWriter {
 public:
  virtual ~ByteWriter() = default;
  // Returns false if the bytes could not be queued (peer gone, buffer full).
  virtual bool write(const std::uint8_t* data, std::size_t len) = 0;
};

// A connection-oriented sink: one instance per TCP connection.
class StreamSink {
 public:
  virtual ~StreamSink() = default;
  // Bytes arrived, in order, in arbitrary chunk sizes (1 byte to megabytes).
  // Returns false to ask the transport to close the connection.
  virtual bool feed(const std::uint8_t* data, std::size_t len,
                    std::uint32_t now_ms) = 0;
  // The connection closed.
  virtual void closed(std::uint32_t now_ms) = 0;
};

// Makes a StreamSink for each new TCP connection on a port.
class StreamSinkFactory {
 public:
  virtual ~StreamSinkFactory() = default;
  // A peer connected. peer stays valid until the transport calls closed() on
  // the returned sink, which it does exactly once. Return null to refuse the
  // connection. The factory owns the sink's storage (no heap needed: a small
  // fixed pool is expected).
  virtual StreamSink* accept(ByteWriter& peer, std::uint32_t now_ms) = 0;
};

// A datagram sink: one instance per UDP port.
class DatagramSink {
 public:
  virtual ~DatagramSink() = default;
  // One whole datagram. reply may be null when the transport cannot answer.
  virtual void datagram(const std::uint8_t* data, std::size_t len,
                        ByteWriter* reply, std::uint32_t now_ms) = 0;
};

// The LED panel. Implemented by the HUB75 driver on the board and by a
// terminal renderer in the simulator.
class Panel {
 public:
  virtual ~Panel() = default;
  virtual bool begin() = 0;
  // Show this frame from the next refresh on. The frame is copied or packed
  // before show() returns; the caller may reuse it.
  virtual void show(const Frame& frame) = 0;
  // 0 is off, 255 is full.
  virtual void setBrightness(std::uint8_t level) = 0;
};

}  // namespace netdmd
