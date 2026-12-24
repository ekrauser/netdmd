// Keeps the encryption key in one flash sector as a log of records. A change
// is written behind the last record and checked, and only then are the older
// ones overwritten with zeros (flash can clear bits without an erase). A
// power cut in between leaves either the old key or the new one.
//
// The sector is erased only when it is full, or holds something that is not
// this log: a 16 KB sector takes 341 changes. A power cut during that erase
// loses the key, and the display then waits for a new one.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/ha/esphome/noise.h"

namespace netdmd {
namespace ha {

// One erasable flash sector. Erased bytes read 0xFF.
class FlashSector {
 public:
  virtual ~FlashSector() = default;
  virtual const std::uint8_t* data() const = 0;
  virtual std::size_t size() const = 0;
  // offset and len are multiples of 4. Bits can only go from 1 to 0.
  virtual bool program(std::size_t offset, const std::uint8_t* data, std::size_t len) = 0;
  virtual bool erase() = 0;
};

class KeyLog final : public KeyStore {
 public:
  static constexpr std::size_t kRecordBytes = 48;

  explicit KeyLog(FlashSector& flash) : flash_(flash) {}

  bool load(std::uint8_t key[32]) override;
  bool save(const std::uint8_t key[32]) override;
  bool erase() override;

 private:
  std::size_t slots() const { return flash_.size() / kRecordBytes; }
  const std::uint8_t* slot(std::size_t i) const { return flash_.data() + i * kRecordBytes; }
  // The newest valid record, or slots() if there is none.
  std::size_t newest() const;
  // The slot behind the last one that is not erased; slots() if full.
  std::size_t firstFree() const;
  bool append(const std::uint8_t* key);
  bool write(std::size_t at, const std::uint8_t record[kRecordBytes]);

  FlashSector& flash_;
};

}  // namespace ha
}  // namespace netdmd
