#include "netif_esp/controller.h"

namespace netif_esp {

void Controller::configure(const ControllerConfig& cfg) {
  cfg_ = cfg;
  link_.configure(cfg.link);
}

void Controller::begin(std::uint32_t now_ms) {
  wanted_ = false;
  link_.begin(now_ms);
}

void Controller::set_wanted(bool wanted, std::uint32_t now_ms) {
  wanted_ = wanted;
  apply_wanted(now_ms);
}

void Controller::apply_wanted(std::uint32_t now_ms) {
  link_.set_radio(wanted_);
  // While the loader has the UART the link stays down; poll() applies the
  // wish when the loader is finished.
  if (!loader_.busy()) link_.set_wanted(wanted_ || check_ == CheckState::Running, now_ms);
}

bool Controller::start_check(std::uint32_t now_ms) {
  if (cfg_.image == nullptr || check_ == CheckState::Running || loader_.busy()) return false;
  check_ = CheckState::Running;
  check_wrote_ = false;
  check_since_ = now_ms;
  apply_wanted(now_ms);
  return true;
}

void Controller::end_check(CheckState result, std::uint32_t now_ms) {
  check_ = result;
  apply_wanted(now_ms);
}

void Controller::poll_check(std::uint32_t now_ms) {
  if (link_.state() == LinkState::Up && runs_image()) {
    return end_check(CheckState::Matches, now_ms);
  }
  if (now_ms - check_since_ >= kCheckMs) return end_check(CheckState::Failed, now_ms);
  if (check_wrote_) {
    if (update_ == UpdateState::Failed) {
      return end_check(loader_.fault() == LoaderFault::NoSync ? CheckState::Absent
                                                              : CheckState::Failed,
                       now_ms);
    }
    if (now_ms - written_at_ >= kRestartMs) end_check(CheckState::Failed, now_ms);
    return;
  }
  const bool silent = link_.state() == LinkState::Absent;
  const bool other = link_.state() == LinkState::Up && link_.module_seen();
  if (silent || other) {
    check_wrote_ = true;
    if (!start_update(now_ms)) end_check(CheckState::Failed, now_ms);
  }
}

bool Controller::start_update(std::uint32_t now_ms) {
  if (cfg_.image == nullptr || loader_.busy()) return false;
  link_.set_wanted(false, now_ms);
  const std::uint32_t clock =
      apply_ppm(cfg_.link.uart_clock_hz, link_.clock_ppm());
  if (!loader_.start(*cfg_.image, 0, clock, now_ms)) {
    update_ = UpdateState::Failed;
    apply_wanted(now_ms);
    return false;
  }
  update_ = UpdateState::Running;
  return true;
}

bool Controller::build_mismatch() const {
  return cfg_.image_build != 0 && link_.module_seen() &&
         link_.module().fw_build != cfg_.image_build;
}

bool Controller::runs_image() const {
  const std::uint8_t want = status_flag::kImageChecked | status_flag::kImageOk;
  return link_.module_seen() && link_.module().fw_build == cfg_.image_build &&
         (link_.module().flags & want) == want;
}

bool Controller::update_verified() const {
  return update_ == UpdateState::Written && runs_image();
}

void Controller::poll(std::uint32_t now_ms) {
  if (loader_.busy()) {
    loader_.poll(now_ms);
    if (!loader_.busy()) {
      update_ = loader_.state() == LoaderState::Done ? UpdateState::Written
                                                     : UpdateState::Failed;
      written_at_ = now_ms;
      apply_wanted(now_ms);
    }
    return;
  }

  link_.poll(now_ms);
  if (check_ == CheckState::Running) return poll_check(now_ms);

  if (!cfg_.auto_update || auto_tried_ || !wanted_ || cfg_.image == nullptr) {
    return;
  }
  const bool silent =
      link_.state() == LinkState::Absent &&
      (link_.fault() == LinkFault::NoAnswer ||
       link_.fault() == LinkFault::WrongProtocol);
  const bool stale = link_.state() == LinkState::Up && build_mismatch();
  if (silent || stale) {
    auto_tried_ = true;
    start_update(now_ms);
  }
}

}  // namespace netif_esp
