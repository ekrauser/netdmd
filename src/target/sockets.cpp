// Socket glue on LwIP's callback API.
// See docs/platform.md, "Sockets".
//
// LwIP calls these functions from inside netService(), so from the main
// loop. Nothing here blocks: a write either fits LwIP's send buffer or is
// refused.
#include "sockets.h"

#include <Arduino.h>

#include <cstring>

#include "lwip/igmp.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"

#include "board.h"

namespace netdmd {
namespace platform {
namespace {

// A peer that has gone without closing is noticed after about
// idle + interval * count = 10 s. LwIP checks every 500 ms.
constexpr std::uint32_t kKeepAliveIdleMs = 5000;
constexpr std::uint32_t kKeepAliveIntervalMs = 1000;
constexpr std::uint32_t kKeepAliveCount = 5;

SocketCounters g_counters;

// ---- UDP -------------------------------------------------------------------

// One datagram out of a listening port. False if it could not be handed to
// the interface: no memory, or no route because there is no link or address.
bool sendDatagram(struct udp_pcb* pcb, const ip_addr_t& addr, u16_t port,
                  const std::uint8_t* data, std::size_t len) {
  if (pcb == nullptr || len > kMaxDatagramBytes) return false;
  struct pbuf* out = pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(len), PBUF_RAM);
  if (out == nullptr) return false;
  if (len != 0) std::memcpy(out->payload, data, len);
  const err_t err = udp_sendto(pcb, out, &addr, port);
  pbuf_free(out);
  return err == ERR_OK;
}

// Answers the sender of the datagram being handled, from the port it was
// sent to.
class UdpReply final : public ByteWriter {
 public:
  UdpReply(struct udp_pcb* pcb, const ip_addr_t& addr, u16_t port)
      : pcb_(pcb), addr_(addr), port_(port) {}

  bool write(const std::uint8_t* data, std::size_t len) override {
    return sendDatagram(pcb_, addr_, port_, data, len);
  }

 private:
  struct udp_pcb* pcb_;
  ip_addr_t addr_;
  u16_t port_;
};

// Sends to a multicast group, from the port that is a member of it.
class GroupWriter final : public ByteWriter {
 public:
  bool write(const std::uint8_t* data, std::size_t len) override {
    return sendDatagram(pcb, group, port, data, len);
  }

  struct udp_pcb* pcb = nullptr;
  ip_addr_t group;
  u16_t port = 0;
};

struct UdpListener {
  struct udp_pcb* pcb = nullptr;
  DatagramSink* sink = nullptr;
  GroupWriter group;       // used when to_group
  bool to_group = false;   // replies go to the group, not to the sender
};

UdpListener g_udp[kMaxUdpListeners];

void onDatagram(void* arg, struct udp_pcb* pcb, struct pbuf* p, const ip_addr_t* addr,
                u16_t port) {
  auto* listener = static_cast<UdpListener*>(arg);
  if (p == nullptr) return;

  // A datagram is always one buffer: a pool buffer holds a whole Ethernet
  // frame (PBUF_POOL_BUFSIZE) and fragments are not reassembled. One that is
  // split all the same is dropped and counted, not copied together.
  const std::uint8_t* data =
      p->next == nullptr ? static_cast<const std::uint8_t*>(p->payload) : nullptr;
  const std::size_t len = p->tot_len;

  if (data != nullptr && listener != nullptr && listener->sink != nullptr) {
    ++g_counters.udp_datagrams;
    g_counters.udp_bytes += len;
    if (listener->to_group) {
      listener->sink->datagram(data, len, &listener->group, millis());
    } else {
      UdpReply reply(pcb, *addr, port);
      listener->sink->datagram(data, len, &reply, millis());
    }
  } else {
    ++g_counters.udp_dropped;
  }
  pbuf_free(p);
}

// ---- TCP -------------------------------------------------------------------

struct TcpListener {
  struct tcp_pcb* pcb = nullptr;
  StreamSinkFactory* factory = nullptr;
  std::uint16_t port = 0;
};

// One open connection. It is the ByteWriter the sink replies through.
class Connection final : public ByteWriter {
 public:
  bool write(const std::uint8_t* data, std::size_t len) override {
    if (pcb == nullptr) return false;
    if (len == 0) return true;
    if (len > tcp_sndbuf(pcb)) return false;
    if (tcp_write(pcb, data, static_cast<u16_t>(len), TCP_WRITE_FLAG_COPY) != ERR_OK) {
      return false;
    }
    // Inside a receive callback LwIP defers this until the callback returns.
    tcp_output(pcb);
    return true;
  }

  struct tcp_pcb* pcb = nullptr;
  StreamSink* sink = nullptr;
  std::uint16_t port = 0;
  bool used = false;
};

TcpListener g_tcp[kMaxTcpListeners];
Connection g_connections[kMaxTcpConnections];

Connection* freeConnection() {
  for (Connection& c : g_connections) {
    if (!c.used) return &c;
  }
  return nullptr;
}

// The connection is over as far as the sink is concerned: tell it, once, and
// free the slot. The LwIP side has been dealt with by the caller.
void finish(Connection& c) {
  StreamSink* sink = c.sink;
  c.sink = nullptr;
  c.pcb = nullptr;  // write() fails from here on, including from inside closed()
  if (sink != nullptr) sink->closed(millis());
  c.used = false;
  if (g_counters.tcp_open != 0) --g_counters.tcp_open;
}

// Close our side. Called from inside one of the connection's own callbacks.
// What the sink has written is sent first: LwIP puts the closing segment
// behind the queued data and keeps the connection until the peer has
// acknowledged both. The sink hears closed() after the close is under way.
err_t closeFromCallback(Connection& c, struct tcp_pcb* pcb) {
  tcp_arg(pcb, nullptr);
  tcp_recv(pcb, nullptr);
  tcp_err(pcb, nullptr);
  c.pcb = nullptr;
  err_t result = ERR_OK;
  if (tcp_close(pcb) != ERR_OK) {
    // No memory to send the closing segment. Reset the connection instead.
    tcp_abort(pcb);
    result = ERR_ABRT;
  }
  finish(c);
  return result;
}

err_t onReceive(void* arg, struct tcp_pcb* pcb, struct pbuf* p, err_t err) {
  auto* c = static_cast<Connection*>(arg);
  if (c == nullptr) {
    // Not attached to a sink (cannot happen once closeFromCallback() has
    // removed this callback). Take the data so the window does not close.
    if (p != nullptr) {
      tcp_recved(pcb, p->tot_len);
      pbuf_free(p);
    }
    return ERR_OK;
  }

  if (p == nullptr || err != ERR_OK) {
    // The peer closed its side.
    if (p != nullptr) pbuf_free(p);
    ++g_counters.tcp_closed_by_peer;
    logLine("tcp %u: peer closed", static_cast<unsigned>(c->port));
    return closeFromCallback(*c, pcb);
  }

  const std::uint32_t now = millis();
  bool keep = true;
  for (struct pbuf* q = p; q != nullptr && keep; q = q->next) {
    if (q->len == 0) continue;
    keep = c->sink->feed(static_cast<const std::uint8_t*>(q->payload), q->len, now);
  }
  g_counters.tcp_bytes += p->tot_len;
  tcp_recved(pcb, p->tot_len);
  pbuf_free(p);

  if (!keep) {
    ++g_counters.tcp_closed_by_sink;
    logLine("tcp %u: closed by the sink", static_cast<unsigned>(c->port));
    return closeFromCallback(*c, pcb);
  }
  return ERR_OK;
}

// LwIP has already freed the connection: reset by the peer, keep-alive ran
// out, retransmissions gave up, or the interface address changed.
void onError(void* arg, err_t err) {
  auto* c = static_cast<Connection*>(arg);
  if (c == nullptr) return;
  ++g_counters.tcp_aborted;
  logLine("tcp %u: connection lost (%d)", static_cast<unsigned>(c->port), static_cast<int>(err));
  finish(*c);
}

err_t onAccept(void* arg, struct tcp_pcb* pcb, err_t err) {
  auto* listener = static_cast<TcpListener*>(arg);
  if (err != ERR_OK || pcb == nullptr || listener == nullptr) return ERR_VAL;

  Connection* c = freeConnection();
  if (c == nullptr) {
    ++g_counters.tcp_refused;
    logLine("tcp %u: refused, all %d connections in use", static_cast<unsigned>(listener->port),
            kMaxTcpConnections);
    tcp_abort(pcb);
    return ERR_ABRT;
  }

  c->used = true;
  c->pcb = pcb;
  c->port = listener->port;
  c->sink = nullptr;

  tcp_nagle_disable(pcb);  // replies are small and wanted at once
  ip_set_option(pcb, SOF_KEEPALIVE);
  pcb->keep_idle = kKeepAliveIdleMs;
  pcb->keep_intvl = kKeepAliveIntervalMs;
  pcb->keep_cnt = kKeepAliveCount;

  // The factory may already write to the peer from inside accept().
  StreamSink* sink = listener->factory->accept(*c, millis());
  if (sink == nullptr) {
    c->pcb = nullptr;
    c->used = false;
    ++g_counters.tcp_refused;
    logLine("tcp %u: refused by the sink", static_cast<unsigned>(listener->port));
    tcp_abort(pcb);
    return ERR_ABRT;
  }

  c->sink = sink;
  tcp_arg(pcb, c);
  tcp_recv(pcb, onReceive);
  tcp_err(pcb, onError);
  ++g_counters.tcp_accepted;
  ++g_counters.tcp_open;

  char peer[IP4ADDR_STRLEN_MAX];
  ip4addr_ntoa_r(ip_2_ip4(&pcb->remote_ip), peer, sizeof(peer));
  logLine("tcp %u: %s:%u connected, %lu open", static_cast<unsigned>(listener->port), peer,
          static_cast<unsigned>(pcb->remote_port), static_cast<unsigned long>(g_counters.tcp_open));
  return ERR_OK;
}

}  // namespace

bool listenUdp(std::uint16_t port, DatagramSink& sink) {
  for (UdpListener& slot : g_udp) {
    if (slot.pcb != nullptr) continue;
    struct udp_pcb* pcb = udp_new();
    if (pcb == nullptr) break;
    if (udp_bind(pcb, IP_ANY_TYPE, port) != ERR_OK) {
      udp_remove(pcb);
      break;
    }
    slot.pcb = pcb;
    slot.sink = &sink;
    udp_recv(pcb, onDatagram, &slot);
    logLine("udp %u: listening", static_cast<unsigned>(port));
    return true;
  }
  logLine("udp %u: could not listen", static_cast<unsigned>(port));
  return false;
}

ByteWriter* listenUdpGroup(std::uint16_t port, const std::uint8_t group[4], DatagramSink& sink) {
  for (UdpListener& slot : g_udp) {
    if (slot.pcb != nullptr) continue;
    ip_addr_t addr;
    IP_ADDR4(&addr, group[0], group[1], group[2], group[3]);
    struct udp_pcb* pcb = udp_new();
    if (pcb == nullptr) break;
    // Membership is per interface and survives link loss: LwIP reports it
    // again whenever the link or the address comes back.
    if (udp_bind(pcb, IP_ANY_TYPE, port) != ERR_OK ||
        igmp_joingroup(IP4_ADDR_ANY4, ip_2_ip4(&addr)) != ERR_OK) {
      udp_remove(pcb);
      break;
    }
    slot.pcb = pcb;
    slot.sink = &sink;
    slot.to_group = true;
    slot.group.pcb = pcb;
    slot.group.group = addr;
    slot.group.port = port;
    udp_recv(pcb, onDatagram, &slot);
    logLine("udp %u: listening, member of %u.%u.%u.%u", static_cast<unsigned>(port),
            static_cast<unsigned>(group[0]), static_cast<unsigned>(group[1]),
            static_cast<unsigned>(group[2]), static_cast<unsigned>(group[3]));
    return &slot.group;
  }
  logLine("udp %u: could not listen", static_cast<unsigned>(port));
  return nullptr;
}

bool listenTcp(std::uint16_t port, StreamSinkFactory& factory) {
  for (TcpListener& slot : g_tcp) {
    if (slot.pcb != nullptr) continue;
    struct tcp_pcb* pcb = tcp_new();
    if (pcb == nullptr) break;
    if (tcp_bind(pcb, IP_ANY_TYPE, port) != ERR_OK) {
      tcp_close(pcb);  // never connected: this only frees it
      break;
    }
    // tcp_listen() frees pcb and returns a smaller one, or returns null and
    // leaves pcb alone.
    struct tcp_pcb* listening = tcp_listen(pcb);
    if (listening == nullptr) {
      tcp_close(pcb);
      break;
    }
    slot.pcb = listening;
    slot.factory = &factory;
    slot.port = port;
    tcp_arg(listening, &slot);
    tcp_accept(listening, onAccept);
    logLine("tcp %u: listening", static_cast<unsigned>(port));
    return true;
  }
  logLine("tcp %u: could not listen", static_cast<unsigned>(port));
  return false;
}

const SocketCounters& socketCounters() { return g_counters; }

void socketsLogStatus() {
  logLine("udp: %lu datagrams, %lu bytes, %lu dropped",
          static_cast<unsigned long>(g_counters.udp_datagrams),
          static_cast<unsigned long>(g_counters.udp_bytes),
          static_cast<unsigned long>(g_counters.udp_dropped));
  logLine("tcp: %lu open, %lu accepted, %lu refused, %lu bytes; closed by peer %lu, sink %lu, "
          "lost %lu",
          static_cast<unsigned long>(g_counters.tcp_open),
          static_cast<unsigned long>(g_counters.tcp_accepted),
          static_cast<unsigned long>(g_counters.tcp_refused),
          static_cast<unsigned long>(g_counters.tcp_bytes),
          static_cast<unsigned long>(g_counters.tcp_closed_by_peer),
          static_cast<unsigned long>(g_counters.tcp_closed_by_sink),
          static_cast<unsigned long>(g_counters.tcp_aborted));
}

}  // namespace platform
}  // namespace netdmd
