// netdmd firmware entry point. See docs/platform.md.
//
// setup() brings the board up; loop() services the network, asks the
// compositor what should be on the display and hands changed frames to the
// panel. Everything runs in the main loop. This module uses no timer and no
// interrupt of its own beyond the core's tick and console UART.
#include <Arduino.h>

#include "netdmd/compositor.h"
#include "netdmd/config.h"
#include "hub75_stm32/hub75_panel.h"
#include "netdmd/frame.h"
#include "netdmd/ha/esphome/server.h"
#include "netdmd/ha/mdns.h"
#include "netdmd/idle.h"
#include "netdmd/io.h"
#include "netdmd/sink_ddp.h"
#include "netdmd/sink_dmdstream.h"
#include "netdmd/sink_zedmd.h"
#include "netif_esp/esp_wifi.h"

#ifdef NETDMD_BENCH_ECHO
#include "bench_echo.h"
#endif
#include "board.h"
#include "ccm.h"
#include "clock.h"
#include "ha_board.h"
#include "keys.h"
#include "net.h"
#include "settings.h"
#include "sntp.h"
#include "sockets.h"
#include "update.h"
#include "usb.h"
#include "wifi.h"

namespace {

using namespace netdmd;

// ===========================================================================
// Wiring: the modules of lib/ on this board. Large objects that only the
// processor touches go in the core-coupled RAM (ccmNew), the rest is static.
// docs/platform.md, "Fitting everything in", has the RAM budget.
// ===========================================================================

Hub75Panel g_panel;

// The first thing setup() does: output enable floats from reset until it is
// driven, and the panel would light whatever it holds.
void blankPanelEarly() { Hub75Panel::blankEarly(); }

// ---- built-in content: the clock ----

class BoardTime final : public idle::TimeSource {
 public:
  bool utcSeconds(std::uint32_t now_ms, std::int64_t& utc_seconds) override {
    return platform::utcSecondsAt(now_ms, utc_seconds);
  }
};
BoardTime g_time;
idle::Renderer g_idle(g_time);

void idleBegin() {
  idle::Settings settings;
  settings.animate_ms = 50;
  settings.hour24 = NETDMD_CLOCK_24H;
  settings.zone = NETDMD_TIME_ZONE;
  g_idle.setSettings(settings);
}

// Draws into the compositor's own frame: a second one would cost 12 KB.
void idlePoll(std::uint32_t now_ms, Compositor& compositor, bool hidden) {
  idle::NetworkStatus net;  // starts with the host name and the version
  net.link_up = platform::netLinkUp() || platform::wifiReady() || platform::usbReady();
  std::uint8_t ip[4];
  if (platform::boardAddress(ip)) net.setAddress(ip[0], ip[1], ip[2], ip[3]);
  g_idle.setNetwork(net);
  g_idle.setHidden(hidden);
  if (g_idle.render(now_ms, compositor.drawInto(Source::Idle))) {
    compositor.submitDrawn(Source::Idle, now_ms);
  }
}

// ---- network ----

DdpSink* g_ddp = nullptr;
zedmd::Device* g_zedmd = nullptr;
platform::HaBoardDevice* g_ha_device = nullptr;
ha::EsphomeServer* g_ha_server = nullptr;
platform::ChipRandom g_random;
ha::MdnsResponder* g_mdns = nullptr;
ByteWriter* g_mdns_group = nullptr;

void listening(bool ok, const char* what) {
  if (!ok) {
    platform::logLine("net: cannot listen: %s", what);
    platform::raiseFault("a network listener did not start");
  }
}

// Everyday frames, the pinball host, and Home Assistant. Called once, after
// the network is up.
void registerSinks(FrameTarget& target) {
  using namespace platform;

  // DDP and DMDStream: docs/protocols.md.
  listening(g_ddp != nullptr && listenUdp(config::kDdpPort, *g_ddp), "DDP, UDP 4048");
  auto* const dmdstream = ccmNew<DmdStreamServer>(target);
  listening(dmdstream != nullptr && listenTcp(config::kDmdStreamPort, *dmdstream),
            "DMDStream, TCP 6789");

  // Pinball: answers as a ZeDMD reached by address. docs/pinball.md. The
  // default settings announce TCP, so the UDP port stays closed.
  static zedmd::Device zedmd(target);
  g_zedmd = &zedmd;
  listening(listenTcp(zedmd::kHttpPort, zedmd.http()), "ZeDMD handshake, TCP 80");
  listening(listenTcp(config::kZeDmdPort, zedmd.stream()), "ZeDMD stream, TCP 3333");

  // Home Assistant: docs/home-assistant.md. Encrypted once Home Assistant has
  // set a key, which it does by itself when the display is added there.
  static ha::Identity identity;
  identity.name = config::kHostname;
  identity.friendly_name = config::kHostname;
  identity.version = version();
  netMacAddress(identity.mac);
  auto* const server_at = ccmNew<ha::EsphomeServer>(identity, *g_ha_device);
  if (server_at == nullptr) return listening(false, "Home Assistant: out of core-coupled RAM");
  ha::EsphomeServer& server = *server_at;
  static KeySector key_sector;
  static ha::KeyLog keys(key_sector);
  server.enableEncryption(keys, g_random);
  logLine("ha: %s", server.hasKey() ? "encryption key set, encrypted clients only"
                                    : "no encryption key yet, open to any client");
  g_ha_server = &server;
  listening(listenTcp(ha::EsphomeServer::kPort, server), "Home Assistant, TCP 6053");

  // mDNS: Home Assistant finds the display by itself, and a pinball host with
  // no address configured finds it as zedmd-wifi.local.
  static ha::MdnsResponder::Service service;
  service.alias = "zedmd-wifi";
  static ha::MdnsResponder mdns(identity, *g_ha_device, service);
  g_mdns = &mdns;
  const std::uint8_t group[4] = {224, 0, 0, 251};
  g_mdns_group = listenUdpGroup(ha::MdnsResponder::kPort, group, mdns);
  listening(g_mdns_group != nullptr, "mDNS, UDP 5353");

  // New firmware: docs/updates.md.
  listening(updateListen(), "updates, TCP 3240");
}

// Encryption of the Home Assistant connection: what happened to it, and the
// button that forgets the key.
void encryptionService(std::uint32_t now_ms) {
  using namespace platform;
  static ha::EsphomeServer::EncryptionStats seen;
  if (forgetKeyAsked(now_ms)) {
    logLine("ha: USER held for 10 s: %s", g_ha_server->forgetKey()
                                               ? "encryption key forgotten"
                                               : "the key could NOT be erased");
  }
  const ha::EsphomeServer::EncryptionStats& now = g_ha_server->encryptionStats();
  if (now.key_changes != seen.key_changes) {
    logLine("ha: encryption key %s", g_ha_server->hasKey() ? "set" : "cleared");
  }
  if (now.key_failures != seen.key_failures) logLine("ha: the key could NOT be stored in flash");
  if (now.no_random != seen.no_random) logLine("ha: the random number generator failed");
  seen = now;
  g_mdns->setEncryption(g_ha_server->hasKey() ? ha::MdnsResponder::Encryption::Required
                                              : ha::MdnsResponder::Encryption::Supported);
}

// Called on every pass of the loop, after the network.
void pollSinks(std::uint32_t now_ms) {
  g_zedmd->poll(now_ms);
  g_ha_server->poll(now_ms);
  encryptionService(now_ms);
  if (g_mdns_group != nullptr) g_mdns->poll(now_ms, *g_mdns_group, g_ha_server->clients() != 0);
  g_ha_device->service(now_ms);
}

// ===========================================================================

Compositor* g_compositor = nullptr;

// What setup() places in the core-coupled RAM must fit it. 64 bytes cover
// alignment. An object added there is added here.
static_assert(sizeof(Compositor) + sizeof(DdpSink) + sizeof(netif_esp::EspWifi) +
                      sizeof(ha::EsphomeServer) + sizeof(update::Server) +
                      sizeof(DmdStreamServer) + 64 <=
                  platform::kCcmBytes - platform::kCcmReservedBytes,
              "the core-coupled RAM is over-committed");

std::uint32_t g_loop_max_us = 0;

// The clock in use, and what the start-up probe saw on the external input.
void logClock() {
  using namespace platform;
  logLine("clock: %s, %lu Hz", clockSourceText(), static_cast<unsigned long>(SystemCoreClock));
  const ExternalProbe& probe = externalProbe();
  if (!probe.ready) {
    logLine("clock: nothing on the external input at reset");
  } else {
    logLine("clock: external input measured %u (8 MHz is %u): %s",
            static_cast<unsigned>(probe.counts), static_cast<unsigned>(kExternalProbeNominal),
            probe.accepted ? "used" : "NOT used");
  }
}

void logStatus() {
  using namespace platform;
  logLine("---- netdmd %s, up %lu s ----", version(), static_cast<unsigned long>(millis() / 1000));
  logClock();
  static const char* const kSources[] = {"idle", "stream", "pinball"};
  const Hub75Panel::Stats scan = g_panel.stats();
  logLine("panel: refresh %lu.%03lu Hz, %lu frames scanned, %lu overruns, %lu DMA errors",
          static_cast<unsigned long>(g_panel.timing().refresh_mhz / 1000),
          static_cast<unsigned long>(g_panel.timing().refresh_mhz % 1000),
          static_cast<unsigned long>(scan.frames), static_cast<unsigned long>(scan.oe_overruns),
          static_cast<unsigned long>(scan.dma_errors));
  logLine("source: %s", g_compositor->showingBlack()
                            ? "none"
                            : kSources[static_cast<int>(g_compositor->shown())]);
  if (g_zedmd != nullptr) {
    logLine("sinks: DDP %lu packets %lu frames, ZeDMD %lu handshakes %lu frames, Home "
            "Assistant %d clients",
            static_cast<unsigned long>(g_ddp->stats().packets),
            static_cast<unsigned long>(g_ddp->stats().frames),
            static_cast<unsigned long>(g_zedmd->stats().handshakes),
            static_cast<unsigned long>(g_zedmd->stats().frames), g_ha_server->clients());
    const ha::EsphomeServer::EncryptionStats& e = g_ha_server->encryptionStats();
    logLine("ha: key %s, %lu handshakes, refused: %lu wrong key, %lu not encrypted",
            g_ha_server->hasKey() ? "set" : "not set", static_cast<unsigned long>(e.handshakes),
            static_cast<unsigned long>(e.bad_keys),
            static_cast<unsigned long>(e.plaintext_refused));
  }
  logLine("display: %lu frames shown, brightness %u of 255, longest loop pass since the last "
          "report %lu us",
          static_cast<unsigned long>(g_ha_device->framesShown()),
          static_cast<unsigned>(g_ha_device->panelBrightness()),
          static_cast<unsigned long>(g_loop_max_us));
  logLine("memory: core-coupled RAM %lu of %lu B used, stack %lu B never used",
          static_cast<unsigned long>(ccmUsedBytes()), static_cast<unsigned long>(kCcmBytes),
          static_cast<unsigned long>(stackNeverUsed()));
  netLogStatus();
  wifiLogStatus();
  usbLogStatus();
  socketsLogStatus();
  timeLogStatus();
  updateLogStatus();
  logLine("fault LED: %s", faultRaised() ? "ON" : "off");
  g_loop_max_us = 0;
}

void showIfChanged(std::uint32_t now_ms) {
  bool changed = false;
  const Frame* frame = g_compositor->pollFrame(now_ms, changed);
  // The brightness follows the source (off never hides pinball), the buttons
  // and Home Assistant, so it is worked out here, before the picture.
  // No frame means black. Idle content is always there once it has drawn.
  const std::uint8_t level = frame != nullptr ? g_ha_device->panelBrightness() : 0;
  if (level != g_panel.brightness()) g_panel.setBrightness(level);
  if (changed && frame != nullptr) {
    g_panel.show(*frame);
    g_ha_device->frameShown();
    platform::ledFrameShown(now_ms);
  }
}

}  // namespace

void setup() {
  using namespace platform;

  blankPanelEarly();
  updateVersion();
  consoleBegin();
  boardBegin();
  watchdogBegin();

  logLine("netdmd %s", version());
  logClock();
  const BootRecord& boot = bootRecord();
  logLine("reset: %s", resetCauseText(boot.cause));
  if (boot.has_fault) {
    logLine("reset: fault at pc 0x%08lx, called from 0x%08lx, status 0x%08lx",
            static_cast<unsigned long>(boot.fault_pc), static_cast<unsigned long>(boot.fault_lr),
            static_cast<unsigned long>(boot.fault_cfsr));
  }
  if (boot.cause == ResetCause::Watchdog) raiseFault("the last run was ended by the watchdog");
  if (boot.cause == ResetCause::Fault) raiseFault("the last run ended in a processor fault");
  if (clockSource() == ClockSource::InternalNoPll) raiseFault("the PLL did not lock");

  // Frames that only the processor touches live in the core-coupled RAM.
  ccmBegin();
  g_compositor = ccmNew<Compositor>();
  if (g_compositor != nullptr) {
    // It draws in the compositor's own frame for the stream.
    g_ddp = ccmNew<DdpSink>(*g_compositor, g_compositor->drawInto(Source::Stream));
  }
  if (g_compositor == nullptr || g_ddp == nullptr) {
    raiseFault("out of core-coupled RAM");
    for (;;) {
      // Nothing can run without these. The watchdog restarts the board.
    }
  }

  updateBegin();
  idleBegin();

  static HaBoardDevice ha_device(*g_compositor, g_idle);
  g_ha_device = &ha_device;

  // The display first: it shows a frame while the network start-up waits.
  g_panel.setBrightness(brightnessLevel());
  if (!g_panel.begin()) raiseFault("the panel did not start");
  idlePoll(millis(), *g_compositor, false);
  showIfChanged(millis());

  logLine("net: starting (waits up to 5 s for a link)");
  if (!netBegin(config::kHostname)) {
    raiseFault("the Ethernet MAC did not reset: no 50 MHz clock from the PHY");
  }
  const ModuleImage module = moduleImage();
  if (!wifiBegin(config::kHostname, module.data, module.size, module.build)) {
    raiseFault("no room for WiFi");
  }
  usbBegin(config::kHostname);
  registerSinks(*g_compositor);
#ifdef NETDMD_BENCH_ECHO
  benchEchoBegin();  // bench aid, not in the normal build: echo on port 7
#endif
  timeBegin(NETDMD_TIME_SERVER);

  logLine("ready: c on this console switches the wired port off and on, for testing WiFi; any "
          "other key prints the status");
  watchdogRunMode();
  consoleRunMode();
}

void loop() {
  using namespace platform;

  const std::uint32_t started_us = micros();
  watchdogReload();

  // Sinks and the SNTP client are called from in here, and stamp what they
  // do with the tick as it is at that moment.
  netService(millis());
  wifiPoll(millis());
  usbService(millis());
  std::uint32_t handshake_us = 0;
  if (g_random.takeStamp(handshake_us)) {
    logLine("ha: encrypted handshake, %lu us of arithmetic",
            static_cast<unsigned long>(micros() - handshake_us));
  }
  // So the pass's own time is read after the network. The compositor and the
  // UTC clock take differences against the stamps above, and a time read
  // before netService() would be older than they are.
  const std::uint32_t now_ms = millis();
  timeService(now_ms, onNetwork());

  if (takeClockLossEvent()) {
    logLine("clock: the external clock stopped, now on the %s", clockSourceText());
    timeTickRateChanged();
    wifiClockChanged(now_ms);
  }
  if (!wifiProgramming() && clockService(now_ms)) {
    logLine("clock: moved to the %s", clockSourceText());
    timeTickRateChanged();
    wifiClockChanged(now_ms);
  }
  buttonsService(now_ms);  // showIfChanged() applies the level
  const int key = consoleKey();
  if (key == 'c') {
    netCableTest(!netCableTestOn());
  } else if (key >= 0) {
    logStatus();
  }
  pollSinks(now_ms);
  updatePoll(now_ms, g_compositor->live(Source::Pinball, now_ms));

  idlePoll(now_ms, *g_compositor, g_compositor->shown() != Source::Idle);
  showIfChanged(now_ms);

  ledsService(now_ms, netLinkUp() || wifiReady() || usbReady(), onNetwork() || usbReady());

  const std::uint32_t took_us = micros() - started_us;
  if (took_us > g_loop_max_us) g_loop_max_us = took_us;
}
