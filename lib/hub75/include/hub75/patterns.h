// Test pictures for the bench. Portable, so the unit tests check them and the
// simulator can show them.
#pragma once

#include <cstdint>

#include "netdmd/frame.h"

namespace netdmd {
namespace hub75 {

enum class Pattern : std::uint8_t {
  SolidRed = 0,   // whole panel one colour; steps through the levels below
  SolidGreen,
  SolidBlue,
  SolidWhite,
  Ramps,          // four bands (red, green, blue, white), dark at left
  Checkerboard,   // one-pixel squares; step 1 is the inverse
  WalkingRow,     // one lit row, top to bottom
  WalkingColumn,  // one lit column, left to right
  Order,          // bands lettered R G B: shows a wrong colour order
  Outline,        // border, corner mark and the seams between panel halves
};

constexpr int kPatternCount = 10;

// Levels the solid patterns step through.
constexpr int kSolidLevelCount = 4;
constexpr std::uint8_t kSolidLevels[kSolidLevelCount] = {255, 128, 32, 8};

const char* patternName(Pattern pattern);

// How many different steps the pattern has. drawPattern takes any step and
// wraps it.
int patternSteps(Pattern pattern);

// How long one step should stay up in an automatic cycle.
std::uint32_t patternStepMs(Pattern pattern);

void drawPattern(Frame& frame, Pattern pattern, int step);

}  // namespace hub75
}  // namespace netdmd
