// THE INTEGRATION SEAM.
//
// Everything that connects a protocol sink or the idle renderer to the
// simulator is in wire(), below. Nothing else under src/sim and nothing in
// platformio.ini changes when a sink is added: ports, log lines, the exit
// summary and the smoke test follow from the name given here, and PlatformIO
// finds a library under lib/ from the #include.
// docs/simulator.md, "Registering a sink".
#include "wiring.h"

#include <ctime>

#include "netdmd/config.h"
#include "netdmd/frame.h"
#include "netdmd/idle.h"
#include "netdmd/sink_ddp.h"
#include "netdmd/sink_dmdstream.h"
#include "netdmd/sink_zedmd.h"
#include "raw_sink.h"

namespace sim {

// See the ZeDMD lines in wire().
constexpr std::uint16_t kSimZeDmdHttpPort = 8080;

// A sink is one static object (it holds a 12 KB Frame, so not a local) and a
// line for each thing it needs:
//
//   w.udp(name, default port, sink)       datagrams to a DatagramSink
//   w.tcp(name, default port, factory)    connections to a StreamSinkFactory
//   w.poll(function)                      a call every few milliseconds
//
// name is what --port NAME=PORT, the log and the exit summary call the
// listener. tools/sim_smoke.sh tests the listeners named "ddp" and
// "dmdstream" when they exist.
void wire(Wiring& w, netdmd::FrameTarget& display) {
  // Test aid, not a netdmd protocol: raw_sink.h.
  static RawUdpSink raw_udp(display);
  static RawTcpFactory raw_tcp(display);
  w.udp("raw", kRawPort, raw_udp);
  w.tcp("raw", kRawPort, raw_tcp);

  // DDP: WLED-style senders. docs/protocols.md.
  static netdmd::Frame ddp_frame;
  static netdmd::DdpSink ddp(display, ddp_frame);
  w.udp("ddp", netdmd::config::kDdpPort, ddp);

  // DMDStream: anything written against libdmdutil's dmdserver.
  static netdmd::DmdStreamServer dmdstream(display);
  w.tcp("dmdstream", netdmd::config::kDmdStreamPort, dmdstream);

  // Pinball: netdmd answers as a ZeDMD reached by address. docs/pinball.md.
  // A pinball host fetches the handshake from TCP port 80 and nowhere else.
  // An ordinary user cannot listen there, so the simulator's default is
  // kSimZeDmdHttpPort and a real host is tried with --port zedmd-http=80.
  // The handshake names the stream port from Settings (3333): under
  // --port-offset the listener is elsewhere and a host will not find it.
  static netdmd::zedmd::Device zedmd(display);
  w.tcp("zedmd-http", kSimZeDmdHttpPort, zedmd.http());
  w.tcp("zedmd", netdmd::config::kZeDmdPort, zedmd.stream());
  w.udp("zedmd", netdmd::config::kZeDmdPort, zedmd.datagrams());
  w.poll([](std::uint32_t now_ms) { zedmd.poll(now_ms); });

  // Idle content: the clock, from the host's time. docs/idle.md.
  static netdmd::idle::SyncedClock wall;
  static netdmd::idle::Renderer renderer(wall);
  static netdmd::idle::Feed idle(renderer, display);
  // The same clock as on the board (src/target/main.cpp).
  netdmd::idle::Settings settings;
  settings.animate_ms = 50;
  settings.hour24 = true;
  renderer.setSettings(settings);
  w.poll([](std::uint32_t now_ms) {
    if (!wall.isSet()) wall.set(std::time(nullptr), now_ms);
    idle.tick(now_ms);
  });
}

}  // namespace sim
