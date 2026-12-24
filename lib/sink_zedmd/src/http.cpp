// The HTTP side channel of the ZeDMD device. Before it sends a frame, the
// host asks for /handshake on TCP port 80 and learns the size of the display
// and which transport and port to stream to (docs/zedmd.md, "Handshake").
//
// The whole response goes to the peer in one write. That matters: the host
// takes the first chunk it receives as the complete response, so headers and
// body must not travel in separate TCP segments.
#include <cstdio>
#include <cstring>

#include "netdmd/sink_zedmd.h"

namespace netdmd {
namespace zedmd {

namespace {

// More request than any host sends. Beyond it the connection is closed.
constexpr std::uint16_t kMaxRequestBytes = 2048;

// What a ZeDMD reports for settings netdmd does not have. Hosts print them
// and never act on them over the network.
constexpr unsigned kUsbPackageSize = 512;
constexpr unsigned kPanelI2sSpeed = 8;
constexpr unsigned kPanelLatchBlanking = 2;
constexpr unsigned kPanelMinRefreshRate = 60;
// Reported in place of a WiFi network name.
const char kNetworkName[] = "ethernet";

}  // namespace

StreamSink* Device::HttpFactory::accept(ByteWriter& peer, std::uint32_t) {
  for (HttpConn& c : dev_.http_conns_) {
    if (c.used) continue;
    c.used = true;
    c.peer = &peer;
    c.total = 0;
    c.line_len = 0;
    c.done = false;
    c.in_headers = false;
    c.line_empty = true;
    return &c;
  }
  return nullptr;
}

// Reads the request line, waits for the blank line that ends the headers,
// answers, and asks for the connection to be closed. A request body is never
// read: nothing netdmd answers has one.
bool Device::HttpConn::feed(const std::uint8_t* data, std::size_t len,
                            std::uint32_t) {
  if (!used || done) return false;
  for (std::size_t i = 0; i < len; ++i) {
    const char c = static_cast<char>(data[i]);
    if (++total > kMaxRequestBytes) {
      done = true;
      return false;
    }
    if (c == '\r') continue;
    if (c == '\n') {
      if (!in_headers) {
        in_headers = true;
        line_empty = true;
      } else if (line_empty) {
        done = true;
        dev->respond(*this);
        return false;
      } else {
        line_empty = true;
      }
      continue;
    }
    if (!in_headers) {
      if (line_len < sizeof(line) - 1) line[line_len++] = c;
    } else {
      line_empty = false;
    }
  }
  return true;
}

void Device::HttpConn::closed(std::uint32_t) {
  used = false;
  peer = nullptr;
}

// The response body for a GET, or -1 when there is nothing at that path.
int Device::httpBody(const char* target, char* out, std::size_t cap) {
  const bool tcp = settings_.transport == Transport::Tcp;
  const char* protocol = tcp ? "TCP" : "UDP";
  const unsigned port = settings_.stream_port;

  if (std::strcmp(target, "/handshake") == 0) {
    ++stats_.handshakes;
    // Fields, separated by '|': width, height, firmware version, S3 flag,
    // protocol, port, UDP delay, USB package size, brightness, RGB order,
    // panel clock phase, panel driver, panel I2S speed, panel latch blanking,
    // panel minimum refresh rate, Y offset, network name, half-height flag,
    // device ID, WiFi power, device type, panel line decoder.
    return std::snprintf(
        out, cap, "%d|%d|%s|0|%s|%u|%u|%u|%u|0|0|0|%u|%u|%u|0|%s|0|%u|0|0|0",
        kWidth, kHeight, settings_.firmware_version, protocol, port,
        static_cast<unsigned>(settings_.udp_delay_ms), kUsbPackageSize,
        static_cast<unsigned>(brightness_), kPanelI2sSpeed,
        kPanelLatchBlanking, kPanelMinRefreshRate, kNetworkName,
        static_cast<unsigned>(settings_.device_id));
  }
  if (std::strcmp(target, "/") == 0) {
    return std::snprintf(
        out, cap,
        "netdmd %s\nAnswers as a ZeDMD (firmware %s): %dx%d, %s port %u.\n",
        netdmd::version(), settings_.firmware_version, kWidth, kHeight,
        protocol, port);
  }

  // The single values a host falls back to when it cannot use /handshake.
  if (std::strcmp(target, "/get_version") == 0) {
    return std::snprintf(out, cap, "%s", settings_.firmware_version);
  }
  if (std::strcmp(target, "/get_protocol") == 0) {
    return std::snprintf(out, cap, "%s", protocol);
  }
  if (std::strcmp(target, "/get_ssid") == 0) {
    return std::snprintf(out, cap, "%s", kNetworkName);
  }

  struct Number {
    const char* path;
    unsigned value;
  };
  const Number numbers[] = {
      {"/get_width", static_cast<unsigned>(kWidth)},
      {"/get_height", static_cast<unsigned>(kHeight)},
      {"/get_s3", 0},
      {"/get_port", port},
      {"/get_udp_delay", settings_.udp_delay_ms},
      {"/get_brightness", brightness_},
      {"/get_usb_package_size", kUsbPackageSize},
      {"/get_short_id", settings_.device_id},
      {"/get_rgb_order", 0},
      {"/get_y_offset", 0},
      {"/get_panel_clkphase", 0},
      {"/get_panel_driver", 0},
      {"/get_panel_i2sspeed", kPanelI2sSpeed},
      {"/get_panel_latchblanking", kPanelLatchBlanking},
      {"/get_panel_minrefreshrate", kPanelMinRefreshRate},
  };
  for (const Number& n : numbers) {
    if (std::strcmp(target, n.path) == 0) {
      return std::snprintf(out, cap, "%u", n.value);
    }
  }
  return -1;
}

void Device::respond(HttpConn& conn) {
  ++stats_.http_requests;
  if (conn.peer == nullptr) return;

  // "GET /handshake HTTP/1.1": method, then the path up to a space or '?'.
  conn.line[conn.line_len] = '\0';
  const char* method = conn.line;
  const char* target = "";
  char* space = std::strchr(conn.line, ' ');
  if (space != nullptr) {
    *space = '\0';
    char* t = space + 1;
    target = t;
    while (*t != '\0' && *t != ' ' && *t != '?') ++t;
    *t = '\0';
  }

  char body[224];
  int status = 200;
  const char* reason = "OK";
  int n;
  if (std::strcmp(method, "GET") != 0) {
    status = 405;
    reason = "Method Not Allowed";
    n = std::snprintf(body, sizeof(body), "netdmd answers GET only\n");
  } else {
    n = httpBody(target, body, sizeof(body));
    if (n < 0) {
      status = 404;
      reason = "Not Found";
      n = std::snprintf(body, sizeof(body), "not found\n");
    }
  }
  if (n >= static_cast<int>(sizeof(body))) n = sizeof(body) - 1;

  char out[384];
  const int h = std::snprintf(out, sizeof(out),
                              "HTTP/1.1 %d %s\r\n"
                              "Content-Type: text/plain\r\n"
                              "Content-Length: %d\r\n"
                              "Connection: close\r\n"
                              "\r\n",
                              status, reason, n);
  if (h < 0 || h + n > static_cast<int>(sizeof(out))) return;
  std::memcpy(out + h, body, static_cast<std::size_t>(n));
  conn.peer->write(reinterpret_cast<const std::uint8_t*>(out),
                   static_cast<std::size_t>(h + n));
}

}  // namespace zedmd
}  // namespace netdmd
