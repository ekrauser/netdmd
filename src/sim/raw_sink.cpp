// TEST AID. See raw_sink.h.
#include "raw_sink.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "log.h"

namespace sim {

namespace {

const std::uint8_t kOk[] = {'o', 'k', '\n'};

}  // namespace

void RawUdpSink::datagram(const std::uint8_t* data, std::size_t len,
                          netdmd::ByteWriter* reply, std::uint32_t now_ms) {
  if (len != netdmd::kFrameBytes) {
    char text[64];
    const int n = std::snprintf(text, sizeof(text),
                                "bad length %zu, want %zu\n", len,
                                netdmd::kFrameBytes);
    warn("raw: datagram of %zu bytes ignored, a frame is %zu", len,
         netdmd::kFrameBytes);
    if (reply != nullptr) {
      reply->write(reinterpret_cast<const std::uint8_t*>(text),
                   static_cast<std::size_t>(n));
    }
    return;
  }
  std::memcpy(frame_.rgb, data, len);
  target_.submit(netdmd::Source::Stream, frame_, now_ms);
  if (reply != nullptr) reply->write(kOk, sizeof(kOk));
}

RawTcpFactory::RawTcpFactory(netdmd::FrameTarget& target) : target_(target) {
  for (Conn& c : pool_) c.owner = this;
}

netdmd::StreamSink* RawTcpFactory::accept(netdmd::ByteWriter& peer,
                                          std::uint32_t /*now_ms*/) {
  for (Conn& c : pool_) {
    if (c.open) continue;
    c.open = true;
    c.peer = &peer;
    c.fill = 0;
    ++open_;
    return &c;
  }
  return nullptr;  // pool is in use: the transport closes the connection
}

bool RawTcpFactory::Conn::feed(const std::uint8_t* data, std::size_t len,
                               std::uint32_t now_ms) {
  if (!open) {
    // The transport broke its contract. Reported, because finding that is
    // what a test aid is for.
    fail("raw: feed() on a connection that is not open");
    return false;
  }
  while (len > 0) {
    const std::size_t n = std::min(len, netdmd::kFrameBytes - fill);
    std::memcpy(frame.rgb + fill, data, n);
    fill += n;
    data += n;
    len -= n;
    if (fill == netdmd::kFrameBytes) {
      fill = 0;
      owner->target_.submit(netdmd::Source::Stream, frame, now_ms);
      owner->showing_ = true;
      peer->write(kOk, sizeof(kOk));
    }
  }
  return true;
}

void RawTcpFactory::Conn::closed(std::uint32_t now_ms) {
  if (!open) {
    fail("raw: closed() called twice for one connection");
    return;
  }
  open = false;
  peer = nullptr;
  fill = 0;
  // A connection that came and went without a frame releases nothing: it
  // must not take the display from a UDP sender.
  if (--owner->open_ == 0 && owner->showing_) {
    owner->showing_ = false;
    owner->target_.release(netdmd::Source::Stream, now_ms);
  }
}

}  // namespace sim
