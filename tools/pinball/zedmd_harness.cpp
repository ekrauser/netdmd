// Host harness for the ZeDMD sink: wraps netdmd::zedmd::Device in real
// sockets so unmodified pinball software can connect to it, and records every
// frame the sink hands over. Linux only. Built and driven by run.sh; see
// docs/pinball.md, "Proof against the real client".
//
// It is the same glue the platform has to write for the board: accept
// connections, pass bytes to feed(), send what the sink writes, close when
// feed() returns false, call poll().
//
//   zedmd_harness [--bind ADDR] [--http-port N] [--port N]
//                 [--transport tcp|udp] [--sessions N] [--udp-delay MS]
//                 [--record FILE] [--slow MS] [--split-http] [--quiet]
//
// --record FILE  append every submitted frame: 4 bytes time in ms (little
//                endian) since start, then 12288 bytes RGB888.
// --slow MS      read at most 1460 bytes from a stream connection per MS
//                milliseconds, with a small TCP receive buffer as on the
//                board: a display that is slower than its host, so the host
//                is held back instead of the kernel hiding the difference.
// --split-http   a fault on purpose: send the headers of an HTTP response,
//                wait 100 ms, then send the body. Shows what the host does
//                with a platform that breaks the one-piece rule.
// Events go to stdout, one per line. On SIGTERM or SIGINT it prints the
// sink's counters as "stat name=value" lines and exits.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "netdmd/sink_zedmd.h"

namespace {

volatile sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }

bool g_quiet = false;
std::uint32_t g_start_ms = 0;

std::uint32_t monotonicMs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint32_t>(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000);
}

std::uint32_t sinceStart() { return monotonicMs() - g_start_ms; }

void event(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void event(const char* fmt, ...) {
  if (g_quiet) return;
  std::printf("%8u ", sinceStart());
  va_list ap;
  va_start(ap, fmt);
  std::vprintf(fmt, ap);
  va_end(ap);
  std::printf("\n");
  std::fflush(stdout);
}

// Receives the frames. Stands in for the compositor.
class Recorder final : public netdmd::FrameTarget {
 public:
  bool open(const char* path) {
    file_ = std::fopen(path, "wb");
    return file_ != nullptr;
  }
  void close() {
    if (file_ != nullptr) std::fclose(file_);
    file_ = nullptr;
  }
  void submit(netdmd::Source src, const netdmd::Frame& frame,
              std::uint32_t) override {
    ++submits_;
    if (src != netdmd::Source::Pinball) {
      event("ERROR frame submitted as source %d, not Pinball",
            static_cast<int>(src));
    }
    if (file_ != nullptr) {
      const std::uint32_t t = sinceStart();
      const std::uint8_t head[4] = {
          static_cast<std::uint8_t>(t), static_cast<std::uint8_t>(t >> 8),
          static_cast<std::uint8_t>(t >> 16), static_cast<std::uint8_t>(t >> 24)};
      std::fwrite(head, 1, sizeof(head), file_);
      std::fwrite(frame.rgb, 1, sizeof(frame.rgb), file_);
      std::fflush(file_);
    }
    if (submits_ == 1 || submits_ % 100 == 0) event("frame %u", submits_);
  }
  void release(netdmd::Source, std::uint32_t) override {
    event("release (display given back after %u frames)", submits_);
  }

 private:
  std::FILE* file_ = nullptr;
  unsigned submits_ = 0;
};

// The answer path the sink gets for one TCP connection.
class SocketWriter final : public netdmd::ByteWriter {
 public:
  SocketWriter(int fd, bool split) : fd_(fd), split_(split) {}
  // One send() call for one write(): what the sink writes in one piece goes
  // out in one piece.
  bool write(const std::uint8_t* data, std::size_t len) override {
    if (split_) return writeSplit(data, len);
    const ssize_t n = ::send(fd_, data, len, MSG_NOSIGNAL);
    return n == static_cast<ssize_t>(len);
  }

 private:
  // --split-http: headers and body as two segments, 100 ms apart.
  bool writeSplit(const std::uint8_t* data, std::size_t len) {
    static const char kEnd[] = "\r\n\r\n";
    std::size_t head = len;
    for (std::size_t i = 0; i + 4 <= len; ++i) {
      if (std::memcmp(data + i, kEnd, 4) == 0) {
        head = i + 4;
        break;
      }
    }
    if (::send(fd_, data, head, MSG_NOSIGNAL) != static_cast<ssize_t>(head)) {
      return false;
    }
    if (head == len) return true;
    ::usleep(100 * 1000);
    return ::send(fd_, data + head, len - head, MSG_NOSIGNAL) ==
           static_cast<ssize_t>(len - head);
  }

  int fd_;
  bool split_;
};

struct Conn {
  int fd = -1;
  bool http = false;
  bool draining = false;          // the sink asked to close; waiting for EOF
  std::uint32_t drain_since = 0;
  std::uint32_t last_read = 0;    // --slow: when this connection was last read
  SocketWriter* writer = nullptr;
  netdmd::StreamSink* sink = nullptr;
};

// rcvbuf > 0 sets the receive buffer accepted connections inherit.
int listenTcp(const char* addr, int port, int rcvbuf = 0) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  if (rcvbuf > 0) {
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
  }
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(static_cast<std::uint16_t>(port));
  ::inet_pton(AF_INET, addr, &sa.sin_addr);
  if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 ||
      ::listen(fd, 16) != 0) {
    std::fprintf(stderr, "cannot listen on TCP %s:%d: %s\n", addr, port,
                 std::strerror(errno));
    ::close(fd);
    return -1;
  }
  return fd;
}

int bindUdp(const char* addr, int port) {
  const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -1;
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  int rcvbuf = 1 << 20;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(static_cast<std::uint16_t>(port));
  ::inet_pton(AF_INET, addr, &sa.sin_addr);
  if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
    std::fprintf(stderr, "cannot bind UDP %s:%d: %s\n", addr, port,
                 std::strerror(errno));
    ::close(fd);
    return -1;
  }
  return fd;
}

void printStats(const netdmd::zedmd::Stats& s) {
  std::printf("stat http_requests=%u\n", s.http_requests);
  std::printf("stat handshakes=%u\n", s.handshakes);
  std::printf("stat connections=%u\n", s.connections);
  std::printf("stat refused=%u\n", s.refused);
  std::printf("stat replaced=%u\n", s.replaced);
  std::printf("stat frames=%u\n", s.frames);
  std::printf("stat clears=%u\n", s.clears);
  std::printf("stat refreshes=%u\n", s.refreshes);
  std::printf("stat hidden=%u\n", s.hidden);
  std::printf("stat zone_chunks=%u\n", s.zone_chunks);
  std::printf("stat zones=%u\n", s.zones);
  std::printf("stat compressed_chunks=%u\n", s.compressed_chunks);
  std::printf("stat keepalives=%u\n", s.keepalives);
  std::printf("stat other_commands=%u\n", s.other_commands);
  std::printf("stat bad_chunks=%u\n", s.bad_chunks);
  std::printf("stat oversize=%u\n", s.oversize);
  std::printf("stat resyncs=%u\n", s.resyncs);
  std::printf("stat ignored_datagrams=%u\n", s.ignored_datagrams);
  std::printf("stat releases=%u\n", s.releases);
  std::fflush(stdout);
}

Recorder g_recorder;
// A Device holds frames: static, as on the board.
alignas(netdmd::zedmd::Device) unsigned char g_device_storage[sizeof(netdmd::zedmd::Device)];

}  // namespace

int main(int argc, char** argv) {
  const char* bind_addr = "127.0.0.1";
  int http_port = netdmd::zedmd::kHttpPort;
  const char* record = nullptr;
  int slow_ms = 0;
  bool split_http = false;
  netdmd::zedmd::Settings settings;

  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = (i + 1 < argc) ? argv[i + 1] : nullptr;
    if (a == "--quiet") {
      g_quiet = true;
    } else if (a == "--split-http") {
      split_http = true;
    } else if (v == nullptr) {
      std::fprintf(stderr, "missing value for %s\n", a.c_str());
      return 2;
    } else if (a == "--bind") {
      bind_addr = v, ++i;
    } else if (a == "--http-port") {
      http_port = std::atoi(v), ++i;
    } else if (a == "--port") {
      settings.stream_port = static_cast<std::uint16_t>(std::atoi(v)), ++i;
    } else if (a == "--transport") {
      settings.transport = std::strcmp(v, "udp") == 0
                               ? netdmd::zedmd::Transport::Udp
                               : netdmd::zedmd::Transport::Tcp;
      ++i;
    } else if (a == "--sessions") {
      settings.sessions = std::atoi(v), ++i;
    } else if (a == "--udp-delay") {
      settings.udp_delay_ms = static_cast<std::uint8_t>(std::atoi(v)), ++i;
    } else if (a == "--record") {
      record = v, ++i;
    } else if (a == "--slow") {
      slow_ms = std::atoi(v), ++i;
    } else {
      std::fprintf(stderr, "unknown option %s\n", a.c_str());
      return 2;
    }
  }

  struct sigaction sa {};
  sa.sa_handler = onSignal;
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);

  g_start_ms = monotonicMs();
  if (record != nullptr && !g_recorder.open(record)) {
    std::fprintf(stderr, "cannot write %s\n", record);
    return 2;
  }

  netdmd::zedmd::Device& device =
      *new (g_device_storage) netdmd::zedmd::Device(g_recorder, settings);
  const bool tcp = settings.transport == netdmd::zedmd::Transport::Tcp;

  const int http_fd = listenTcp(bind_addr, http_port);
  const int stream_fd =
      tcp ? listenTcp(bind_addr, settings.stream_port, slow_ms > 0 ? 4096 : 0)
          : -1;
  const int udp_fd = tcp ? -1 : bindUdp(bind_addr, settings.stream_port);
  if (http_fd < 0 || (tcp && stream_fd < 0) || (!tcp && udp_fd < 0)) return 1;

  event("listening on %s: http %d, %s %u, sizeof(Device)=%zu", bind_addr,
        http_port, tcp ? "tcp" : "udp",
        static_cast<unsigned>(settings.stream_port),
        sizeof(netdmd::zedmd::Device));

  std::vector<Conn> conns;
  static std::uint8_t buf[65536];

  while (!g_stop) {
    std::vector<pollfd> fds;
    fds.push_back({http_fd, POLLIN, 0});
    fds.push_back({tcp ? stream_fd : udp_fd, POLLIN, 0});
    for (const Conn& c : conns) fds.push_back({c.fd, POLLIN, 0});
    ::poll(fds.data(), fds.size(), 5);
    const std::uint32_t now = monotonicMs();

    // Data and closes on the connections that were polled. Connections
    // accepted further down are polled from the next round on.
    for (std::size_t i = 0; i < conns.size();) {
      Conn& c = conns[i];
      const short revents = fds[2 + i].revents;
      bool gone = false;
      const bool throttled = slow_ms > 0 && !c.http && !c.draining &&
                             now - c.last_read < static_cast<std::uint32_t>(slow_ms);
      if (!throttled && (revents & (POLLIN | POLLHUP | POLLERR))) {
        const std::size_t want = (slow_ms > 0 && !c.http) ? 1460 : sizeof(buf);
        const ssize_t n = ::recv(c.fd, buf, want, MSG_DONTWAIT);
        c.last_read = now;
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
          gone = true;
        } else if (n > 0 && !c.draining) {
          if (!c.sink->feed(buf, static_cast<std::size_t>(n), now)) {
            // The sink is done with this peer. Send what it wrote, then end
            // our side and wait for the peer to close: closing with unread
            // data would reset the connection and could lose the response.
            if (!c.http) event("stream connection closed by the sink");
            c.sink->closed(now);
            c.sink = nullptr;
            ::shutdown(c.fd, SHUT_WR);
            c.draining = true;
            c.drain_since = now;
          }
        }
      }
      if (c.draining && now - c.drain_since > 1000) gone = true;
      if (gone) {
        if (c.sink != nullptr) {
          if (!c.http) event("stream connection closed");
          c.sink->closed(now);
        }
        ::close(c.fd);
        delete c.writer;
        conns.erase(conns.begin() + static_cast<std::ptrdiff_t>(i));
        fds.erase(fds.begin() + static_cast<std::ptrdiff_t>(2 + i));
        continue;
      }
      ++i;
    }

    // New connections.
    for (int which = 0; which < 2; ++which) {
      if (!(fds[which].revents & POLLIN)) continue;
      if (which == 1 && !tcp) continue;
      const int cfd = ::accept(fds[which].fd, nullptr, nullptr);
      if (cfd < 0) continue;
      int one = 1;
      ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
      Conn c;
      c.fd = cfd;
      c.http = (which == 0);
      c.writer = new SocketWriter(cfd, c.http && split_http);
      c.sink = c.http ? device.http().accept(*c.writer, now)
                      : device.stream().accept(*c.writer, now);
      if (c.sink == nullptr) {
        event("%s connection refused by the sink", c.http ? "http" : "stream");
        delete c.writer;
        ::close(cfd);
        continue;
      }
      if (!c.http) event("stream connection accepted");
      conns.push_back(c);
    }

    // Datagrams.
    if (!tcp && (fds[1].revents & POLLIN)) {
      for (;;) {
        const ssize_t n = ::recv(udp_fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n <= 0) break;
        device.datagrams().datagram(buf, static_cast<std::size_t>(n), nullptr,
                                    now);
      }
    }

    device.poll(now);
  }

  event("stopping");
  printStats(device.stats());
  g_recorder.close();
  return 0;
}
