#include "log.h"
#include "wiring.h"

namespace sim {

bool Wiring::portFor(const char* name, std::uint16_t default_port,
                     std::uint16_t* port) {
  registered_.insert(name);
  const auto it = named_.find(name);
  if (it != named_.end()) {
    *port = it->second;  // as given, the offset does not apply. 0: any free port
    return true;
  }
  const long p = static_cast<long>(default_port) + offset_;
  if (p < 1 || p > 65535) {
    // The command line's doing, not a runtime failure: main reports it.
    if (usage_error_.empty()) {
      usage_error_ = "--port-offset " + std::to_string(offset_) + " puts " +
                     name + " (" + std::to_string(default_port) +
                     ") outside ports 1 to 65535";
    }
    return false;
  }
  *port = static_cast<std::uint16_t>(p);
  return true;
}

// The format of this line is relied on by tools/sim_smoke.sh.
void Wiring::started(const char* proto, const char* name,
                     std::uint16_t port) {
  info("listening %s %s:%u %s", proto, bind_address_.c_str(),
       static_cast<unsigned>(port), name);
}

std::uint16_t Wiring::udp(const char* name, std::uint16_t default_port,
                          netdmd::DatagramSink& sink) {
  std::uint16_t port = 0;
  if (!portFor(name, default_port, &port)) return 0;
  const std::uint16_t bound = loop_.listenUdp(port, sink, name);
  if (bound == 0) {
    fail("cannot listen on %s", loop_.lastError().c_str());
    ok_ = false;
    return 0;
  }
  started("udp", name, bound);
  return bound;
}

std::uint16_t Wiring::tcp(const char* name, std::uint16_t default_port,
                          netdmd::StreamSinkFactory& factory) {
  std::uint16_t port = 0;
  if (!portFor(name, default_port, &port)) return 0;
  const std::uint16_t bound = loop_.listenTcp(port, factory, name);
  if (bound == 0) {
    fail("cannot listen on %s", loop_.lastError().c_str());
    ok_ = false;
    return 0;
  }
  started("tcp", name, bound);
  return bound;
}

std::vector<std::string> Wiring::unknownNames() const {
  std::vector<std::string> unknown;
  for (const auto& entry : named_) {
    if (registered_.count(entry.first) == 0) unknown.push_back(entry.first);
  }
  return unknown;
}

std::string Wiring::names() const {
  std::string all;
  for (const std::string& name : registered_) {
    if (!all.empty()) all += ", ";
    all += name;
  }
  return all;
}

}  // namespace sim
