#include "netif_esp/crc16.h"

namespace netif_esp {

std::uint16_t crc16_update(std::uint16_t crc, const std::uint8_t* data,
                           std::size_t len) {
  for (std::size_t i = 0; i < len; ++i) crc = crc16_update(crc, data[i]);
  return crc;
}

}  // namespace netif_esp
