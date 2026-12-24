// Turns a Frame into the byte stream the scan engine clocks out to the panel.
//
// The panel is 128 wide and scans 1 in 16: one row address lights a row of
// the upper half (data lines R0 G0 B0) and the row 16 below it (R1 G1 B1).
// Brightness is binary coded: for every row address there is one line of
// data per bit of the colour value, and the line for bit n is shown 2^n
// times as long as the line for bit 0.
//
// A packed frame is 16 row addresses * depth lines * kLineBytes bytes, in the
// order the engine sends them: row address 0 bit 0, row 0 bit 1, ... row 15
// bit depth-1. Every byte is written as it is to the low byte of the data
// port:
//
//   bit 0 R0   bit 1 G0   bit 2 B0     pixel of the upper half
//   bit 3 R1   bit 4 G1   bit 5 B1     pixel of the lower half
//   bit 6 CLK                          the HUB75 clock
//   bit 7 0
//
// The clock is part of the data. A line is:
//
//   byte 0             pixel 0, clock low    (lead-in, see docs/hub75.md)
//   byte 1 + 2x        pixel x, clock low
//   byte 2 + 2x        pixel x, clock high   (the panel samples on this edge)
//   byte 257           0: clock and data low until the next line
//
// Nothing here touches hardware; the same code runs in the unit tests.
#pragma once

#include <cstddef>
#include <cstdint>

#include "hub75/colour_order.h"
#include "netdmd/frame.h"

namespace netdmd {
namespace hub75 {

constexpr int kMaxBitDepth = 12;
constexpr int kRowPairs = 16;  // row addresses: 32 rows scanned 1 in 16
constexpr int kLineBytes = 2 * kWidth + 2;
constexpr std::uint8_t kClockBit = 0x40;
constexpr std::uint8_t kDataMask = 0x3F;

constexpr std::size_t packedBytes(int depth) {
  return static_cast<std::size_t>(kRowPairs) * static_cast<std::size_t>(depth) *
         kLineBytes;
}

// Where the line for (row address, bit) starts in a packed frame.
constexpr std::size_t lineOffset(int depth, int row_pair, int bit) {
  return (static_cast<std::size_t>(row_pair) * static_cast<std::size_t>(depth) +
          static_cast<std::size_t>(bit)) *
         kLineBytes;
}

// Lookup tables for one depth and gamma. 3.6 KB; build once, keep.
struct PackTables {
  int depth = 0;
  // 8-bit input to depth-bit output through the gamma curve.
  std::uint16_t gamma[256];
  // The same value with its bits spread out: byte j of spread[w][v] is bit
  // (4w + j) of gamma[v], as 0 or 1. Six of these, shifted and OR-ed, give
  // the data bytes of four bit planes at once.
  std::uint32_t spread[(kMaxBitDepth + 3) / 4][256];
};

// depth is clamped to 1..kMaxBitDepth. gamma 1.0 is a straight line.
void buildPackTables(PackTables& tables, int depth, float gamma);

struct PackOptions {
  ColourOrder order = ColourOrder::RGB;
  bool flip_x = false;  // pixel sent first is the frame's last column
  bool flip_y = false;  // top row of the panel is the frame's last row
};

// Packs frame into out, which holds packedBytes(tables.depth) bytes.
void packFrame(const Frame& frame, const PackTables& tables,
               const PackOptions& options, std::uint8_t* out);

// A black frame: every line clocks out 128 dark pixels. A buffer of plain
// zeros is not black, it has no clock edges and leaves whatever the shift
// registers held.
void packBlack(int depth, std::uint8_t* out);

}  // namespace hub75
}  // namespace netdmd
