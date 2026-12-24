// Log lines of the simulator. Host only.
#pragma once

namespace sim {

// info: progress. Hidden by --quiet.
// warn: a sender or a sink did something wrong. The simulator carries on.
// fail: the simulator could not do its job. Makes the exit status 1.
void info(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void fail(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

void setQuiet(bool quiet);
int failures();

// Finished lines go to stderr unless a writer is set. The terminal panel sets
// one so that log lines scroll above the picture instead of through it.
using LineWriter = void (*)(void* ctx, const char* line);
void setLineWriter(LineWriter writer, void* ctx);

}  // namespace sim
