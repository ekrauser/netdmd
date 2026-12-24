// Sockets for the simulator: one thread, non-blocking, poll(2).
//
// It feeds the interfaces of netdmd/io.h the way the board's network code
// does, so a sink cannot tell the two apart:
//
//   UDP  one datagram() call per datagram, whole, with a ByteWriter that
//        answers its sender. That writer works during the call only.
//   TCP  accept() on the factory for each connection; feed() with the bytes
//        in arrival order, in whatever pieces the kernel hands over; a false
//        return from feed() closes the connection; closed() exactly once per
//        accepted connection, whoever ended it. The ByteWriter given to
//        accept() works until closed() returns. What a sink wrote before the
//        connection is closed from this side still reaches the peer: the
//        socket is wound up in order, not dropped.
//
// now_ms comes from the Clock, read immediately before each call.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "clock.h"
#include "netdmd/io.h"

namespace sim {

class EventLoop {
 public:
  struct ListenerInfo {
    std::string name;
    bool tcp = false;
    std::uint16_t port = 0;
    std::uint64_t count = 0;    // datagrams, or connections accepted
    std::uint64_t bytes = 0;    // received
    std::uint64_t refused = 0;  // TCP: connections the factory turned down
  };

  // bind_address is a dotted IPv4 address; "0.0.0.0" is every interface.
  EventLoop(const Clock& clock, const std::string& bind_address);
  ~EventLoop();
  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;

  // Start listening. Port 0 lets the kernel pick. Returns the port bound, or
  // 0 on failure with the reason in lastError(). The sink or factory must
  // outlive the loop. name appears in log lines.
  std::uint16_t listenUdp(std::uint16_t port, netdmd::DatagramSink& sink,
                          const char* name = "udp");
  std::uint16_t listenTcp(std::uint16_t port,
                          netdmd::StreamSinkFactory& factory,
                          const char* name = "tcp");

  // Wait up to timeout_ms for socket activity and deliver it.
  void poll(int timeout_ms);

  // Close every connection (closed() on its sink, once) and every listener.
  void shutdown();

  const std::string& lastError() const { return error_; }
  std::vector<ListenerInfo> listeners() const;
  // Connections whose sink has not had closed() yet.
  std::size_t openConnections() const;
  // TCP sockets held, those still being wound up after closed() included.
  std::size_t sockets() const;

 private:
  struct Udp;
  struct Tcp;
  struct Conn;
  struct Slot;

  bool bindTo(int fd, std::uint16_t port, const char* what, const char* name);
  void receive(Udp& u);
  void acceptFrom(Tcp& t);
  void serve(Conn& c, short revents);
  void readFrom(Conn& c);
  void discard(Conn& c);
  void finish(Conn& c, const char* why);
  void reap();

  const Clock& clock_;
  std::string bind_address_;
  std::string error_;
  std::vector<std::unique_ptr<Udp>> udp_;
  std::vector<std::unique_ptr<Tcp>> tcp_;
  std::vector<std::unique_ptr<Conn>> conns_;
  std::vector<std::uint8_t> buffer_;
};

}  // namespace sim
