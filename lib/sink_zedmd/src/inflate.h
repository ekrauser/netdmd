// The one place that touches the vendored decompressor.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace zedmd {

// Decompresses one complete zlib stream (RFC 1950: header, deflate data,
// Adler-32) from in to out. state is caller-owned scratch memory of at least
// kInflaterStateBytes, aligned to 8; nothing in it survives the call. Returns
// false, with out undefined, if the stream is damaged, truncated, fails its
// checksum, or does not fit in out_cap.
bool inflateZlib(void* state, std::size_t state_bytes, const std::uint8_t* in,
                 std::size_t in_len, std::uint8_t* out, std::size_t out_cap,
                 std::size_t* out_len);

}  // namespace zedmd
}  // namespace netdmd
