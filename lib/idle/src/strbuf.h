// A fixed buffer that text is appended to. Anything that does not fit is
// dropped; the result is always NUL-terminated. Stands in for snprintf, which
// the library does without.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace idle {

class StrBuf {
 public:
  StrBuf(char* buf, std::size_t size) : buf_(buf), size_(size) {
    if (size_ > 0) buf_[0] = '\0';
  }

  void put(char c) {
    if (len_ + 1 >= size_) return;
    buf_[len_++] = c;
    buf_[len_] = '\0';
  }

  void put(const char* s) {
    for (; *s != '\0'; ++s) put(*s);
  }

  // Decimal, padded with zeros on the left to at least min_digits.
  void putUint(std::uint32_t value, int min_digits = 1) {
    char digits[10];
    int n = 0;
    do {
      digits[n++] = static_cast<char>('0' + value % 10u);
      value /= 10u;
    } while (value != 0);
    for (int pad = min_digits - n; pad > 0; --pad) put('0');
    while (n > 0) put(digits[--n]);
  }

  void putInt(std::int32_t value, int min_digits = 1) {
    std::uint32_t magnitude = static_cast<std::uint32_t>(value);
    if (value < 0) {
      put('-');
      magnitude = 0u - magnitude;
    }
    putUint(magnitude, min_digits);
  }

 private:
  char* buf_;
  std::size_t size_;
  std::size_t len_ = 0;
};

}  // namespace idle
}  // namespace netdmd
