// Bench aid: an echo on UDP and TCP port 7.
//
// Compiled in only with -DNETDMD_BENCH_ECHO (see [env:nucleo_f439zi]). It is
// not part of the product: it exists so the socket glue can be exercised on
// the bench before any real sink is wired in, and it is the one build in
// which the glue is linked while no sink is registered.
//
// A datagram or a piece of a TCP stream of up to 64 bytes is sent back. A
// longer one is only counted (by sockets.cpp, in the status report), so the
// same port serves as a sink for a load test.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/io.h"

#include "sockets.h"

namespace netdmd {
namespace platform {

constexpr std::uint16_t kBenchEchoPort = 7;
constexpr std::size_t kBenchEchoMaxBytes = 64;

class BenchUdpEcho final : public DatagramSink {
 public:
  void datagram(const std::uint8_t* data, std::size_t len, ByteWriter* reply,
                std::uint32_t /*now_ms*/) override {
    if (reply != nullptr && len <= kBenchEchoMaxBytes) reply->write(data, len);
  }
};

class BenchTcpEcho final : public StreamSink {
 public:
  void open(ByteWriter& peer) {
    peer_ = &peer;
    in_use_ = true;
  }
  bool inUse() const { return in_use_; }

  bool feed(const std::uint8_t* data, std::size_t len, std::uint32_t /*now_ms*/) override {
    // A reply that does not fit the send buffer is dropped, not waited for.
    if (len <= kBenchEchoMaxBytes) peer_->write(data, len);
    return true;
  }
  void closed(std::uint32_t /*now_ms*/) override {
    peer_ = nullptr;
    in_use_ = false;
  }

 private:
  ByteWriter* peer_ = nullptr;
  bool in_use_ = false;
};

// Two connections at once; a third is refused, which shows the refusal path.
class BenchTcpEchoFactory final : public StreamSinkFactory {
 public:
  StreamSink* accept(ByteWriter& peer, std::uint32_t /*now_ms*/) override {
    for (BenchTcpEcho& sink : pool_) {
      if (sink.inUse()) continue;
      sink.open(peer);
      return &sink;
    }
    return nullptr;
  }

 private:
  BenchTcpEcho pool_[2];
};

inline void benchEchoBegin() {
  static BenchUdpEcho udp;
  static BenchTcpEchoFactory tcp;
  listenUdp(kBenchEchoPort, udp);
  listenTcp(kBenchEchoPort, tcp);
}

}  // namespace platform
}  // namespace netdmd
