// What wiring.cpp, the integration seam, is written against.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "event_loop.h"
#include "netdmd/frame_target.h"
#include "netdmd/io.h"

namespace sim {

// What wire() attaches things to: listeners on ports, and calls from the
// main loop.
//
// A listener gets the port named for it on the command line (--port
// NAME=PORT), else its default port plus --port-offset. Failures are reported
// here and stop the simulator; wire() checks nothing.
class Wiring {
 public:
  using PollFn = std::function<void(std::uint32_t now_ms)>;

  Wiring(EventLoop& loop, const std::string& bind_address)
      : loop_(loop), bind_address_(bind_address) {}

  // ---- for wire() ----

  // Listen on UDP: each datagram goes to sink.datagram().
  // Listen on TCP: each connection gets a sink from factory.accept().
  // Both return the port the listener got, for a sink that has to announce
  // its own port, or 0 if it could not be started.
  std::uint16_t udp(const char* name, std::uint16_t default_port,
                    netdmd::DatagramSink& sink);
  std::uint16_t tcp(const char* name, std::uint16_t default_port,
                    netdmd::StreamSinkFactory& factory);
  // Call fn from the main loop every few milliseconds with now_ms: an idle
  // renderer's tick, a sink's poll(). In the order registered.
  void poll(PollFn fn) { polls_.push_back(std::move(fn)); }

  // ---- for main() ----

  void setOffset(long offset) { offset_ = offset; }
  void setPort(const std::string& name, std::uint16_t port) {
    named_[name] = port;
  }
  // Runs the poll functions.
  void tick(std::uint32_t now_ms) {
    for (const PollFn& fn : polls_) fn(now_ms);
  }
  // False once a listener could not be started.
  bool ok() const { return ok_; }
  // Not empty when the ports asked for on the command line cannot be.
  const std::string& usageError() const { return usage_error_; }
  // Names given to setPort() that no listener has.
  std::vector<std::string> unknownNames() const;
  // The names registered, for an error message.
  std::string names() const;

 private:
  bool portFor(const char* name, std::uint16_t default_port,
               std::uint16_t* port);
  void started(const char* proto, const char* name, std::uint16_t port);

  EventLoop& loop_;
  std::string bind_address_;
  long offset_ = 0;
  std::map<std::string, std::uint16_t> named_;
  std::set<std::string> registered_;
  std::vector<PollFn> polls_;
  std::string usage_error_;
  bool ok_ = true;
};

// wiring.cpp. Called once at start: attaches every sink and the idle content.
// display is the FrameTarget they submit to; it outlives everything attached.
void wire(Wiring& w, netdmd::FrameTarget& display);

}  // namespace sim
