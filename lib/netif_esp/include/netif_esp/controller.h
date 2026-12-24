// Owns the link and the ROM loader, which share the UART and the pins, and
// decides when the module is reprogrammed.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netif_esp/host_link.h"
#include "netif_esp/rom_loader.h"

namespace netif_esp {

struct ControllerConfig {
  HostLinkConfig link;
  // The module firmware to program, and its build number. Null: the board
  // cannot program the module.
  ImageSource* image = nullptr;
  std::uint32_t image_build = 0;
  // Program the module without being asked when it does not answer, or
  // answers with another build. At most once per power cycle.
  bool auto_update = false;
};

enum class UpdateState : std::uint8_t {
  None,
  Running,
  Written,  // every block acknowledged; the link is coming back up
  Failed,
};

// Bringing the module to the configured image: start_check().
enum class CheckState : std::uint8_t {
  None,
  Running,
  Matches,  // it runs the image, and its own test of its flash passed
  Absent,   // nothing answered, not even the ROM loader
  Failed,   // it is there and does not run the image
};

class Controller {
 public:
  Controller(HostPort& port, std::uint8_t* tx_storage, std::size_t tx_capacity)
      : link_(port, tx_storage, tx_capacity), loader_(port) {}

  void configure(const ControllerConfig& cfg);
  // Puts the module in reset. Call once before the first poll().
  void begin(std::uint32_t now_ms);
  // false holds the module in reset.
  void set_wanted(bool wanted, std::uint32_t now_ms);
  bool wanted() const { return wanted_; }
  void poll(std::uint32_t now_ms);

  HostLink& link() { return link_; }
  const HostLink& link() const { return link_; }
  const RomLoader& loader() const { return loader_; }

  // Programs the module with the configured image now, wanted or not. False
  // if there is no image or an update is already running.
  bool start_update(std::uint32_t now_ms);
  UpdateState update_state() const { return update_; }
  // HostLink::clock_changed(). Not while the module is being programmed: the
  // ROM loader has settled on the old rate.
  void clock_changed(std::uint32_t now_ms) {
    if (!loader_.busy()) link_.clock_changed(now_ms);
  }
  // Asks the module what it runs, wanted or not, and programs the image if
  // that is something else or nothing. Once: a failure is not repeated. The
  // radio stays off unless the module is wanted anyway. False if there is no
  // image or a check is running.
  bool start_check(std::uint32_t now_ms);
  CheckState check_state() const { return check_; }
  // The module answered with a build other than the configured image's.
  bool build_mismatch() const;
  // After an update: the module runs the new build and its own check of its
  // flash image passed.
  bool update_verified() const;

 private:
  static constexpr std::uint32_t kRestartMs = 30000;  // after programming
  static constexpr std::uint32_t kCheckMs = 180000;   // all of it
  bool runs_image() const;
  void apply_wanted(std::uint32_t now_ms);
  void poll_check(std::uint32_t now_ms);
  void end_check(CheckState result, std::uint32_t now_ms);

  ControllerConfig cfg_;
  HostLink link_;
  RomLoader loader_;
  bool wanted_ = false;
  bool auto_tried_ = false;
  UpdateState update_ = UpdateState::None;
  CheckState check_ = CheckState::None;
  bool check_wrote_ = false;
  std::uint32_t check_since_ = 0;
  std::uint32_t written_at_ = 0;
};

}  // namespace netif_esp
