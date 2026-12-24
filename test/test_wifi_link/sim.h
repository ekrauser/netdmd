// A simulated board-to-module UART for the netif_esp tests: a wire that
// carries bytes at each sender's baud rate and garbles them when the two ends
// disagree, a module that runs the real ModuleLink behind a fake radio, and a
// model of the ESP8266 ROM loader. One step is one millisecond.
#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "netif_esp/baud.h"
#include "netif_esp/host_link.h"
#include "netif_esp/module_link.h"
#include "netif_esp/port.h"
#include "netif_esp/protocol.h"
#include "netif_esp/rom_loader.h"

namespace sim {

using namespace netif_esp;

struct Wire {
  double host_clock_hz = 45000000.0;  // the board's true UART clock
  double max_clean_baud = 1e12;       // above this the wire garbles
  std::uint32_t host_div = 391;
  std::uint32_t module_div = kModuleBaseDivider;
  bool module_autobaud = false;  // the ROM loader follows the host's rate
  bool rts_stuck = false;        // the module never lets the host send
  bool host_tx_never_idle = false;  // the board's transmitter looks busy for good
  std::deque<std::uint8_t> h_fifo, m_fifo;      // waiting in each transmitter
  std::deque<std::uint8_t> to_module, to_host;  // arrived
  double h_credit = 0, m_credit = 0;
  std::uint32_t seed = 0xACE1u;
  std::uint64_t garbled = 0;

  double host_baud() const { return host_clock_hz / host_div; }
  double module_baud() const {
    return module_autobaud ? host_baud() : 80e6 / module_div;
  }
  bool clean(double sender_baud) const {
    double mismatch = host_baud() / module_baud() - 1.0;
    if (mismatch < 0) mismatch = -mismatch;
    return mismatch < 0.03 && sender_baud <= max_clean_baud;
  }
  std::uint8_t noise() {
    seed = seed * 1103515245u + 12345u;
    return static_cast<std::uint8_t>(seed >> 16);
  }
  void move(std::deque<std::uint8_t>& from, std::deque<std::uint8_t>& to,
            double baud, double& credit) {
    if (from.empty()) {
      credit = 0;
      return;
    }
    credit += baud / 10000.0;  // 10 bits per byte, one millisecond
    const bool ok = clean(baud);
    while (credit >= 1.0 && !from.empty()) {
      const std::uint8_t b = from.front();
      from.pop_front();
      credit -= 1.0;
      if (ok) {
        to.push_back(b);
      } else {
        ++garbled;
        const std::uint8_t n = noise();
        if (n & 3) to.push_back(n);
      }
    }
  }
  void step_ms() {
    move(h_fifo, to_module, host_baud(), h_credit);
    move(m_fifo, to_host, module_baud(), m_credit);
  }
};

struct Module;

// The board's end: USART2 with 64-byte DMA chunks, and the two control pins.
struct HostSide : HostPort {
  explicit HostSide(Wire& wire) : w(wire) {}
  Wire& w;
  Module* module = nullptr;
  bool reset = false;
  bool boot_low = false;
  bool flow_control = true;
  int reset_releases = 0;

  std::size_t read(std::uint8_t* buf, std::size_t cap) override {
    std::size_t n = 0;
    while (n < cap && !w.to_host.empty()) {
      buf[n++] = w.to_host.front();
      w.to_host.pop_front();
    }
    return n;
  }
  std::size_t write(const std::uint8_t* data, std::size_t len) override {
    if (!w.h_fifo.empty()) return 0;                         // chunk in flight
    if (flow_control && (w.rts_stuck || w.to_module.size() >= 96)) return 0;  // module's RTS
    const std::size_t n = len < 64 ? len : 64;
    for (std::size_t i = 0; i < n; ++i) w.h_fifo.push_back(data[i]);
    return n;
  }
  bool tx_idle() override { return w.h_fifo.empty() && !w.host_tx_never_idle; }
  void set_divider(std::uint32_t d) override { w.host_div = d; }
  void set_reset(bool asserted) override;
  void set_boot_select(bool rom_loader) override { boot_low = rom_loader; }
  void set_flow_control(bool enabled) override { flow_control = enabled; }
};

// The module's UART0: a 128-byte transmit FIFO.
struct ModuleSide : SerialPort {
  explicit ModuleSide(Wire& wire) : w(wire) {}
  Wire& w;
  std::size_t read(std::uint8_t* buf, std::size_t cap) override {
    std::size_t n = 0;
    while (n < cap && !w.to_module.empty()) {
      buf[n++] = w.to_module.front();
      w.to_module.pop_front();
    }
    return n;
  }
  std::size_t write(const std::uint8_t* data, std::size_t len) override {
    const std::size_t room = 128 - (w.m_fifo.size() < 128 ? w.m_fifo.size() : 128);
    const std::size_t n = len < room ? len : room;
    for (std::size_t i = 0; i < n; ++i) w.m_fifo.push_back(data[i]);
    return n;
  }
  bool tx_idle() override { return w.m_fifo.empty(); }
  void set_divider(std::uint32_t d) override { w.module_div = d; }
};

struct FakeRadio : Radio {
  ModuleLink* link = nullptr;
  bool enabled = false;
  bool was_enabled = false;  // ever
  bool portal = false;
  bool has_creds = false;
  bool stored = false;  // credentials survive a module restart
  Credentials creds;
  ModuleState state = ModuleState::RadioOff;
  std::uint32_t now = 0;
  std::uint32_t connect_at = 0;
  int reboots = 0;
  int portal_starts = 0;
  bool refuse_tx = false;
  std::vector<std::vector<std::uint8_t>> sent;  // frames that went to the air
  // Switching the real radio on does not return for about 100 ms
  // (ESP8266WiFiGeneric.cpp, mode()). block() lets that time pass for the
  // rest of the bench while the module's firmware is stuck in the call.
  std::uint32_t enable_block_ms = 0;
  std::function<void(std::uint32_t)> block;

  void restart() {  // the module restarted: RAM state is gone
    enabled = false;
    portal = false;
    if (!stored) has_creds = false;
    state = ModuleState::RadioOff;
  }
  void update() {
    ModuleState next;
    if (!enabled) {
      next = ModuleState::RadioOff;
    } else if (!has_creds) {
      next = portal ? ModuleState::Portal : ModuleState::NoCredentials;
    } else if (state == ModuleState::Connected) {
      next = ModuleState::Connected;
    } else {
      next = ModuleState::Connecting;
      if (state != ModuleState::Connecting) connect_at = now + 300;
    }
    if (next != state) {
      state = next;
      if (link) link->radio_changed();
    }
  }
  void tick(std::uint32_t now_ms) {
    now = now_ms;
    if (enabled) was_enabled = true;
    if (state == ModuleState::Connecting &&
        static_cast<std::int32_t>(now - connect_at) >= 0) {
      state = ModuleState::Connected;
      if (link) link->radio_changed();
    }
  }
  void drop_connection() {
    if (state == ModuleState::Connected) {
      state = ModuleState::RadioOff;
      update();
    }
  }

  void set_enabled(bool on) override {
    if (on && !enabled && enable_block_ms != 0 && block) block(enable_block_ms);
    enabled = on;
    update();
  }
  void set_portal(bool on) override {
    if (on && !portal) ++portal_starts;
    portal = on;
    update();
  }
  void set_credentials(const Credentials& c) override {
    creds = c;
    has_creds = true;
    stored = c.persist;
    if (state == ModuleState::Connected) state = ModuleState::RadioOff;
    update();
  }
  void forget_credentials() override {
    has_creds = false;
    stored = false;
    creds = Credentials{};
    if (state == ModuleState::Connected) state = ModuleState::RadioOff;
    update();
  }
  bool has_credentials() override { return has_creds; }
  void reboot() override { ++reboots; }
  void describe(ModuleStatus* st) override {
    st->state = state;
    st->flags = status_flag::kImageChecked | status_flag::kImageOk;
    if (has_creds) st->flags |= status_flag::kHasCredentials;
    if (portal) st->flags |= status_flag::kPortalActive;
    st->rssi = state == ModuleState::Connected ? -52 : 0;
    st->channel = state == ModuleState::Connected ? 6 : 0;
    const std::uint8_t mac[6] = {0x5c, 0xcf, 0x7f, 0x01, 0x02, 0x03};
    std::memcpy(st->mac, mac, 6);
    st->ssid_len = has_creds ? creds.ssid_len : 0;
    std::memcpy(st->ssid, creds.ssid, st->ssid_len);
    st->ssid[st->ssid_len] = '\0';
  }
  bool transmit(const std::uint8_t* frame, std::size_t len) override {
    if (state != ModuleState::Connected || refuse_tx) return false;
    sent.emplace_back(frame, frame + len);
    return true;
  }
};

// The ESP8266 ROM loader, as far as programming flash needs it. The erase
// model is the fault Espressif documents: the ROM erases the sectors up to
// the next 64 KB boundary in addition to the count it was asked for.
struct FakeRom {
  explicit FakeRom(Wire& wire) : w(wire), flash(1u << 20, 0xFF) {}
  Wire& w;
  std::vector<std::uint8_t> flash;
  std::vector<std::uint8_t> pkt;
  bool in_pkt = false;
  bool esc = false;
  std::deque<std::pair<std::uint32_t, std::vector<std::uint8_t>>> due;
  std::uint32_t now = 0;

  int syncs = 0;
  int begins = 0;
  int blocks = 0;
  std::uint32_t erase_param = 0;
  std::uint32_t erased_from = 0;
  std::uint32_t erased_to = 0;
  std::uint32_t offset = 0;
  std::uint32_t block_size = 0;
  std::uint32_t erase_ms = 400;
  // Faults.
  int bad_status_at = -1;  // answer this block with a failure, once
  int silent_at = -1;      // never answer this block
  bool write_twice = false;
  bool bad_checksum_seen = false;

  void restart() {
    pkt.clear();
    in_pkt = esc = false;
    due.clear();
  }
  static std::uint32_t le32(const std::uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
  }
  void respond(std::uint8_t op, bool ok, std::uint32_t delay_ms) {
    std::vector<std::uint8_t> r = {0xC0, 0x01, op, 0x02, 0x00, 0, 0, 0, 0,
                                   static_cast<std::uint8_t>(ok ? 0 : 1),
                                   static_cast<std::uint8_t>(ok ? 0 : 7), 0xC0};
    due.emplace_back(now + delay_ms, std::move(r));
  }
  void handle() {
    if (pkt.size() < 8 || pkt[0] != 0x00) return;
    const std::uint8_t op = pkt[1];
    const std::size_t len = pkt[2] | (pkt[3] << 8);
    if (pkt.size() != 8 + len) return;
    const std::uint8_t* d = pkt.data() + 8;
    if (op == rom::kSync) {
      ++syncs;
      for (int i = 0; i < 8; ++i) respond(op, true, 2 + i);
    } else if (op == rom::kFlashBegin && len == 16) {
      ++begins;
      erase_param = le32(d);
      block_size = le32(d + 8);
      offset = le32(d + 12);
      const std::uint32_t first = offset / 4096;
      const std::uint32_t asked = (erase_param + 4095) / 4096;
      std::uint32_t head = 16 - (first % 16);
      if (head > asked) head = asked;
      erased_from = first * 4096;
      erased_to = (first + head + asked) * 4096;
      for (std::uint32_t a = erased_from; a < erased_to && a < flash.size(); ++a) {
        flash[a] = 0xFF;
      }
      respond(op, true, erase_ms);
    } else if (op == rom::kFlashData && len >= 16) {
      const std::uint32_t n = le32(d);
      const std::uint32_t seq = le32(d + 4);
      std::uint8_t sum = rom::kChecksumSeed;
      for (std::uint32_t i = 0; i < n && 16 + i < len; ++i) sum ^= d[16 + i];
      if (static_cast<int>(seq) == silent_at) return;
      if (static_cast<int>(seq) == bad_status_at) {
        bad_status_at = -1;
        respond(op, false, 5);
        return;
      }
      if (le32(pkt.data() + 4) != sum || n != block_size || len != 16 + n) {
        bad_checksum_seen = true;
        respond(op, false, 5);
        return;
      }
      const std::uint32_t at = offset + seq * block_size;
      for (std::uint32_t i = 0; i < n && at + i < flash.size(); ++i) {
        // NOR flash: a write can only clear bits.
        if (flash[at + i] != 0xFF && flash[at + i] != d[16 + i]) write_twice = true;
        flash[at + i] &= d[16 + i];
      }
      ++blocks;
      respond(op, true, 15);
    }
  }
  void step(std::uint32_t now_ms) {
    now = now_ms;
    while (!w.to_module.empty()) {
      std::uint8_t b = w.to_module.front();
      w.to_module.pop_front();
      if (b == 0xC0) {
        if (in_pkt && !pkt.empty()) handle();
        pkt.clear();
        in_pkt = true;
        esc = false;
        continue;
      }
      if (!in_pkt) continue;
      if (esc) {
        esc = false;
        b = (b == 0xDC) ? 0xC0 : (b == 0xDD) ? 0xDB : b;
      } else if (b == 0xDB) {
        esc = true;
        continue;
      }
      pkt.push_back(b);
    }
    while (!due.empty() && static_cast<std::int32_t>(now - due.front().first) >= 0) {
      for (std::uint8_t b : due.front().second) w.m_fifo.push_back(b);
      due.pop_front();
    }
  }
};

// Where the Arduino core's build tooling stores the image CRC, which the
// firmware reports as its build number (docs/wifi.md).
constexpr std::uint32_t kBuildOffset = 0x1014;

inline std::vector<std::uint8_t> make_image(std::uint32_t size,
                                            std::uint32_t build) {
  std::vector<std::uint8_t> img(size);
  std::uint32_t s = build * 2654435761u + 1;
  for (auto& b : img) {
    s = s * 1664525u + 1013904223u;
    b = static_cast<std::uint8_t>(s >> 24);
  }
  img[0] = rom::kImageMagic;
  img[kBuildOffset] = static_cast<std::uint8_t>(build);
  img[kBuildOffset + 1] = static_cast<std::uint8_t>(build >> 8);
  img[kBuildOffset + 2] = static_cast<std::uint8_t>(build >> 16);
  img[kBuildOffset + 3] = static_cast<std::uint8_t>(build >> 24);
  return img;
}

struct Module {
  Module(Wire& wire, HostSide& host_side)
      : w(wire), host(host_side), port(wire), rom(wire), tx(16384) {
    host.module = this;
  }
  enum class Mode { InReset, Rom, Firmware, Dead };
  Wire& w;
  HostSide& host;
  ModuleSide port;
  FakeRom rom;
  FakeRadio radio;
  std::vector<std::uint8_t> tx;
  std::unique_ptr<ModuleLink> link;
  Mode mode = Mode::Dead;
  bool present = true;  // false: no module, or a dead one
  bool booted = false;
  std::uint32_t real_ms = 0;
  std::uint32_t boot_ms = 0;
  int firmware_boots = 0;
  double uptime_scale = 1.0;  // not 1: the module reports a wrong uptime

  void install(const std::vector<std::uint8_t>& image) {
    std::memcpy(rom.flash.data(), image.data(), image.size());
  }
  std::uint32_t build() const {
    if (rom.flash[0] != rom::kImageMagic) return 0;
    return FakeRom::le32(rom.flash.data() + kBuildOffset);
  }
  void reset_changed(bool asserted) {
    if (asserted) {
      mode = Mode::InReset;
      w.m_fifo.clear();
      return;
    }
    start();
  }
  // Power-on, reset release, or the firmware restarting itself.
  void start() {
    w.m_fifo.clear();
    link.reset();
    radio.link = nullptr;
    radio.restart();
    w.module_autobaud = false;
    w.module_div = kModuleBaseDivider;
    if (!present) {
      mode = Mode::Dead;
    } else if (host.boot_low) {
      mode = Mode::Rom;
      w.module_autobaud = true;
      rom.restart();
    } else if (build() != 0) {
      mode = Mode::Firmware;
      booted = false;
      boot_ms = real_ms;
      ++firmware_boots;
      // The ROM's boot text at 74880 baud, as the board's UART hears it.
      for (int i = 0; i < 60; ++i) w.to_host.push_back(w.noise());
    } else {
      mode = Mode::Dead;
    }
  }
  void step(std::uint32_t now_real_ms) {
    real_ms = now_real_ms;
    switch (mode) {
      case Mode::InReset:
      case Mode::Dead:
        w.to_module.clear();
        break;
      case Mode::Rom:
        rom.step(real_ms);
        break;
      case Mode::Firmware: {
        if (real_ms - boot_ms < 250) {
          w.to_module.clear();
          break;
        }
        const std::uint32_t t =
            static_cast<std::uint32_t>((real_ms - boot_ms) * uptime_scale);
        if (!booted) {
          booted = true;
          link.reset(new ModuleLink(port, radio, tx.data(), tx.size(), build()));
          radio.link = link.get();
          link->begin(t);
        }
        radio.tick(t);
        link->poll(t);
        break;
      }
    }
  }
};

inline void HostSide::set_reset(bool asserted) {
  if (asserted == reset) return;
  reset = asserted;
  if (!asserted) ++reset_releases;
  if (module) module->reset_changed(asserted);
}

// The whole bench: wire, board side, module. clock_error is how far the
// board's oscillator is off (+0.02: two percent fast); it scales both the
// board's UART clock and its idea of a millisecond.
struct Bench {
  explicit Bench(double clock_error = 0.0)
      : host(wire), module(wire, host), error(clock_error) {
    wire.host_clock_hz = 45000000.0 * (1.0 + clock_error);
    // While the module is stuck in a blocking call, the wire and the board
    // carry on.
    module.radio.block = [this](std::uint32_t ms) {
      for (std::uint32_t i = 0; i < ms; ++i) {
        ++real_ms;
        wire.step_ms();
        if (board) board(host_now());
      }
      module.real_ms = real_ms;
    };
  }
  Wire wire;
  HostSide host;
  Module module;
  double error;
  std::uint32_t real_ms = 0;
  std::uint32_t host_base = 5000;
  std::uint32_t error_since = 0;
  std::function<void(std::uint32_t)> board;  // the board's poll, while running

  std::uint32_t host_now() const {
    return host_base + static_cast<std::uint32_t>((real_ms - error_since) * (1.0 + error));
  }
  // The board moves to another oscillator. Its milliseconds go on from here.
  void set_clock_error(double e) {
    host_base = host_now();
    error_since = real_ms;
    error = e;
    wire.host_clock_hz = 45000000.0 * (1.0 + e);
  }
  template <typename Fn>
  void run(std::uint32_t ms, Fn&& each) {
    board = [&each](std::uint32_t now) { each(now); };
    for (std::uint32_t i = 0; i < ms; ++i) {
      ++real_ms;
      wire.step_ms();
      module.step(real_ms);
      each(host_now());
    }
    board = nullptr;
  }
  // Runs until done() or the time is up; returns whether done() came true.
  template <typename Fn, typename Pred>
  bool run_until(std::uint32_t max_ms, Fn&& each, Pred&& done) {
    board = [&each](std::uint32_t now) { each(now); };
    bool reached = false;
    for (std::uint32_t i = 0; i < max_ms && !reached; ++i) {
      ++real_ms;
      wire.step_ms();
      module.step(real_ms);
      each(host_now());
      reached = done();
    }
    board = nullptr;
    return reached;
  }
};

}  // namespace sim
