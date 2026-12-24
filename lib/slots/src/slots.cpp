#include "netdmd/slots/boot_log.h"
#include "netdmd/slots/layout.h"

namespace netdmd {
namespace slots {

bool headerFits(const SlotHeader& h, int slot) {
  if (h.magic != kHeaderMagic || h.format != kHeaderFormat || h.hardware != kHardware) return false;
  if (h.slot != static_cast<std::uint32_t>(slot)) return false;
  if (h.size == 0 || h.size % 4 != 0 || h.size > kSlotBytes - kHeaderBytes) return false;
  if (h.code_size == 0 || h.code_size > h.size) return false;
  if (h.esp_offset < h.code_size || h.esp_offset > h.size) return false;
  if (h.esp_size > h.size - h.esp_offset) return false;
  return h.version[sizeof(h.version) - 1] == '\0';
}

std::uint32_t crcWords(const std::uint8_t* data, std::size_t bytes) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i + 4 <= bytes; i += 4) {
    crc ^= static_cast<std::uint32_t>(data[i]) | static_cast<std::uint32_t>(data[i + 1]) << 8 |
           static_cast<std::uint32_t>(data[i + 2]) << 16 |
           static_cast<std::uint32_t>(data[i + 3]) << 24;
    for (int b = 0; b < 32; ++b) crc = (crc & 0x80000000u) != 0 ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
  }
  return crc;
}

namespace {

bool good(const BootRecord& r) {
  return r.magic == kRecordMagic && r.check == ~r.slot && r.slot < kSlots;
}

bool blank(const BootRecord& r) {
  const std::uint32_t* w = reinterpret_cast<const std::uint32_t*>(&r);
  for (int i = 0; i < 8; ++i) {
    if (w[i] != kBlank) return false;
  }
  return true;
}

// The first record behind the last one written, whole or torn.
std::size_t firstFree(const BootRecord* log, std::size_t count) {
  std::size_t n = count;
  while (n > 0 && blank(log[n - 1])) --n;
  return n;
}

}  // namespace

const BootRecord* latestRecord(const BootRecord* log, std::size_t count) {
  for (std::size_t i = count; i > 0; --i) {
    if (good(log[i - 1])) return &log[i - 1];
  }
  return nullptr;
}

Decision decide(const BootRecord* log, std::size_t count, SlotCheck& check) {
  Decision d;
  const BootRecord* r = latestRecord(log, count);
  if (r == nullptr) {
    d.slot = check.usable(0) ? 0 : (check.usable(1) ? 1 : -1);
    return d;
  }
  const int named = static_cast<int>(r->slot);
  const int other = 1 - named;

  if (r->outcome == kConfirmed) {
    d.slot = check.usable(named) ? named : (check.usable(other) ? other : -1);
    return d;
  }
  if (r->outcome == kRejected) {
    d.slot = check.usable(other) ? other : (check.usable(named) ? named : -1);
    return d;
  }

  // On trial.
  int attempt = 0;
  while (attempt < kAttempts && r->attempt[attempt] != kBlank) ++attempt;
  if (check.usable(named) && attempt < kAttempts) {
    d.slot = named;
    d.record = r;
    d.attempt = attempt;
    return d;
  }
  if (check.usable(other)) {
    d.slot = other;
    d.record = r;
    d.reject = true;
    return d;
  }
  // Nothing to go back to: keep trying what there is.
  d.slot = check.usable(named) ? named : -1;
  return d;
}

const BootRecord* BootLog::mine() const {
  const BootRecord* r = latestRecord(log_, count_);
  return r != nullptr && r->slot == static_cast<std::uint32_t>(running_) ? r : nullptr;
}

void BootLog::begin() {
  const BootRecord* r = latestRecord(log_, count_);
  if (r != nullptr && r->slot == static_cast<std::uint32_t>(running_) && r->outcome != kRejected) {
    return;
  }
  // This slot was started although the log names the other one, or rejects
  // this one: the way back. Without any record it came over USB.
  went_back_ = r != nullptr;
  if (append(running_)) confirm();
}

bool BootLog::onTrial() const {
  const BootRecord* r = mine();
  return r != nullptr && r->outcome == kBlank;
}

bool BootLog::moduleMatches() const {
  const BootRecord* r = mine();
  return r != nullptr && r->module == kModuleMatches;
}

bool BootLog::programAndCheck(std::size_t word, std::uint32_t value) {
  return flash_.program(word, value) &&
         reinterpret_cast<const volatile std::uint32_t*>(log_)[word] == value;
}

bool BootLog::mark(std::size_t word, std::uint32_t value) {
  const BootRecord* r = mine();
  if (r == nullptr) return false;
  const std::size_t at = static_cast<std::size_t>(r - log_) * 8 + word;
  const std::uint32_t now = reinterpret_cast<const volatile std::uint32_t*>(log_)[at];
  if (now == value) return true;
  return now == kBlank && programAndCheck(at, value);
}

bool BootLog::append(int slot) {
  std::size_t at = firstFree(log_, count_);
  if (at >= count_) {
    // Power lost between here and the next record starts slot A if it is
    // whole. Once in five hundred updates, for a few milliseconds.
    if (!flash_.erase()) return false;
    at = 0;
  }
  const std::uint32_t s = static_cast<std::uint32_t>(slot);
  return programAndCheck(at * 8 + 1, s) && programAndCheck(at * 8 + 2, ~s) &&
         programAndCheck(at * 8, kRecordMagic);
}

bool BootLog::activateOther() {
  // With one free record left the log is started afresh here, so that the
  // running slot is on record when the new one goes in.
  if (firstFree(log_, count_) + 1 >= count_) {
    const bool module = moduleMatches();
    if (!flash_.erase() || !append(running_) || !confirm()) return false;
    if (module && !setModuleMatches()) return false;
  }
  return append(1 - running_);
}

}  // namespace slots
}  // namespace netdmd
