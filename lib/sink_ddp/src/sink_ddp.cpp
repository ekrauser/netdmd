// DDP receiver. Written from the specification at http://www.3waylabs.com/ddp/
// (read 2026-12-23, "Last update 2022-09-05"). docs/protocols.md has the wire
// format and every decision taken here.
#include "netdmd/sink_ddp.h"

#include <cstring>

namespace netdmd {

namespace {

constexpr std::size_t kHeaderBytes = 10;
constexpr std::size_t kTimecodeBytes = 4;

// Byte 0.
constexpr std::uint8_t kVersionMask = 0xC0;
constexpr std::uint8_t kVersion1 = 0x40;
constexpr std::uint8_t kFlagTimecode = 0x10;
constexpr std::uint8_t kFlagStorage = 0x08;
constexpr std::uint8_t kFlagReply = 0x04;
constexpr std::uint8_t kFlagQuery = 0x02;
constexpr std::uint8_t kFlagPush = 0x01;

// Byte 2, "C R TTT SSS": customer bit, reserved, type, element size.
constexpr std::uint8_t kTypeCustomer = 0x80;
constexpr std::uint8_t kTypeUndefined = 0;
constexpr std::uint8_t kTypeRgb = 1;

// Byte 3.
constexpr std::uint8_t kIdDefaultOutput = 1;
constexpr std::uint8_t kIdAllDevices = 255;

constexpr std::uint32_t kFrameRowBytes = static_cast<std::uint32_t>(kWidth) * 3;

// Bytes are RGB, one byte per channel, when the type field says RGB or says
// nothing. The element size bits are not looked at: senders in the field set
// them wrong (docs/protocols.md).
bool isRgbType(std::uint8_t type) {
  if (type & kTypeCustomer) return false;
  const std::uint8_t ttt = static_cast<std::uint8_t>((type >> 3) & 0x07);
  return ttt == kTypeUndefined || ttt == kTypeRgb;
}

}  // namespace

DdpSink::DdpSink(FrameTarget& target, Frame& work) : DdpSink(target, work, Config{}) {}

DdpSink::DdpSink(FrameTarget& target, Frame& work, const Config& cfg)
    : target_(target), work_(work) {
  setConfig(cfg);
}

void DdpSink::setConfig(const Config& cfg) {
  cfg_ = cfg;
  if (cfg_.canvas_width < 1 || cfg_.canvas_width > kWidth) {
    cfg_.canvas_width = kWidth;
  }
  const std::uint32_t width = static_cast<std::uint32_t>(cfg_.canvas_width);
  const std::uint32_t spare = static_cast<std::uint32_t>(kWidth) - width;
  std::uint32_t x0 = 0;
  switch (cfg_.align) {
    case Align::Left:
      x0 = 0;
      break;
    case Align::Right:
      x0 = spare;
      break;
    case Align::Centre:
    default:
      x0 = spare / 2;  // an odd spare column goes to the right
      break;
  }
  row_bytes_ = width * 3;
  canvas_bytes_ = row_bytes_ * static_cast<std::uint32_t>(kHeight);
  x0_bytes_ = x0 * 3;
  work_.clear();
}

void DdpSink::apply(std::uint32_t offset, const std::uint8_t* data,
                    std::uint32_t len) {
  // A canvas row is a run of row_bytes_ in the canvas and sits at x0_bytes_
  // in the same row of the frame. Copy one row's share at a time.
  while (len > 0) {
    const std::uint32_t row = offset / row_bytes_;
    const std::uint32_t col = offset - row * row_bytes_;
    std::uint32_t n = row_bytes_ - col;
    if (n > len) n = len;
    std::memcpy(&work_.rgb[row * kFrameRowBytes + x0_bytes_ + col], data, n);
    offset += n;
    data += n;
    len -= n;
  }
}

void DdpSink::datagram(const std::uint8_t* data, std::size_t len,
                       ByteWriter* /*reply*/, std::uint32_t now_ms) {
  ++stats_.packets;

  if (data == nullptr || len < kHeaderBytes) {
    ++stats_.dropped_short;
    return;
  }
  const std::uint8_t flags = data[0];
  if ((flags & kVersionMask) != kVersion1) {
    ++stats_.dropped_version;
    return;
  }
  // "if Reply, Q flag is ignored": reply is tested first.
  if (flags & kFlagReply) {
    ++stats_.dropped_reply;
    return;
  }
  if (flags & kFlagQuery) {
    ++stats_.dropped_query;
    return;
  }
  if (flags & kFlagStorage) {
    ++stats_.dropped_storage;
    return;
  }
  const std::size_t header =
      kHeaderBytes + ((flags & kFlagTimecode) ? kTimecodeBytes : 0);
  if (len < header) {
    ++stats_.dropped_short;
    return;
  }
  const std::uint8_t id = data[3];
  if (id != kIdDefaultOutput && id != kIdAllDevices) {
    ++stats_.dropped_destination;
    return;
  }
  if (!isRgbType(data[2])) {
    ++stats_.dropped_type;
    return;
  }

  // The packet is ours from here on.
  const std::uint8_t seq = static_cast<std::uint8_t>(data[1] & 0x0F);
  if (seq != 0) {
    const std::uint8_t next = static_cast<std::uint8_t>(last_seq_ % 15 + 1);
    if (last_seq_ != 0 && seq != next) ++stats_.sequence_jumps;
    last_seq_ = seq;
  }

  const std::uint32_t offset = (static_cast<std::uint32_t>(data[4]) << 24) |
                               (static_cast<std::uint32_t>(data[5]) << 16) |
                               (static_cast<std::uint32_t>(data[6]) << 8) |
                               static_cast<std::uint32_t>(data[7]);
  std::uint32_t length = (static_cast<std::uint32_t>(data[8]) << 8) |
                         static_cast<std::uint32_t>(data[9]);

  // Never read past the datagram: the length field may claim more than came.
  const std::size_t present = len - header;
  if (present < length) {
    ++stats_.truncated;
    length = static_cast<std::uint32_t>(present);
  }

  // Never write past the canvas. offset is compared before it is added to
  // anything, so a huge offset cannot wrap.
  std::uint32_t usable = 0;
  if (offset < canvas_bytes_) {
    usable = canvas_bytes_ - offset;
    if (usable > length) usable = length;
  }
  if (usable < length) {
    ++stats_.clipped;
    stats_.clipped_bytes += length - usable;
  }
  if (usable > 0) apply(offset, data + header, usable);

  // The timecode, when present, is not used: push shows the frame now.
  if (flags & kFlagPush) {
    target_.submit(Source::Stream, work_, now_ms);
    ++stats_.frames;
  }
}

}  // namespace netdmd
