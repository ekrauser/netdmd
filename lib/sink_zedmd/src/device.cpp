// The stream side of the ZeDMD device: the command parser, zone decoding and
// which connected host owns the display. Written from the protocol as
// described in docs/zedmd.md; no code is taken from ZeDMD or libzedmd.
#include <cstring>

#include "inflate.h"
#include "netdmd/sink_zedmd.h"

namespace netdmd {
namespace zedmd {

namespace {

// Every command starts with these five characters.
const std::uint8_t kCtrl[5] = {'Z', 'e', 'D', 'M', 'D'};
// Every message the host sends (one or more commands) starts with these. On
// TCP they carry no information. On UDP they mark the first datagram of a
// message.
const std::uint8_t kFrameMark[5] = {'F', 'R', 'A', 'M', 'E'};

// The commands netdmd acts on. docs/zedmd.md lists all of them.
constexpr std::uint8_t kCmdRgb888Zones = 0x04;
constexpr std::uint8_t kCmdRgb565Zones = 0x05;
constexpr std::uint8_t kCmdRenderFrame = 0x06;
constexpr std::uint8_t kCmdClearScreen = 0x0a;
constexpr std::uint8_t kCmdKeepAlive = 0x0b;
constexpr std::uint8_t kCmdBrightness = 0x16;

constexpr std::uint8_t kMaxBrightness = 15;

// The picture is cut into 16 by 8 zones. A zone byte below 128 is the index
// of a zone whose pixels follow; 128 or more is index + 128 of a zone that is
// all black and has no pixels.
constexpr int kZonesPerRow = 16;
constexpr int kZoneRows = 8;
constexpr int kZoneWidth = kWidth / kZonesPerRow;
constexpr int kZoneHeight = kHeight / kZoneRows;
constexpr std::size_t kZoneBytes565 = kZoneWidth * kZoneHeight * 2;
constexpr std::size_t kZoneBytes888 = kZoneWidth * kZoneHeight * 3;
constexpr std::uint8_t kBlackZone = 128;

static_assert(kZonesPerRow * kZoneRows == kBlackZone,
              "a zone index must fit below the black-zone marker");

// Widen 5 and 6 bit channels to 8 bits by repeating the top bits, so full
// scale stays full scale.
inline std::uint8_t expand5(unsigned v) {
  return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}
inline std::uint8_t expand6(unsigned v) {
  return static_cast<std::uint8_t>((v << 2) | (v >> 4));
}

// Milliseconds from then to now on a clock that may wrap.
inline std::uint32_t elapsed(std::uint32_t now_ms, std::uint32_t then_ms) {
  return now_ms - then_ms;
}

inline bool keepsPayload(std::uint8_t command) {
  return command == kCmdRgb888Zones || command == kCmdRgb565Zones ||
         command == kCmdBrightness;
}

void clearZone(Frame& frame, unsigned index) {
  const int x0 = static_cast<int>(index % kZonesPerRow) * kZoneWidth;
  const int y0 = static_cast<int>(index / kZonesPerRow) * kZoneHeight;
  for (int y = 0; y < kZoneHeight; ++y) {
    std::memset(frame.px(x0, y0 + y), 0, kZoneWidth * 3);
  }
}

void fillZone(Frame& frame, unsigned index, const std::uint8_t* src,
              bool rgb888) {
  const int x0 = static_cast<int>(index % kZonesPerRow) * kZoneWidth;
  const int y0 = static_cast<int>(index / kZonesPerRow) * kZoneHeight;
  for (int y = 0; y < kZoneHeight; ++y) {
    std::uint8_t* dst = frame.px(x0, y0 + y);
    if (rgb888) {
      std::memcpy(dst, src, kZoneWidth * 3);
      src += kZoneWidth * 3;
      continue;
    }
    for (int x = 0; x < kZoneWidth; ++x) {
      // RGB565, low byte first.
      const unsigned v = src[0] | (static_cast<unsigned>(src[1]) << 8);
      src += 2;
      *dst++ = expand5(v >> 11);
      *dst++ = expand6((v >> 5) & 0x3f);
      *dst++ = expand5(v & 0x1f);
    }
  }
}

}  // namespace

Device::Device(FrameTarget& target) : Device(target, Settings()) {}

Device::Device(FrameTarget& target, const Settings& settings)
    : target_(target),
      settings_(settings),
      stream_factory_(*this),
      http_factory_(*this),
      datagram_sink_(*this),
      brightness_(settings.brightness > kMaxBrightness ? kMaxBrightness
                                                        : settings.brightness) {
  for (StreamConn& c : stream_conns_) c.dev = this;
  for (HttpConn& c : http_conns_) c.dev = this;
}

int Device::sessionLimit() const {
  if (settings_.sessions < 1) return 1;
  if (settings_.sessions > kSessions) return kSessions;
  return settings_.sessions;
}

bool Device::silent(const Session& s, std::uint32_t now_ms) const {
  return elapsed(now_ms, s.last_rx_ms) >= settings_.host_timeout_ms;
}

void Device::startSession(int s, std::uint32_t now_ms) {
  Session& x = sessions_[s];
  // A host that has just connected believes the display is black and sends
  // every zone that is not.
  x.frame.clear();
  x.last_rx_ms = now_ms;
  x.order = next_order_++;
  x.size = 0;
  x.have = 0;
  x.state = State::Hunt;
  x.matched = 0;
  x.command = 0;
  x.compressed = false;
  x.in_use = true;
  x.drawn = false;
}

void Device::endSession(int s, std::uint32_t now_ms) {
  sessions_[s].in_use = false;
  sessions_[s].drawn = false;
  if (owner_ == s) {
    owner_ = -1;
    handOver(now_ms);
  }
}

// The owner is gone. Another connected host that has drawn a picture and is
// still talking gets the display, the most recently connected first.
// Otherwise the display is given back to the compositor.
void Device::handOver(std::uint32_t now_ms) {
  int best = -1;
  for (int i = 0; i < sessionLimit(); ++i) {
    const Session& x = sessions_[i];
    if (!x.in_use || !x.drawn || silent(x, now_ms)) continue;
    if (best < 0 || x.order > sessions_[best].order) best = i;
  }
  if (best >= 0) {
    owner_ = best;
    ++stats_.refreshes;
    submit(best, now_ms);
    return;
  }
  ++stats_.releases;
  target_.release(Source::Pinball, now_ms);
}

// Which session a new connection takes when all are in use: one whose host
// has gone silent, else the earliest that does not own the display, else the
// owner.
int Device::sessionToReplace(std::uint32_t now_ms) const {
  int pick = -1;
  for (int i = 0; i < sessionLimit(); ++i) {
    if (!silent(sessions_[i], now_ms)) continue;
    if (pick < 0 || sessions_[i].order < sessions_[pick].order) pick = i;
  }
  if (pick >= 0) return pick;
  for (int i = 0; i < sessionLimit(); ++i) {
    if (i == owner_) continue;
    if (pick < 0 || sessions_[i].order < sessions_[pick].order) pick = i;
  }
  return pick >= 0 ? pick : owner_;
}

void Device::poll(std::uint32_t now_ms) {
  if (owner_ >= 0 && silent(sessions_[owner_], now_ms)) {
    // Its connection may still be open. If the host speaks again it gets the
    // display back (dispatch, keep-alive).
    owner_ = -1;
    handOver(now_ms);
  }
}

void Device::submit(int s, std::uint32_t now_ms) {
  last_submit_ms_ = now_ms;
  target_.submit(Source::Pinball, sessions_[s].frame, now_ms);
}

// Whether session s, which has a picture, may take the display from whoever
// has it. The host that connected last owns the display. An earlier host gets
// it only when there is no owner or the owner has gone silent.
bool Device::mayTake(int s, std::uint32_t now_ms) const {
  if (owner_ < 0) return true;
  return sessions_[owner_].order < sessions_[s].order ||
         silent(sessions_[owner_], now_ms);
}

// Session s has asked for its picture to be shown.
void Device::drew(int s, std::uint32_t now_ms) {
  sessions_[s].drawn = true;
  if (owner_ != s) {
    if (!mayTake(s, now_ms)) {
      ++stats_.hidden;
      return;
    }
    owner_ = s;
  }
  submit(s, now_ms);
}

void Device::applyZones(Session& x, bool rgb888) {
  const std::uint8_t* p = x.payload;
  std::size_t n = x.size;
  if (x.compressed) {
    ++stats_.compressed_chunks;
    if (!inflateZlib(inflater_, sizeof(inflater_), x.payload, x.size,
                     inflated_, sizeof(inflated_), &n)) {
      ++stats_.bad_chunks;
      return;
    }
    p = inflated_;
  }

  const std::size_t zone_bytes = rgb888 ? kZoneBytes888 : kZoneBytes565;
  std::size_t pos = 0;
  while (pos < n) {
    const std::uint8_t id = p[pos++];
    if (id >= kBlackZone) {
      clearZone(x.frame, id - kBlackZone);
      ++stats_.zones;
      continue;
    }
    if (n - pos < zone_bytes) {
      ++stats_.bad_chunks;
      break;
    }
    fillZone(x.frame, id, p + pos, rgb888);
    pos += zone_bytes;
    ++stats_.zones;
  }
  ++stats_.zone_chunks;
}

// One whole command of session s has arrived.
void Device::dispatch(int s, std::uint32_t now_ms) {
  Session& x = sessions_[s];
  x.last_rx_ms = now_ms;

  switch (x.command) {
    case kCmdRgb565Zones:
      applyZones(x, false);
      break;
    case kCmdRgb888Zones:
      applyZones(x, true);
      break;
    case kCmdRenderFrame:
      ++stats_.frames;
      drew(s, now_ms);
      break;
    case kCmdClearScreen:
      ++stats_.clears;
      x.frame.clear();
      drew(s, now_ms);
      break;
    case kCmdKeepAlive:
      ++stats_.keepalives;
      if (!x.drawn) break;
      if (owner_ == s) {
        // Nothing changed on the host, and it is alive: keep its picture up.
        if (elapsed(now_ms, last_submit_ms_) >= settings_.refresh_ms) {
          ++stats_.refreshes;
          submit(s, now_ms);
        }
      } else if (mayTake(s, now_ms)) {
        // This host has a picture and should be showing it: the display was
        // given back or handed to an earlier host while this one was quiet,
        // or the owner has stopped talking.
        owner_ = s;
        ++stats_.refreshes;
        submit(s, now_ms);
      }
      break;
    case kCmdBrightness:
      if (x.size >= 1) {
        brightness_ = x.payload[0] > kMaxBrightness ? kMaxBrightness
                                                    : x.payload[0];
      }
      break;
    default:
      // Settings, debug, reset, LED test, USB handshake: a real ZeDMD acts on
      // these. netdmd has nothing to do for them.
      ++stats_.other_commands;
      break;
  }
}

void Device::consume(int s, const std::uint8_t* data, std::size_t len,
                     std::uint32_t now_ms) {
  Session& x = sessions_[s];
  while (len > 0) {
    switch (x.state) {
      case State::Hunt: {
        const std::uint8_t b = *data++;
        --len;
        if (b == kCtrl[x.matched]) {
          if (++x.matched == sizeof(kCtrl)) {
            x.matched = 0;
            x.state = State::Command;
          }
        } else {
          // 'Z' occurs only at the start of the marker, so a mismatch can
          // itself be the start of one.
          x.matched = (b == kCtrl[0]) ? 1 : 0;
        }
        break;
      }
      case State::Command:
        x.command = *data++;
        --len;
        x.state = State::SizeHigh;
        break;
      case State::SizeHigh:
        x.size = static_cast<std::uint16_t>(*data++ << 8);
        --len;
        x.state = State::SizeLow;
        break;
      case State::SizeLow:
        x.size = static_cast<std::uint16_t>(x.size | *data++);
        --len;
        x.state = State::Flag;
        break;
      case State::Flag:
        x.compressed = (*data++ != 0);
        --len;
        x.have = 0;
        if (x.size == 0) {
          x.state = State::Hunt;
          dispatch(s, now_ms);
        } else if (!keepsPayload(x.command)) {
          x.state = State::Skip;
        } else if (x.size > kMaxPayload) {
          // Not something a host sends. Look for the next command instead of
          // trusting the size.
          ++stats_.oversize;
          x.state = State::Hunt;
        } else {
          x.state = State::Payload;
        }
        break;
      case State::Payload: {
        std::size_t n = static_cast<std::size_t>(x.size - x.have);
        if (n > len) n = len;
        std::memcpy(x.payload + x.have, data, n);
        x.have = static_cast<std::uint16_t>(x.have + n);
        data += n;
        len -= n;
        if (x.have == x.size) {
          x.state = State::Hunt;
          dispatch(s, now_ms);
        }
        break;
      }
      case State::Skip: {
        std::size_t n = static_cast<std::size_t>(x.size - x.have);
        if (n > len) n = len;
        x.have = static_cast<std::uint16_t>(x.have + n);
        data += n;
        len -= n;
        if (x.have == x.size) {
          x.state = State::Hunt;
          dispatch(s, now_ms);
        }
        break;
      }
    }
  }
}

StreamSink* Device::StreamFactory::accept(ByteWriter&, std::uint32_t now_ms) {
  Device& d = dev_;
  if (d.settings_.transport != Transport::Tcp) {
    ++d.stats_.refused;
    return nullptr;
  }
  StreamConn* conn = nullptr;
  for (StreamConn& c : d.stream_conns_) {
    if (!c.used) {
      conn = &c;
      break;
    }
  }
  if (conn == nullptr) {
    ++d.stats_.refused;
    return nullptr;
  }

  int s = -1;
  for (int i = 0; i < d.sessionLimit(); ++i) {
    if (!d.sessions_[i].in_use) {
      s = i;
      break;
    }
  }
  if (s < 0) {
    s = d.sessionToReplace(now_ms);
    // Whoever held that session is closed the next time it sends anything.
    for (StreamConn& c : d.stream_conns_) {
      if (c.used && c.session == s) c.session = -1;
    }
    ++d.stats_.replaced;
    d.endSession(s, now_ms);
  }

  d.startSession(s, now_ms);
  conn->used = true;
  conn->session = s;
  ++d.stats_.connections;
  return conn;
}

bool Device::StreamConn::feed(const std::uint8_t* data, std::size_t len,
                              std::uint32_t now_ms) {
  if (!used || session < 0) return false;
  dev->consume(session, data, len, now_ms);
  return true;
}

void Device::StreamConn::closed(std::uint32_t now_ms) {
  if (used && session >= 0) dev->endSession(session, now_ms);
  session = -1;
  used = false;
}

void Device::Datagrams::datagram(const std::uint8_t* data, std::size_t len,
                                 ByteWriter*, std::uint32_t now_ms) {
  Device& d = dev_;
  if (d.settings_.transport != Transport::Udp || len == 0) {
    ++d.stats_.ignored_datagrams;
    return;
  }
  // UDP has no connections: one session, whoever sends.
  Session& x = d.sessions_[0];
  if (!x.in_use) d.startSession(0, now_ms);

  // The host cuts each message into datagrams of up to 1400 bytes, and every
  // message starts with "FRAME". Such a datagram arriving while a command is
  // incomplete means a datagram was lost: drop the partial command instead of
  // filling it with the next message.
  if (x.state != State::Hunt && len >= sizeof(kFrameMark) &&
      std::memcmp(data, kFrameMark, sizeof(kFrameMark)) == 0) {
    ++d.stats_.resyncs;
    x.state = State::Hunt;
    x.matched = 0;
  }
  d.consume(0, data, len, now_ms);
}

}  // namespace zedmd
}  // namespace netdmd
