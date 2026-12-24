// The idle content's settings, and the network facts the board reports.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/idle/canvas.h"
#include "netdmd/idle/local_time.h"

namespace netdmd {
namespace idle {

enum class DateStyle : std::uint8_t {
  WeekdayMonthDay,  // "Wednesday, Dec 23"
  WeekdayDayMonth,  // "Wednesday, 23 Dec"
  Iso,              // "Wed 2026-12-23"
};

struct Settings {
  // The zone the clock shows. The board sets it from src/target/settings.h.
  Zone zone = zones::kUtc;
  // false: "9:41 PM". true: "21:41".
  bool hour24 = false;
  // true: the colon shows during even seconds and hides during odd ones.
  // false: it is always lit, and the clock redraws once a minute.
  bool blink_colon = true;
  DateStyle date_style = DateStyle::WeekdayMonthDay;
  // 0: the plain clock in time_color and date_color. Otherwise the animated
  // clock, redrawn every so many milliseconds; it has colours of its own.
  std::uint16_t animate_ms = 0;
  // How long the network screen stays up after start. 0 skips it. Read at
  // the first render(); later changes have no effect.
  std::uint32_t boot_status_ms = 10000;

  // Clock screen.
  Color time_color{255, 96, 0};     // digits and colon
  Color date_color{150, 150, 150};  // weekday and date line, AM/PM marker
  // Status screens.
  Color title_color{255, 96, 0};    // hostname, "No time yet"
  Color text_color{150, 150, 150};  // address, firmware version
  Color good_color{0, 190, 70};     // "link up"
  Color bad_color{230, 50, 20};     // "no link", "no address"
};

bool operator==(const Settings& a, const Settings& b);
inline bool operator!=(const Settings& a, const Settings& b) {
  return !(a == b);
}

// What the network screen shows. The board fills one in and hands it to
// Renderer::setNetwork whenever something changes (or every loop: an equal
// status costs a comparison and no redraw).
struct NetworkStatus {
  static constexpr std::size_t kHostnameSize = 32;
  static constexpr std::size_t kVersionSize = 24;

  char hostname[kHostnameSize];  // NUL-terminated
  char version[kVersionSize];    // NUL-terminated
  bool link_up = false;          // the Ethernet link is up
  bool has_address = false;      // address below is valid
  std::uint8_t address[4] = {0, 0, 0, 0};  // IPv4: 192.168.1.57 is {192,168,1,57}

  // Starts as config::kHostname and netdmd::version(), link down, no address.
  NetworkStatus();

  // Copy a name in, cutting it to fit.
  void setHostname(const char* name);
  void setVersion(const char* text);
  // Sets the address and has_address.
  void setAddress(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                  std::uint8_t d);
  void clearAddress();
};

bool operator==(const NetworkStatus& a, const NetworkStatus& b);
inline bool operator!=(const NetworkStatus& a, const NetworkStatus& b) {
  return !(a == b);
}

}  // namespace idle
}  // namespace netdmd
