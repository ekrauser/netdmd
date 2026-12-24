#include "inflate.h"

#include <new>

#include "miniz_config.h"
#include "netdmd/sink_zedmd.h"

#include "../third_party/miniz/miniz.h"

namespace netdmd {
namespace zedmd {

static_assert(sizeof(tinfl_decompressor) <= kInflaterStateBytes,
              "kInflaterStateBytes is too small for miniz's tinfl_decompressor");
static_assert(alignof(tinfl_decompressor) <= 8,
              "the inflater state must be aligned for tinfl_decompressor");

bool inflateZlib(void* state, std::size_t state_bytes, const std::uint8_t* in,
                 std::size_t in_len, std::uint8_t* out, std::size_t out_cap,
                 std::size_t* out_len) {
  if (state == nullptr || state_bytes < sizeof(tinfl_decompressor)) return false;

  tinfl_decompressor* inflater = new (state) tinfl_decompressor;
  tinfl_init(inflater);

  std::size_t in_size = in_len;
  std::size_t out_size = out_cap;
  // The whole input is here and the whole output fits in out, so the output
  // buffer doubles as the dictionary. With the zlib header flag miniz also
  // checks the Adler-32 at the end of the stream.
  const tinfl_status status = tinfl_decompress(
      inflater, in, &in_size, out, out, &out_size,
      TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  if (status != TINFL_STATUS_DONE) return false;

  *out_len = out_size;
  return true;
}

}  // namespace zedmd
}  // namespace netdmd
