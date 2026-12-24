#include "netif_esp/cobs.h"

#include <cstring>

namespace netif_esp {

std::size_t cobs_encode(const std::uint8_t* in, std::size_t len,
                        std::uint8_t* out, std::size_t cap) {
  if (cap < cobs_max_encoded(len)) return kCobsBad;
  std::size_t code_at = 0;  // where the current group's length byte goes
  std::size_t o = 1;
  std::uint8_t code = 1;
  for (std::size_t i = 0; i < len; ++i) {
    if (in[i] == 0) {
      out[code_at] = code;
      code_at = o++;
      code = 1;
    } else {
      out[o++] = in[i];
      if (++code == 0xFF) {
        out[code_at] = code;
        code_at = o++;
        code = 1;
      }
    }
  }
  out[code_at] = code;
  return o;
}

std::size_t cobs_decode(const std::uint8_t* in, std::size_t len,
                        std::uint8_t* out) {
  std::size_t i = 0;
  std::size_t o = 0;
  while (i < len) {
    const std::uint8_t code = in[i++];
    if (code == 0) return kCobsBad;
    const std::size_t n = static_cast<std::size_t>(code) - 1;
    if (n > len - i) return kCobsBad;
    for (std::size_t k = 0; k < n; ++k) {
      if (in[i + k] == 0) return kCobsBad;
    }
    std::memmove(out + o, in + i, n);
    o += n;
    i += n;
    // A group shorter than 254 bytes stands for its bytes and one zero,
    // except the last group, which stands for its bytes alone.
    if (code != 0xFF && i < len) out[o++] = 0;
  }
  return o;
}

}  // namespace netif_esp
