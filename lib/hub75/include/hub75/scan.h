// The two pieces of scan bookkeeping that do not need hardware: where the
// scan is in the frame, and how a new frame is handed to it without tearing.
// Header-only so the interrupt handler inlines them, and so the unit tests
// exercise the very code the handler runs.
#pragma once

#include <cstddef>
#include <cstdint>

#include "hub75/pack.h"

namespace netdmd {
namespace hub75 {

// Position in the frame, in slots. Lines are sent in the order they lie in a
// packed frame, so the cursor is also the index of a line.
struct ScanCursor {
  std::uint8_t row = 0;  // row address, 0..15
  std::uint8_t bit = 0;  // bit plane, 0..depth-1

  // Moves to the next slot. Returns true when that is the first slot of a
  // frame.
  bool advance(int depth) {
    if (++bit < depth) return false;
    bit = 0;
    if (++row < kRowPairs) return false;
    row = 0;
    return true;
  }

  int lineIndex(int depth) const { return row * depth + bit; }
};

// Two packed frames: the scan reads one while show() fills the other, and
// they change places only between frames.
//
// One side is the main program (beginPack, commit), the other the scan
// interrupt (onFrameStart). It needs no lock on a single core: the interrupt
// runs to completion between any two statements of the main side, and the
// order of the two statements in beginPack is what makes that safe.
class BufferSwap {
 public:
  static constexpr std::uint8_t kNone = 0xFF;

  // Main side. Returns the buffer (0 or 1) to pack the next frame into. A
  // frame handed over earlier that the scan has not taken yet is withdrawn:
  // the newest frame wins.
  int beginPack() {
    ready_ = kNone;      // from here on the scan keeps the buffer it has
    return 1 - scan_;    // so this cannot change under the packer
  }

  // Main side. The buffer from beginPack() is complete.
  void commit(int buffer) { ready_ = static_cast<std::uint8_t>(buffer); }

  // Scan side, when the next line to send is the first of a frame. Returns
  // the buffer to send that frame from.
  int onFrameStart() {
    const std::uint8_t ready = ready_;
    if (ready != kNone) {
      scan_ = ready;
      ready_ = kNone;
      ++swaps_;
    }
    return scan_;
  }

  int scanning() const { return scan_; }
  bool pending() const { return ready_ != kNone; }
  std::uint32_t swaps() const { return swaps_; }

 private:
  volatile std::uint8_t scan_ = 0;
  volatile std::uint8_t ready_ = kNone;
  volatile std::uint32_t swaps_ = 0;
};

// Everything the scan interrupt decides at the end of a line: which slot the
// line that just went out belongs to, and which line goes out next.
//
// The engine is always one line ahead of the picture: while the LEDs show one
// slot, the line for the next slot is on its way into the shift registers.
class ScanSequencer {
 public:
  explicit ScanSequencer(int depth) : depth_(depth) {}

  // The line in flight has been sent completely. Returns its slot: latch it
  // and light it now. From here on sending(), buffer() and sendingOffset()
  // describe the next line to send. A frame handed over with commit() is
  // taken exactly when that next line is the first of a frame, so all the
  // lines of one frame come from one buffer.
  ScanCursor lineDone() {
    const ScanCursor shown = sending_;
    if (sending_.advance(depth_)) {
      buffer_ = static_cast<std::uint8_t>(swap_.onFrameStart());
    }
    return shown;
  }

  const ScanCursor& sending() const { return sending_; }
  int buffer() const { return buffer_; }
  std::size_t sendingOffset() const {
    return lineOffset(depth_, sending_.row, sending_.bit);
  }
  int depth() const { return depth_; }

  BufferSwap& swap() { return swap_; }
  const BufferSwap& swap() const { return swap_; }

 private:
  int depth_;
  ScanCursor sending_;
  std::uint8_t buffer_ = 0;
  BufferSwap swap_;
};

}  // namespace hub75
}  // namespace netdmd
