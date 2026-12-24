#include "log.h"

#include <cstdarg>
#include <cstdio>

namespace sim {

namespace {

bool g_quiet = false;
int g_failures = 0;
LineWriter g_writer = nullptr;
void* g_writer_ctx = nullptr;

void emit(const char* prefix, const char* fmt, va_list args) {
  char line[1024];
  const int n = std::snprintf(line, sizeof(line), "%s", prefix);
  std::vsnprintf(line + n, sizeof(line) - static_cast<std::size_t>(n), fmt,
                 args);
  if (g_writer != nullptr) {
    g_writer(g_writer_ctx, line);
  } else {
    std::fprintf(stderr, "%s\n", line);
    std::fflush(stderr);
  }
}

}  // namespace

void info(const char* fmt, ...) {
  if (g_quiet) return;
  va_list args;
  va_start(args, fmt);
  emit("", fmt, args);
  va_end(args);
}

void warn(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  emit("warning: ", fmt, args);
  va_end(args);
}

void fail(const char* fmt, ...) {
  ++g_failures;
  va_list args;
  va_start(args, fmt);
  emit("error: ", fmt, args);
  va_end(args);
}

void setQuiet(bool quiet) { g_quiet = quiet; }

int failures() { return g_failures; }

void setLineWriter(LineWriter writer, void* ctx) {
  g_writer = writer;
  g_writer_ctx = ctx;
}

}  // namespace sim
