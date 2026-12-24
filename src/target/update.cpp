#include "update.h"

#include <Arduino.h>

#include <cstdio>
#include <cstring>

#include "board.h"
#include "ccm.h"
#include "clock.h"
#include "netdmd/frame.h"
#include "netdmd/slots/boot_log.h"
#include "netdmd/slots/layout.h"
#include "netdmd/slots/stm32_flash.h"
#include "net.h"
#include "sockets.h"
#if __has_include("update_key.h")
#include "update_key.h"
#else
#error "No signing key yet. Run: tools/netdmd_update.py keygen (docs/updates.md)"
#endif
#include "usb.h"
#include "wifi.h"

namespace netdmd {
namespace platform {

namespace {

using slots::SlotHeader;

// Behind the slot's header stands the vector table in use.
int runningSlot() { return SCB->VTOR >= slots::kFlashBase + slots::kBankBytes ? 1 : 0; }
const SlotHeader& header() {
  return *reinterpret_cast<const SlotHeader*>(slots::slotAddress(runningSlot()));
}
// False for a firmware that was put into the flash without its header.
bool headerGood() { return slots::headerFits(header(), runningSlot()); }

class OtherSlot final : public update::Store {
 public:
  int slot() const override { return 1 - runningSlot(); }

  void eraseStart(std::uint32_t bytes) override {
    // An erase left over from a sender that went away may still run;
    // erasePoll() waits for it.
    next_ = slots::slotFirstSector(slot());
    end_ = next_ + slots::slotSectorsFor(bytes);
  }

  Erase erasePoll() override {
    if (running_) {
      const slots::EraseState s = slots::flashErasePoll();
      if (s == slots::EraseState::Busy) return Erase::Busy;
      running_ = false;
      if (s == slots::EraseState::Failed) return Erase::Failed;
    }
    if (next_ == end_) return Erase::Done;
    slots::flashEraseStart(next_++);
    running_ = true;
    return Erase::Busy;
  }

  bool program(std::uint32_t offset, const std::uint8_t* data, std::size_t len) override {
    return slots::flashProgram(slots::slotAddress(slot()) + offset, data, len);
  }

  const std::uint8_t* contents() override {
    return reinterpret_cast<const std::uint8_t*>(slots::slotAddress(slot()));
  }

  std::uint32_t crc(std::uint32_t offset, std::uint32_t len) override {
    return slots::crcUnit(slots::slotAddress(slot()) + offset, len);
  }

  bool activate() override;

 private:
  int next_ = 0;
  int end_ = 0;
  bool running_ = false;
};

class LogSector final : public slots::LogFlash {
 public:
  bool program(std::size_t word, std::uint32_t value) override {
    std::uint8_t b[4];
    for (int i = 0; i < 4; ++i) b[i] = static_cast<std::uint8_t>(value >> (8 * i));
    return slots::flashProgram(slots::kBootLogAddress + word * 4, b, sizeof(b));
  }
  // The board stands still for this, a quarter of a second, when it runs
  // from slot A. Once in about 250 updates.
  bool erase() override { return slots::flashErase(slots::kBootLogSector); }
};

class ThisBoard final : public update::Host {
 public:
  void describe(char* out, std::size_t cap) override;
  const char* refusal() override;
  void restart() override;
};

OtherSlot g_other;
LogSector g_log_sector;
ThisBoard g_board;
slots::BootLog* g_log = nullptr;
update::Server* g_server = nullptr;
update::Trial g_trial;

bool g_on_trial = false;
bool g_module_marked = false;  // the log says that the module matches
bool g_module_asked = false;   // a check was started in this run
bool g_pinball = false;
bool g_restart = false;
std::uint32_t g_restart_ms = 0;
// The time of this pass of the main loop. millis() is ahead of it, and a
// difference taken the wrong way round is a very long time.
std::uint32_t g_now_ms = 0;

update::Module moduleNow() {
  if (header().esp_size == 0) return update::Module::Absent;
  if (g_module_asked) return wifiModule();
  return g_module_marked ? update::Module::Matches : update::Module::Checking;
}

const char* moduleText(update::Module m) {
  switch (m) {
    case update::Module::Matches: return "ok";
    case update::Module::Absent: return "absent";
    case update::Module::Failed: return "failed";
    default: return "checking";
  }
}

bool OtherSlot::activate() { return g_log->activateOther(); }

void ThisBoard::describe(char* out, std::size_t cap) {
  std::snprintf(out, cap, "running=%c version=%s state=%s module=%s went_back=%d pinball=%d up=%lu",
                'A' + runningSlot(), version(), g_on_trial ? "trial" : "confirmed",
                moduleText(moduleNow()), g_log->wentBack() ? 1 : 0, g_pinball ? 1 : 0,
                static_cast<unsigned long>(millis() / 1000));
  const std::size_t n = std::strlen(out);
  std::snprintf(out + n, cap - n, " clock=%s clock_since_ms=%lu",
                clockSource() == ClockSource::External ? "external" : "internal",
                static_cast<unsigned long>(clockSinceMs()));
  const std::size_t m = std::strlen(out);
  std::snprintf(out + m, cap - m, " stack_free=%lu rx_ring_max=%lu",
                static_cast<unsigned long>(stackNeverUsed()),
                static_cast<unsigned long>(netCounters().rx_burst_max));
  const std::size_t u = std::strlen(out);
  usbDescribe(out + u, cap - u);
  const std::size_t w = std::strlen(out);
  wifiDescribe(out + w, cap - w);
}

const char* ThisBoard::refusal() {
  if (g_pinball) return "pinball is running";
  // The other slot is what this version would go back to.
  if (g_on_trial) return "this version is still on trial, try again in a minute";
  if (moduleNow() == update::Module::Checking) return "the WiFi module is being brought up to date";
  if (g_restart) return "about to restart";
  return nullptr;
}

void ThisBoard::restart() {
  g_restart = true;
  g_restart_ms = g_now_ms;
}

void moduleService(std::uint32_t now_ms) {
  // After an update, after going back, and when the module turns out to run
  // something else after all: once in a run.
  if (!g_module_asked && header().esp_size != 0 && (!g_module_marked || wifiModuleIsOff())) {
    if (wifiStartCheck(now_ms)) {
      g_module_asked = true;
      logLine("update: checking the WiFi module's firmware");
    }
    return;
  }
  if (!g_module_asked) return;
  static update::Module seen = update::Module::Checking;
  const update::Module m = wifiModule();
  if (m == seen) return;
  seen = m;
  logLine("update: WiFi module %s", moduleText(m));
  if (m == update::Module::Failed) raiseFault("the WiFi module could not be programmed");
  if (m == update::Module::Matches && !g_module_marked) {
    g_module_marked = g_log->setModuleMatches();
    if (!g_module_marked) raiseFault("the boot log could not be written");
  }
}

void trialService(std::uint32_t now_ms) {
  if (!g_on_trial || g_restart) return;
  switch (g_trial.judge(now_ms, onNetwork(), moduleNow())) {
    case update::Verdict::Wait:
      return;
    case update::Verdict::Confirm:
      if (g_log->confirm()) {
        g_on_trial = false;
        logLine("update: %s works and stays", version());
        return;
      }
      break;
    case update::Verdict::Reject:
      break;
  }
  logLine("update: %s does not work here, going back", version());
  g_log->reject();
  g_board.restart();
}

}  // namespace

void updateVersion() {
  if (headerGood()) setVersion(header().version);
}

void updateBegin() {
  static slots::BootLog log(reinterpret_cast<const slots::BootRecord*>(slots::kBootLogAddress),
                            slots::kBootLogBytes / sizeof(slots::BootRecord), g_log_sector,
                            runningSlot());
  g_log = &log;
  log.begin();
  g_on_trial = log.onTrial();
  g_module_marked = log.moduleMatches();
  g_server = ccmNew<update::Server>(g_other, g_board, kUpdateKey);
  logLine("update: running from slot %c, %s", 'A' + runningSlot(),
          g_on_trial ? "on trial" : "confirmed");
  if (log.wentBack()) raiseFault("the last update did not hold, this is the version before it");
}

bool updateListen() {
  return g_server != nullptr && headerGood() && listenTcp(update::kPort, *g_server);
}

void updatePoll(std::uint32_t now_ms, bool pinball) {
  if (g_server == nullptr || !headerGood()) return;
  g_pinball = pinball;
  g_now_ms = now_ms;
  g_server->poll(now_ms);
  moduleService(now_ms);
  trialService(now_ms);
  // Late enough for the console, and for LwIP to answer the sender's close.
  if (g_restart && !pinball && now_ms - g_restart_ms >= 200) NVIC_SystemReset();
}

void updateLogStatus() {
  char line[256];
  g_board.describe(line, sizeof(line));
  logLine("update: %s", line);
}

ModuleImage moduleImage() {
  ModuleImage m;
  if (!headerGood() || header().esp_size == 0) return m;
  m.data = reinterpret_cast<const std::uint8_t*>(&header()) + slots::kHeaderBytes +
           header().esp_offset;
  m.size = header().esp_size;
  m.build = header().esp_build;
  return m;
}

}  // namespace platform
}  // namespace netdmd
