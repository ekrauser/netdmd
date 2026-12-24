// Socket glue: carries bytes between LwIP and the sink interfaces of
// lib/netdmd_core/include/netdmd/io.h.
// See docs/platform.md, "Sockets".
//
// Register after netBegin() and before the main loop starts. Everything a
// sink sees is called from the main loop, never from an interrupt:
//
//   DatagramSink::datagram   one whole datagram per call
//   StreamSinkFactory::accept  once per new connection
//   StreamSink::feed         the connection's bytes, in order
//   StreamSink::closed       exactly once per accepted connection
//
// now_ms in each call is millis() at that moment. The main loop reads its own
// time for the compositor after netService() returns, so it is never older
// than a time a sink passed to FrameTarget::submit.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/io.h"

namespace netdmd {
namespace platform {

constexpr int kMaxUdpListeners = 4;
constexpr int kMaxTcpListeners = 6;
// Connections open at once, over all TCP ports: more than the pools of all
// the sinks together (20 on 2026-12-23), so that the limit on a port is
// always its own factory returning null from accept().
constexpr int kMaxTcpConnections = 24;
// The largest datagram there is to hand over: what fits one Ethernet frame.
// IP fragments are not reassembled (config/STM32lwipopts.h).
constexpr std::size_t kMaxDatagramBytes = 1472;

struct SocketCounters {
  std::uint32_t udp_datagrams = 0;
  std::uint32_t udp_bytes = 0;
  std::uint32_t udp_dropped = 0;      // could not be handed over in one piece
  std::uint32_t tcp_accepted = 0;
  std::uint32_t tcp_refused = 0;      // the factory returned null, or no slot free
  std::uint32_t tcp_bytes = 0;
  std::uint32_t tcp_closed_by_peer = 0;
  std::uint32_t tcp_closed_by_sink = 0;  // feed() returned false
  std::uint32_t tcp_aborted = 0;      // reset, keep-alive expired, address changed
  std::uint32_t tcp_open = 0;         // right now
};

// Every datagram that arrives on port goes to sink.datagram(), whole. The
// reply writer passed with it answers the sender from the same port and is
// valid only during that call. False if the port could not be opened.
bool listenUdp(std::uint16_t port, DatagramSink& sink);

// A UDP port that is a member of a multicast group: mDNS is group
// 224.0.0.251, port 5353. Every datagram that arrives on port goes to
// sink.datagram(). The writer passed with it sends to the group address and
// port, from port, not to the sender. The same writer is returned: it stays
// valid for good and may be used from the main loop at any time. Its write()
// returns false while there is no link or no address. Null if the port could
// not be opened or the group not joined.
ByteWriter* listenUdpGroup(std::uint16_t port, const std::uint8_t group[4], DatagramSink& sink);

// Each connection to port gets a sink from factory.accept(). The ByteWriter
// passed to accept() sends on that connection and stays valid until the
// sink's closed() is called. write() queues the bytes whole or returns false.
// A connection can have 5840 bytes (TCP_SND_BUF) and 32 separate writes
// (TCP_SND_QUEUELEN) queued and not yet acknowledged by the peer. False if
// the port could not be opened.
bool listenTcp(std::uint16_t port, StreamSinkFactory& factory);

const SocketCounters& socketCounters();
void socketsLogStatus();

}  // namespace platform
}  // namespace netdmd
