// How the board's 2 MB of flash is divided, and what stands at the start of a
// firmware slot. Shared by the bootloader (src/boot), the firmware and the
// tests; tools/netdmd_update.py writes the same header. docs/updates.md.
//
//   first bank                          second bank
//   0x08000000  bootloader, 16 KB       0x08100000  Home Assistant key, 16 KB
//   0x08004000  boot log, 16 KB         0x08104000  free
//   0x08010000  slot A, 960 KB          0x08110000  slot B, 960 KB
//
// One slot runs while the other is written: the chip can fetch code from one
// bank while it erases or programs the other.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace slots {

constexpr int kSlots = 2;
constexpr std::uint32_t kFlashBase = 0x08000000u;
constexpr std::uint32_t kBankBytes = 0x100000u;
constexpr std::uint32_t kSlotOffset = 0x10000u;
constexpr std::uint32_t kSlotBytes = kBankBytes - kSlotOffset;
constexpr std::uint32_t kBootLogAddress = 0x08004000u;
constexpr std::uint32_t kBootLogBytes = 0x4000u;
constexpr int kBootLogSector = 1;

constexpr std::uint32_t slotAddress(int slot) {
  return kFlashBase + static_cast<std::uint32_t>(slot) * kBankBytes + kSlotOffset;
}
constexpr int slotFirstSector(int slot) { return 4 + 12 * slot; }
// A slot starts with a sector of 64 KB; the rest are 128 KB.
constexpr int slotSectorsFor(std::uint32_t bytes) {
  return bytes <= 0x10000u ? 1 : 1 + static_cast<int>((bytes - 0x10000u + 0x1FFFFu) / 0x20000u);
}

constexpr std::uint32_t kHeaderMagic = 0x4C53444Eu;  // "NDSL"
constexpr std::uint32_t kHeaderFormat = 1;
// Changes when a firmware for another board or shield wiring appears.
constexpr std::uint32_t kHardware = 0x04390001u;

// At the start of a slot. The body follows: the board firmware, whose vector
// table comes first, then the firmware of the WiFi module. 512 bytes, because
// the processor wants its vector table on such a boundary. Little-endian.
struct SlotHeader {
  std::uint32_t magic;
  std::uint32_t format;
  std::uint32_t slot;       // the slot the board firmware is linked for
  std::uint32_t hardware;
  std::uint32_t size;       // of the body; a multiple of 4
  std::uint32_t crc;        // of the body, as the chip's CRC unit computes it
  std::uint32_t code_size;
  std::uint32_t esp_offset; // in the body
  std::uint32_t esp_size;
  std::uint32_t esp_build;  // what the module reports when it runs this
  std::uint32_t reserved0;
  std::uint32_t built;      // seconds since 1970
  char version[48];         // NUL-terminated
  std::uint8_t digest[32];  // BLAKE2b-256 of the body
  std::uint8_t reserved[320];
  std::uint8_t signature[64];  // Ed25519, over everything above
};
constexpr std::uint32_t kHeaderBytes = 512;
constexpr std::uint32_t kSignedBytes = kHeaderBytes - 64;
static_assert(sizeof(SlotHeader) == kHeaderBytes, "the header is 512 bytes");

// Whether the header describes something that can stand in that slot. Says
// nothing about the body or the signature.
bool headerFits(const SlotHeader& h, int slot);

// The chip's CRC unit in software: 32-bit words, polynomial 0x04C11DB7, start
// value all ones, nothing reflected.
std::uint32_t crcWords(const std::uint8_t* data, std::size_t bytes);

}  // namespace slots
}  // namespace netdmd
