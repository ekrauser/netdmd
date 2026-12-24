// The LED panel on the PIN2DMD V4 shield: netdmd::Panel for the STM32F439.
//
// One panel exists, so there is one engine: make one Hub75Panel, static.
//
// What it takes from the chip (docs/hub75.md has the reasons):
//   TIM8                 paces the data bytes; its update event is the DMA request
//   DMA2 stream 1        writes those bytes to the low byte of GPIOE's output register
//   DMA2_Stream1_IRQn    the only interrupt: once per line of data
//   TIM3 channel 2       one-pulse on PC7: output enable
//   PE0..PE6, PD10..PD15, PC7
//
// This header includes no Arduino or STM32 header.
#pragma once

#include <cstddef>
#include <cstdint>

#include "hub75/colour_order.h"
#include "hub75/pack.h"
#include "hub75/timing.h"
#include "hub75/tunables.h"
#include "netdmd/io.h"

namespace netdmd {

class Hub75Panel final : public Panel {
 public:
  // RAM the engine holds: two packed frames, plus about 4 KB of tables.
  static constexpr std::size_t kFrameBufferBytes =
      2 * hub75::packedBytes(hub75::tune::kBitDepth);

  struct Stats {
    std::uint32_t frames = 0;       // full frames scanned since begin()
    std::uint32_t swaps = 0;        // frames from show() that reached the panel
    std::uint32_t oe_overruns = 0;  // a line ended with the LEDs still on: must stay 0
    std::uint32_t dma_errors = 0;   // DMA transfer errors: must stay 0
  };

  // Drives output enable high (LEDs off) and nothing else. PC7 floats from
  // reset until something drives it and the shield has no pull resistor on
  // it, so call this as early as the firmware can. begin() calls it too.
  static void blankEarly();

  // Starts the scan with a black picture. Reads the clock tree as it is at
  // this moment: call it after the system clock is set up and call it again
  // if the clocks change. False if the timing cannot be met at all; timing()
  // then says nothing useful.
  bool begin() override;

  // Packs the frame and hands it to the scan, which takes it at the next
  // frame boundary. Returns after packing: about 1.6 ms at 8 bits, by
  // instruction count.
  void show(const Frame& frame) override;

  // 0 is off, 255 is full. Changes the output-enable pulse widths from the
  // next frame on. Does not need the picture again.
  void setBrightness(std::uint8_t level) override;
  std::uint8_t brightness() const { return brightness_; }

  // These apply to the next show(). The driver keeps no copy of the picture.
  void setColourOrder(hub75::ColourOrder order) { options_.order = order; }
  hub75::ColourOrder colourOrder() const { return options_.order; }
  void setFlip(bool flip_x, bool flip_y) {
    options_.flip_x = flip_x;
    options_.flip_y = flip_y;
  }
  void setGamma(float gamma);

  // The clocks found by begin() and the numbers computed from them.
  const hub75::Clocks& clocks() const { return clocks_; }
  const hub75::ScanTiming& timing() const { return timing_; }

  Stats stats() const;

 private:
  void loadPulses();

  hub75::Clocks clocks_;
  hub75::ScanTiming timing_;
  hub75::PackOptions options_ = {
      static_cast<hub75::ColourOrder>(hub75::tune::kColourOrder),
      hub75::tune::kFlipX, hub75::tune::kFlipY};
  float gamma_ = hub75::tune::kGamma;
  std::uint8_t brightness_ = 255;
  bool running_ = false;
};

}  // namespace netdmd
