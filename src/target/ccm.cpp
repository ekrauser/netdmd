// Start-up allocator over the core-coupled RAM.
#include "ccm.h"

#include <cstring>

namespace netdmd {
namespace platform {
namespace {

constexpr std::uintptr_t kFirst = kCcmBase + kCcmReservedBytes;
constexpr std::uintptr_t kEnd = kCcmBase + kCcmBytes;

std::uintptr_t g_next = kFirst;

}  // namespace

void ccmBegin() {
  std::memset(reinterpret_cast<void*>(kFirst), 0, kEnd - kFirst);
  g_next = kFirst;
}

void* ccmAlloc(std::size_t bytes, std::size_t align) {
  if (align == 0) align = 1;
  const std::uintptr_t start = (g_next + (align - 1)) & ~static_cast<std::uintptr_t>(align - 1);
  if (start > kEnd || bytes > kEnd - start) return nullptr;
  g_next = start + bytes;
  return reinterpret_cast<void*>(start);
}

std::size_t ccmUsedBytes() { return g_next - kCcmBase; }
std::size_t ccmFreeBytes() { return kEnd - g_next; }

}  // namespace platform
}  // namespace netdmd
