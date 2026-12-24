// What the encrypted Home Assistant connection needs from the chip: random
// numbers and a place for its key.
// docs/home-assistant.md, "Encryption".
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/ha/esphome/key_log.h"
#include "netdmd/ha/esphome/noise.h"

namespace netdmd {
namespace platform {

// The hardware random number generator. fill() fails if the generator
// reports an error, repeats itself or does not answer.
class ChipRandom final : public ha::Random {
 public:
  bool fill(std::uint8_t* out, std::size_t len) override;
  // True once after each fill(), with micros() as it was then. The handshake
  // draws its secret right before its two curve operations, so the main loop
  // can tell how long they took.
  bool takeStamp(std::uint32_t& at_us);

 private:
  std::uint32_t at_us_ = 0;
  bool stamped_ = false;
};

// Sector 12: the first 16 KB of the second flash bank, at 0x08100000, in
// front of slot B. No update and no programming over USB touches it. Running
// from slot B, the processor is held up while it is erased, for a quarter of
// a second; that happens once in 256 changes of the key.
class KeySector final : public ha::FlashSector {
 public:
  static constexpr std::uint32_t kAddress = 0x08100000;
  static constexpr std::size_t kBytes = 16 * 1024;
  const std::uint8_t* data() const override {
    return reinterpret_cast<const std::uint8_t*>(kAddress);
  }
  std::size_t size() const override { return kBytes; }
  bool program(std::size_t offset, const std::uint8_t* data, std::size_t len) override;
  bool erase() override;
};

}  // namespace platform
}  // namespace netdmd
