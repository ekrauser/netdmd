// Checks that EventLoop keeps the contract of netdmd/io.h. The sinks here are
// mocks that record what the loop does to them; the peers are ordinary
// sockets in this same thread, driven a step at a time between loop.poll()
// calls.
#include "selftest.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "clock.h"
#include "event_loop.h"
#include "log.h"
#include "netdmd/io.h"

namespace sim {

namespace {

using Bytes = std::vector<std::uint8_t>;

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* what, int line) {
  ++g_checks;
  if (ok) return;
  ++g_failed;
  std::fprintf(stderr, "selftest: FAILED, selftest.cpp:%d: %s\n", line, what);
}
#define CHECK(cond) check((cond), #cond, __LINE__)

// Log lines of the loop under test are collected instead of printed.
std::vector<std::string> g_lines;

void collect(void*, const char* line) { g_lines.emplace_back(line); }

bool logged(const char* needle) {
  for (const std::string& line : g_lines) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

// A byte that depends on its position, so misplaced data is noticed.
std::uint8_t patternAt(std::size_t k) {
  return static_cast<std::uint8_t>(k * 7 + (k >> 8) * 13 + (k >> 16));
}

Bytes pattern(std::size_t len, std::size_t from = 0) {
  Bytes b(len);
  for (std::size_t i = 0; i < len; ++i) b[i] = patternAt(from + i);
  return b;
}

std::string text(const Bytes& b) { return std::string(b.begin(), b.end()); }

bool writeText(netdmd::ByteWriter& w, const std::string& s) {
  return w.write(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

// ------------------------------------------------------------------ mocks

struct Datagrams final : netdmd::DatagramSink {
  std::vector<Bytes> got;
  std::vector<std::uint32_t> times;
  bool always_had_reply = true;
  bool answer = false;  // answer each datagram with "got <length>"
  bool answers_taken = true;
  netdmd::ByteWriter* kept = nullptr;

  void datagram(const std::uint8_t* data, std::size_t len,
                netdmd::ByteWriter* reply, std::uint32_t now_ms) override {
    got.emplace_back(data, data + len);
    times.push_back(now_ms);
    if (reply == nullptr) always_had_reply = false;
    kept = reply;
    if (answer && reply != nullptr) {
      answers_taken =
          writeText(*reply, "got " + std::to_string(len)) && answers_taken;
    }
  }
};

struct Stream final : netdmd::StreamSink {
  netdmd::ByteWriter* peer = nullptr;
  Bytes got;
  int feeds = 0;
  int closed_calls = 0;
  int feeds_after_close = 0;

  // Behaviour, set by the test.
  bool echo = false;                // answer every feed() with its bytes
  std::size_t stop_at = SIZE_MAX;   // feed() returns false at this many bytes
  std::string farewell;             // written just before that false
  bool flood = false;               // first feed(): write until refused
  std::size_t flooded = 0;          // bytes the writer took in the flood
  bool flood_refused = false;

  bool feed(const std::uint8_t* data, std::size_t len,
            std::uint32_t /*now_ms*/) override {
    if (closed_calls > 0) ++feeds_after_close;
    ++feeds;
    got.insert(got.end(), data, data + len);
    if (echo) peer->write(data, len);
    if (flood && feeds == 1) {
      for (int i = 0; i < 4096 && !flood_refused; ++i) {
        const Bytes block = pattern(64 * 1024, flooded);
        if (peer->write(block.data(), block.size())) {
          flooded += block.size();
        } else {
          flood_refused = true;
        }
      }
    }
    if (got.size() >= stop_at) {
      if (!farewell.empty()) writeText(*peer, farewell);
      return false;
    }
    return true;
  }

  void closed(std::uint32_t /*now_ms*/) override { ++closed_calls; }
};

struct Factory final : netdmd::StreamSinkFactory {
  std::vector<std::unique_ptr<Stream>> made;
  int asked = 0;
  bool refuse = false;
  std::string greeting;                  // written inside accept()
  std::function<void(Stream&)> prepare;  // sets up each new sink

  netdmd::StreamSink* accept(netdmd::ByteWriter& peer,
                             std::uint32_t /*now_ms*/) override {
    ++asked;
    if (!greeting.empty()) writeText(peer, greeting);
    if (refuse) return nullptr;
    made.push_back(std::make_unique<Stream>());
    made.back()->peer = &peer;
    if (prepare) prepare(*made.back());
    return made.back().get();
  }
};

// ---------------------------------------------------------------- clients

sockaddr_in loopback(std::uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return a;
}

int udpClient(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  const sockaddr_in a = loopback(port);
  // Connected: it then takes answers from that address and port only.
  if (fd < 0 ||
      ::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) {
    return -1;
  }
  return fd;
}

int tcpClient(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  const sockaddr_in a = loopback(port);
  // Completes against the listen backlog, before the loop has accepted.
  if (fd < 0 ||
      ::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) {
    return -1;
  }
  return fd;
}

using Deadline = std::chrono::steady_clock::time_point;

Deadline in(int ms) {
  return std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
}

bool past(Deadline d) { return std::chrono::steady_clock::now() > d; }

// Turns the loop until done() or the time is up.
bool pump(EventLoop& loop, const std::function<bool()>& done,
          int timeout_ms = 3000) {
  const Deadline until = in(timeout_ms);
  while (!done()) {
    if (past(until)) return false;
    loop.poll(2);
  }
  return true;
}

void turn(EventLoop& loop, int rounds = 20) {
  for (int i = 0; i < rounds; ++i) loop.poll(1);
}

// Sends everything without ever blocking this thread, which is also the one
// that has to read it at the other end.
bool sendAll(EventLoop& loop, int fd, const std::uint8_t* data,
             std::size_t len) {
  const Deadline until = in(5000);
  std::size_t sent = 0;
  while (sent < len) {
    const ssize_t n =
        ::send(fd, data + sent, len - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n > 0) {
      sent += static_cast<std::size_t>(n);
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      return false;
    }
    loop.poll(n > 0 ? 0 : 2);
    if (past(until)) return false;
  }
  return true;
}

bool sendText(EventLoop& loop, int fd, const std::string& s) {
  return sendAll(loop, fd, reinterpret_cast<const std::uint8_t*>(s.data()),
                 s.size());
}

struct Read {
  Bytes data;
  bool eof = false;    // the connection ended
  bool reset = false;  // and it ended with a reset, not in order
};

// Reads from a TCP client while turning the loop, until `want` bytes came,
// the connection ended, or the time is up.
Read readClient(EventLoop& loop, int fd, std::size_t want,
                int timeout_ms = 3000) {
  Read r;
  const Deadline until = in(timeout_ms);
  Bytes buf(64 * 1024);
  while (r.data.size() < want && !past(until)) {
    loop.poll(1);
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), MSG_DONTWAIT);
    if (n > 0) {
      r.data.insert(r.data.end(), buf.begin(), buf.begin() + n);
    } else if (n == 0) {
      r.eof = true;
      break;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      r.eof = true;
      r.reset = true;
      break;
    }
  }
  return r;
}

Read readToEnd(EventLoop& loop, int fd) {
  return readClient(loop, fd, SIZE_MAX);
}

// One datagram, or nothing within the time.
bool readDatagram(EventLoop& loop, int fd, Bytes* out, int timeout_ms = 3000) {
  const Deadline until = in(timeout_ms);
  Bytes buf(64 * 1024);
  while (!past(until)) {
    loop.poll(1);
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), MSG_DONTWAIT);
    if (n >= 0) {
      out->assign(buf.begin(), buf.begin() + n);
      return true;
    }
  }
  return false;
}

// ------------------------------------------------------------------ tests

// Datagrams arrive whole, one call each, in order, with a working reply.
void testDatagrams() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Datagrams sink;
  const std::uint16_t port = loop.listenUdp(0, sink, "selftest-udp");
  CHECK(port != 0);
  const int fd = udpClient(port);
  CHECK(fd >= 0);

  // The smallest, an empty one, a DDP-sized one, a frame, and the largest.
  const std::size_t sizes[] = {1, 0, 1450, 12288, 65507};
  std::vector<Bytes> sent;
  for (std::size_t size : sizes) {
    sent.push_back(pattern(size, size));
    const ssize_t n = ::send(fd, sent.back().data(), size, 0);
    CHECK(n == static_cast<ssize_t>(size));
  }
  CHECK(pump(loop, [&] { return sink.got.size() >= sent.size(); }));
  CHECK(sink.got == sent);
  CHECK(sink.always_had_reply);
  CHECK(!sink.times.empty() &&
        static_cast<std::uint32_t>(clock.nowMs() - sink.times.back()) < 3000);

  // An answer reaches the sender, from the port the sender sent to.
  sink.answer = true;
  CHECK(::send(fd, "ping", 4, 0) == 4);
  Bytes answer;
  CHECK(readDatagram(loop, fd, &answer));
  CHECK(text(answer) == "got 4");
  CHECK(sink.answers_taken);

  // The reply writer is for the duration of datagram(). Later it refuses.
  const std::uint8_t late = 'x';
  CHECK(sink.kept != nullptr && !sink.kept->write(&late, 1));
  CHECK(logged("after datagram() returned"));
  Bytes nothing;
  CHECK(!readDatagram(loop, fd, &nothing, 50));

  // A UDP port that is taken is reported, not shared.
  Datagrams second;
  CHECK(loop.listenUdp(port, second, "selftest-udp-2") == 0);
  CHECK(!loop.lastError().empty());

  ::close(fd);
}

// TCP bytes arrive in order whatever the pieces; closed() once on peer close.
void testStreamInOrder() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.greeting = "hello\n";
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  CHECK(port != 0);
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  CHECK(pump(loop, [&] { return factory.made.size() == 1; }));
  if (factory.made.size() != 1) return;
  Stream& s = *factory.made[0];
  CHECK(loop.openConnections() == 1);

  // What accept() wrote arrives: the writer works before the first feed().
  CHECK(text(readClient(loop, fd, 6).data) == "hello\n");

  // 300 KB, sent as 1 byte, 7 bytes, 4096 bytes and the rest.
  const Bytes data = pattern(300 * 1024);
  std::size_t pos = 0;
  for (std::size_t piece : {std::size_t{1}, std::size_t{7}, std::size_t{4096},
                            data.size() - 4104}) {
    CHECK(sendAll(loop, fd, data.data() + pos, piece));
    turn(loop, 2);
    pos += piece;
  }
  CHECK(pump(loop, [&] { return s.got.size() >= data.size(); }));
  CHECK(s.got == data);
  CHECK(s.feeds >= 4);
  CHECK(s.closed_calls == 0);

  ::close(fd);
  CHECK(pump(loop, [&] { return s.closed_calls > 0; }));
  turn(loop);
  CHECK(s.closed_calls == 1);
  CHECK(s.feeds_after_close == 0);
  CHECK(loop.openConnections() == 0);
  CHECK(logged("closed by the peer"));
}

// A peer that resets the connection instead of closing it: closed() once.
void testPeerResets() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  CHECK(sendText(loop, fd, "abc"));
  CHECK(pump(loop, [&] {
    return factory.made.size() == 1 && factory.made[0]->got.size() == 3;
  }));
  if (factory.made.size() != 1) return;
  Stream& s = *factory.made[0];

  // Linger of zero seconds: close() sends a reset, not an orderly end.
  const linger now{1, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
  ::close(fd);
  CHECK(pump(loop, [&] { return s.closed_calls > 0; }));
  turn(loop);
  CHECK(s.closed_calls == 1);
  CHECK(s.feeds_after_close == 0);
  CHECK(text(s.got) == "abc");
  CHECK(loop.openConnections() == 0);
  CHECK(logged("reset by peer"));  // it was the reset path, not an orderly end
}

// What a sink writes from feed() reaches the peer, in order.
void testReplies() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.prepare = [](Stream& s) { s.echo = true; };
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);

  const Bytes data = pattern(100 * 1000, 5);
  Bytes back;
  // Send and read in turns, so neither direction fills up.
  for (std::size_t pos = 0; pos < data.size(); pos += 10000) {
    CHECK(sendAll(loop, fd, data.data() + pos, 10000));
    const Read r = readClient(loop, fd, 10000);
    back.insert(back.end(), r.data.begin(), r.data.end());
  }
  CHECK(back == data);
  ::close(fd);
  turn(loop);
  CHECK(factory.made.size() == 1 && factory.made[0]->closed_calls == 1);
}

// A false return from feed() closes the connection; closed() once; what the
// sink wrote before returning still arrives.
void testSinkCloses() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.prepare = [](Stream& s) {
    s.stop_at = 10;
    s.farewell = "bye\n";
  };
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  CHECK(sendText(loop, fd, "0123456789"));

  const Read r = readToEnd(loop, fd);
  CHECK(r.eof && !r.reset);
  CHECK(text(r.data) == "bye\n");
  CHECK(factory.made.size() == 1);
  if (factory.made.size() != 1) return;
  Stream& s = *factory.made[0];
  CHECK(s.closed_calls == 1);
  CHECK(loop.openConnections() == 0);
  CHECK(logged("closed by the sink"));

  // The peer writing on does not bring the sink back.
  ::send(fd, "more", 4, MSG_DONTWAIT | MSG_NOSIGNAL);
  turn(loop);
  CHECK(s.closed_calls == 1);
  CHECK(s.feeds_after_close == 0);
  // The socket is kept until the peer has ended the connection too.
  CHECK(loop.sockets() == 1);
  ::close(fd);
  CHECK(pump(loop, [&] { return loop.sockets() == 0; }, 500));
}

// The same while the peer is still sending: bytes that arrive after the sink
// is gone are dropped, and the connection still ends in order. Closing it
// with bytes unread would reset it and could cost the peer the reply.
void testSinkClosesMidStream() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.prepare = [](Stream& s) {
    s.stop_at = 10;
    s.farewell = "bye\n";
  };
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  // Far more than one read takes, so some of it is unread when feed() says
  // false, and the rest arrives after.
  const Bytes data = pattern(400 * 1024);
  CHECK(sendAll(loop, fd, data.data(), data.size()));

  const Read r = readToEnd(loop, fd);
  CHECK(r.eof && !r.reset);
  CHECK(text(r.data) == "bye\n");
  CHECK(factory.made.size() == 1);
  if (factory.made.size() != 1) return;
  Stream& s = *factory.made[0];
  CHECK(s.closed_calls == 1);
  CHECK(s.feeds == 1);
  CHECK(s.feeds_after_close == 0);
  ::close(fd);
  CHECK(pump(loop, [&] { return loop.sockets() == 0; }, 500));
}

// A peer that never ends the connection does not hold a socket for ever.
void testLingerEnds() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.prepare = [](Stream& s) { s.stop_at = 1; };
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  CHECK(sendText(loop, fd, "x"));
  CHECK(pump(loop, [&] {
    return factory.made.size() == 1 && factory.made[0]->closed_calls == 1;
  }));
  turn(loop);
  CHECK(loop.sockets() == 1);  // waiting for the peer, which does nothing
  CHECK(pump(loop, [&] { return loop.sockets() == 0; }, 4000));
  ::close(fd);
}

// A factory that returns null: the connection is closed, there is no sink
// and so no closed(). What accept() wrote still arrives.
void testFactoryRefuses() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.refuse = true;
  factory.greeting = "busy\n";
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  // A client that speaks first: its bytes are there, unread, when the
  // connection is refused. It still gets the answer and an orderly end.
  const Bytes hello = pattern(1000);
  CHECK(::send(fd, hello.data(), hello.size(), MSG_NOSIGNAL) == 1000);
  const Read r = readToEnd(loop, fd);
  CHECK(r.eof && !r.reset);
  CHECK(text(r.data) == "busy\n");
  CHECK(factory.asked == 1);
  CHECK(factory.made.empty());
  CHECK(loop.openConnections() == 0);
  CHECK(logged("refused by the sink"));
  ::close(fd);
  CHECK(pump(loop, [&] { return loop.sockets() == 0; }, 500));

  // The listener goes on taking connections afterwards.
  factory.refuse = false;
  const int fd2 = tcpClient(port);
  CHECK(fd2 >= 0);
  CHECK(pump(loop, [&] { return factory.made.size() == 1; }));
  ::close(fd2);
  turn(loop);
}

// A peer that does not read: write() takes bytes until its queue is full,
// then returns false. Everything it took arrives, in order, and nothing else.
void testWriterFillsUp() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  factory.prepare = [](Stream& s) { s.flood = true; };
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  CHECK(sendText(loop, fd, "go"));
  CHECK(pump(loop, [&] {
    return factory.made.size() == 1 && factory.made[0]->feeds >= 1;
  }));
  if (factory.made.size() != 1) return;
  Stream& s = *factory.made[0];
  CHECK(s.flood_refused);
  CHECK(s.flooded > 0);

  const Read r = readClient(loop, fd, s.flooded, 20000);
  CHECK(r.data.size() == s.flooded);
  CHECK(r.data == pattern(r.data.size()));
  CHECK(!r.eof);
  // Nothing of the refused block follows.
  turn(loop);
  std::uint8_t extra;
  CHECK(::recv(fd, &extra, 1, MSG_DONTWAIT) < 0);
  CHECK(s.closed_calls == 0);
  ::close(fd);
  turn(loop);
  CHECK(s.closed_calls == 1);
}

// A peer that resets while its bytes are still unread here, and a sink that
// answers: the answer cannot be written, and the sink is still fed everything
// that arrived before the reset.
void testWriteFailureKeepsReading() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int fd = tcpClient(port);
  CHECK(fd >= 0);
  // Read 2 MB first: the kernel then lets far more than one read's worth
  // wait unread.
  const Bytes data = pattern(4 * 1024 * 1024);
  const std::size_t first = 2 * 1024 * 1024;
  CHECK(sendAll(loop, fd, data.data(), first));
  CHECK(pump(loop, [&] {
    return factory.made.size() == 1 && factory.made[0]->got.size() == first;
  }));
  if (factory.made.size() != 1) return;
  Stream& s = *factory.made[0];

  // Now without turning the loop: more bytes, then a reset.
  std::size_t more = 0;
  for (int i = 0; i < 200 && more < 1024 * 1024; ++i) {
    const ssize_t n = ::send(fd, data.data() + first + more, 1024 * 1024 - more,
                             MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n > 0) more += static_cast<std::size_t>(n);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const linger now{1, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
  ::close(fd);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));

  s.echo = true;  // from here every feed() tries to answer, and cannot
  CHECK(pump(loop, [&] { return s.closed_calls > 0; }));
  turn(loop);
  CHECK(s.closed_calls == 1);
  CHECK(s.feeds_after_close == 0);
  const std::size_t after = s.got.size() - first;
  // More than one read's worth arrived before the reset, and all of it was
  // fed although the first answer already failed.
  CHECK(after > 2 * 64 * 1024);
  CHECK(after <= more);
  CHECK(s.got == pattern(s.got.size()));
  CHECK(loop.sockets() == 0);
}

// shutdown() ends every connection: closed() once each, never again.
void testShutdown() {
  Clock clock;
  EventLoop loop(clock, "127.0.0.1");
  Factory factory;
  const std::uint16_t port = loop.listenTcp(0, factory, "selftest-tcp");
  const int a = tcpClient(port);
  const int b = tcpClient(port);
  CHECK(a >= 0 && b >= 0);
  CHECK(pump(loop, [&] { return factory.made.size() == 2; }));
  if (factory.made.size() != 2) return;
  CHECK(sendText(loop, a, "x"));
  CHECK(pump(loop, [&] { return factory.made[0]->got.size() == 1; }));

  loop.shutdown();
  CHECK(factory.made[0]->closed_calls == 1);
  CHECK(factory.made[1]->closed_calls == 1);
  CHECK(loop.openConnections() == 0);
  loop.shutdown();
  loop.poll(1);
  CHECK(factory.made[0]->closed_calls == 1);
  CHECK(factory.made[1]->closed_calls == 1);

  // Both peers see the end of the connection.
  std::uint8_t byte;
  timeval tv{2, 0};
  ::setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(b, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  CHECK(::recv(a, &byte, 1, 0) == 0);
  CHECK(::recv(b, &byte, 1, 0) == 0);
  ::close(a);
  ::close(b);
}

// now_ms is the clock's, and it wraps.
void testClockWraps() {
  Clock clock(0xFFFFFFFFu - 199);  // 200 ms before the wrap
  EventLoop loop(clock, "127.0.0.1");
  Datagrams sink;
  const std::uint16_t port = loop.listenUdp(0, sink, "selftest-udp");
  const int fd = udpClient(port);
  CHECK(fd >= 0);

  CHECK(::send(fd, "a", 1, 0) == 1);
  CHECK(pump(loop, [&] { return sink.got.size() == 1; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(260));
  CHECK(::send(fd, "b", 1, 0) == 1);
  CHECK(pump(loop, [&] { return sink.got.size() == 2; }));
  if (sink.times.size() == 2) {
    CHECK(sink.times[1] < 0x80000000u);  // after the wrap: a small number
    // Wrap-safe difference: the second came 260 ms or more after the first.
    const std::uint32_t apart = sink.times[1] - sink.times[0];
    CHECK(apart >= 260 && apart < 10000);
  }
  CHECK(clock.upMs() >= 260);  // the simulator's own count does not wrap
  ::close(fd);
}

}  // namespace

int selfTest() {
  setLineWriter(collect, nullptr);
  const int failures_before = failures();

  testDatagrams();
  testStreamInOrder();
  testPeerResets();
  testReplies();
  testSinkCloses();
  testSinkClosesMidStream();
  testLingerEnds();
  testFactoryRefuses();
  testWriterFillsUp();
  testWriteFailureKeepsReading();
  testShutdown();
  testClockWraps();

  setLineWriter(nullptr, nullptr);
  CHECK(failures() == failures_before);  // the loop reported no error
  if (g_failed != 0) {
    std::fprintf(stderr, "selftest: %d of %d checks FAILED\n", g_failed,
                 g_checks);
    for (const std::string& line : g_lines) {
      std::fprintf(stderr, "selftest:   log: %s\n", line.c_str());
    }
    return 1;
  }
  std::fprintf(stderr, "selftest: ok, %d checks\n", g_checks);
  return 0;
}

}  // namespace sim
