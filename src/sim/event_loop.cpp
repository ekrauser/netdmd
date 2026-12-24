#include "event_loop.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "log.h"

namespace sim {

namespace {

// One recv(). Also larger than any UDP datagram (65507 bytes of payload), so
// a datagram is never cut short.
constexpr std::size_t kReadChunk = 64 * 1024;
// Reply bytes a connection may have waiting for the peer to read them.
constexpr std::size_t kMaxQueued = 1024 * 1024;
// How long a connection whose sink is gone is kept, to deliver the replies
// still queued and to let the peer end the connection in order.
constexpr std::uint64_t kLingerMs = 2000;
// How long a listener is left alone after accept() failed for want of file
// descriptors or memory. It stays readable all that time.
constexpr std::uint64_t kAcceptPauseMs = 200;
// Fairness: what one socket may take in one poll() round.
constexpr int kDatagramsPerRound = 64;
constexpr int kAcceptsPerRound = 16;
// Asked of the kernel, which caps it at net.core.rmem_max. A burst of frames
// from a sender that does not pace itself should not be dropped here.
constexpr int kUdpReceiveBuffer = 4 * 1024 * 1024;
// A listener logs a peer once, then remembers it among this many.
constexpr int kPeersRemembered = 8;

std::string addressOf(const sockaddr_in& a) {
  char ip[INET_ADDRSTRLEN] = "?";
  ::inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
  return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

std::uint16_t boundPort(int fd) {
  sockaddr_in a{};
  socklen_t len = sizeof(a);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) != 0) return 0;
  return ntohs(a.sin_port);
}

bool samePeer(const sockaddr_in& a, const sockaddr_in& b) {
  return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

// Answers the sender of the datagram being delivered. It works during that
// datagram() call only. Afterwards write() refuses and says so once, so a
// sink that kept the pointer is caught here and not on the board.
class UdpReply final : public netdmd::ByteWriter {
 public:
  void arm(int fd, const sockaddr_in& peer) {
    fd_ = fd;
    peer_ = peer;
    armed_ = true;
  }
  void disarm() { armed_ = false; }
  void setName(const std::string& name) { name_ = name; }

  bool write(const std::uint8_t* data, std::size_t len) override {
    if (!armed_) {
      if (!complained_) {
        warn("%s: the reply writer was used after datagram() returned",
             name_.c_str());
        complained_ = true;
      }
      return false;
    }
    ssize_t n;
    do {
      n = ::sendto(fd_, data, len, MSG_NOSIGNAL,
                   reinterpret_cast<const sockaddr*>(&peer_), sizeof(peer_));
    } while (n < 0 && errno == EINTR);
    return n == static_cast<ssize_t>(len);
  }

 private:
  int fd_ = -1;
  sockaddr_in peer_{};
  std::string name_;
  bool armed_ = false;
  bool complained_ = false;
};

}  // namespace

struct EventLoop::Udp {
  int fd = -1;
  std::uint16_t port = 0;
  std::string name;
  netdmd::DatagramSink* sink = nullptr;
  std::uint64_t datagrams = 0;
  std::uint64_t bytes = 0;
  UdpReply reply;
  sockaddr_in peers[kPeersRemembered] = {};
  int peer_count = 0;
  int peer_next = 0;

  // True the first time a peer is seen (among the last few).
  bool isNew(const sockaddr_in& peer) {
    for (int i = 0; i < peer_count; ++i) {
      if (samePeer(peers[i], peer)) return false;
    }
    peers[peer_next] = peer;
    peer_next = (peer_next + 1) % kPeersRemembered;
    if (peer_count < kPeersRemembered) ++peer_count;
    return true;
  }
};

struct EventLoop::Tcp {
  int fd = -1;
  std::uint16_t port = 0;
  std::string name;
  netdmd::StreamSinkFactory* factory = nullptr;
  std::uint64_t connections = 0;
  std::uint64_t bytes = 0;
  std::uint64_t refused = 0;
  bool complained = false;         // an accept() error has been logged
  std::uint64_t paused_until = 0;  // Clock::upMs(): no accept() before this
};

// One TCP connection, and the ByteWriter its sink answers through.
//
// While it has a sink it is read and fed. From closed() on it is only wound
// up, by reap(): what the sink wrote is delivered, then our end of the stream
// is sent, then the peer's bytes are read and dropped until the peer ends the
// connection too. Closing a socket that still has bytes to read would make
// the kernel reset the connection, and a reset can cost the peer the replies
// it has not read yet.
struct EventLoop::Conn final : public netdmd::ByteWriter {
  int fd = -1;
  Tcp* from = nullptr;
  std::string peer;
  // Null while the factory decides and from the moment closed() is called.
  netdmd::StreamSink* sink = nullptr;
  // Reply bytes the kernel has not taken yet.
  std::vector<std::uint8_t> out;
  std::size_t out_pos = 0;
  // A send failed. Nothing more can be written. What the peer sent before
  // that can still be read, so a sink keeps being fed until the read ends.
  bool write_failed = false;
  bool peer_done = false;  // the peer's end of the stream has been read
  bool dead = false;       // reading failed: nothing is left to wait for
  bool shut = false;       // our end of the stream has been sent
  std::uint64_t linger_until = 0;  // Clock::upMs(): close by then regardless

  std::size_t queued() const { return out.size() - out_pos; }

  // All or nothing: the bytes are sent or queued whole, or refused whole.
  bool write(const std::uint8_t* data, std::size_t len) override {
    if (fd < 0 || write_failed || shut) return false;
    if (len == 0) return true;
    if (len > kMaxQueued - queued()) return false;
    std::size_t sent = 0;
    if (queued() == 0) {
      while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
          sent += static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
          continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
          break;
        } else {
          failWrites();
          return false;
        }
      }
    }
    if (sent < len) {
      if (out_pos > 0) {
        out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(out_pos));
        out_pos = 0;
      }
      out.insert(out.end(), data + sent, data + len);
    }
    return true;
  }

  void failWrites() {
    write_failed = true;
    out.clear();
    out_pos = 0;
  }

  void flush() {
    while (fd >= 0 && !write_failed && queued() > 0) {
      const ssize_t n =
          ::send(fd, out.data() + out_pos, queued(), MSG_NOSIGNAL);
      if (n > 0) {
        out_pos += static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        break;
      } else {
        failWrites();
      }
    }
    if (queued() == 0) {
      out.clear();
      out_pos = 0;
    }
  }
};

struct EventLoop::Slot {
  enum Kind { kUdp, kTcp, kConn } kind;
  void* what;
};

EventLoop::EventLoop(const Clock& clock, const std::string& bind_address)
    : clock_(clock), bind_address_(bind_address), buffer_(kReadChunk) {}

EventLoop::~EventLoop() { shutdown(); }

bool EventLoop::bindTo(int fd, std::uint16_t port, const char* what,
                       const char* name) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  if (::inet_pton(AF_INET, bind_address_.c_str(), &addr.sin_addr) != 1) {
    error_ = "'" + bind_address_ + "' is not an IPv4 address";
    return false;
  }
  if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    error_ = std::string(what) + " " + bind_address_ + ":" +
             std::to_string(port) + " (" + name + "): " + std::strerror(errno);
    return false;
  }
  return true;
}

std::uint16_t EventLoop::listenUdp(std::uint16_t port,
                                   netdmd::DatagramSink& sink,
                                   const char* name) {
  const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    error_ = std::string("socket: ") + std::strerror(errno);
    return 0;
  }
  // No SO_REUSEADDR: on Linux a second UDP socket could then bind the same
  // port and take the datagrams without either side noticing.
  const int size = kUdpReceiveBuffer;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
  if (!bindTo(fd, port, "udp", name)) {
    ::close(fd);
    return 0;
  }
  auto u = std::make_unique<Udp>();
  u->fd = fd;
  u->port = boundPort(fd);
  u->name = name;
  u->sink = &sink;
  u->reply.setName(u->name);
  udp_.push_back(std::move(u));
  return udp_.back()->port;
}

std::uint16_t EventLoop::listenTcp(std::uint16_t port,
                                   netdmd::StreamSinkFactory& factory,
                                   const char* name) {
  const int fd =
      ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    error_ = std::string("socket: ") + std::strerror(errno);
    return 0;
  }
  // So a restart can bind while old connections are still in TIME_WAIT. It
  // does not let two programs listen on the port at once.
  const int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  if (!bindTo(fd, port, "tcp", name)) {
    ::close(fd);
    return 0;
  }
  if (::listen(fd, 16) != 0) {
    error_ = std::string("listen (") + name + "): " + std::strerror(errno);
    ::close(fd);
    return 0;
  }
  auto t = std::make_unique<Tcp>();
  t->fd = fd;
  t->port = boundPort(fd);
  t->name = name;
  t->factory = &factory;
  tcp_.push_back(std::move(t));
  return tcp_.back()->port;
}

void EventLoop::poll(int timeout_ms) {
  std::vector<pollfd> fds;
  std::vector<Slot> slots;
  const auto watch = [&](int fd, short events, Slot::Kind kind, void* what) {
    if (fd < 0) return;
    fds.push_back(pollfd{fd, events, 0});
    slots.push_back(Slot{kind, what});
  };
  const std::uint64_t up = clock_.upMs();
  for (auto& u : udp_) watch(u->fd, POLLIN, Slot::kUdp, u.get());
  for (auto& t : tcp_) {
    if (up >= t->paused_until) watch(t->fd, POLLIN, Slot::kTcp, t.get());
  }
  for (auto& c : conns_) {
    short events = 0;
    // With a sink: to feed it. Without: to drop what comes and to see the
    // peer's end of the stream.
    if (c->sink != nullptr || !c->peer_done) events |= POLLIN;
    if (c->queued() > 0) events |= POLLOUT;
    watch(c->fd, events, Slot::kConn, c.get());
  }

  const int ready = ::poll(fds.data(), fds.size(), timeout_ms);
  if (ready < 0) {
    if (errno != EINTR) fail("poll: %s", std::strerror(errno));
  } else if (ready > 0) {
    // Connections accepted in this round are appended to conns_ and are not
    // in fds: they are served from the next round on.
    for (std::size_t i = 0; i < fds.size(); ++i) {
      if (fds[i].revents == 0) continue;
      switch (slots[i].kind) {
        case Slot::kUdp:
          receive(*static_cast<Udp*>(slots[i].what));
          break;
        case Slot::kTcp:
          acceptFrom(*static_cast<Tcp*>(slots[i].what));
          break;
        case Slot::kConn:
          serve(*static_cast<Conn*>(slots[i].what), fds[i].revents);
          break;
      }
    }
  }
  reap();
}

void EventLoop::receive(Udp& u) {
  for (int i = 0; i < kDatagramsPerRound; ++i) {
    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    const ssize_t n = ::recvfrom(u.fd, buffer_.data(), buffer_.size(), 0,
                                 reinterpret_cast<sockaddr*>(&peer), &len);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        warn("%s: recvfrom: %s", u.name.c_str(), std::strerror(errno));
      }
      return;
    }
    // n == 0 is a real, empty datagram and is delivered like any other.
    ++u.datagrams;
    u.bytes += static_cast<std::uint64_t>(n);
    if (u.isNew(peer)) {
      info("%s: datagrams from %s", u.name.c_str(), addressOf(peer).c_str());
    }
    u.reply.arm(u.fd, peer);
    u.sink->datagram(buffer_.data(), static_cast<std::size_t>(n), &u.reply,
                     clock_.nowMs());
    u.reply.disarm();
  }
}

void EventLoop::acceptFrom(Tcp& t) {
  for (int i = 0; i < kAcceptsPerRound; ++i) {
    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    const int fd = ::accept4(t.fd, reinterpret_cast<sockaddr*>(&peer), &len,
                             SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) {
      if (errno == EINTR || errno == ECONNABORTED) continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        // Out of file descriptors or memory. The connection stays in the
        // backlog and the listener stays readable: look away for a while
        // instead of spinning, and say so once.
        if (!t.complained) {
          warn("%s: accept: %s", t.name.c_str(), std::strerror(errno));
          t.complained = true;
        }
        t.paused_until = clock_.upMs() + kAcceptPauseMs;
      }
      return;
    }
    // Replies are small and part of handshakes: send them at once.
    const int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    auto owned = std::make_unique<Conn>();
    Conn* c = owned.get();
    c->fd = fd;
    c->from = &t;
    c->peer = addressOf(peer);
    conns_.push_back(std::move(owned));

    // The connection is complete before the factory sees it: accept() may
    // already write a greeting.
    netdmd::StreamSink* sink = t.factory->accept(*c, clock_.nowMs());
    if (sink == nullptr) {
      ++t.refused;
      c->linger_until = clock_.upMs() + kLingerMs;
      info("%s: %s refused by the sink", t.name.c_str(), c->peer.c_str());
    } else {
      c->sink = sink;
      ++t.connections;
      info("%s: %s connected", t.name.c_str(), c->peer.c_str());
    }
  }
}

void EventLoop::serve(Conn& c, short revents) {
  if (c.fd < 0) return;
  if ((revents & POLLOUT) != 0) c.flush();
  if ((revents & (POLLIN | POLLHUP | POLLERR)) == 0) return;
  if (c.sink != nullptr) {
    readFrom(c);
  } else {
    discard(c);
  }
}

// A connection without a sink: what the peer still sends is read and dropped.
void EventLoop::discard(Conn& c) {
  ssize_t n;
  do {
    n = ::recv(c.fd, buffer_.data(), buffer_.size(), 0);
  } while (n < 0 && errno == EINTR);
  if (n == 0) {
    c.peer_done = true;
  } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    c.dead = true;
  }
}

void EventLoop::readFrom(Conn& c) {
  ssize_t n;
  do {
    n = ::recv(c.fd, buffer_.data(), buffer_.size(), 0);
  } while (n < 0 && errno == EINTR);
  if (n > 0) {
    c.from->bytes += static_cast<std::uint64_t>(n);
    if (!c.sink->feed(buffer_.data(), static_cast<std::size_t>(n),
                      clock_.nowMs())) {
      finish(c, "closed by the sink");
    }
  } else if (n == 0) {
    c.peer_done = true;
    finish(c, "closed by the peer");
  } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
    const int err = errno;
    c.dead = true;
    finish(c, std::strerror(err));
  }
}

// The one place closed() is called from. The socket itself is closed by
// reap().
void EventLoop::finish(Conn& c, const char* why) {
  if (c.sink == nullptr) return;
  netdmd::StreamSink* sink = c.sink;
  c.sink = nullptr;  // before the call, so nothing can reach closed() twice
  sink->closed(clock_.nowMs());
  c.linger_until = clock_.upMs() + kLingerMs;
  info("%s: %s %s", c.from->name.c_str(), c.peer.c_str(), why);
}

// Winds up the connections that have no sink any more, a step a round, and
// closes those that are done. See Conn.
void EventLoop::reap() {
  const std::uint64_t up = clock_.upMs();
  for (auto& c : conns_) {
    if (c->fd < 0 || c->sink != nullptr) continue;
    bool done = c->dead || c->write_failed || up >= c->linger_until;
    if (!done && c->queued() == 0) {
      if (!c->shut) {
        ::shutdown(c->fd, SHUT_WR);  // everything is delivered: end our side
        c->shut = true;
      }
      done = c->peer_done;
    }
    if (done) {
      ::close(c->fd);
      c->fd = -1;
    }
  }
  conns_.erase(std::remove_if(conns_.begin(), conns_.end(),
                              [](const std::unique_ptr<Conn>& c) {
                                return c->fd < 0;
                              }),
               conns_.end());
}

void EventLoop::shutdown() {
  for (auto& c : conns_) {
    if (c->fd < 0) continue;
    finish(*c, "closed, the simulator is stopping");
    c->flush();
    ::close(c->fd);
    c->fd = -1;
  }
  conns_.clear();
  for (auto& u : udp_) {
    if (u->fd >= 0) ::close(u->fd);
    u->fd = -1;
  }
  for (auto& t : tcp_) {
    if (t->fd >= 0) ::close(t->fd);
    t->fd = -1;
  }
}

std::vector<EventLoop::ListenerInfo> EventLoop::listeners() const {
  std::vector<ListenerInfo> all;
  for (const auto& u : udp_) {
    ListenerInfo li;
    li.name = u->name;
    li.tcp = false;
    li.port = u->port;
    li.count = u->datagrams;
    li.bytes = u->bytes;
    all.push_back(li);
  }
  for (const auto& t : tcp_) {
    ListenerInfo li;
    li.name = t->name;
    li.tcp = true;
    li.port = t->port;
    li.count = t->connections;
    li.bytes = t->bytes;
    li.refused = t->refused;
    all.push_back(li);
  }
  return all;
}

std::size_t EventLoop::openConnections() const {
  std::size_t n = 0;
  for (const auto& c : conns_) {
    if (c->sink != nullptr) ++n;
  }
  return n;
}

std::size_t EventLoop::sockets() const { return conns_.size(); }

}  // namespace sim
