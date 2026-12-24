// Runs the Home Assistant module on real sockets, on this machine, against a
// simulated display. It is the test peer for tools/ha/check_*.py and the
// reference for the glue the board and the simulator have to provide:
//
//   TCP listen on the API port  -> EsphomeServer::accept / feed / closed
//   UDP 5353, group 224.0.0.251 -> MdnsResponder::datagram, replies to the group
//   main loop                   -> EsphomeServer::poll, MdnsResponder::poll
//
// Everything the simulated display is told to do is printed as "EVENT ..."
// on stdout. Lines on stdin change the display from the device side:
//   source idle|stream|pinball|none    frames N    ip A.B.C.D
//   brightness N    power 0|1    refuse 0|1    forget-key    quit
//
// --key-file FILE turns encryption on and keeps the key in FILE, which stands
// for the flash: it is there again after a restart.
//
// Host tool: heap and the standard library are fine here. Not built for the
// board.
#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "netdmd/frame.h"
#include "netdmd/ha/device.h"
#include "netdmd/ha/esphome/key_log.h"
#include "netdmd/ha/esphome/server.h"
#include "netdmd/ha/mdns.h"

using namespace netdmd;

namespace {

std::uint32_t nowMs() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint32_t>(static_cast<std::uint64_t>(ts.tv_sec) * 1000u +
                                    static_cast<std::uint64_t>(ts.tv_nsec) / 1000000u);
}

void event(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void event(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::fputs("EVENT ", stdout);
  std::vprintf(fmt, ap);
  std::fputc('\n', stdout);
  std::fflush(stdout);
  va_end(ap);
}

// The display, as far as Home Assistant can see it.
class SimDevice final : public ha::Device {
 public:
  ha::Status st;
  bool refuse_messages = false;
  bool messages = true;       // --no-messages: a firmware without a message renderer
  std::uint8_t screens = 3;   // --idle-screens N

  void status(ha::Status& out, std::uint32_t) override { out = st; }
  std::uint8_t idleScreenCount() const override { return screens; }
  const char* idleScreenName(std::uint8_t i) const override {
    static const char* const kNames[] = {"Clock", "Status", "Blank"};
    return i < screens ? kNames[i] : nullptr;
  }
  bool canShowMessages() const override { return messages; }
  void setPower(bool on) override {
    st.on = on;
    event("setPower %d", on ? 1 : 0);
  }
  void setBrightness(std::uint8_t level) override {
    st.brightness = level;
    event("setBrightness %u", level);
  }
  bool setIdleScreen(std::uint8_t index) override {
    if (index >= idleScreenCount()) return false;
    st.idle_screen = index;
    event("setIdleScreen %u %s", index, idleScreenName(index));
    return true;
  }
  bool showMessage(const ha::Message& m) override {
    std::string hex;
    static const char kHex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < m.len; ++i) {
      const unsigned char ch = static_cast<unsigned char>(m.text[i]);
      hex += kHex[ch >> 4];
      hex += kHex[ch & 15];
    }
    event("showMessage accepted=%d rgb=%u,%u,%u seconds=%u bytes=%zu hex=%s",
          refuse_messages ? 0 : 1, m.colour.r, m.colour.g, m.colour.b, m.seconds, m.len,
          hex.c_str());
    return !refuse_messages;
  }
  void restart() override { event("restart"); }
};

class SystemRandom final : public ha::Random {
 public:
  bool fill(std::uint8_t* out, std::size_t len) override {
    return getrandom(out, len, 0) == static_cast<ssize_t>(len);
  }
};

// A flash sector in a file, so that the key log runs as it does on the board.
class FileSector final : public ha::FlashSector {
 public:
  explicit FileSector(const char* path) : path_(path), mem_(16384, 0xFF) {
    if (std::FILE* f = std::fopen(path, "rb")) {
      if (std::fread(mem_.data(), 1, mem_.size(), f) != mem_.size()) mem_.assign(16384, 0xFF);
      std::fclose(f);
    }
  }
  const std::uint8_t* data() const override { return mem_.data(); }
  std::size_t size() const override { return mem_.size(); }
  bool program(std::size_t offset, const std::uint8_t* d, std::size_t len) override {
    for (std::size_t i = 0; i < len; ++i) mem_[offset + i] &= d[i];
    return store();
  }
  bool erase() override {
    mem_.assign(mem_.size(), 0xFF);
    return store();
  }

 private:
  bool store() {
    std::FILE* f = std::fopen(path_, "wb");
    if (f == nullptr) return false;
    const bool ok = std::fwrite(mem_.data(), 1, mem_.size(), f) == mem_.size();
    return std::fclose(f) == 0 && ok;
  }
  const char* path_;
  std::vector<std::uint8_t> mem_;
};

// One TCP connection's way back to the peer. Like the board's TCP stack, it
// takes a message whole or not at all, and has a small send buffer.
class SocketWriter final : public ByteWriter {
 public:
  explicit SocketWriter(std::size_t cap) : cap_(cap) {}
  bool write(const std::uint8_t* data, std::size_t len) override {
    if (out.size() + len > cap_) {
      ++refused;
      return false;
    }
    out.insert(out.end(), data, data + len);
    return true;
  }
  std::vector<std::uint8_t> out;
  unsigned refused = 0;  // writes turned away because the buffer was full

 private:
  std::size_t cap_;
};

struct Client {
  int fd = -1;
  StreamSink* sink = nullptr;
  SocketWriter* writer = nullptr;
};

// Replies of the discovery responder go to the mDNS group, on the interface
// the socket is bound to.
class GroupWriter final : public ByteWriter {
 public:
  int fd = -1;
  bool write(const std::uint8_t* data, std::size_t len) override {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(ha::MdnsResponder::kPort);
    to.sin_addr.s_addr = htonl(0xE00000FBu);  // 224.0.0.251
    return sendto(fd, data, len, 0, reinterpret_cast<sockaddr*>(&to), sizeof(to)) ==
           static_cast<ssize_t>(len);
  }
};

void setNonBlocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

int listenTcp(const char* bind_ip, std::uint16_t port, std::uint16_t& bound_port) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, bind_ip, &a.sin_addr);
  if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(fd, 8) != 0) {
    std::perror("tcp listen");
    std::exit(2);
  }
  socklen_t len = sizeof(a);
  getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
  bound_port = ntohs(a.sin_port);
  setNonBlocking(fd);
  return fd;
}

// UDP 5353, member of 224.0.0.251 on the interface that owns if_ip.
int openMdns(const char* if_ip) {
  const int fd = socket(AF_INET, SOCK_DGRAM, 0);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
  setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(ha::MdnsResponder::kPort);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    std::perror("mdns bind");
    std::exit(2);
  }
  ip_mreq mreq{};
  mreq.imr_multiaddr.s_addr = htonl(0xE00000FBu);
  inet_pton(AF_INET, if_ip, &mreq.imr_interface);
  if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
    std::perror("mdns join");
    std::exit(2);
  }
  setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &mreq.imr_interface, sizeof(mreq.imr_interface));
  unsigned char ttl = 255, loop = 1;
  setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
  setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
  setNonBlocking(fd);
  return fd;
}

void parseIp(const char* text, std::uint8_t out[4]) {
  in_addr a{};
  if (inet_pton(AF_INET, text, &a) == 1) std::memcpy(out, &a.s_addr, 4);
}

void usage() {
  std::fprintf(stderr,
               "usage: ha_host [--port N] [--bind IP] [--ip IP] [--mdns] [--name NAME]\n"
               "               [--no-messages] [--idle-screens 0..3] [--mdns-alias NAME]\n"
               "               [--mac AA:BB:CC:DD:EE:FF] [--api-minor N] [--sndbuf BYTES]\n"
               "               [--key-file FILE]\n"
               "               [--fps-window-ms N] [--uptime-interval-ms N] [--keepalive-ms N]\n");
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGPIPE, SIG_IGN);
  std::uint16_t port = ha::EsphomeServer::kPort;
  const char* bind_ip = "127.0.0.1";
  const char* device_ip = "127.0.0.1";
  bool mdns_on = false;
  bool no_messages = false;
  int idle_screens = 3;
  const char* mdns_alias = nullptr;
  const char* key_file = nullptr;
  std::size_t sndbuf = 2920;  // two TCP segments, a small board-like buffer

  static ha::Identity id;
  id.name = "netdmd-test";
  id.friendly_name = "netdmd test";
  const std::uint8_t mac[6] = {0x02, 0x00, 0x00, 0xD0, 0x0D, 0x01};  // locally administered
  std::memcpy(id.mac, mac, 6);
  id.version = netdmd::version();
  ha::EsphomeServer::Config cfg;

  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--mdns") { mdns_on = true; continue; }
    if (a == "--no-messages") { no_messages = true; continue; }
    if (v == nullptr) { usage(); return 2; }
    ++i;
    if (a == "--port") port = static_cast<std::uint16_t>(std::atoi(v));
    else if (a == "--bind") bind_ip = v;
    else if (a == "--ip") device_ip = v;
    else if (a == "--name") id.name = v;
    else if (a == "--friendly-name") id.friendly_name = v;
    else if (a == "--api-minor") cfg.api_version_minor = static_cast<std::uint8_t>(std::atoi(v));
    else if (a == "--sndbuf") sndbuf = static_cast<std::size_t>(std::atol(v));
    else if (a == "--idle-screens") idle_screens = std::atoi(v);
    else if (a == "--mdns-alias") mdns_alias = v;
    else if (a == "--key-file") key_file = v;
    else if (a == "--fps-window-ms") cfg.fps_window_ms = static_cast<std::uint32_t>(std::atol(v));
    else if (a == "--uptime-interval-ms") cfg.uptime_interval_ms = static_cast<std::uint32_t>(std::atol(v));
    else if (a == "--keepalive-ms") cfg.keepalive_ms = static_cast<std::uint32_t>(std::atol(v));
    else if (a == "--mac") {
      unsigned m[6];
      if (std::sscanf(v, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
        usage();
        return 2;
      }
      for (int k = 0; k < 6; ++k) id.mac[k] = static_cast<std::uint8_t>(m[k]);
    } else { usage(); return 2; }
  }

  static SimDevice device;
  device.messages = !no_messages;
  device.screens = static_cast<std::uint8_t>(idle_screens < 0 ? 0 : (idle_screens > 3 ? 3 : idle_screens));
  parseIp(device_ip, device.st.ip);
  static ha::EsphomeServer server(id, device, cfg);
  static SystemRandom random_source;
  static FileSector sector(key_file != nullptr ? key_file : "");
  static ha::KeyLog keys(sector);
  if (key_file != nullptr) server.enableEncryption(keys, random_source);
  ha::EsphomeServer::EncryptionStats seen;

  std::uint16_t bound = 0;
  const int listen_fd = listenTcp(bind_ip, port, bound);

  ha::MdnsResponder::Service svc;
  svc.port = bound;
  svc.alias = mdns_alias;
  static ha::MdnsResponder mdns(id, device, svc);
  GroupWriter group;
  if (mdns_on) group.fd = openMdns(device_ip);

  std::printf("READY port=%u mdns=%d\n", bound, mdns_on ? 1 : 0);
  std::fflush(stdout);

  std::vector<Client> clients;
  std::string line;
  setNonBlocking(STDIN_FILENO);
  bool running = true;
  bool stdin_open = true;

  while (running) {
    std::vector<pollfd> fds;
    fds.push_back({listen_fd, POLLIN, 0});
    fds.push_back({stdin_open ? STDIN_FILENO : -1, POLLIN, 0});
    fds.push_back({mdns_on ? group.fd : -1, POLLIN, 0});
    for (const Client& c : clients) {
      fds.push_back({c.fd, static_cast<short>(POLLIN | (c.writer->out.empty() ? 0 : POLLOUT)), 0});
    }
    poll(fds.data(), fds.size(), 5);
    const std::uint32_t now = nowMs();
    const bool incoming = (fds[0].revents & POLLIN) != 0;

    if ((fds[1].revents & (POLLIN | POLLHUP)) != 0) {
      char buf[256];
      const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
      if (n == 0) stdin_open = false;  // keep serving; the parent kills us
      for (ssize_t k = 0; k < n; ++k) {
        if (buf[k] != '\n') { line += buf[k]; continue; }
        char word[32] = {0};
        char arg[64] = {0};
        std::sscanf(line.c_str(), "%31s %63s", word, arg);
        const std::string w = word;
        if (w == "quit") running = false;
        else if (w == "forget-key") server.forgetKey();
        else if (w == "frames") device.st.frames_shown += static_cast<std::uint32_t>(std::atol(arg));
        else if (w == "ip") { std::memset(device.st.ip, 0, 4); parseIp(arg, device.st.ip); }
        else if (w == "brightness") device.st.brightness = static_cast<std::uint8_t>(std::atoi(arg));
        else if (w == "power") device.st.on = std::atoi(arg) != 0;
        else if (w == "refuse") device.refuse_messages = std::atoi(arg) != 0;
        else if (w == "source") {
          const std::string s = arg;
          device.st.blank = s == "none";
          device.st.source = s == "pinball" ? Source::Pinball : s == "stream" ? Source::Stream : Source::Idle;
        }
        line.clear();
      }
    }

    if (mdns_on && (fds[2].revents & POLLIN) != 0) {
      std::uint8_t buf[1500];
      for (;;) {
        const ssize_t n = recv(group.fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        mdns.datagram(buf, static_cast<std::size_t>(n), &group, now);
      }
    }

    for (std::size_t k = 0; k < clients.size();) {
      Client& c = clients[k];
      const short re = fds[3 + k].revents;
      bool drop = false;
      if ((re & (POLLIN | POLLHUP | POLLERR)) != 0) {
        std::uint8_t buf[2048];
        const ssize_t n = recv(c.fd, buf, sizeof(buf), 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) drop = true;
        else if (n > 0 && !c.sink->feed(buf, static_cast<std::size_t>(n), now)) drop = true;
      }
      // Flush what the server queued, including a last reply before a close.
      if (!c.writer->out.empty()) {
        const ssize_t n = ::send(c.fd, c.writer->out.data(), c.writer->out.size(), MSG_NOSIGNAL);
        if (n > 0) c.writer->out.erase(c.writer->out.begin(), c.writer->out.begin() + n);
        else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) drop = true;
      }
      if (drop) {
        c.sink->closed(now);
        close(c.fd);
        const unsigned refused = c.writer->refused;
        delete c.writer;
        clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(k));
        fds.erase(fds.begin() + static_cast<std::ptrdiff_t>(3 + k));
        event("disconnected clients=%zu refused_writes=%u", clients.size(), refused);
        continue;
      }
      ++k;
    }

    // New connections last: fds was built for the clients known before poll().
    if (incoming) {
      const int fd = ::accept(listen_fd, nullptr, nullptr);
      if (fd >= 0) {
        setNonBlocking(fd);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        auto* writer = new SocketWriter(sndbuf);
        StreamSink* sink = server.accept(*writer, now);
        if (sink == nullptr) {
          event("refused");
          delete writer;
          close(fd);
        } else {
          clients.push_back({fd, sink, writer});
          event("connected clients=%zu", clients.size());
        }
      }
    }

    server.poll(now);
    const ha::EsphomeServer::EncryptionStats& stats = server.encryptionStats();
    if (stats.handshakes != seen.handshakes) event("handshake");
    if (stats.key_changes != seen.key_changes) event("key %s", server.hasKey() ? "set" : "cleared");
    seen = stats;
    if (server.encryptionEnabled()) {
      mdns.setEncryption(server.hasKey() ? ha::MdnsResponder::Encryption::Required
                                         : ha::MdnsResponder::Encryption::Supported);
    }
    if (mdns_on) mdns.poll(now, group);
  }
  return 0;
}
