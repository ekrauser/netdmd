// CRC-16/CCITT-FALSE: polynomial 0x1021, initial value 0xFFFF, no reflection,
// no final XOR. The check value for the ASCII string "123456789" is 0x29B1.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netif_esp {

constexpr std::uint16_t kCrc16Init = 0xFFFF;

namespace detail {

struct Crc16Table {
  std::uint16_t v[256];
};

constexpr Crc16Table make_crc16_table() {
  Crc16Table t{};
  for (int i = 0; i < 256; ++i) {
    std::uint16_t crc = static_cast<std::uint16_t>(i << 8);
    for (int bit = 0; bit < 8; ++bit) {
      crc = static_cast<std::uint16_t>((crc & 0x8000) ? (crc << 1) ^ 0x1021
                                                      : (crc << 1));
    }
    t.v[i] = crc;
  }
  return t;
}

inline constexpr Crc16Table kCrc16Table = make_crc16_table();

}  // namespace detail

inline std::uint16_t crc16_update(std::uint16_t crc, std::uint8_t byte) {
  return static_cast<std::uint16_t>(
      (crc << 8) ^
      detail::kCrc16Table.v[static_cast<std::uint8_t>(crc >> 8) ^ byte]);
}

std::uint16_t crc16_update(std::uint16_t crc, const std::uint8_t* data,
                           std::size_t len);

}  // namespace netif_esp
