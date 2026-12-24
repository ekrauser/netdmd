#include "netdmd/ha/esphome/key_log.h"

#include <cstring>

namespace netdmd {
namespace ha {

namespace {

// A record: 4 bytes magic, 1 byte kind, 3 bytes zero, 32 bytes key, then the
// first 8 bytes of the SHA-256 of the 40 before them.
const std::uint8_t kMagic[4] = {'N', 'D', 'K', '1'};
constexpr std::uint8_t kKindNone = 0x4E;  // the key was cleared
constexpr std::uint8_t kKindKey = 0x4B;
constexpr std::size_t kKeyAt = 8;
constexpr std::size_t kCheckAt = 40;

void check(const std::uint8_t* record, std::uint8_t out[8]) {
  std::uint8_t digest[noise::kHashBytes];
  noise::Sha256 s;
  s.update(record, kCheckAt);
  s.finish(digest);
  std::memcpy(out, digest, 8);
}

bool valid(const std::uint8_t* record) {
  if (std::memcmp(record, kMagic, sizeof(kMagic)) != 0) return false;
  if (record[4] != kKindNone && record[4] != kKindKey) return false;
  std::uint8_t want[8];
  check(record, want);
  return std::memcmp(record + kCheckAt, want, sizeof(want)) == 0;
}

bool allBytes(const std::uint8_t* p, std::size_t len, std::uint8_t value) {
  for (std::size_t i = 0; i < len; ++i) {
    if (p[i] != value) return false;
  }
  return true;
}

}  // namespace

std::size_t KeyLog::newest() const {
  for (std::size_t i = slots(); i-- > 0;) {
    if (valid(slot(i))) return i;
  }
  return slots();
}

std::size_t KeyLog::firstFree() const {
  std::size_t i = slots();
  while (i > 0 && allBytes(slot(i - 1), kRecordBytes, 0xFF)) --i;
  return i;
}

bool KeyLog::load(std::uint8_t key[32]) {
  const std::size_t i = newest();
  if (i == slots() || slot(i)[4] != kKindKey) return false;
  std::memcpy(key, slot(i) + kKeyAt, noise::kKeyBytes);
  return true;
}

bool KeyLog::save(const std::uint8_t key[32]) { return append(key); }

bool KeyLog::erase() {
  if (newest() == slots()) return true;  // never had one
  return append(nullptr);
}

bool KeyLog::write(std::size_t at, const std::uint8_t record[kRecordBytes]) {
  return flash_.program(at * kRecordBytes, record, kRecordBytes) &&
         std::memcmp(slot(at), record, kRecordBytes) == 0;
}

bool KeyLog::append(const std::uint8_t* key) {
  std::uint8_t record[kRecordBytes] = {0};
  std::memcpy(record, kMagic, sizeof(kMagic));
  record[4] = key != nullptr ? kKindKey : kKindNone;
  if (key != nullptr) std::memcpy(record + kKeyAt, key, noise::kKeyBytes);
  check(record, record + kCheckAt);

  std::size_t at = firstFree();
  if (at == slots() || !write(at, record)) {
    if (!flash_.erase()) return false;
    at = 0;
    if (!write(at, record)) return false;
  }
  // Old keys do not stay readable. A failure here is not a failure to save:
  // the newest record wins.
  static const std::uint8_t kGone[kRecordBytes] = {0};
  for (std::size_t i = 0; i < at; ++i) {
    if (!allBytes(slot(i), kRecordBytes, 0)) flash_.program(i * kRecordBytes, kGone, kRecordBytes);
  }
  return true;
}

}  // namespace ha
}  // namespace netdmd
