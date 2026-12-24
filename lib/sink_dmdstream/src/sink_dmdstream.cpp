// DMDStream receiver. Written from the dmdserver section of the libdmdutil
// README and from reading (not copying: libdmdutil is GPL) src/DMDServer.cpp
// and src/DMD.cpp at v0.15.0. docs/protocols.md cites the lines and lists
// every decision taken here.
#include "netdmd/sink_dmdstream.h"

#include <cstring>

namespace netdmd {

namespace {

constexpr std::size_t kMagicBytes = 10;
constexpr std::uint8_t kMagic[kMagicBytes] = {'D', 'M', 'D', 'S', 't',
                                              'r', 'e', 'a', 'm', 0};
constexpr std::uint8_t kVersion = 1;

// Offsets in the 25-byte header.
constexpr std::size_t kOffVersion = 10;
constexpr std::size_t kOffMode = 11;
constexpr std::size_t kOffWidth = 15;
constexpr std::size_t kOffHeight = 17;
constexpr std::size_t kOffBuffered = 19;
constexpr std::size_t kOffDisconnectOthers = 20;
constexpr std::size_t kOffLength = 21;

// The geometry below is written for the one display netdmd drives.
static_assert(kWidth == 128 && kHeight == 32, "layouts assume 128x32");
constexpr std::uint16_t kHalfWidth = 256;   // shown at half size
constexpr std::uint16_t kHalfHeight = 64;
constexpr std::uint16_t kShortHeight = 16;  // 128x16, centred
constexpr std::uint32_t kShortFirstPixel =
    static_cast<std::uint32_t>((kHeight - kShortHeight) / 2) * kWidth;

std::uint16_t read16(const std::uint8_t* p, bool big_endian) {
  return big_endian ? static_cast<std::uint16_t>((p[0] << 8) | p[1])
                    : static_cast<std::uint16_t>((p[1] << 8) | p[0]);
}

std::uint32_t read32(const std::uint8_t* p, bool big_endian) {
  const std::uint32_t a = p[0], b = p[1], c = p[2], d = p[3];
  return big_endian ? (a << 24) | (b << 16) | (c << 8) | d
                    : (d << 24) | (c << 16) | (b << 8) | a;
}

}  // namespace

namespace dmdstream {

HeaderStatus parseHeader(const std::uint8_t* bytes, Header& out) {
  if (std::memcmp(bytes, kMagic, kMagicBytes) != 0) {
    return HeaderStatus::BadMagic;
  }
  if (bytes[kOffVersion] != kVersion) return HeaderStatus::BadVersion;

  // libdmdutil up to 0.9.1 sent the header in the sender's own byte order
  // (little-endian in practice, and what the README example shows). From
  // 0.10.0 it sends network byte order. Modes are small numbers, so the mode
  // field tells the two apart: three of its four bytes are zero, and which
  // three says where the low byte is.
  const std::uint8_t* m = bytes + kOffMode;
  bool big_endian = false;
  std::uint32_t mode = 0;
  if (m[1] == 0 && m[2] == 0 && m[3] == 0) {
    mode = m[0];
  } else if (m[0] == 0 && m[1] == 0 && m[2] == 0) {
    big_endian = true;
    mode = m[3];
  } else {
    return HeaderStatus::BadMode;
  }
  if (mode == kModeData) return HeaderStatus::ModeData;
  if (mode != kModeRgb24 && mode != kModeRgb565) return HeaderStatus::BadMode;

  const std::uint16_t width = read16(bytes + kOffWidth, big_endian);
  const std::uint16_t height = read16(bytes + kOffHeight, big_endian);
  const std::uint32_t length = read32(bytes + kOffLength, big_endian);
  const std::uint64_t expected = static_cast<std::uint64_t>(width) * height *
                                 (mode == kModeRgb565 ? 2u : 3u);
  if (length != expected) return HeaderStatus::BadLength;

  out.mode = mode;
  out.width = width;
  out.height = height;
  out.buffered = bytes[kOffBuffered] != 0;
  out.disconnect_others = bytes[kOffDisconnectOthers] != 0;
  out.length = length;
  out.big_endian = big_endian;
  return HeaderStatus::Ok;
}

}  // namespace dmdstream

// ---------------------------------------------------------------- server ---

DmdStreamServer::DmdStreamServer(FrameTarget& target) : target_(target) {
  for (Connection& c : pool_) c.server_ = this;
  work_.clear();
}

StreamSink* DmdStreamServer::accept(ByteWriter& /*peer*/,
                                    std::uint32_t /*now_ms*/) {
  for (Connection& c : pool_) {
    if (c.in_use_) continue;
    c.reset();
    c.in_use_ = true;
    c.live_ = true;
    live_[live_count_++] = &c;
    ++stats_.accepted;
    return &c;
  }
  ++stats_.refused_full;
  return nullptr;
}

int DmdStreamServer::connections() const {
  int n = 0;
  for (const Connection& c : pool_) {
    if (c.in_use_) ++n;
  }
  return n;
}

DmdStreamServer::Connection* DmdStreamServer::active() const {
  for (int i = live_count_; i-- > 0;) {
    if (live_[i]->started_) return live_[i];
  }
  return nullptr;
}

void DmdStreamServer::retire(Connection& c, std::uint32_t now_ms) {
  int kept = 0;
  for (int i = 0; i < live_count_; ++i) {
    if (live_[i] != &c) live_[kept++] = live_[i];
  }
  live_count_ = kept;
  c.live_ = false;

  if (c.remaining_ > 0) ++stats_.frames_cut;
  c.decoding_ = false;
  if (decoder_ == &c) decoder_ = nullptr;

  if (active() == nullptr) {
    // Nobody is left to show. A buffered last frame stays up until the
    // compositor's stream timeout; anything else gives the display back now.
    if (holding_ && !last_buffered_) target_.release(Source::Stream, now_ms);
    holding_ = false;
  }
}

void DmdStreamServer::disconnectOlderThan(Connection& c,
                                          std::uint32_t now_ms) {
  // live_ is oldest first and c is in it: everything ahead of c is older.
  while (live_count_ > 0 && live_[0] != &c) {
    ++stats_.closed_by_other;
    retire(*live_[0], now_ms);
  }
}

// ------------------------------------------------------------ connection ---

void DmdStreamServer::Connection::reset() {
  in_use_ = false;
  live_ = false;
  started_ = false;
  header_fill_ = 0;
  remaining_ = 0;
  pos_ = 0;
  layout_ = Layout::Skip;
  rgb565_ = false;
  big_endian_ = false;
  buffered_ = false;
  decoding_ = false;
  carry_fill_ = 0;
}

bool DmdStreamServer::Connection::owns() const {
  return decoding_ && server_->decoder_ == this && server_->active() == this;
}

bool DmdStreamServer::Connection::refuse(std::uint32_t Stats::*counter,
                                         std::uint32_t now_ms) {
  ++(server_->stats_.*counter);
  header_fill_ = 0;
  server_->retire(*this, now_ms);
  return false;
}

bool DmdStreamServer::Connection::feed(const std::uint8_t* data,
                                       std::size_t len, std::uint32_t now_ms) {
  // Told to close (bad input, or another peer's disconnectOthers): keep
  // asking the transport to close until it calls closed().
  if (!live_) return false;
  if (data == nullptr) return true;

  while (len > 0) {
    if (remaining_ == 0) {
      // Between frames: collect a header. Magic and version are checked as
      // their bytes arrive, so a peer speaking something else is closed at
      // its first wrong byte instead of after 25.
      const std::uint8_t b = *data++;
      --len;
      if (header_fill_ < kMagicBytes) {
        if (b != kMagic[header_fill_]) {
          return refuse(&Stats::closed_bad_magic, now_ms);
        }
      } else if (header_fill_ == kOffVersion) {
        if (b != kVersion) return refuse(&Stats::closed_bad_version, now_ms);
      }
      header_[header_fill_++] = b;
      if (header_fill_ == dmdstream::kHeaderBytes) {
        header_fill_ = 0;
        if (!startFrame(now_ms)) return false;
      }
      continue;
    }

    std::size_t n = len;
    if (n > remaining_) n = remaining_;
    payload(data, n);
    data += n;
    len -= n;
    remaining_ -= static_cast<std::uint32_t>(n);
    if (remaining_ == 0) endFrame(now_ms);
  }
  return true;
}

void DmdStreamServer::Connection::closed(std::uint32_t now_ms) {
  if (live_) server_->retire(*this, now_ms);
  in_use_ = false;
}

bool DmdStreamServer::Connection::startFrame(std::uint32_t now_ms) {
  dmdstream::Header h;
  switch (dmdstream::parseHeader(header_, h)) {
    case dmdstream::HeaderStatus::Ok:
      break;
    case dmdstream::HeaderStatus::BadMagic:
      return refuse(&Stats::closed_bad_magic, now_ms);
    case dmdstream::HeaderStatus::BadVersion:
      return refuse(&Stats::closed_bad_version, now_ms);
    case dmdstream::HeaderStatus::ModeData:
      return refuse(&Stats::closed_mode_data, now_ms);
    case dmdstream::HeaderStatus::BadLength:
      return refuse(&Stats::closed_bad_length, now_ms);
    case dmdstream::HeaderStatus::BadMode:
    default:
      return refuse(&Stats::closed_bad_mode, now_ms);
  }

  DmdStreamServer& s = *server_;
  started_ = true;
  const bool shown = s.active() == this;

  // Acted on only while this connection is the one shown. Repeating it does
  // nothing more: whatever was older is gone, and nothing older can arrive.
  if (h.disconnect_others && shown) s.disconnectOlderThan(*this, now_ms);

  if (h.width == kWidth && h.height == kHeight) {
    layout_ = Layout::Native;
  } else if (h.width == kHalfWidth && h.height == kHalfHeight) {
    layout_ = Layout::Half;
  } else if (h.width == kWidth && h.height == kShortHeight) {
    layout_ = Layout::Centre16;
  } else {
    layout_ = Layout::Skip;
  }
  rgb565_ = h.mode == dmdstream::kModeRgb565;
  big_endian_ = h.big_endian;
  buffered_ = h.buffered;
  remaining_ = h.length;
  pos_ = 0;
  carry_fill_ = 0;

  decoding_ = shown && layout_ != Layout::Skip;
  if (decoding_) {
    s.decoder_ = this;
    if (layout_ == Layout::Centre16) {
      s.work_.clear();  // the rows above and below the image are black
    } else if (layout_ == Layout::Half) {
      std::memset(s.acc_, 0, sizeof(s.acc_));
    }
  }

  if (remaining_ == 0) endFrame(now_ms);  // a 0x0 frame has no payload
  return true;
}

void DmdStreamServer::Connection::payload(const std::uint8_t* data,
                                          std::size_t len) {
  DmdStreamServer& s = *server_;
  if (!owns()) {
    // Not shown, or another connection took the display or the working frame
    // since this frame began. The rest of the frame is read and dropped.
    if (decoding_ && s.decoder_ == this) s.decoder_ = nullptr;
    decoding_ = false;
    return;
  }

  if (!rgb565_ && layout_ != Layout::Half) {
    // RGB24 at the display's width: payload bytes are frame bytes.
    const std::size_t first =
        layout_ == Layout::Centre16 ? kShortFirstPixel * 3u : 0u;
    std::memcpy(&s.work_.rgb[first + pos_], data, len);
    pos_ += static_cast<std::uint32_t>(len);
    return;
  }

  const std::uint8_t pixel_bytes = rgb565_ ? 2 : 3;
  while (len > 0) {
    if (carry_fill_ == 0 && len >= pixel_bytes) {
      pixel(data);
      data += pixel_bytes;
      len -= pixel_bytes;
      continue;
    }
    // A pixel split across two feed() calls is put together in carry_.
    carry_[carry_fill_++] = *data++;
    --len;
    if (carry_fill_ == pixel_bytes) {
      carry_fill_ = 0;
      pixel(carry_);
    }
  }
}

void DmdStreamServer::Connection::pixel(const std::uint8_t* raw) {
  std::uint8_t r, g, b;
  if (rgb565_) {
    const unsigned v = read16(raw, big_endian_);
    const unsigned r5 = v >> 11;
    const unsigned g6 = (v >> 5) & 0x3Fu;
    const unsigned b5 = v & 0x1Fu;
    // Widen by repeating the top bits, so full scale maps to 255.
    r = static_cast<std::uint8_t>((r5 << 3) | (r5 >> 2));
    g = static_cast<std::uint8_t>((g6 << 2) | (g6 >> 4));
    b = static_cast<std::uint8_t>((b5 << 3) | (b5 >> 2));
  } else {
    r = raw[0];
    g = raw[1];
    b = raw[2];
  }

  DmdStreamServer& s = *server_;
  const std::uint32_t index = pos_++;

  if (layout_ == Layout::Half) {
    // Box filter: each output pixel is the mean of a 2x2 block. Sum the block
    // as its four pixels pass, and write the output row when the lower source
    // row of the pair is complete.
    const std::uint32_t sx = index % kHalfWidth;
    const std::uint32_t sy = index / kHalfWidth;
    std::uint16_t* sum = &s.acc_[(sx / 2) * 3];
    sum[0] = static_cast<std::uint16_t>(sum[0] + r);
    sum[1] = static_cast<std::uint16_t>(sum[1] + g);
    sum[2] = static_cast<std::uint16_t>(sum[2] + b);
    if (sx == kHalfWidth - 1u && (sy & 1u) != 0) {
      std::uint8_t* out = &s.work_.rgb[(sy / 2) * kWidth * 3];
      for (std::size_t i = 0; i < static_cast<std::size_t>(kWidth) * 3; ++i) {
        out[i] = static_cast<std::uint8_t>((s.acc_[i] + 2u) >> 2);  // rounded
        s.acc_[i] = 0;
      }
    }
    return;
  }

  const std::uint32_t first =
      layout_ == Layout::Centre16 ? kShortFirstPixel : 0u;
  std::uint8_t* out = &s.work_.rgb[(first + index) * 3];
  out[0] = r;
  out[1] = g;
  out[2] = b;
}

void DmdStreamServer::Connection::endFrame(std::uint32_t now_ms) {
  DmdStreamServer& s = *server_;
  if (layout_ == Layout::Skip) {
    ++s.stats_.frames_dropped_size;
  } else if (owns()) {
    s.target_.submit(Source::Stream, s.work_, now_ms);
    s.holding_ = true;
    s.last_buffered_ = buffered_;
    ++s.stats_.frames_shown;
  } else {
    ++s.stats_.frames_dropped_paused;
  }
  decoding_ = false;
  if (s.decoder_ == this) s.decoder_ = nullptr;
}

}  // namespace netdmd
