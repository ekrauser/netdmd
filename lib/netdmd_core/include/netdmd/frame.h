// The one frame format every module shares: 128x32, RGB888, row-major.
//
// A Frame is 12 KB. On the target it must never live on the stack: declare
// frames static or as members of long-lived objects.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace netdmd {

constexpr int kWidth = 128;
constexpr int kHeight = 32;
constexpr std::size_t kPixels = static_cast<std::size_t>(kWidth) * kHeight;
constexpr std::size_t kFrameBytes = kPixels * 3;

struct Frame {
  // rgb[(y * kWidth + x) * 3 + 0..2] = R, G, B. No gamma applied: values are
  // what the sender sent. The panel driver owns gamma and brightness.
  std::uint8_t rgb[kFrameBytes];

  void clear() { std::memset(rgb, 0, sizeof(rgb)); }

  void fill(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    for (std::size_t i = 0; i < kFrameBytes; i += 3) {
      rgb[i] = r;
      rgb[i + 1] = g;
      rgb[i + 2] = b;
    }
  }

  // No bounds check. Callers clip.
  std::uint8_t* px(int x, int y) {
    return &rgb[(static_cast<std::size_t>(y) * kWidth + x) * 3];
  }
  const std::uint8_t* px(int x, int y) const {
    return &rgb[(static_cast<std::size_t>(y) * kWidth + x) * 3];
  }

  void set(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    if (x < 0 || y < 0 || x >= kWidth || y >= kHeight) return;
    std::uint8_t* p = px(x, y);
    p[0] = r;
    p[1] = g;
    p[2] = b;
  }
};

// Build identification, defined in netdmd_core/src/version.cpp.
const char* version();
// The board calls this first thing, with the version in the header of the
// slot it runs from (docs/updates.md). text must stay valid.
void setVersion(const char* text);

}  // namespace netdmd
