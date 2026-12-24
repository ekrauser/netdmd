#include "netdmd/idle/settings.h"

#include <cstring>

#include "netdmd/config.h"
#include "netdmd/frame.h"

namespace netdmd {
namespace idle {

namespace {

// strncpy that always terminates.
void copyText(char* dst, std::size_t size, const char* src) {
  if (src == nullptr) src = "";
  std::size_t i = 0;
  for (; i + 1 < size && src[i] != '\0'; ++i) dst[i] = src[i];
  // Fill the rest so two statuses with the same text compare equal whatever
  // was in the buffer before.
  for (; i < size; ++i) dst[i] = '\0';
}

}  // namespace

bool operator==(const Settings& a, const Settings& b) {
  return a.zone == b.zone && a.hour24 == b.hour24 &&
         a.blink_colon == b.blink_colon && a.date_style == b.date_style &&
         a.animate_ms == b.animate_ms &&
         a.boot_status_ms == b.boot_status_ms && a.time_color == b.time_color &&
         a.date_color == b.date_color && a.title_color == b.title_color &&
         a.text_color == b.text_color && a.good_color == b.good_color &&
         a.bad_color == b.bad_color;
}

NetworkStatus::NetworkStatus() {
  setHostname(config::kHostname);
  setVersion(netdmd::version());
}

void NetworkStatus::setHostname(const char* name) {
  copyText(hostname, sizeof(hostname), name);
}

void NetworkStatus::setVersion(const char* text) {
  copyText(version, sizeof(version), text);
}

void NetworkStatus::setAddress(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                               std::uint8_t d) {
  address[0] = a;
  address[1] = b;
  address[2] = c;
  address[3] = d;
  has_address = true;
}

void NetworkStatus::clearAddress() {
  address[0] = address[1] = address[2] = address[3] = 0;
  has_address = false;
}

bool operator==(const NetworkStatus& a, const NetworkStatus& b) {
  return a.link_up == b.link_up && a.has_address == b.has_address &&
         std::memcmp(a.address, b.address, sizeof(a.address)) == 0 &&
         std::strncmp(a.hostname, b.hostname, sizeof(a.hostname)) == 0 &&
         std::strncmp(a.version, b.version, sizeof(a.version)) == 0;
}

}  // namespace idle
}  // namespace netdmd
