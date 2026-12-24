// DDP receiver (http://www.3waylabs.com/ddp/). One DdpSink per UDP port.
//
// It writes each packet's data into a working frame at the packet's byte
// offset, and submits that frame as Source::Stream when a packet carries the
// push flag. It never answers: reply is unused.
//
// The working frame is the caller's and outlives the sink. Where 12 KB are
// hard to find it can be the compositor's own frame for the stream
// (Compositor::drawInto(Source::Stream)). What is accepted, every limit and
// every counter: docs/protocols.md.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/frame.h"
#include "netdmd/frame_target.h"
#include "netdmd/io.h"

namespace netdmd {

class DdpSink final : public DatagramSink {
 public:
  // Where a canvas narrower than the display sits. The columns beside it stay
  // black.
  enum class Align : std::uint8_t { Left, Centre, Right };

  struct Config {
    // Width in pixels of the image the sender addresses, 1 to kWidth. Offsets
    // in packets are byte offsets into a canvas_width x kHeight RGB image.
    // A value outside 1..kWidth is taken as kWidth.
    int canvas_width = kWidth;
    Align align = Align::Centre;
  };

  // Counters since construction or resetStats(). They wrap at 2^32.
  struct Stats {
    std::uint32_t packets = 0;  // datagrams handed in, good or bad
    std::uint32_t frames = 0;   // frames submitted (pushes honoured)

    // Whole packet dropped, nothing written, push not honoured.
    std::uint32_t dropped_short = 0;        // shorter than its own header
    std::uint32_t dropped_version = 0;      // version field is not 1
    std::uint32_t dropped_reply = 0;        // reply flag: sent by a display
    std::uint32_t dropped_query = 0;        // query flag: a read request
    std::uint32_t dropped_storage = 0;      // storage flag: data is a name
    std::uint32_t dropped_destination = 0;  // ID is neither 1 nor 255
    std::uint32_t dropped_type = 0;         // data type is not RGB

    // Packet used, part of its data lost.
    std::uint32_t truncated = 0;  // fewer data bytes than its length field
    std::uint32_t clipped = 0;    // data ran past the end of the canvas
    std::uint32_t clipped_bytes = 0;  // how many bytes that was

    // Sequence number was not the previous one plus one: packets lost,
    // reordered or repeated on the way, or two senders at once.
    std::uint32_t sequence_jumps = 0;
  };

  // Both blank the working frame.
  DdpSink(FrameTarget& target, Frame& work);
  DdpSink(FrameTarget& target, Frame& work, const Config& cfg);

  void datagram(const std::uint8_t* data, std::size_t len, ByteWriter* reply,
                std::uint32_t now_ms) override;

  // Changes the canvas geometry and blanks the working frame.
  void setConfig(const Config& cfg);
  const Config& config() const { return cfg_; }

  const Stats& stats() const { return stats_; }
  void resetStats() { stats_ = Stats{}; }

 private:
  // Copies canvas bytes [offset, offset + len) into the working frame.
  // offset + len must not exceed the canvas size.
  void apply(std::uint32_t offset, const std::uint8_t* data, std::uint32_t len);

  FrameTarget& target_;
  Frame& work_;
  Config cfg_;
  std::uint32_t canvas_bytes_ = 0;  // canvas_width * kHeight * 3
  std::uint32_t row_bytes_ = 0;     // canvas_width * 3
  std::uint32_t x0_bytes_ = 0;      // byte column of the canvas's left edge
  std::uint8_t last_seq_ = 0;       // 0: none seen yet
  Stats stats_;
};

}  // namespace netdmd
