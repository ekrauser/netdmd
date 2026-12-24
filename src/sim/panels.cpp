#include "panels.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "log.h"

namespace sim {

namespace {

constexpr int kTextRows = netdmd::kHeight / 2;
// At most this many redraws a second. A frame is tens of kilobytes of escape
// codes, and a terminal that falls behind would stall the event loop.
constexpr auto kRedrawInterval = std::chrono::milliseconds(33);
// What the terminal gets to take the last output once a stop is asked for.
constexpr auto kStopBudget = std::chrono::milliseconds(1000);

void appendColour(std::string& out, const char* plane, const std::uint8_t* p) {
  char buf[32];
  const int n = std::snprintf(buf, sizeof(buf), "\x1b[%s;2;%u;%u;%um", plane,
                              static_cast<unsigned>(p[0]),
                              static_cast<unsigned>(p[1]),
                              static_cast<unsigned>(p[2]));
  out.append(buf, static_cast<std::size_t>(n));
}

std::uint32_t packed(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 16) |
         (static_cast<std::uint32_t>(p[1]) << 8) | p[2];
}

// The window's size in character cells. False when stdout cannot tell.
bool windowSize(int* cols, int* rows) {
  winsize ws{};
  if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 ||
      ws.ws_row == 0) {
    return false;
  }
  *cols = ws.ws_col;
  *rows = ws.ws_row;
  return true;
}

// Ends a line of `cells` cells: colours off, the rest of the line cleared,
// next line. A line that reaches the window's right edge is not cleared:
// the cursor then still stands on its last cell, and "erase to end of line"
// would take that cell with it. window_cols 0: width unknown.
void endLine(std::string& out, int cells, int window_cols) {
  out += "\x1b[0m";
  if (window_cols == 0 || cells < window_cols) out += "\x1b[K";
  out += "\r\n";
}

}  // namespace

// ---------------------------------------------------------------- terminal

bool TerminalPanel::begin() {
  frame_.clear();
  return true;
}

void TerminalPanel::show(const netdmd::Frame& frame) {
  frame_ = frame;
  have_frame_ = true;
  pending_ = true;
  tick();
}

void TerminalPanel::tick() {
  if (!pending_ || failed_ || gave_up_) return;
  if (std::chrono::steady_clock::now() - last_draw_ < kRedrawInterval) return;
  draw();
}

void TerminalPanel::printAbove(const char* line) {
  if (failed_ || gave_up_) return;
  int window_cols = 0;
  int window_rows = 0;
  windowSize(&window_cols, &window_rows);
  std::string s;
  if (lines_drawn_ > 0) {
    s += "\x1b[" + std::to_string(lines_drawn_) + "A";
  }
  s += "\r";
  s += line;
  // A long line wraps. What counts is where its last row ends.
  int last_row_cells = static_cast<int>(std::strlen(line));
  if (window_cols > 0 && last_row_cells > window_cols) {
    last_row_cells = (last_row_cells - 1) % window_cols + 1;
  }
  endLine(s, last_row_cells, window_cols);
  if (!put(s)) return;
  // The line took the picture's top row. Draw the picture again below it.
  lines_drawn_ = 0;
  if (have_frame_) draw();
}

void TerminalPanel::end() {
  if (pending_ && !failed_ && !gave_up_) draw();
}

bool TerminalPanel::put(const std::string& bytes) {
  std::size_t done = 0;
  while (done < bytes.size()) {
    ssize_t n;
    if (stop_ == nullptr || *stop_ == 0) {
      // The usual case: a blocking write. A signal that asks us to stop
      // interrupts it, and the rest goes the careful way below.
      n = ::write(STDOUT_FILENO, bytes.data() + done, bytes.size() - done);
    } else {
      // Asked to stop. A terminal whose output is held (Ctrl-S) would block
      // a write, and with it the program, for as long as it likes. So from
      // here on nothing blocks: the terminal gets kStopBudget in all to take
      // what is left, then it is left alone.
      const auto now = std::chrono::steady_clock::now();
      if (!stopping_) {
        stopping_ = true;
        give_up_at_ = now + kStopBudget;
      }
      if (now >= give_up_at_) {
        gave_up_ = true;
        return false;
      }
      const int wait = static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(give_up_at_ -
                                                                now)
              .count());
      pollfd room{STDOUT_FILENO, POLLOUT, 0};
      if (::poll(&room, 1, wait + 1) <= 0) continue;  // time up, or a signal
      // The flag is on the terminal itself, which the shell shares: it is
      // set for this one call only.
      const int flags = ::fcntl(STDOUT_FILENO, F_GETFL);
      ::fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK);
      n = ::write(STDOUT_FILENO, bytes.data() + done, bytes.size() - done);
      const int err = errno;
      ::fcntl(STDOUT_FILENO, F_SETFL, flags);
      errno = err;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
    }
    if (n > 0) {
      done += static_cast<std::size_t>(n);
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      const int err = errno;
      failed_ = true;
      // This panel may be where log lines go. Send them to stderr again
      // before reporting, or the report would come straight back here.
      setLineWriter(nullptr, nullptr);
      fail("terminal: %s", std::strerror(err));
      return false;
    }
  }
  return true;
}

void TerminalPanel::draw() {
  // Clip to the window: a line that wraps would break redrawing in place.
  int cols = netdmd::kWidth;
  int rows = kTextRows;
  int window_cols = 0;
  int window_rows = 0;
  if (windowSize(&window_cols, &window_rows)) {
    // One picture line, the caption and the line the cursor rests on are the
    // least that can be redrawn in place.
    if (window_rows < 3) {
      pending_ = false;
      return;
    }
    cols = std::min(cols, window_cols);
    rows = std::min(rows, window_rows - 2);
  }

  out_.clear();
  out_ += "\x1b[?2026h";  // synchronised update: no half-drawn picture
  if (lines_drawn_ > 0) {
    out_ += "\x1b[" + std::to_string(lines_drawn_) + "A";
  }
  out_ += "\r\x1b[?7l";  // no auto-wrap while drawing
  for (int ty = 0; ty < rows; ++ty) {
    std::uint32_t fg = 0xFFFFFFFFu;
    std::uint32_t bg = 0xFFFFFFFFu;
    for (int x = 0; x < cols; ++x) {
      // Upper half block: foreground is the top pixel, background the bottom.
      const std::uint8_t* top = frame_.px(x, ty * 2);
      const std::uint8_t* bottom = frame_.px(x, ty * 2 + 1);
      if (packed(top) != fg) {
        fg = packed(top);
        appendColour(out_, "38", top);
      }
      if (packed(bottom) != bg) {
        bg = packed(bottom);
        appendColour(out_, "48", bottom);
      }
      out_ += "\xe2\x96\x80";
    }
    endLine(out_, cols, window_cols);
  }
  std::string caption = caption_;
  if (cols < netdmd::kWidth || rows < kTextRows) {
    caption += "  (window too small: " + std::to_string(cols) + "x" +
               std::to_string(rows * 2) + " of 128x32 shown)";
  }
  if (window_cols > 0 && static_cast<int>(caption.size()) > window_cols) {
    caption.resize(static_cast<std::size_t>(window_cols));
  }
  out_ += caption;
  endLine(out_, static_cast<int>(caption.size()), window_cols);
  out_ += "\x1b[?7h\x1b[?2026l";

  if (!put(out_)) return;
  lines_drawn_ = rows + 1;
  pending_ = false;
  last_draw_ = std::chrono::steady_clock::now();
}

// -------------------------------------------------------------------- dump

DumpPanel::~DumpPanel() {
  if (index_ != nullptr) std::fclose(index_);
}

bool DumpPanel::begin() {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(dir_, ec);
  if (ec) {
    fail("dump: cannot create %s: %s", dir_.c_str(), ec.message().c_str());
    failed_ = true;
    return false;
  }
  // Two runs in one directory could not be told apart afterwards.
  for (fs::directory_iterator it(dir_, ec), end; !ec && it != end;
       it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name == "index.tsv" || name.rfind("frame-", 0) == 0) {
      fail("dump: %s already holds a dump (%s). Remove it or name another "
           "directory.",
           dir_.c_str(), name.c_str());
      failed_ = true;
      return false;
    }
  }
  if (ec) {
    fail("dump: cannot read %s: %s", dir_.c_str(), ec.message().c_str());
    failed_ = true;
    return false;
  }
  const std::string path = dir_ + "/index.tsv";
  index_ = std::fopen(path.c_str(), "w");
  if (index_ == nullptr ||
      std::fputs("seq\tnow_ms\tsource\tfile\n", index_) < 0 ||
      std::fflush(index_) != 0) {
    fail("dump: cannot write %s: %s", path.c_str(), std::strerror(errno));
    failed_ = true;
    return false;
  }
  return true;
}

void DumpPanel::label(const char* source, std::uint32_t now_ms) {
  source_ = source;
  now_ms_ = now_ms;
}

void DumpPanel::show(const netdmd::Frame& frame) {
  if (failed_ || index_ == nullptr) return;
  char name[64];
  std::snprintf(name, sizeof(name), "frame-%06u-%s.ppm",
                static_cast<unsigned>(seq_ + 1), source_.c_str());
  const std::string path = dir_ + "/" + name;
  const std::string tmp = path + ".tmp";

  // Written under another name and renamed, so a reader never sees a frame
  // file that is not complete.
  std::FILE* f = std::fopen(tmp.c_str(), "wb");
  bool ok = f != nullptr;
  if (ok) {
    ok = std::fprintf(f, "P6\n%d %d\n255\n", netdmd::kWidth, netdmd::kHeight) >
             0 &&
         std::fwrite(frame.rgb, 1, sizeof(frame.rgb), f) == sizeof(frame.rgb);
    ok = (std::fclose(f) == 0) && ok;
  }
  ok = ok && std::rename(tmp.c_str(), path.c_str()) == 0;
  ok = ok && std::fprintf(index_, "%u\t%u\t%s\t%s\n",
                          static_cast<unsigned>(seq_ + 1),
                          static_cast<unsigned>(now_ms_), source_.c_str(),
                          name) > 0;
  ok = ok && std::fflush(index_) == 0;
  if (!ok) {
    failed_ = true;
    fail("dump: cannot write %s: %s", path.c_str(), std::strerror(errno));
    return;
  }
  ++seq_;
}

}  // namespace sim
