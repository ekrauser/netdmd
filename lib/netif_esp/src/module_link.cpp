#include "netif_esp/module_link.h"

#include <cstring>

#include "netif_esp/host_link.h"  // link_timing

namespace netif_esp {

using namespace link_timing;

namespace {
// Fastest rate the module accepts: the smallest divider at or below the
// documented maximum.
constexpr std::uint32_t kMinDivider =
    (kModuleUartClockHz + kModuleMaxBaud - 1) / kModuleMaxBaud;
}  // namespace

ModuleLink::ModuleLink(SerialPort& port, Radio& radio, std::uint8_t* tx_storage,
                       std::size_t tx_capacity, std::uint32_t fw_build)
    : port_(port),
      radio_(radio),
      tx_(tx_storage, tx_capacity),
      writer_(tx_),
      fw_build_(fw_build) {}

void ModuleLink::begin(std::uint32_t now_ms) {
  now_ = now_ms;
  port_.set_divider(kModuleBaseDivider);
  divider_ = kModuleBaseDivider;
  sw_ = Switch::Steady;
  host_alive_ = false;
  radio_on_ = false;
  want_radio_on_ = false;
  forward_ = false;
  credentials_pending_ = false;
  forget_pending_ = false;
  portal_on_ = false;
  tx_.clear();
  rx_.reset();
  radio_.set_portal(false);
  radio_.set_enabled(false);
}

void ModuleLink::poll(std::uint32_t now_ms) {
  now_ = now_ms;

  std::uint8_t buf[128];
  for (int i = 0; i < 32; ++i) {
    const std::size_t n = port_.read(buf, sizeof(buf));
    if (n == 0) break;
    rx_.feed(buf, n, *this);
  }

  if (host_alive_ && now_ - last_hello_ >= kHostSilenceMs) host_lost();

  switch (sw_) {
    case Switch::Steady:
      break;
    case Switch::AckQueued:
      // The acknowledgement must leave at the old rate, whole.
      if (tx_.empty() && port_.tx_idle()) {
        sw_ = Switch::Hold;
        sw_since_ = now_;
      } else if (now_ - sw_since_ >= kUnverifiedMs) {
        sw_ = Switch::Steady;  // it never left: stay at this rate
      }
      break;
    case Switch::Hold:
      if (now_ - sw_since_ >= kDrainHoldMs) {
        port_.set_divider(pending_divider_);
        divider_ = pending_divider_;
        rx_.reset();
        sw_ = Switch::Unverified;
        sw_since_ = now_;
      }
      break;
    case Switch::Unverified:
      // The host has to be heard at the new rate, or it never got there.
      if (now_ - sw_since_ >= kUnverifiedMs) revert_base();
      break;
  }

  if (status_due_ && host_alive_ &&
      (sw_ == Switch::Steady || sw_ == Switch::Unverified)) {
    send_status();
  }
  pump_tx();
  // Last, because it can take long.
  apply_radio();
}

void ModuleLink::apply_radio() {
  if (want_radio_on_ != radio_on_) {
    radio_on_ = want_radio_on_;
    radio_.set_enabled(radio_on_);
    status_due_ = true;
  }
  if (forget_pending_) {
    forget_pending_ = false;
    radio_.forget_credentials();
    status_due_ = true;
  }
  if (credentials_pending_) {
    credentials_pending_ = false;
    radio_.set_credentials(credentials_);
    credentials_ = Credentials{};  // do not keep the passphrase
    status_due_ = true;
  }
  update_portal();
}

bool ModuleLink::pump_tx() {
  if (sw_ == Switch::Hold) return false;
  for (;;) {
    const std::uint8_t* p = nullptr;
    const std::size_t n = tx_.peek(&p);
    if (n == 0) return false;
    const std::size_t took = port_.write(p, n);
    if (took == 0) return true;
    tx_.consume(took);
  }
}

bool ModuleLink::from_air(const std::uint8_t* frame, std::size_t len) {
  if (!host_alive_ || !forward_ || !radio_on_ || sw_ != Switch::Steady) {
    return false;
  }
  if (len < kMinEthFrame || len > kMaxEthFrame) return false;
  if (!writer_.send(MsgType::Ethernet, frame, len)) {
    ++dropped_to_host_;
    return false;
  }
  return true;
}

void ModuleLink::log(const char* text) {
  if (!host_alive_ || sw_ != Switch::Steady) return;
  std::size_t n = std::strlen(text);
  if (n > 200) n = 200;
  writer_.send(MsgType::Log, reinterpret_cast<const std::uint8_t*>(text), n);
}

void ModuleLink::on_frame(MsgType type, const std::uint8_t* payload,
                          std::size_t len) {
  if (sw_ == Switch::Unverified) sw_ = Switch::Steady;
  switch (type) {
    case MsgType::Hello:
      on_hello(payload, len);
      break;
    case MsgType::SetBaud:
      on_set_baud(payload, len);
      break;
    case MsgType::SetCredentials:
      if (decode_credentials(payload, len, &credentials_)) {
        credentials_pending_ = true;
        forget_pending_ = false;
      }
      break;
    case MsgType::Command:
      if (len >= 1) {
        if (payload[0] == static_cast<std::uint8_t>(Command::ForgetCredentials)) {
          forget_pending_ = true;
          credentials_pending_ = false;
          credentials_ = Credentials{};
        } else if (payload[0] == static_cast<std::uint8_t>(Command::Reboot)) {
          radio_.reboot();
        }
      }
      break;
    case MsgType::Ethernet:
      if (!radio_on_ || len < kMinEthFrame || !radio_.transmit(payload, len)) {
        ++dropped_to_air_;
      }
      break;
    default:
      break;
  }
}

void ModuleLink::on_hello(const std::uint8_t* payload, std::size_t len) {
  Hello h;
  if (!decode_hello(payload, len, &h)) return;
  last_hello_ = now_;
  host_alive_ = true;
  status_due_ = true;
  // A host of another protocol version gets a Status, which tells it ours,
  // and nothing else.
  if (h.proto != kProtoVersion) return;

  portal_allowed_ = (h.flags & hello_flag::kPortalAllowed) != 0;
  if (!portal_allowed_) portal_expired_ = false;
  want_radio_on_ = (h.flags & hello_flag::kRadioOn) != 0;
  forward_ = (h.flags & hello_flag::kForward) != 0;
}

void ModuleLink::on_set_baud(const std::uint8_t* payload, std::size_t len) {
  std::uint32_t div = 0;
  if (!decode_u32(payload, len, &div)) return;
  if (div < kMinDivider || div > kModuleBaseDivider) return;
  if (sw_ != Switch::Steady) return;
  std::uint8_t buf[4];
  const std::size_t n = encode_u32(div, buf, sizeof(buf));
  if (!writer_.send(MsgType::BaudAck, buf, n)) return;
  pending_divider_ = div;
  sw_ = Switch::AckQueued;
  sw_since_ = now_;
}

void ModuleLink::host_lost() {
  host_alive_ = false;
  want_radio_on_ = false;  // applied at the end of this poll
  forward_ = false;
  tx_.clear();
  revert_base();
}

void ModuleLink::revert_base() {
  if (divider_ != kModuleBaseDivider) {
    port_.set_divider(kModuleBaseDivider);
    divider_ = kModuleBaseDivider;
    rx_.reset();
    tx_.clear();
  }
  sw_ = Switch::Steady;
}

// The setup access point runs only while the host allows it, the radio is
// wanted and there is no network to join, and for at most ten minutes. After
// that it stays off until the module restarts or the host withdraws and
// renews its permission.
void ModuleLink::update_portal() {
  const bool want = host_alive_ && radio_on_ && portal_allowed_ &&
                    !portal_expired_ && !radio_.has_credentials();
  if (want && !portal_on_) {
    portal_on_ = true;
    portal_since_ = now_;
    radio_.set_portal(true);
    status_due_ = true;
  } else if (portal_on_) {
    const bool timed_out = now_ - portal_since_ >= kPortalWindowMs;
    if (!want || timed_out) {
      if (want && timed_out) portal_expired_ = true;
      portal_on_ = false;
      radio_.set_portal(false);
      status_due_ = true;
    }
  }
}

void ModuleLink::send_status() {
  ModuleStatus st;
  radio_.describe(&st);
  st.proto = kProtoVersion;
  st.fw_build = fw_build_;
  st.uptime_ms = now_;
  st.dropped_to_host = dropped_to_host_;
  st.dropped_to_air = dropped_to_air_;
  st.rx_errors = static_cast<std::uint16_t>(rx_.errors());
  if (!radio_on_) st.state = ModuleState::RadioOff;
  std::uint8_t buf[kStatusMaxLen];
  const std::size_t n = encode_status(st, buf, sizeof(buf));
  if (n != 0 && writer_.send(MsgType::Status, buf, n)) status_due_ = false;
}

}  // namespace netif_esp
