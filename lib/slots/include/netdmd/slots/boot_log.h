// Which slot the bootloader starts, and what became of it. docs/updates.md.
//
// A flash sector holds 512 records of eight words; the last one counts. A new
// firmware gets a record of its own and is on trial: every start marks one of
// three attempts, until the firmware confirms itself or is rejected. The
// bootloader then goes back to the other slot. Every word is written once
// between two erases, so power may fail at any point.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace slots {

constexpr std::uint32_t kBlank = 0xFFFFFFFFu;
constexpr std::uint32_t kRecordMagic = 0x474F4C42u;  // "BLOG"
constexpr std::uint32_t kConfirmed = 0x4F4B4F4Bu;
constexpr std::uint32_t kRejected = 0x42414442u;
constexpr std::uint32_t kModuleMatches = 0x57494649u;
constexpr std::uint32_t kAttemptMade = 0;
constexpr int kAttempts = 3;

struct BootRecord {
  std::uint32_t magic;  // written last
  std::uint32_t slot;
  std::uint32_t check;  // ~slot
  std::uint32_t attempt[kAttempts];
  std::uint32_t outcome;  // blank, kConfirmed or kRejected
  std::uint32_t module;   // kModuleMatches: the WiFi module runs this slot's firmware
};
static_assert(sizeof(BootRecord) == 32, "eight words");

// Null if there is none.
const BootRecord* latestRecord(const BootRecord* log, std::size_t count);

// ---- the bootloader's side -------------------------------------------------

class SlotCheck {
 public:
  virtual ~SlotCheck() = default;
  // Header in place and the body's CRC right.
  virtual bool usable(int slot) = 0;
};

struct Decision {
  int slot = -1;                       // -1: nothing to start
  const BootRecord* record = nullptr;  // the one to mark, if any
  int attempt = -1;                    // mark this attempt before starting
  bool reject = false;                 // mark the record rejected
};
Decision decide(const BootRecord* log, std::size_t count, SlotCheck& check);

// ---- the firmware's side ---------------------------------------------------

class LogFlash {
 public:
  virtual ~LogFlash() = default;
  // Programs one word of the log, by its index.
  virtual bool program(std::size_t word, std::uint32_t value) = 0;
  virtual bool erase() = 0;
};

class BootLog {
 public:
  // running: the slot this code runs from.
  BootLog(const BootRecord* log, std::size_t count, LogFlash& flash, int running)
      : log_(log), count_(count), flash_(flash), running_(running) {}

  // Once, at start-up. Without a record for the running slot (first start
  // after programming over USB, or after going back) it writes one.
  void begin();

  int running() const { return running_; }
  bool onTrial() const;
  // The last update did not make it, and this is the version before it.
  bool wentBack() const { return went_back_; }
  bool moduleMatches() const;

  bool confirm() { return mark(kOutcomeWord, kConfirmed); }
  bool reject() { return mark(kOutcomeWord, kRejected); }
  bool setModuleMatches() { return mark(kModuleWord, kModuleMatches); }
  // Puts the other slot on trial from the next start on.
  bool activateOther();

 private:
  static constexpr std::size_t kOutcomeWord = 6;
  static constexpr std::size_t kModuleWord = 7;
  const BootRecord* mine() const;
  bool mark(std::size_t word, std::uint32_t value);
  bool append(int slot);
  bool programAndCheck(std::size_t word, std::uint32_t value);

  const BootRecord* log_;
  std::size_t count_;
  LogFlash& flash_;
  int running_;
  bool went_back_ = false;
};

}  // namespace slots
}  // namespace netdmd
