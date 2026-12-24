// The simulator's panels. Both implement netdmd::Panel, the interface the
// HUB75 driver implements on the board. Headless mode is simply neither.
//
// Neither models the LEDs: no scan timing, no brightness, no gamma, no colour
// order. They show the bytes of the Frame as they are.
#pragma once

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <string>

#include "netdmd/frame.h"
#include "netdmd/io.h"

namespace sim {

// Draws the frame on stdout with 24-bit colour, two pixel rows per text line
// (128 columns, 16 lines, one caption line), and redraws it in place.
class TerminalPanel final : public netdmd::Panel {
 public:
  bool begin() override;
  // Keeps the frame and draws it, unless the last draw was less than a
  // redraw interval ago: then tick() draws it. The newest frame always gets
  // drawn; frames in between may not.
  void show(const netdmd::Frame& frame) override;
  // Accepted and not applied.
  void setBrightness(std::uint8_t level) override { brightness_ = level; }

  // One line of text under the picture.
  void setCaption(const std::string& text) { caption_ = text; }
  // Draws a frame that show() held back. Call it from the main loop.
  void tick();
  // Prints one line above the picture. The picture moves down a line.
  void printAbove(const char* line);
  // Draws what is pending and leaves the cursor under the picture.
  void end();
  // stdout stopped taking output.
  bool failed() const { return failed_; }

  // The flag a signal handler sets to stop the program. Once it is up, the
  // terminal has a second to take what is still to be written; a terminal
  // that holds its output (Ctrl-S) is then given up on and nothing more is
  // drawn.
  void setStopFlag(const volatile std::sig_atomic_t* flag) { stop_ = flag; }
  bool gaveUp() const { return gave_up_; }

 private:
  void draw();
  bool put(const std::string& bytes);

  netdmd::Frame frame_;
  std::string out_;
  std::string caption_;
  std::chrono::steady_clock::time_point last_draw_{};
  int lines_drawn_ = 0;  // lines between the picture's top and the cursor
  bool have_frame_ = false;
  bool pending_ = false;
  bool failed_ = false;
  bool gave_up_ = false;
  bool stopping_ = false;
  std::chrono::steady_clock::time_point give_up_at_{};
  const volatile std::sig_atomic_t* stop_ = nullptr;
  std::uint8_t brightness_ = 255;
};

// Writes every frame it is shown as a binary PPM (P6) file into a directory,
// and one line per frame into index.tsv there.
//
//   frame-000001-idle.ppm    "P6\n128 32\n255\n", then the 12288 frame bytes
//   index.tsv                seq, now_ms, source, file; tab-separated
//
// A frame file appears under its name only when it is complete, and its index
// line is written after that.
class DumpPanel final : public netdmd::Panel {
 public:
  explicit DumpPanel(const std::string& dir) : dir_(dir) {}
  ~DumpPanel() override;

  // Creates the directory. Fails if it already holds a dump, or cannot be
  // written.
  bool begin() override;
  void show(const netdmd::Frame& frame) override;
  void setBrightness(std::uint8_t) override {}

  // Describes the frame the next show() gets: which source owns the display
  // ("idle", "stream", "pinball", "black") and the now_ms it was shown at.
  void label(const char* source, std::uint32_t now_ms);
  bool failed() const { return failed_; }
  std::uint32_t written() const { return seq_; }

 private:
  std::string dir_;
  std::string source_ = "unknown";
  std::uint32_t now_ms_ = 0;
  std::uint32_t seq_ = 0;
  std::FILE* index_ = nullptr;
  bool failed_ = false;
};

}  // namespace sim
