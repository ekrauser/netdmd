// The board's HostLink against the module's ModuleLink over a simulated UART
// (sim.h): bring-up, baud agreement on an inaccurate clock, frames both ways,
// and every way the module can be missing or misbehave.
#include <unity.h>

#include <cstring>
#include <vector>

#include "netif_esp/failover.h"
#include "sim.h"

using namespace netif_esp;
using sim::Bench;

void setUp() {}
void tearDown() {}

namespace {

const std::uint32_t kFirmwareBuild = 0x11223344;

struct Listener : LinkListener {
  std::vector<std::vector<std::uint8_t>> frames;
  int logs = 0;
  void on_ethernet(const std::uint8_t* frame, std::size_t len) override {
    frames.emplace_back(frame, frame + len);
  }
  void on_module_log(const char*, std::size_t) override { ++logs; }
};

// A board with a module that carries the firmware.
struct Rig {
  explicit Rig(double clock_error = 0.0, std::size_t tx_bytes = 4096)
      : bench(clock_error), tx(tx_bytes), link(bench.host, tx.data(), tx.size()) {
    bench.module.install(sim::make_image(8192, kFirmwareBuild));
    link.set_listener(&listener);
    link.begin(bench.host_now());
  }
  Bench bench;
  std::vector<std::uint8_t> tx;
  HostLink link;
  Listener listener;

  void run(std::uint32_t ms) {
    bench.run(ms, [&](std::uint32_t now) { link.poll(now); });
  }
  template <typename Pred>
  bool run_until(std::uint32_t max_ms, Pred&& done) {
    return bench.run_until(
        max_ms, [&](std::uint32_t now) { link.poll(now); }, done);
  }
  bool up(std::uint32_t max_ms = 10000) {
    link.set_wanted(true, bench.host_now());
    return run_until(max_ms, [&] { return link.state() == LinkState::Up; });
  }
  bool carrier(std::uint32_t max_ms = 5000) {
    return run_until(max_ms, [&] { return link.carrier(); });
  }
};

std::vector<std::uint8_t> eth_frame(std::size_t len, int kind) {
  std::vector<std::uint8_t> f(len);
  std::uint32_t s = 99u + static_cast<std::uint32_t>(kind) * 7919u;
  for (std::size_t i = 0; i < len; ++i) {
    if (kind == 0) {
      f[i] = 0x00;
    } else if (kind == 1) {
      f[i] = 0xC0;
    } else {
      s = s * 1664525u + 1013904223u;
      f[i] = static_cast<std::uint8_t>(s >> 24);
    }
  }
  return f;
}

}  // namespace

static void test_disabled_holds_the_module_in_reset() {
  Rig r;
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Disabled);
  TEST_ASSERT_TRUE(r.bench.host.reset);
  r.run(3000);
  TEST_ASSERT_TRUE(r.bench.host.reset);
  TEST_ASSERT_EQUAL(0, r.bench.module.firmware_boots);
  TEST_ASSERT_FALSE(r.link.carrier());
}

static void test_comes_up_at_two_and_a_half_megabaud() {
  Rig r;
  TEST_ASSERT_TRUE(r.up());
  TEST_ASSERT_EQUAL_UINT32(2500000, r.link.baud());
  TEST_ASSERT_EQUAL_UINT32(18, r.bench.wire.host_div);
  TEST_ASSERT_EQUAL_UINT32(32, r.bench.wire.module_div);
  TEST_ASSERT_INT32_WITHIN(2500, 0, r.link.clock_ppm());
  TEST_ASSERT_TRUE(r.link.module_seen());
  TEST_ASSERT_EQUAL_HEX32(kFirmwareBuild, r.link.module().fw_build);
  TEST_ASSERT_TRUE(r.link.fault() == LinkFault::None);
  // Bring-up is bounded: reset, boot, probe, two seconds of calibration.
  TEST_ASSERT_TRUE(r.bench.real_ms < 4000);
  // The boot text and the rate change cost no frame errors once up.
  const std::uint32_t errors = r.link.rx_errors();
  r.run(30000);
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
  TEST_ASSERT_EQUAL_UINT32(errors, r.link.rx_errors());
  TEST_ASSERT_EQUAL_UINT32(1, r.link.stats().resets);
}

static void test_stays_at_base_rate_when_asked() {
  Rig r;
  HostLinkConfig cfg;
  cfg.max_baud = 115200;
  r.link.configure(cfg);
  TEST_ASSERT_TRUE(r.up());
  TEST_ASSERT_EQUAL_UINT32(kModuleBaseDivider, r.bench.wire.module_div);
  r.run(10000);
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
}

static void test_credentials_bring_the_carrier() {
  Rig r;
  TEST_ASSERT_TRUE(r.up());
  r.run(1500);
  // No network to join: the module offers its setup access point.
  TEST_ASSERT_FALSE(r.link.carrier());
  TEST_ASSERT_TRUE(r.link.module().state == ModuleState::Portal);
  TEST_ASSERT_TRUE(r.bench.module.radio.portal);

  TEST_ASSERT_FALSE(r.link.set_credentials("net", "short", true));
  TEST_ASSERT_TRUE(r.link.set_credentials("net", "a passphrase", true));
  TEST_ASSERT_TRUE(r.carrier());
  TEST_ASSERT_FALSE(r.bench.module.radio.portal);
  TEST_ASSERT_EQUAL_STRING("net", r.link.module().ssid);
  TEST_ASSERT_EQUAL_STRING("a passphrase", r.bench.module.radio.creds.pass);
  TEST_ASSERT_TRUE(r.link.module().flags & status_flag::kHasCredentials);
  const std::uint8_t mac[6] = {0x5c, 0xcf, 0x7f, 0x01, 0x02, 0x03};
  TEST_ASSERT_EQUAL_MEMORY(mac, r.link.module().mac, 6);

  // Losing the network takes the carrier away and gives it back.
  r.bench.module.radio.drop_connection();
  TEST_ASSERT_TRUE(r.run_until(200, [&] { return !r.link.carrier(); }));
  TEST_ASSERT_TRUE(r.carrier(2000));

  r.link.forget_credentials();
  TEST_ASSERT_TRUE(r.run_until(3000, [&] { return !r.link.carrier(); }));
  TEST_ASSERT_FALSE(r.bench.module.radio.has_creds);
}

static void test_ethernet_frames_cross_intact_both_ways() {
  Rig r;
  TEST_ASSERT_TRUE(r.up());
  r.link.set_credentials("net", "a passphrase", true);
  TEST_ASSERT_TRUE(r.carrier());

  const std::size_t sizes[] = {14, 60, 255, 1024, 1514};
  std::vector<std::vector<std::uint8_t>> out;
  for (int kind = 0; kind < 4; ++kind) {
    for (std::size_t n : sizes) out.push_back(eth_frame(n, kind));
  }
  // Board to air. The queue holds two full frames; send as it drains.
  std::size_t next = 0;
  TEST_ASSERT_TRUE(r.run_until(20000, [&] {
    if (next < out.size() && r.link.send_ethernet(out[next].data(), out[next].size())) ++next;
    return r.bench.module.radio.sent.size() == out.size();
  }));
  for (std::size_t i = 0; i < out.size(); ++i) {
    TEST_ASSERT_EQUAL(static_cast<int>(out[i].size()),
                      static_cast<int>(r.bench.module.radio.sent[i].size()));
    TEST_ASSERT_EQUAL_MEMORY(out[i].data(), r.bench.module.radio.sent[i].data(),
                             out[i].size());
  }

  // Air to board, as a burst: nine full frames is one DDP display frame.
  std::size_t queued = 0;
  for (int i = 0; i < 9; ++i) {
    const std::vector<std::uint8_t> f = eth_frame(1514, 2 + i);
    if (r.bench.module.link->from_air(f.data(), f.size())) ++queued;
  }
  TEST_ASSERT_EQUAL(9, static_cast<int>(queued));
  TEST_ASSERT_TRUE(r.run_until(2000, [&] { return r.listener.frames.size() == 9; }));
  for (int i = 0; i < 9; ++i) {
    const std::vector<std::uint8_t> f = eth_frame(1514, 2 + i);
    TEST_ASSERT_EQUAL(1514, static_cast<int>(r.listener.frames[i].size()));
    TEST_ASSERT_EQUAL_MEMORY(f.data(), r.listener.frames[i].data(), 1514);
  }
  TEST_ASSERT_EQUAL_UINT32(0, r.bench.wire.garbled);
  TEST_ASSERT_EQUAL_UINT16(0, r.link.module().dropped_to_host);

  // A frame that is too short to be Ethernet is not passed on.
  const std::uint8_t runt[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  TEST_ASSERT_FALSE(r.bench.module.link->from_air(runt, sizeof(runt)));
}

static void test_no_carrier_no_frames() {
  Rig r;
  const std::vector<std::uint8_t> f = eth_frame(100, 3);
  TEST_ASSERT_FALSE(r.link.send_ethernet(f.data(), f.size()));  // disabled
  TEST_ASSERT_TRUE(r.up());
  TEST_ASSERT_FALSE(r.link.send_ethernet(f.data(), f.size()));  // not associated
  TEST_ASSERT_EQUAL_UINT32(2, r.link.stats().eth_tx_dropped);
  // The module forwards nothing from the air either: the radio is in the
  // portal, and the board would have nowhere to put it.
  r.run(1500);
  r.link.set_credentials("net", "a passphrase", true);
  TEST_ASSERT_TRUE(r.carrier());
  r.link.set_wanted(false, r.bench.host_now());
  TEST_ASSERT_FALSE(r.link.carrier());
  TEST_ASSERT_TRUE(r.bench.host.reset);
}

static void test_overflow_drops_whole_frames_only() {
  Rig r(0.0, 2048);  // room for one full frame, not two
  TEST_ASSERT_TRUE(r.up());
  r.link.set_credentials("net", "a passphrase", true);
  TEST_ASSERT_TRUE(r.carrier());
  const std::vector<std::uint8_t> f = eth_frame(1514, 4);
  int accepted = 0;
  for (int i = 0; i < 5; ++i) {
    if (r.link.send_ethernet(f.data(), f.size())) ++accepted;
  }
  TEST_ASSERT_EQUAL(1, accepted);
  r.run(3000);
  TEST_ASSERT_EQUAL(1, static_cast<int>(r.bench.module.radio.sent.size()));
  TEST_ASSERT_EQUAL_MEMORY(f.data(), r.bench.module.radio.sent[0].data(), 1514);
  // The heartbeat still got through a full queue.
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);

  // The module's queue overflows the same way, and says so.
  int queued = 0;
  for (int i = 0; i < 20; ++i) {
    if (r.bench.module.link->from_air(f.data(), f.size())) ++queued;
  }
  TEST_ASSERT_TRUE(queued >= 9 && queued < 20);
  r.run(3000);
  TEST_ASSERT_EQUAL(queued, static_cast<int>(r.listener.frames.size()));
  TEST_ASSERT_EQUAL_UINT16(20 - queued, r.link.module().dropped_to_host);
  TEST_ASSERT_EQUAL_UINT32(0, r.bench.wire.garbled);
}

static void test_clock_error_is_measured_and_planned_around() {
  const double errors[] = {0.02, -0.02, 0.012, -0.007};
  for (double e : errors) {
    Rig r(e);
    TEST_ASSERT_TRUE(r.up());
    TEST_ASSERT_INT32_WITHIN(2500, static_cast<std::int32_t>(e * 1e6),
                             r.link.clock_ppm());
    // The pair was chosen for the clock as it is, not as it is labelled.
    const double mismatch =
        r.bench.wire.host_baud() / r.bench.wire.module_baud() - 1.0;
    TEST_ASSERT_TRUE(mismatch < 0.008 && mismatch > -0.008);
    TEST_ASSERT_TRUE(r.link.baud() >= 1500000 && r.link.baud() <= 2500000);
    r.link.set_credentials("net", "a passphrase", true);
    TEST_ASSERT_TRUE(r.carrier());
    const std::vector<std::uint8_t> f = eth_frame(1514, 5);
    TEST_ASSERT_TRUE(r.bench.module.link->from_air(f.data(), f.size()));
    r.run(200);
    TEST_ASSERT_EQUAL(1, static_cast<int>(r.listener.frames.size()));
    TEST_ASSERT_EQUAL_MEMORY(f.data(), r.listener.frames[0].data(), 1514);
    r.run(20000);
    TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
    TEST_ASSERT_EQUAL_UINT32(1, r.link.stats().resets);
  }
}

// A start on 5 V alone: two percent fast at first, then the right clock.
static void test_clock_that_changes_under_a_running_link() {
  Rig right;
  TEST_ASSERT_TRUE(right.up());
  Rig r(0.021);
  r.link.set_credentials("net", "a passphrase", true);
  TEST_ASSERT_TRUE(r.up());
  TEST_ASSERT_TRUE(r.carrier());
  TEST_ASSERT_TRUE(r.link.baud() < right.link.baud());
  r.bench.set_clock_error(0.0);
  r.link.clock_changed(r.bench.host_now());
  TEST_ASSERT_FALSE(r.link.carrier());
  TEST_ASSERT_TRUE(r.carrier(10000));
  TEST_ASSERT_EQUAL_UINT32(right.link.baud(), r.link.baud());
  TEST_ASSERT_INT32_WITHIN(1500, 0, r.link.clock_ppm());
  r.run(100);  // the module hears that frames are wanted again
  const std::vector<std::uint8_t> f = eth_frame(1514, 5);
  TEST_ASSERT_TRUE(r.bench.module.link->from_air(f.data(), f.size()));
  r.run(200);
  TEST_ASSERT_EQUAL(1, static_cast<int>(r.listener.frames.size()));
  // While the link is not wanted there is nothing to start again.
  r.link.set_wanted(false, r.bench.host_now());
  r.link.clock_changed(r.bench.host_now());
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Disabled);
}

static void test_radio_that_blocks_does_not_skew_the_clock() {
  // Switching the ESP8266's radio on takes 100 ms, inside the handling of
  // the first Hello. A Status stamped before the call and sent after it
  // would make the board's clock look 5 percent slow.
  const double errors[] = {0.0, 0.015};
  for (double e : errors) {
    Rig r(e);
    r.bench.module.radio.enable_block_ms = 100;
    TEST_ASSERT_TRUE(r.up());
    TEST_ASSERT_INT32_WITHIN(2500, static_cast<std::int32_t>(e * 1e6),
                             r.link.clock_ppm());
    TEST_ASSERT_TRUE(r.link.baud() >= 2000000);
    TEST_ASSERT_EQUAL_UINT32(1, r.link.stats().resets);
  }
}

static void test_traffic_during_bring_up_is_held_back() {
  // A sender keeps streaming to the display while the link comes up. Frames
  // queued ahead of the module's answers at 115200 baud would delay them by
  // 87 microseconds a byte and spoil the clock measurement; the module takes
  // none until the board says it is ready.
  Rig r;
  r.bench.module.radio.has_creds = true;
  r.bench.module.radio.stored = true;
  std::memcpy(r.bench.module.radio.creds.ssid, "home", 5);
  r.bench.module.radio.creds.ssid_len = 4;
  const std::vector<std::uint8_t> f = eth_frame(1514, 3);
  int taken_before_up = 0;
  r.link.set_wanted(true, r.bench.host_now());
  TEST_ASSERT_TRUE(r.run_until(10000, [&] {
    if (r.bench.module.link && r.link.state() != LinkState::Up &&
        r.bench.module.link->from_air(f.data(), f.size())) {
      ++taken_before_up;
    }
    return r.link.state() == LinkState::Up;
  }));
  TEST_ASSERT_EQUAL(0, taken_before_up);
  TEST_ASSERT_EQUAL_UINT32(2500000, r.link.baud());
  TEST_ASSERT_INT32_WITHIN(2500, 0, r.link.clock_ppm());
  TEST_ASSERT_EQUAL_UINT32(1, r.link.stats().resets);
  // Once up, they flow.
  TEST_ASSERT_TRUE(r.carrier());
  r.run(50);
  TEST_ASSERT_TRUE(r.bench.module.link->from_air(f.data(), f.size()));
  r.run(100);
  TEST_ASSERT_EQUAL(1, static_cast<int>(r.listener.frames.size()));
}

static void test_clock_measurement_that_contradicts_probing_is_not_used() {
  // The module reports an uptime that runs 6 percent fast. Probing worked at
  // the nominal divider, so the board's clock cannot be that far off: the
  // measurement is thrown away and the plan is made for what probing showed.
  Rig r;
  r.bench.module.uptime_scale = 1.06;
  TEST_ASSERT_TRUE(r.up(15000));
  TEST_ASSERT_EQUAL_INT32(0, r.link.clock_ppm());
  TEST_ASSERT_EQUAL_UINT32(2500000, r.link.baud());
  TEST_ASSERT_EQUAL_UINT32(1, r.link.stats().resets);
}

static void test_base_rate_is_recentred_on_the_measured_clock() {
  // Staying at 115200 on a board 2 percent fast: the divider moves from the
  // nominal 390 to the one for the clock as measured.
  Rig r(0.02);
  HostLinkConfig cfg;
  cfg.max_baud = 115200;
  r.link.configure(cfg);
  TEST_ASSERT_TRUE(r.up());
  r.run(1500);
  TEST_ASSERT_UINT32_WITHIN(1, 398, r.bench.wire.host_div);
  r.run(15000);
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
}

static void test_setup_page_may_hold_the_module_for_seconds() {
  // The module's web server can block its main loop for a client's 5 s read
  // timeout. With the setup page up the board waits longer before it calls
  // the link dead.
  {
    Rig r;
    TEST_ASSERT_TRUE(r.up());
    r.run(1500);
    TEST_ASSERT_TRUE(r.link.module().flags & status_flag::kPortalActive);
    const std::uint32_t resets = r.link.stats().resets;
    r.bench.board = [&](std::uint32_t now) { r.link.poll(now); };
    r.bench.module.radio.block(5500);
    r.bench.board = nullptr;
    r.run(3000);
    TEST_ASSERT_EQUAL_UINT32(resets, r.link.stats().resets);
    TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
  }
  // Without the setup page the same stall is a dead module, and is treated
  // as one.
  {
    Rig r;
    r.bench.module.radio.has_creds = true;
    r.bench.module.radio.stored = true;
    TEST_ASSERT_TRUE(r.up());
    TEST_ASSERT_TRUE(r.carrier());
    const std::uint32_t resets = r.link.stats().resets;
    r.bench.board = [&](std::uint32_t now) { r.link.poll(now); };
    r.bench.module.radio.block(5500);
    r.bench.board = nullptr;
    TEST_ASSERT_TRUE(r.link.stats().resets > resets);
    TEST_ASSERT_TRUE(r.run_until(20000, [&] { return r.link.carrier(); }));
  }
}

static void test_clock_far_off_is_found_by_probing() {
  // Four percent off is beyond what a UART tolerates at the nominal divider.
  const double errors[] = {0.04, -0.04};
  for (double e : errors) {
    Rig r(e);
    TEST_ASSERT_TRUE(r.up(12000));
    TEST_ASSERT_INT32_WITHIN(2500, static_cast<std::int32_t>(e * 1e6),
                             r.link.clock_ppm());
    r.run(15000);
    TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
  }
}

static void test_no_module_ends_absent_and_costs_nothing() {
  Rig r;
  r.bench.module.present = false;
  r.link.set_wanted(true, r.bench.host_now());
  TEST_ASSERT_TRUE(r.run_until(6000, [&] { return r.link.state() == LinkState::Absent; }));
  TEST_ASSERT_TRUE(r.link.fault() == LinkFault::NoAnswer);
  TEST_ASSERT_TRUE(r.bench.host.reset);
  TEST_ASSERT_FALSE(r.link.carrier());
  TEST_ASSERT_FALSE(r.link.module_seen());
  // It tries again later, with growing pauses, and never leaves reset
  // released in between.
  const std::uint32_t resets = r.link.stats().resets;
  r.run(9000);
  TEST_ASSERT_EQUAL_UINT32(resets, r.link.stats().resets);
  TEST_ASSERT_TRUE(r.bench.host.reset);
  r.run(120000);
  TEST_ASSERT_TRUE(r.link.stats().resets >= resets + 2);
  TEST_ASSERT_TRUE(r.link.stats().resets <= resets + 4);
}

static void test_module_appearing_later_is_picked_up() {
  Rig r;
  r.bench.module.present = false;
  r.link.set_wanted(true, r.bench.host_now());
  r.run(6000);
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Absent);
  r.bench.module.present = true;
  TEST_ASSERT_TRUE(r.run_until(20000, [&] { return r.link.state() == LinkState::Up; }));
}

static void test_blank_module_is_absent() {
  Bench bench;
  std::vector<std::uint8_t> tx(4096);
  HostLink link(bench.host, tx.data(), tx.size());
  link.begin(bench.host_now());
  link.set_wanted(true, bench.host_now());
  bench.run(6000, [&](std::uint32_t now) { link.poll(now); });
  TEST_ASSERT_TRUE(link.state() == LinkState::Absent);
  TEST_ASSERT_TRUE(link.fault() == LinkFault::NoAnswer);
}

static void test_other_protocol_version_is_refused() {
  // A module firmware that answers, but with another protocol version.
  Bench bench;
  std::vector<std::uint8_t> tx(4096);
  HostLink link(bench.host, tx.data(), tx.size());
  link.begin(bench.host_now());
  link.set_wanted(true, bench.host_now());

  struct Alien : FrameHandler {
    sim::Wire* w = nullptr;
    void on_frame(MsgType type, const std::uint8_t*, std::size_t) override {
      if (type != MsgType::Hello) return;
      ModuleStatus st;
      st.proto = kProtoVersion + 1;
      std::uint8_t payload[kStatusMaxLen];
      const std::size_t n = encode_status(st, payload, sizeof(payload));
      std::uint8_t store[256];
      ByteRing ring(store, sizeof(store));
      FrameWriter fw(ring);
      fw.send(MsgType::Status, payload, n);
      const std::uint8_t* p = nullptr;
      for (std::size_t k = ring.peek(&p); k > 0; k = ring.peek(&p)) {
        for (std::size_t i = 0; i < k; ++i) w->m_fifo.push_back(p[i]);
        ring.consume(k);
      }
    }
  } alien;
  alien.w = &bench.wire;
  static FrameReceiver rx;
  rx = FrameReceiver();
  for (int i = 0; i < 6000 && link.state() != LinkState::Absent; ++i) {
    ++bench.real_ms;
    bench.wire.step_ms();
    while (!bench.wire.to_module.empty()) {
      const std::uint8_t b = bench.wire.to_module.front();
      bench.wire.to_module.pop_front();
      rx.feed(&b, 1, alien);
    }
    link.poll(bench.host_now());
  }
  TEST_ASSERT_TRUE(link.state() == LinkState::Absent);
  TEST_ASSERT_TRUE(link.fault() == LinkFault::WrongProtocol);
  TEST_ASSERT_TRUE(bench.host.reset);
}

static void test_module_restart_is_recovered() {
  Rig r;
  TEST_ASSERT_TRUE(r.up());
  // Kept in the module's RAM only, so a restart loses it.
  r.link.set_credentials("net", "a passphrase", false);
  TEST_ASSERT_TRUE(r.carrier());

  // The module restarts by itself (watchdog, brown-out) and comes back at the
  // base rate while the board is at 2.5 Mbaud.
  r.bench.module.start();
  TEST_ASSERT_FALSE(r.bench.module.radio.has_creds);
  TEST_ASSERT_TRUE(r.run_until(5000, [&] { return !r.link.carrier(); }));
  TEST_ASSERT_TRUE(r.run_until(12000, [&] { return r.link.carrier(); }));
  TEST_ASSERT_EQUAL_UINT32(2500000, r.link.baud());
  TEST_ASSERT_EQUAL_STRING("a passphrase", r.bench.module.radio.creds.pass);
  // Silence with no damaged frames is a restart, not a bad rate: the rate
  // is not lowered for it.
  r.run(70000);
  TEST_ASSERT_TRUE(r.link.carrier());
}

static void test_wire_that_cannot_do_the_rate_settles_lower() {
  Rig r;
  r.bench.wire.max_clean_baud = 1200000;
  TEST_ASSERT_TRUE(r.up(30000));
  TEST_ASSERT_TRUE(r.link.baud() <= 1200000);
  TEST_ASSERT_TRUE(r.link.baud() >= 500000);
  r.link.set_credentials("net", "a passphrase", true);
  TEST_ASSERT_TRUE(r.carrier());
  const std::vector<std::uint8_t> f = eth_frame(1514, 6);
  TEST_ASSERT_TRUE(r.bench.module.link->from_air(f.data(), f.size()));
  r.run(300);
  TEST_ASSERT_EQUAL(1, static_cast<int>(r.listener.frames.size()));
  r.run(30000);
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
}

static void test_wire_that_only_does_the_base_rate() {
  Rig r;
  r.bench.wire.max_clean_baud = 120000;
  // Each failed attempt halves the limit: 2.5 M, 1.25 M, 625 k, 312.5 k,
  // 156.25 k, then the base rate. Four failures in a row put the link in
  // Absent for ten seconds on the way.
  TEST_ASSERT_TRUE(r.up(60000));
  TEST_ASSERT_EQUAL_UINT32(kModuleBaseDivider, r.bench.wire.module_div);
  TEST_ASSERT_TRUE(r.link.stats().resets >= 6);
  r.run(20000);
  TEST_ASSERT_TRUE(r.link.state() == LinkState::Up);
}

static void test_stuck_flow_control_is_a_fault_not_a_hang() {
  Rig r;
  TEST_ASSERT_TRUE(r.up());
  r.bench.wire.rts_stuck = true;
  const std::uint32_t resets = r.link.stats().resets;
  TEST_ASSERT_TRUE(r.run_until(8000, [&] { return r.link.stats().resets > resets; }));
  TEST_ASSERT_TRUE(r.link.fault() == LinkFault::TxStalled ||
                   r.link.fault() == LinkFault::Silent);
  r.bench.wire.rts_stuck = false;
  TEST_ASSERT_TRUE(r.run_until(20000, [&] { return r.link.state() == LinkState::Up; }));
}

static void test_rate_switch_cannot_hang() {
  // The module acknowledged the new rate, and then the board's transmitter
  // never reports idle. The switch must give up, not wait for ever.
  Rig r;
  r.link.set_wanted(true, r.bench.host_now());
  TEST_ASSERT_TRUE(r.run_until(6000, [&] { return r.link.state() == LinkState::SwitchingBaud; }));
  r.bench.wire.host_tx_never_idle = true;
  const std::uint32_t resets = r.link.stats().resets;
  TEST_ASSERT_TRUE(r.run_until(2000, [&] { return r.link.stats().resets > resets; }));
  TEST_ASSERT_TRUE(r.link.fault() == LinkFault::TxStalled);
  r.bench.wire.host_tx_never_idle = false;
  TEST_ASSERT_TRUE(r.run_until(20000, [&] { return r.link.state() == LinkState::Up; }));
}

static void test_module_goes_quiet_when_the_board_stops() {
  Rig r;
  TEST_ASSERT_TRUE(r.up());
  r.link.set_credentials("net", "a passphrase", true);
  TEST_ASSERT_TRUE(r.carrier());
  TEST_ASSERT_TRUE(r.bench.module.radio.enabled);
  // The board firmware hangs or is replaced: nothing polls the link.
  r.bench.run(5000, [](std::uint32_t) {});
  TEST_ASSERT_FALSE(r.bench.module.radio.enabled);
  TEST_ASSERT_FALSE(r.bench.module.link->host_alive());
  TEST_ASSERT_EQUAL_UINT32(kModuleBaseDivider, r.bench.wire.module_div);
  // And it sends nothing at all until it is spoken to again.
  r.bench.wire.to_host.clear();
  r.bench.run(5000, [](std::uint32_t) {});
  TEST_ASSERT_EQUAL(0, static_cast<int>(r.bench.wire.to_host.size()));
  const std::vector<std::uint8_t> f = eth_frame(100, 7);
  TEST_ASSERT_FALSE(r.bench.module.link->from_air(f.data(), f.size()));
}

static void test_setup_portal_rules() {
  // Allowed and no credentials: it opens, for ten minutes at most.
  {
    Rig r;
    TEST_ASSERT_TRUE(r.up());
    r.run(1500);
    TEST_ASSERT_TRUE(r.bench.module.radio.portal);
    TEST_ASSERT_TRUE(r.link.module().flags & status_flag::kPortalActive);
    r.run(link_timing::kPortalWindowMs + 5000);
    TEST_ASSERT_FALSE(r.bench.module.radio.portal);
    TEST_ASSERT_TRUE(r.link.module().state == ModuleState::NoCredentials);
    r.run(60000);
    TEST_ASSERT_EQUAL(1, r.bench.module.radio.portal_starts);
  }
  // Not allowed: never.
  {
    Rig r;
    HostLinkConfig cfg;
    cfg.portal_allowed = false;
    r.link.configure(cfg);
    TEST_ASSERT_TRUE(r.up());
    r.run(5000);
    TEST_ASSERT_EQUAL(0, r.bench.module.radio.portal_starts);
    TEST_ASSERT_TRUE(r.link.module().state == ModuleState::NoCredentials);
  }
  // Credentials stored: never, even while the network is unreachable.
  {
    Rig r;
    r.bench.module.radio.has_creds = true;
    r.bench.module.radio.stored = true;
    std::memcpy(r.bench.module.radio.creds.ssid, "home", 5);
    r.bench.module.radio.creds.ssid_len = 4;
    TEST_ASSERT_TRUE(r.up());
    TEST_ASSERT_TRUE(r.carrier());
    r.bench.module.radio.drop_connection();
    r.run(5000);
    TEST_ASSERT_EQUAL(0, r.bench.module.radio.portal_starts);
  }
}

static void test_failover_policy() {
  Failover f;
  // Power-up with a cable: the wired link takes a few seconds to negotiate,
  // and WiFi is never asked for.
  std::uint32_t t = 1000;
  TEST_ASSERT_FALSE(f.update(false, t));
  TEST_ASSERT_FALSE(f.update(false, t += 3000));
  TEST_ASSERT_FALSE(f.update(true, t += 500));
  TEST_ASSERT_FALSE(f.update(true, t += 60000));
  // Cable out for five seconds: WiFi.
  TEST_ASSERT_FALSE(f.update(false, t += 10));
  TEST_ASSERT_FALSE(f.update(false, t += 4900));
  TEST_ASSERT_TRUE(f.update(false, t += 100));
  // A flicker of wired link does not drop it; two seconds of link does.
  TEST_ASSERT_TRUE(f.update(true, t += 1000));
  TEST_ASSERT_TRUE(f.update(false, t += 500));
  TEST_ASSERT_TRUE(f.update(true, t += 500));
  TEST_ASSERT_TRUE(f.update(true, t += 1999));
  TEST_ASSERT_FALSE(f.update(true, t += 1));
  // No cable at power-up: WiFi after five seconds, also across a wrap.
  Failover g;
  t = 0xFFFFF000u;
  TEST_ASSERT_FALSE(g.update(false, t));
  TEST_ASSERT_FALSE(g.update(false, t + 4999));
  TEST_ASSERT_TRUE(g.update(false, t + 5000));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_disabled_holds_the_module_in_reset);
  RUN_TEST(test_comes_up_at_two_and_a_half_megabaud);
  RUN_TEST(test_stays_at_base_rate_when_asked);
  RUN_TEST(test_credentials_bring_the_carrier);
  RUN_TEST(test_ethernet_frames_cross_intact_both_ways);
  RUN_TEST(test_no_carrier_no_frames);
  RUN_TEST(test_overflow_drops_whole_frames_only);
  RUN_TEST(test_clock_error_is_measured_and_planned_around);
  RUN_TEST(test_clock_that_changes_under_a_running_link);
  RUN_TEST(test_radio_that_blocks_does_not_skew_the_clock);
  RUN_TEST(test_traffic_during_bring_up_is_held_back);
  RUN_TEST(test_clock_measurement_that_contradicts_probing_is_not_used);
  RUN_TEST(test_base_rate_is_recentred_on_the_measured_clock);
  RUN_TEST(test_setup_page_may_hold_the_module_for_seconds);
  RUN_TEST(test_clock_far_off_is_found_by_probing);
  RUN_TEST(test_no_module_ends_absent_and_costs_nothing);
  RUN_TEST(test_module_appearing_later_is_picked_up);
  RUN_TEST(test_blank_module_is_absent);
  RUN_TEST(test_other_protocol_version_is_refused);
  RUN_TEST(test_module_restart_is_recovered);
  RUN_TEST(test_wire_that_cannot_do_the_rate_settles_lower);
  RUN_TEST(test_wire_that_only_does_the_base_rate);
  RUN_TEST(test_stuck_flow_control_is_a_fault_not_a_hang);
  RUN_TEST(test_rate_switch_cannot_hang);
  RUN_TEST(test_module_goes_quiet_when_the_board_stops);
  RUN_TEST(test_setup_portal_rules);
  RUN_TEST(test_failover_policy);
  return UNITY_END();
}
