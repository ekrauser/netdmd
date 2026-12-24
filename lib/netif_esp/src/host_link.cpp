#include "netif_esp/host_link.h"

#include <cstring>

namespace netif_esp {

using namespace link_timing;

namespace {

// Seconds to stay Absent before the next attempt, by attempt number.
// How far the base-rate divider is moved on each probing step. A larger
// divider is a slower rate: it suits a clock that runs fast.
const std::int32_t kProbeSkew[kProbeSteps] = {0, kProbeSkewPpm, -kProbeSkewPpm};

std::uint32_t absent_backoff_ms(std::uint8_t attempt) {
  switch (attempt) {
    case 0: return 10000;
    case 1: return 30000;
    case 2: return 60000;
    default: return 300000;
  }
}

}  // namespace

HostLink::HostLink(HostPort& port, std::uint8_t* tx_storage,
                   std::size_t tx_capacity)
    : port_(port), tx_(tx_storage, tx_capacity), writer_(tx_) {}

void HostLink::begin(std::uint32_t now_ms) {
  now_ = now_ms;
  wanted_ = false;
  stop();
}

void HostLink::set_wanted(bool wanted, std::uint32_t now_ms) {
  now_ = now_ms;
  if (wanted == wanted_) return;
  wanted_ = wanted;
  if (!wanted) {
    stop();
    return;
  }
  clock_changed(now_ms);
}

void HostLink::clock_changed(std::uint32_t now_ms) {
  now_ = now_ms;
  if (!wanted_) return;
  failures_ = 0;
  absences_ = 0;
  ceiling_ = cfg_.max_baud;
  start_reset();
}

void HostLink::set_radio(bool on) {
  if (on == radio_) return;
  radio_ = on;
  next_hello_ = now_;  // tell it now
}

bool HostLink::carrier() const {
  return state_ == LinkState::Up && module_.state == ModuleState::Connected;
}

void HostLink::enter(LinkState s) {
  state_ = s;
  state_since_ = now_;
}

void HostLink::stop() {
  port_.set_boot_select(false);
  port_.set_reset(true);
  tx_.clear();
  rx_.reset();
  eth_open_ = false;
  module_seen_ = false;
  module_ = ModuleStatus{};
  fault_ = LinkFault::None;
  enter(LinkState::Disabled);
}

void HostLink::start_reset() {
  port_.set_boot_select(false);
  port_.set_reset(true);
  tx_.clear();
  rx_.reset();
  eth_open_ = false;
  module_seen_ = false;
  module_ = ModuleStatus{};
  ratio_.reset();
  // Always from the nominal clock. An earlier measurement is not carried
  // over: if it was wrong, the link would never find the module again.
  base_ = base_plan(cfg_.uart_clock_hz);
  port_.set_flow_control(true);
  port_.set_divider(base_.host_divider);
  current_baud_ = base_.baud;
  pending_base_divider_ = 0;
  ++stats_.resets;
  enter(LinkState::Resetting);
}

void HostLink::go_absent(LinkFault why) {
  fault_ = why;
  // Held in reset while waiting: whatever firmware is on the module, it does
  // not get to run its own access point in the meantime.
  port_.set_reset(true);
  tx_.clear();
  rx_.reset();
  eth_open_ = false;
  module_seen_ = false;
  module_.state = ModuleState::RadioOff;
  absent_wait_ms_ = absent_backoff_ms(absences_);
  if (absences_ < 255) ++absences_;
  failures_ = 0;
  enter(LinkState::Absent);
}

void HostLink::fail(LinkFault why) {
  // A failure of the rate itself halves the ceiling for the rest of this
  // power cycle: not getting to a raised rate, or damaged frames at one.
  // Plain silence is not the rate's fault. A module that restarted is back
  // at the base rate and cannot hear the board, so nothing arrives, damaged
  // or not; a rate that has gone bad shows as frames that fail their check.
  std::uint32_t rate = 0;
  if (state_ == LinkState::SwitchingBaud || state_ == LinkState::Verifying) {
    rate = plan_.baud;
  } else if (state_ == LinkState::Up && current_baud_ > base_.baud) {
    const bool damaged = rx_.errors() != errors_at_last_rx_;
    if (why == LinkFault::Degraded || (why == LinkFault::Silent && damaged)) {
      rate = current_baud_;
    }
  }
  if (rate != 0) {
    ceiling_ = rate / 2 > kBaseBaud ? rate / 2 : kBaseBaud;
  }
  if (++failures_ >= kMaxFailures) {
    go_absent(why);
    return;
  }
  fault_ = why;
  start_reset();
}

void HostLink::enter_up() {
  enter(LinkState::Up);
  fault_ = LinkFault::None;
  next_hello_ = now_;
  last_rx_ = now_;
  last_tx_progress_ = now_;
  window_start_ = now_;
  window_errors_ = rx_.errors();
  window_module_errors_ = module_.rx_errors;
  creds_dirty_ = have_creds_;
  creds_sent_at_ = now_ - 1000;
}

void HostLink::apply_probe_skew() {
  const std::uint32_t div =
      apply_ppm(base_.host_divider, kProbeSkew[probe_step_]);
  port_.set_divider(div);
}

// True if the measurement agrees with what probing already showed: the UART
// worked with the divider moved by kProbeSkew[probe_step_], so the clock's
// error is within a UART's tolerance of that.
bool HostLink::estimate_usable() const {
  if (!ratio_.valid()) return false;
  const std::int32_t off = ratio_.ppm() - kProbeSkew[probe_step_];
  return off <= kProbeConsistencyPpm && off >= -kProbeConsistencyPpm;
}

void HostLink::choose_rate() {
  // Without a usable measurement, the probing step that worked is the best
  // knowledge there is.
  clock_ppm_ = estimate_usable() ? ratio_.ppm() : kProbeSkew[probe_step_];
  const std::uint32_t clock = apply_ppm(cfg_.uart_clock_hz, clock_ppm_);
  const std::uint32_t limit = cfg_.max_baud < ceiling_ ? cfg_.max_baud : ceiling_;
  plan_ = plan_baud(clock, limit);
  if (plan_.module_divider >= kModuleBaseDivider) {
    // Staying at the base rate, with the divider moved from the probing
    // step's to the one for the clock as measured, once the line is quiet.
    pending_base_divider_ = plan_.host_divider;
    enter_up();
    return;
  }
  baud_acked_ = false;
  baud_tries_ = 0;
  send_set_baud();
  enter(LinkState::SwitchingBaud);
}

bool HostLink::send_hello() {
  Hello h;
  h.flags = radio_ ? hello_flag::kRadioOn : 0;
  if (cfg_.portal_allowed) h.flags |= hello_flag::kPortalAllowed;
  // Frames from the air are wanted only once the link is up.
  if (state_ == LinkState::Up) h.flags |= hello_flag::kForward;
  std::uint8_t buf[kHelloLen];
  const std::size_t n = encode_hello(h, buf, sizeof(buf));
  return writer_.send(MsgType::Hello, buf, n);
}

bool HostLink::send_set_baud() {
  std::uint8_t buf[4];
  const std::size_t n = encode_u32(plan_.module_divider, buf, sizeof(buf));
  return writer_.send(MsgType::SetBaud, buf, n);
}

void HostLink::hello_tick(std::uint32_t interval_ms) {
  if (static_cast<std::int32_t>(now_ - next_hello_) < 0) return;
  // If the queue is full the Hello is tried again on the next poll.
  if (send_hello()) next_hello_ = now_ + interval_ms;
}

void HostLink::poll(std::uint32_t now_ms) {
  now_ = now_ms;
  if (state_ == LinkState::Disabled) return;
  pump_rx();
  step();
  pump_tx();
}

void HostLink::pump_rx() {
  std::uint8_t buf[128];
  for (int i = 0; i < 128; ++i) {
    const std::size_t n = port_.read(buf, sizeof(buf));
    if (n == 0) break;
    // Until the module firmware runs, the line carries the ROM's boot text.
    if (state_ == LinkState::Resetting || state_ == LinkState::Booting ||
        state_ == LinkState::Absent) {
      continue;
    }
    rx_.feed(buf, n, *this);
    if (state_ == LinkState::Disabled) break;
  }
}

void HostLink::pump_tx() {
  if (state_ == LinkState::Resetting || state_ == LinkState::Booting ||
      state_ == LinkState::Absent || state_ == LinkState::Disabled) {
    return;
  }
  for (;;) {
    const std::uint8_t* p = nullptr;
    const std::size_t n = tx_.peek(&p);
    if (n == 0) break;
    const std::size_t took = port_.write(p, n);
    if (took == 0) break;
    tx_.consume(took);
    last_tx_progress_ = now_;
  }
  if (tx_.empty()) last_tx_progress_ = now_;
}

void HostLink::step() {
  switch (state_) {
    case LinkState::Disabled:
      break;

    case LinkState::Resetting:
      if (since() >= kResetPulseMs) {
        port_.set_reset(false);
        enter(LinkState::Booting);
      }
      break;

    case LinkState::Booting:
      if (since() >= kBootMs) {
        rx_.reset();
        probe_step_ = 0;
        apply_probe_skew();
        next_hello_ = now_;
        last_rx_ = now_;
        enter(LinkState::Probing);
      }
      break;

    case LinkState::Probing:
      if (since() >= kProbeStepMs * (probe_step_ + 1u)) {
        if (++probe_step_ >= kProbeSteps) {
          go_absent(LinkFault::NoAnswer);
          break;
        }
        apply_probe_skew();
      }
      hello_tick(kFastHelloMs);
      break;

    case LinkState::Calibrating:
      if (now_ - last_rx_ >= kSilenceMs) {
        fail(LinkFault::Silent);
        break;
      }
      // The estimate is wanted, not required.
      if ((since() >= kCalibrateMs && estimate_usable()) ||
          since() >= 3 * kCalibrateMs) {
        choose_rate();
        break;
      }
      hello_tick(kFastHelloMs);
      break;

    case LinkState::SwitchingBaud:
      if (baud_acked_ && tx_.empty() && port_.tx_idle()) {
        port_.set_divider(plan_.host_divider);
        current_baud_ = plan_.baud;
        rx_.reset();
        next_hello_ = now_ + kSettleMs;
        enter(LinkState::Verifying);
      } else if (since() >= kBaudAckMs) {
        if (baud_acked_) {
          // Acknowledged, but the board's own transmitter never went idle.
          fail(LinkFault::TxStalled);
        } else if (++baud_tries_ >= 2) {
          fail(LinkFault::BaudRefused);
        } else {
          send_set_baud();
          state_since_ = now_;
        }
      }
      break;

    case LinkState::Verifying:
      if (since() >= kVerifyMs) {
        fail(LinkFault::BaudUnverified);
        break;
      }
      hello_tick(kVerifyHelloMs);
      break;

    case LinkState::Up:
      step_up();
      break;

    case LinkState::Absent:
      if (since() >= absent_wait_ms_) start_reset();
      break;
  }
}

void HostLink::step_up() {
  const bool portal = (module_.flags & status_flag::kPortalActive) != 0;
  if (now_ - last_rx_ >= (portal ? kPortalSilenceMs : kSilenceMs)) {
    fail(LinkFault::Silent);
    return;
  }
  if (pending_base_divider_ != 0 && tx_.empty() && port_.tx_idle()) {
    port_.set_divider(pending_base_divider_);
    pending_base_divider_ = 0;
  }
  if (!tx_.empty() && now_ - last_tx_progress_ >= kTxStallMs) {
    fail(LinkFault::TxStalled);
    return;
  }
  if (now_ - window_start_ >= kErrorWindowMs) {
    const std::uint32_t errors =
        (rx_.errors() - window_errors_) +
        static_cast<std::uint16_t>(module_.rx_errors - window_module_errors_);
    if (errors >= kErrorLimit) {
      fail(LinkFault::Degraded);
      return;
    }
    window_start_ = now_;
    window_errors_ = rx_.errors();
    window_module_errors_ = module_.rx_errors;
  }
  if (since() >= kStableMs) {
    failures_ = 0;
    absences_ = 0;
  }

  if (forget_pending_) {
    const std::uint8_t op = static_cast<std::uint8_t>(Command::ForgetCredentials);
    if (writer_.send(MsgType::Command, &op, 1)) forget_pending_ = false;
  } else if (creds_dirty_ && have_creds_ && now_ - creds_sent_at_ >= 1000) {
    std::uint8_t buf[kCredentialsMaxLen];
    const std::size_t n = encode_credentials(creds_, buf, sizeof(buf));
    if (n != 0 && writer_.send(MsgType::SetCredentials, buf, n)) {
      creds_dirty_ = false;
      creds_sent_at_ = now_;
    }
    std::memset(buf, 0, sizeof(buf));
  }

  hello_tick(kHelloMs);
}

void HostLink::on_frame(MsgType type, const std::uint8_t* payload,
                        std::size_t len) {
  last_rx_ = now_;
  errors_at_last_rx_ = rx_.errors();
  switch (type) {
    case MsgType::Status: {
      ModuleStatus st;
      if (decode_status(payload, len, &st)) on_status(st);
      break;
    }
    case MsgType::BaudAck: {
      std::uint32_t div = 0;
      if (state_ == LinkState::SwitchingBaud && decode_u32(payload, len, &div) &&
          div == plan_.module_divider) {
        baud_acked_ = true;
      }
      break;
    }
    case MsgType::Ethernet:
      if (state_ == LinkState::Up && len >= kMinEthFrame && listener_) {
        ++stats_.eth_rx;
        listener_->on_ethernet(payload, len);
      }
      break;
    case MsgType::Log:
      if (listener_) {
        listener_->on_module_log(reinterpret_cast<const char*>(payload), len);
      }
      break;
    default:
      break;
  }
}

void HostLink::on_status(const ModuleStatus& st) {
  module_ = st;
  module_seen_ = true;
  switch (state_) {
    case LinkState::Probing:
      if (st.proto != kProtoVersion) {
        go_absent(LinkFault::WrongProtocol);
        return;
      }
      ratio_.reset();
      ratio_.add(now_, st.uptime_ms);
      next_hello_ = now_ + kFastHelloMs;
      enter(LinkState::Calibrating);
      break;
    case LinkState::Calibrating:
      ratio_.add(now_, st.uptime_ms);
      break;
    case LinkState::Verifying:
      enter_up();
      break;
    case LinkState::Up:
      // A module that has lost its network (it restarted, or it was told to
      // keep the credentials in RAM only) gets it again.
      if (have_creds_ && (st.flags & status_flag::kHasCredentials) == 0 &&
          now_ - creds_sent_at_ >= 2000) {
        creds_dirty_ = true;
      }
      break;
    default:
      break;
  }
}

bool HostLink::send_ethernet(const std::uint8_t* frame, std::size_t len) {
  eth_begin();
  eth_write(frame, len);
  return eth_end();
}

void HostLink::eth_begin() {
  eth_open_ = carrier();
  if (eth_open_) writer_.begin(MsgType::Ethernet);
}

void HostLink::eth_write(const std::uint8_t* data, std::size_t len) {
  if (eth_open_) writer_.write(data, len);
}

bool HostLink::eth_end() {
  const bool ok = eth_open_ && writer_.end();
  eth_open_ = false;
  if (ok) {
    ++stats_.eth_tx;
  } else {
    ++stats_.eth_tx_dropped;
  }
  return ok;
}

bool HostLink::set_credentials(const char* ssid, const char* passphrase,
                               bool persist) {
  Credentials c;
  if (!make_credentials(ssid, passphrase, persist, &c)) return false;
  creds_ = c;
  have_creds_ = true;
  creds_dirty_ = true;
  forget_pending_ = false;
  return true;
}

void HostLink::forget_credentials() {
  creds_ = Credentials{};
  have_creds_ = false;
  creds_dirty_ = false;
  forget_pending_ = true;
}

}  // namespace netif_esp
