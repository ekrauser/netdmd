// The board's side of the link: brings the module up, agrees a baud rate,
// keeps a heartbeat, carries Ethernet frames, and recovers by itself.
//
// Everything is driven by poll(now_ms) and nothing in here waits. With the
// module missing, blank or dead the state settles in Absent and the caller
// loses a few microseconds per poll.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netif_esp/baud.h"
#include "netif_esp/frame.h"
#include "netif_esp/port.h"
#include "netif_esp/protocol.h"

namespace netif_esp {

namespace link_timing {
constexpr std::uint32_t kResetPulseMs = 20;
// Reset release to the module firmware listening. The ESP-12 has an RC on its
// reset pin and the ROM prints at 74880 baud first; all of it is discarded.
constexpr std::uint32_t kBootMs = 400;
constexpr std::uint32_t kFastHelloMs = 200;
// Probing tries the base rate, then 2.5 percent slow, then 2.5 percent fast,
// in case the board's clock is far off.
constexpr std::uint32_t kProbeStepMs = 1200;
constexpr int kProbeSteps = 3;
constexpr std::int32_t kProbeSkewPpm = 25000;
// A clock measurement further than this from the probing step that worked is
// a broken measurement: the UART would not have worked at all.
constexpr std::int32_t kProbeConsistencyPpm = 40000;
constexpr std::uint32_t kCalibrateMs = 2000;
constexpr std::uint32_t kBaudAckMs = 400;
constexpr std::uint32_t kSettleMs = 30;
constexpr std::uint32_t kVerifyHelloMs = 100;
constexpr std::uint32_t kVerifyMs = 1000;
constexpr std::uint32_t kHelloMs = 1000;
constexpr std::uint32_t kSilenceMs = 3500;
// While the module serves its setup page, its web server can hold its main
// loop for a client's 5 s read timeout (ESP8266WiFi, WiFiClient).
constexpr std::uint32_t kPortalSilenceMs = 12000;
constexpr std::uint32_t kTxStallMs = 2000;
constexpr std::uint32_t kErrorWindowMs = 10000;
constexpr std::uint32_t kErrorLimit = 16;
constexpr std::uint32_t kStableMs = 60000;
constexpr int kMaxFailures = 4;
// Module side.
constexpr std::uint32_t kDrainHoldMs = 3;
constexpr std::uint32_t kUnverifiedMs = 1500;
constexpr std::uint32_t kHostSilenceMs = 3500;
constexpr std::uint32_t kPortalWindowMs = 600000;
}  // namespace link_timing

enum class LinkState : std::uint8_t {
  Disabled,       // not wanted: the module is held in reset
  Resetting,      // reset pulse
  Booting,        // waiting for the module firmware to start
  Probing,        // sending Hello, no answer yet
  Calibrating,    // measuring the board's clock against the module's
  SwitchingBaud,  // SetBaud sent, waiting for the acknowledgement
  Verifying,      // at the new rate, waiting for the first answer
  Up,             // heartbeat running
  Absent,         // nothing usable answered: held in reset, retried later
};

enum class LinkFault : std::uint8_t {
  None,
  NoAnswer,        // nothing spoke the protocol: no module, or other firmware
  WrongProtocol,   // module firmware of another protocol version
  Silent,          // the heartbeat stopped
  BaudRefused,     // no acknowledgement of SetBaud
  BaudUnverified,  // no answer at the new rate
  Degraded,        // too many damaged frames
  TxStalled,       // the module's flow control never let the board send
};

class LinkListener {
 public:
  virtual ~LinkListener() = default;
  // One Ethernet frame from the air. Valid only during the call.
  virtual void on_ethernet(const std::uint8_t* frame, std::size_t len) = 0;
  // A line of text from the module firmware, not NUL terminated.
  virtual void on_module_log(const char* text, std::size_t len) {}
};

struct HostLinkConfig {
  // The clock that feeds the board's UART divider, as configured (nominal).
  std::uint32_t uart_clock_hz = 45000000;
  std::uint32_t max_baud = 2500000;
  // Lets an unconfigured module open its setup access point.
  bool portal_allowed = true;
};

struct HostLinkStats {
  std::uint32_t eth_rx = 0;
  std::uint32_t eth_tx = 0;
  std::uint32_t eth_tx_dropped = 0;
  std::uint32_t resets = 0;
};

class HostLink : private FrameHandler {
 public:
  HostLink(HostPort& port, std::uint8_t* tx_storage, std::size_t tx_capacity);

  void configure(const HostLinkConfig& cfg) { cfg_ = cfg; }
  void set_listener(LinkListener* listener) { listener_ = listener; }

  // Puts the module in reset. Call once before the first poll().
  void begin(std::uint32_t now_ms);
  // false holds the module in reset; true starts bringing the link up.
  void set_wanted(bool wanted, std::uint32_t now_ms);
  bool wanted() const { return wanted_; }
  // The board's clock has changed its rate: start again, measure it, and
  // choose the link's rate from the top. What was learned at the old rate
  // does not count.
  void clock_changed(std::uint32_t now_ms);
  // false brings the link up with the module's radio left off: enough to ask
  // which firmware it runs. Default true.
  void set_radio(bool on);
  void poll(std::uint32_t now_ms);

  LinkState state() const { return state_; }
  // Why the link last went down or failed to come up.
  LinkFault fault() const { return fault_; }
  // Up and the module is associated: Ethernet frames flow.
  bool carrier() const;
  // The module's last Status. Meaningful once module_seen().
  const ModuleStatus& module() const { return module_; }
  bool module_seen() const { return module_seen_; }
  std::uint32_t baud() const { return current_baud_; }
  // Measured error of the board's clock; 0 until measured.
  std::int32_t clock_ppm() const { return clock_ppm_; }
  std::uint32_t rx_errors() const { return rx_.errors(); }
  const HostLinkStats& stats() const { return stats_; }

  // Queues one Ethernet frame for the air. False if there is no carrier or
  // no room; the frame is then dropped, as on any network interface.
  bool send_ethernet(const std::uint8_t* frame, std::size_t len);
  // The same for a frame that arrives in pieces.
  void eth_begin();
  void eth_write(const std::uint8_t* data, std::size_t len);
  bool eth_end();

  // Hands the module a network to join. The copy kept here is pushed again
  // whenever the module reports it has none. False if the values are not
  // usable (protocol.h, make_credentials).
  bool set_credentials(const char* ssid, const char* passphrase, bool persist);
  // Makes the module erase its stored network, and drops the copy kept here.
  void forget_credentials();

 private:
  void on_frame(MsgType type, const std::uint8_t* payload,
                std::size_t len) override;
  void on_status(const ModuleStatus& st);
  void enter(LinkState s);
  void stop();
  void start_reset();
  void fail(LinkFault why);
  void go_absent(LinkFault why);
  void enter_up();
  void choose_rate();
  bool estimate_usable() const;
  void apply_probe_skew();
  void pump_rx();
  void pump_tx();
  void step();
  void step_up();
  void hello_tick(std::uint32_t interval_ms);
  bool send_hello();
  bool send_set_baud();
  std::uint32_t since() const { return now_ - state_since_; }

  HostPort& port_;
  ByteRing tx_;
  FrameWriter writer_;
  FrameReceiver rx_;
  HostLinkConfig cfg_;
  LinkListener* listener_ = nullptr;

  LinkState state_ = LinkState::Disabled;
  LinkFault fault_ = LinkFault::None;
  bool wanted_ = false;
  bool radio_ = true;
  std::uint32_t now_ = 0;
  std::uint32_t state_since_ = 0;
  std::uint32_t next_hello_ = 0;
  std::uint32_t last_rx_ = 0;
  std::uint32_t errors_at_last_rx_ = 0;
  std::uint32_t last_tx_progress_ = 0;

  ModuleStatus module_;
  bool module_seen_ = false;

  ClockRatio ratio_;
  std::int32_t clock_ppm_ = 0;
  BaudPlan base_;
  BaudPlan plan_;
  std::uint32_t current_baud_ = kBaseBaud;
  std::uint32_t pending_base_divider_ = 0;
  std::uint32_t ceiling_ = 0;
  bool eth_open_ = false;
  bool baud_acked_ = false;
  std::uint8_t baud_tries_ = 0;
  std::uint8_t probe_step_ = 0;
  std::uint8_t failures_ = 0;
  std::uint8_t absences_ = 0;
  std::uint32_t absent_wait_ms_ = 0;

  Credentials creds_;
  bool have_creds_ = false;
  bool creds_dirty_ = false;
  bool forget_pending_ = false;
  std::uint32_t creds_sent_at_ = 0;

  std::uint32_t window_start_ = 0;
  std::uint32_t window_errors_ = 0;
  std::uint16_t window_module_errors_ = 0;

  HostLinkStats stats_;
};

}  // namespace netif_esp
