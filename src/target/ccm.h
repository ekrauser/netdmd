// The core-coupled RAM: 64 KB at 0x10000000 that the linker script declares
// and puts nothing in. See docs/platform.md, "Memory".
//
// It is ordinary RAM for the processor, and peripherals cannot reach it: no
// DMA, so no Ethernet or panel buffers. Frames that only the processor
// touches belong here, which leaves the main RAM for what DMA needs.
//
// Objects are placed here once, in setup(), and live for ever. There is no
// free.
#pragma once

#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>

namespace netdmd {
namespace platform {

// The first bytes hold the fault record (board.cpp), which must survive a
// reset; the allocator hands out the rest.
constexpr std::uintptr_t kCcmBase = 0x10000000u;
constexpr std::size_t kCcmBytes = 64 * 1024;
constexpr std::size_t kCcmReservedBytes = 32;

// Zero the allocatable part. Call once, in setup(), before ccmAlloc().
void ccmBegin();
// Null when the region is exhausted.
void* ccmAlloc(std::size_t bytes, std::size_t align);
std::size_t ccmUsedBytes();
std::size_t ccmFreeBytes();

// Construct a T in the core-coupled RAM. Null when it does not fit.
template <typename T, typename... Args>
T* ccmNew(Args&&... args) {
  void* p = ccmAlloc(sizeof(T), alignof(T));
  return p != nullptr ? new (p) T(std::forward<Args>(args)...) : nullptr;
}

}  // namespace platform
}  // namespace netdmd
