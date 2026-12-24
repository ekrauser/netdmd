// Colour order of the panel: which colour of LED its R, G and B lines drive.
#pragma once

#include <cstdint>

namespace netdmd {
namespace hub75 {

// Named by the LED colour on the panel's R, G and B lines, in that order.
// GRB means: the line the connector calls R lights green LEDs, the line it
// calls G lights red LEDs, B lights blue.
//
// To find it at the bench: set RGB, show the bring-up "order" pattern (three
// bands lettered R, G, B) and read the colours the bands have, left to right.
// That word is the setting.
enum class ColourOrder : std::uint8_t { RGB = 0, RBG, GRB, GBR, BRG, BGR };

constexpr int kColourOrderCount = 6;

// Which channel of a frame pixel (0 red, 1 green, 2 blue) goes out on each
// panel line. A line that lights LEDs of colour X carries the frame's X.
struct ChannelMap {
  std::uint8_t r_line;
  std::uint8_t g_line;
  std::uint8_t b_line;
};

constexpr ChannelMap channelMap(ColourOrder order) {
  switch (order) {
    case ColourOrder::RGB: return {0, 1, 2};
    case ColourOrder::RBG: return {0, 2, 1};
    case ColourOrder::GRB: return {1, 0, 2};
    case ColourOrder::GBR: return {1, 2, 0};
    case ColourOrder::BRG: return {2, 0, 1};
    case ColourOrder::BGR: return {2, 1, 0};
  }
  return {0, 1, 2};
}

constexpr const char* colourOrderName(ColourOrder order) {
  switch (order) {
    case ColourOrder::RGB: return "RGB";
    case ColourOrder::RBG: return "RBG";
    case ColourOrder::GRB: return "GRB";
    case ColourOrder::GBR: return "GBR";
    case ColourOrder::BRG: return "BRG";
    case ColourOrder::BGR: return "BGR";
  }
  return "?";
}

// The order after this one, wrapping. For stepping through all six.
constexpr ColourOrder nextColourOrder(ColourOrder order) {
  return static_cast<ColourOrder>((static_cast<int>(order) + 1) %
                                  kColourOrderCount);
}

}  // namespace hub75
}  // namespace netdmd
