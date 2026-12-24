// Host simulator entry point.
//
// netdmd's portable core on Linux: real sockets in, and as the panel a
// picture in the terminal, PPM files, or nothing. The sinks and the
// compositor are the code the board runs; what differs is this directory.
// Sinks are registered in wiring.cpp. docs/simulator.md.
#include <arpa/inet.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "clock.h"
#include "display.h"
#include "event_loop.h"
#include "log.h"
#include "netdmd/compositor.h"
#include "netdmd/frame.h"
#include "panels.h"
#include "selftest.h"
#include "wiring.h"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitFailed = 1;  // a runtime error, reported on stderr
constexpr int kExitUsage = 2;   // the command line was wrong

// The compositor wants to be asked every few milliseconds.
constexpr int kTickMs = 5;

const char kUsage[] =
    "usage: program [options]\n"
    "\n"
    "netdmd host simulator: the sinks and the compositor on real sockets,\n"
    "with the panel drawn in the terminal. Runs until Ctrl-C.\n"
    "\n"
    "panel\n"
    "  --headless            draw nothing (also when stdout is not a terminal)\n"
    "  --dump DIR            write each shown frame as a PPM file into DIR\n"
    "\n"
    "network\n"
    "  --bind ADDR           IPv4 address to listen on (default 0.0.0.0)\n"
    "  --port-offset N       add N to every default port\n"
    "  --port NAME=PORT      set one listener's port; 0 picks a free one.\n"
    "                        May be repeated. NAME as in the 'listening' lines\n"
    "\n"
    "run\n"
    "  --duration SECONDS    stop after this long (default: run until stopped)\n"
    "  --quiet               print warnings and errors only\n"
    "  --stream-timeout MS   silence after which Stream loses the display\n"
    "  --pinball-timeout MS  the same for Pinball\n"
    "  --clock-start MS      first value of now_ms (to put the wrap at 2^32\n"
    "                        inside a run)\n"
    "  --selftest            check the socket glue against mock sinks, exit\n"
    "  --version, --help\n"
    "\n"
    "exit status: 0 clean stop, 1 runtime error, 2 bad command line\n";

struct Options {
  bool headless = false;
  bool quiet = false;
  bool selftest = false;
  bool dump = false;
  std::string dump_dir;
  bool timed = false;
  double duration_s = 0;
  std::string bind = "0.0.0.0";
  long port_offset = 0;
  std::vector<std::pair<std::string, std::uint16_t>> ports;
  std::uint32_t clock_start = 0;
  netdmd::Compositor::Config compositor;
};

volatile std::sig_atomic_t g_stop = 0;

void onSignal(int) { g_stop = 1; }

// The numbers on the command line are plain decimals. strtol and strtod take
// more than that (leading blanks, hex, exponents, "inf"), so the text is
// checked first.
bool allDigits(const std::string& s, std::size_t from) {
  if (from >= s.size()) return false;
  for (std::size_t i = from; i < s.size(); ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
  }
  return true;
}

bool parseUnsigned(const std::string& s, unsigned long max,
                   unsigned long* out) {
  if (!allDigits(s, 0)) return false;
  errno = 0;
  const unsigned long v = std::strtoul(s.c_str(), nullptr, 10);
  if (errno != 0 || v > max) return false;
  *out = v;
  return true;
}

bool parseSigned(const std::string& s, long min, long max, long* out) {
  const bool sign = !s.empty() && (s[0] == '-' || s[0] == '+');
  if (!allDigits(s, sign ? 1 : 0)) return false;
  errno = 0;
  const long v = std::strtol(s.c_str(), nullptr, 10);
  if (errno != 0 || v < min || v > max) return false;
  *out = v;
  return true;
}

// Seconds, with an optional fraction: "30", "0.5", ".5", "2.".
bool parseSeconds(const std::string& s, double* out) {
  std::size_t digits = 0;
  std::size_t dots = 0;
  for (char ch : s) {
    if (ch >= '0' && ch <= '9') ++digits;
    else if (ch == '.') ++dots;
    else return false;
  }
  if (digits == 0 || dots > 1) return false;
  errno = 0;
  const double v = std::strtod(s.c_str(), nullptr);
  if (errno != 0 || v > 1e9) return false;
  *out = v;
  return true;
}

int usageError(const std::string& message) {
  std::fprintf(stderr, "error: %s\nTry --help.\n", message.c_str());
  return kExitUsage;
}

// Returns -1 to carry on, or the exit status to stop with.
int parseArgs(int argc, char** argv, Options* opt) {
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    std::string value;
    bool has_value = false;
    const std::size_t eq = arg.find('=');
    if (arg.rfind("--", 0) == 0 && eq != std::string::npos) {
      value = arg.substr(eq + 1);
      arg = arg.substr(0, eq);
      has_value = true;
    }
    // Options that take a value accept "--name value" and "--name=value".
    const auto need = [&](std::string* out) {
      if (has_value) {
        *out = value;
        return true;
      }
      if (i + 1 >= argc) return false;
      *out = argv[++i];
      return true;
    };
    const auto flag = [&](bool* out) {
      *out = true;
      return !has_value;
    };

    std::string v;
    unsigned long n = 0;
    if (arg == "--help" || arg == "-h") {
      if (has_value) return usageError("--help takes no value");
      std::fputs(kUsage, stdout);
      return kExitOk;
    } else if (arg == "--version") {
      if (has_value) return usageError("--version takes no value");
      std::printf("netdmd sim %s\n", netdmd::version());
      return kExitOk;
    } else if (arg == "--headless") {
      if (!flag(&opt->headless)) return usageError("--headless takes no value");
    } else if (arg == "--quiet") {
      if (!flag(&opt->quiet)) return usageError("--quiet takes no value");
    } else if (arg == "--selftest") {
      if (!flag(&opt->selftest)) return usageError("--selftest takes no value");
    } else if (arg == "--dump") {
      if (!need(&opt->dump_dir) || opt->dump_dir.empty()) {
        return usageError("--dump needs a directory");
      }
      opt->dump = true;
    } else if (arg == "--duration") {
      if (!need(&v) || !parseSeconds(v, &opt->duration_s)) {
        return usageError("--duration needs a number of seconds");
      }
      opt->timed = true;
    } else if (arg == "--bind") {
      in_addr parsed{};
      if (!need(&opt->bind) ||
          ::inet_pton(AF_INET, opt->bind.c_str(), &parsed) != 1) {
        return usageError(
            "--bind needs an IPv4 address in numbers, such as 127.0.0.1");
      }
    } else if (arg == "--port-offset") {
      if (!need(&v) || !parseSigned(v, -65535, 65535, &opt->port_offset)) {
        return usageError("--port-offset needs a number");
      }
    } else if (arg == "--port") {
      // The value has an '=' of its own: --port ddp=14048, --port=ddp=14048.
      if (!need(&v)) return usageError("--port needs NAME=PORT");
      const std::size_t sep = v.find('=');
      if (sep == std::string::npos || sep == 0 ||
          !parseUnsigned(v.substr(sep + 1), 65535, &n)) {
        return usageError("--port needs NAME=PORT, for example --port raw=5000");
      }
      opt->ports.emplace_back(v.substr(0, sep), static_cast<std::uint16_t>(n));
    } else if (arg == "--stream-timeout") {
      if (!need(&v) || !parseUnsigned(v, 0xFFFFFFFFul, &n) || n == 0) {
        return usageError("--stream-timeout needs milliseconds, 1 or more");
      }
      opt->compositor.stream_timeout_ms = static_cast<std::uint32_t>(n);
    } else if (arg == "--pinball-timeout") {
      if (!need(&v) || !parseUnsigned(v, 0xFFFFFFFFul, &n) || n == 0) {
        return usageError("--pinball-timeout needs milliseconds, 1 or more");
      }
      opt->compositor.pinball_timeout_ms = static_cast<std::uint32_t>(n);
    } else if (arg == "--clock-start") {
      if (!need(&v) || !parseUnsigned(v, 0xFFFFFFFFul, &n)) {
        return usageError("--clock-start needs milliseconds, 0 to 4294967295");
      }
      opt->clock_start = static_cast<std::uint32_t>(n);
    } else {
      return usageError("unknown option " + std::string(argv[i]));
    }
  }
  return -1;
}

void printAbovePicture(void* ctx, const char* line) {
  static_cast<sim::TerminalPanel*>(ctx)->printAbove(line);
}

int run(const Options& opt) {
  sim::info("netdmd sim %s", netdmd::version());

  // Panels.
  std::unique_ptr<sim::TerminalPanel> terminal;
  if (!opt.headless) {
    if (::isatty(STDOUT_FILENO) != 0) {
      terminal = std::make_unique<sim::TerminalPanel>();
      terminal->setStopFlag(&g_stop);
      terminal->begin();
    } else {
      sim::info("stdout is not a terminal: running headless");
    }
  }
  // The dump directory is touched further down, once the command line and
  // the ports have turned out to be good.
  std::unique_ptr<sim::DumpPanel> dump;
  if (opt.dump) dump = std::make_unique<sim::DumpPanel>(opt.dump_dir);

  // The same compositor as on the board, with the panels behind it. Static:
  // it holds three frames.
  static netdmd::Compositor compositor(opt.compositor);
  static sim::Display display(compositor, terminal.get(), dump.get());

  // Sockets and sinks.
  const sim::Clock clock(opt.clock_start);
  sim::EventLoop loop(clock, opt.bind);
  sim::Wiring wiring(loop, opt.bind);
  wiring.setOffset(opt.port_offset);
  for (const auto& p : opt.ports) wiring.setPort(p.first, p.second);
  sim::wire(wiring, display);
  if (!wiring.usageError().empty()) return usageError(wiring.usageError());
  if (!wiring.ok()) return kExitFailed;
  const std::vector<std::string> unknown = wiring.unknownNames();
  if (!unknown.empty()) {
    return usageError("--port " + unknown[0] + ": no listener has that name (" +
                      wiring.names() + ")");
  }
  if (dump) {
    if (!dump->begin()) return kExitFailed;
    sim::info("dumping frames to %s", opt.dump_dir.c_str());
  }
  // tools/sim_smoke.sh waits for this line before it sends.
  sim::info("ready");

  // From here log lines share the terminal with the picture.
  if (terminal && ::isatty(STDERR_FILENO) != 0) {
    sim::setLineWriter(printAbovePicture, terminal.get());
  }

  const std::uint64_t run_ms =
      static_cast<std::uint64_t>(opt.duration_s * 1000.0 + 0.5);
  while (g_stop == 0 && sim::failures() == 0) {
    const std::uint32_t now = clock.nowMs();
    wiring.tick(now);   // the idle renderer, the sinks' poll()
    display.tick(now);  // a source that timed out loses the display
    if (terminal) terminal->tick();

    int wait = kTickMs;
    if (opt.timed) {
      const std::uint64_t up = clock.upMs();
      if (up >= run_ms) break;
      wait = static_cast<int>(
          std::min<std::uint64_t>(run_ms - up, static_cast<std::uint64_t>(wait)));
    }
    loop.poll(wait);
  }

  loop.shutdown();  // closed() to every sink that still has a connection
  if (terminal) terminal->end();
  sim::setLineWriter(nullptr, nullptr);
  // A terminal that held its output until we were told to stop would hold
  // the summary too.
  if (terminal && terminal->gaveUp() && ::isatty(STDERR_FILENO) != 0) {
    return sim::failures() == 0 ? kExitOk : kExitFailed;
  }

  std::string by_kind;
  for (int k = 0; k < sim::Display::kKinds; ++k) {
    if (!by_kind.empty()) by_kind += ", ";
    by_kind += std::string(sim::Display::kindName(k)) + " " +
               std::to_string(display.shown(k));
  }
  sim::info("frames shown: %u (%s)", static_cast<unsigned>(display.shownTotal()),
            by_kind.c_str());
  for (const sim::EventLoop::ListenerInfo& li : loop.listeners()) {
    if (li.tcp) {
      sim::info("%s tcp %u: connections %llu, refused %llu, bytes %llu",
                li.name.c_str(), static_cast<unsigned>(li.port),
                static_cast<unsigned long long>(li.count),
                static_cast<unsigned long long>(li.refused),
                static_cast<unsigned long long>(li.bytes));
    } else {
      sim::info("%s udp %u: datagrams %llu, bytes %llu", li.name.c_str(),
                static_cast<unsigned>(li.port),
                static_cast<unsigned long long>(li.count),
                static_cast<unsigned long long>(li.bytes));
    }
  }
  return sim::failures() == 0 ? kExitOk : kExitFailed;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  const int stop = parseArgs(argc, argv, &opt);
  if (stop >= 0) return stop;
  sim::setQuiet(opt.quiet);

  // A peer or a terminal that went away is an error return, not a signal.
  std::signal(SIGPIPE, SIG_IGN);
  struct sigaction sa {};
  sa.sa_handler = onSignal;  // no SA_RESTART: poll() returns and the loop ends
  ::sigemptyset(&sa.sa_mask);
  ::sigaction(SIGINT, &sa, nullptr);
  ::sigaction(SIGTERM, &sa, nullptr);

  if (opt.selftest) return sim::selfTest();
  return run(opt);
}
