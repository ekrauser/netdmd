// TEST AID. Not a netdmd protocol, not in the firmware, not for real senders.
//
// The shortest way from a socket to the display, so the simulator's sockets,
// the compositor and the panels can be tested without any protocol sink:
// 12288 bytes are one 128x32 RGB frame, submitted as Source::Stream.
//
//   UDP  One datagram of exactly 12288 bytes is one frame, answered "ok\n".
//        A datagram of any other length is not shown and is answered
//        "bad length N, want 12288\n".
//   TCP  The byte stream is cut every 12288 bytes. Each complete frame is
//        answered "ok\n". An incomplete frame at the end is dropped. When the
//        last raw connection closes, Stream is released if a frame came over
//        TCP. Two connections at a time; a third is refused.
//
// The answer is written after the frame was submitted, so a sender that waits
// for it knows the frame has been shown. tools/send_raw.py is the sender.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/frame.h"
#include "netdmd/frame_target.h"
#include "netdmd/io.h"

namespace sim {

// Default port of both raw listeners: the number of bytes in a frame.
constexpr std::uint16_t kRawPort = 12288;

class RawUdpSink final : public netdmd::DatagramSink {
 public:
  explicit RawUdpSink(netdmd::FrameTarget& target) : target_(target) {}

  void datagram(const std::uint8_t* data, std::size_t len,
                netdmd::ByteWriter* reply, std::uint32_t now_ms) override;

 private:
  netdmd::FrameTarget& target_;
  netdmd::Frame frame_;
};

// Hands out sinks from a fixed pool, the way the real stream sinks do.
class RawTcpFactory final : public netdmd::StreamSinkFactory {
 public:
  static constexpr int kConnections = 2;

  explicit RawTcpFactory(netdmd::FrameTarget& target);

  netdmd::StreamSink* accept(netdmd::ByteWriter& peer,
                             std::uint32_t now_ms) override;

 private:
  class Conn final : public netdmd::StreamSink {
   public:
    bool feed(const std::uint8_t* data, std::size_t len,
              std::uint32_t now_ms) override;
    void closed(std::uint32_t now_ms) override;

    RawTcpFactory* owner = nullptr;
    netdmd::ByteWriter* peer = nullptr;
    bool open = false;
    std::size_t fill = 0;
    netdmd::Frame frame;
  };

  netdmd::FrameTarget& target_;
  Conn pool_[kConnections];
  int open_ = 0;
  bool showing_ = false;  // a frame came over TCP and Stream is not released
};

}  // namespace sim
