// Consistent Overhead Byte Stuffing (Cheshire and Baker, "Consistent Overhead
// Byte Stuffing", IEEE/ACM Transactions on Networking, 1999). Removes every
// zero byte from a packet at a cost of one byte per 254, so a zero can mark
// the end of a packet on the wire whatever the packet holds.
//
// Why not SLIP: SLIP doubles every 0xC0 and 0xDB. 0xC0 is the grey level 192,
// so a frame of light grey pixels would double on the wire. COBS adds at most
// 0.4 percent whatever the pixels are.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netif_esp {

// Largest encoded size of n bytes, without the terminating zero.
constexpr std::size_t cobs_max_encoded(std::size_t n) {
  return n + n / 254 + 1;
}

constexpr std::size_t kCobsBad = static_cast<std::size_t>(-1);

// Encodes len bytes into out. Returns the number of bytes written, or
// kCobsBad if cap is too small. Writes no terminating zero.
std::size_t cobs_encode(const std::uint8_t* in, std::size_t len,
                        std::uint8_t* out, std::size_t cap);

// Decodes len bytes that contain no zero. out may be the same buffer as in:
// the decoder never writes past what it has read. Returns the decoded length,
// or kCobsBad if the input is not a valid encoding.
std::size_t cobs_decode(const std::uint8_t* in, std::size_t len,
                        std::uint8_t* out);

}  // namespace netif_esp
