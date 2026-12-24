// DMDStream receiver: the frame protocol of libdmdutil's dmdserver, raw TCP.
//
// DmdStreamServer is the StreamSinkFactory for the port. It hands out one
// connection object per peer from a fixed pool and submits complete frames as
// Source::Stream. Nothing is ever written back to a peer.
//
// A DmdStreamServer holds a Frame (about 13 KB in all). Declare it static or
// as a member of a long-lived object, never on the stack. It is not
// thread-safe: accept(), feed() and closed() come from one loop.
//
// What is accepted, every limit, every deviation from dmdserver and every
// counter: docs/protocols.md.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/frame.h"
#include "netdmd/frame_target.h"
#include "netdmd/io.h"

namespace netdmd {

namespace dmdstream {

constexpr std::size_t kHeaderBytes = 25;

constexpr std::uint32_t kModeData = 1;    // libdmdutil's own update struct
constexpr std::uint32_t kModeRgb24 = 2;   // R, G, B, one byte each
constexpr std::uint32_t kModeRgb565 = 3;  // one 16-bit value per pixel

// One decoded header. Filled in only when parseHeader() returns Ok.
struct Header {
  std::uint32_t mode = 0;  // kModeRgb24 or kModeRgb565
  std::uint16_t width = 0;
  std::uint16_t height = 0;
  bool buffered = false;
  bool disconnect_others = false;
  std::uint32_t length = 0;  // payload bytes that follow
  // The byte order the sender used for mode, width, height and length. RGB565
  // pixels are in the same order.
  bool big_endian = false;
};

enum class HeaderStatus : std::uint8_t {
  Ok,
  BadMagic,    // does not start with "DMDStream" and a zero byte
  BadVersion,  // version is not 1
  ModeData,    // mode 1, refused
  BadMode,     // any mode other than 1, 2, 3
  BadLength,   // length is not width * height * bytes per pixel
};

// Checks and decodes the kHeaderBytes bytes at bytes.
HeaderStatus parseHeader(const std::uint8_t* bytes, Header& out);

}  // namespace dmdstream

class DmdStreamServer final : public StreamSinkFactory {
 public:
  // Peers connected at once. One more is refused.
  static constexpr int kMaxConnections = 4;

  // Counters since construction or resetStats(). They wrap at 2^32.
  struct Stats {
    std::uint32_t accepted = 0;      // connections given a slot
    std::uint32_t refused_full = 0;  // connections refused: no free slot

    std::uint32_t frames_shown = 0;  // frames submitted

    // Frames received and not shown.
    std::uint32_t frames_dropped_size = 0;    // size is not an accepted one
    std::uint32_t frames_dropped_paused = 0;  // sender was not the one shown
    std::uint32_t frames_cut = 0;  // connection ended inside the payload

    // Connections netdmd closed, by reason.
    std::uint32_t closed_bad_magic = 0;
    std::uint32_t closed_bad_version = 0;
    std::uint32_t closed_mode_data = 0;   // mode 1
    std::uint32_t closed_bad_mode = 0;    // mode other than 1, 2, 3
    std::uint32_t closed_bad_length = 0;  // length does not fit size and mode
    std::uint32_t closed_by_other = 0;    // a newer peer's disconnectOthers
  };

  explicit DmdStreamServer(FrameTarget& target);
  DmdStreamServer(const DmdStreamServer&) = delete;
  DmdStreamServer& operator=(const DmdStreamServer&) = delete;

  // Null when all kMaxConnections slots are taken.
  StreamSink* accept(ByteWriter& peer, std::uint32_t now_ms) override;

  // Slots in use: accepted and not yet closed() by the transport.
  int connections() const;

  const Stats& stats() const { return stats_; }
  void resetStats() { stats_ = Stats{}; }

 private:
  class Connection final : public StreamSink {
   public:
    bool feed(const std::uint8_t* data, std::size_t len,
              std::uint32_t now_ms) override;
    void closed(std::uint32_t now_ms) override;

   private:
    friend class DmdStreamServer;

    enum class Layout : std::uint8_t {
      Skip,      // size not accepted: the payload is read and dropped
      Native,    // 128x32
      Centre16,  // 128x16, shown on rows 8 to 23
      Half,      // 256x64, each 2x2 block averaged into one pixel
    };

    void reset();
    // The frame being received is still this connection's to write and show:
    // it started while this was the active connection, no byte of it was
    // dropped, and nobody else has used the working frame since.
    bool owns() const;
    // The 25 header bytes are in. False: the connection is to be closed.
    bool startFrame(std::uint32_t now_ms);
    void payload(const std::uint8_t* data, std::size_t len);
    void pixel(const std::uint8_t* raw);
    void endFrame(std::uint32_t now_ms);
    bool refuse(std::uint32_t Stats::*counter, std::uint32_t now_ms);

    DmdStreamServer* server_ = nullptr;
    bool in_use_ = false;   // between accept() and closed()
    bool live_ = false;     // in use and not told to close
    bool started_ = false;  // has sent a valid header: may take the display

    std::uint8_t header_[dmdstream::kHeaderBytes] = {};
    std::uint8_t header_fill_ = 0;

    // The frame being received. remaining_ == 0 means "between frames".
    std::uint32_t remaining_ = 0;  // payload bytes still to come
    // RGB24 at display width: payload bytes copied. Otherwise: pixels placed.
    std::uint32_t pos_ = 0;
    Layout layout_ = Layout::Skip;
    bool rgb565_ = false;
    bool big_endian_ = false;
    bool buffered_ = false;
    bool decoding_ = false;  // this frame is going into the working frame
    std::uint8_t carry_[3] = {};  // a pixel split across two feed() calls
    std::uint8_t carry_fill_ = 0;
  };

  // The connection whose frames are shown: the most recently accepted live
  // one that has sent a valid header. Null if there is none.
  Connection* active() const;
  // c stops being live. Releases the display if nobody is left to show.
  void retire(Connection& c, std::uint32_t now_ms);
  void disconnectOlderThan(Connection& c, std::uint32_t now_ms);

  FrameTarget& target_;
  Connection pool_[kMaxConnections];
  Connection* live_[kMaxConnections] = {};  // live connections, oldest first
  int live_count_ = 0;
  // The connection writing work_ and acc_ for the frame it is in. Only the
  // active connection starts a frame there, so there is one writer at a time.
  Connection* decoder_ = nullptr;
  bool holding_ = false;  // a frame of ours has been submitted, not released
  bool last_buffered_ = false;  // the last submitted frame had buffered set
  Stats stats_;
  std::uint16_t acc_[kWidth * 3] = {};  // 256x64: sums for one output row
  Frame work_;
};

}  // namespace netdmd
