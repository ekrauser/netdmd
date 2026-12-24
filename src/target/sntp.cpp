// SNTP client on LwIP's UDP callback API, and the UTC clock it sets.
// See docs/platform.md, "Time".
//
// The LwIP library pinned for this build ships the headers of LwIP's own
// SNTP application and not its source, so the client is here. The packet and
// the clock arithmetic are in sntp_packet.h and wallclock.h, which have no
// board dependencies.
#include "sntp.h"

#include <Arduino.h>

#include <cstdlib>
#include <cstring>

#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"

#include "board.h"
#include "sntp_packet.h"
#include "wallclock.h"

namespace netdmd {
namespace platform {
namespace {

constexpr std::uint32_t kAnswerTimeoutMs = 3000;
constexpr std::uint32_t kResolveTimeoutMs = 10000;
// After an answer the next question comes after 64 s, then 128, up to 1024.
// The short first intervals let the clock measure the tick rate early.
constexpr std::uint32_t kPollFirstS = 64;
constexpr std::uint32_t kPollMaxS = 1024;
// After a failure the next server is tried after 4 s, then 8, up to 64.
constexpr std::uint32_t kRetryFirstS = 4;
constexpr std::uint32_t kRetryMaxS = 64;
// A correction this large is worth a console line.
constexpr std::int64_t kReportStepMs = 100;

enum class State : std::uint8_t {
  Idle,       // waiting for next_ms_ or for the network
  Resolving,  // waiting for DNS
  Waiting,    // request sent, waiting for the answer
};

WallClock g_clock;

State g_state = State::Idle;
struct udp_pcb* g_pcb = nullptr;
const char* g_configured = nullptr;
ip_addr_t g_dhcp_servers[LWIP_DHCP_MAX_NTP_SERVERS];
std::uint8_t g_dhcp_count = 0;

std::uint32_t g_candidate = 0;   // which server is asked next
ip_addr_t g_server;              // the server being asked
std::uint32_t g_cookie_hi = 0;
std::uint32_t g_cookie_lo = 0;
std::uint32_t g_sent_ms = 0;
std::uint32_t g_deadline_ms = 0;
std::uint32_t g_next_ms = 0;
std::uint32_t g_poll_s = kPollFirstS;
std::uint32_t g_retry_s = kRetryFirstS;
std::uintptr_t g_generation = 0;  // tells a late DNS answer from a current one
bool g_network_was_ready = false;

std::uint32_t g_sent = 0;
std::uint32_t g_answers = 0;
std::uint32_t g_rejected = 0;
std::uint32_t g_timeouts = 0;
std::uint8_t g_stratum = 0;
char g_server_text[IP4ADDR_STRLEN_MAX] = "none";

// True from at_ms on, for the 24.8 days that a signed difference can tell
// "after" from "before". Nothing here waits longer than 1024 s.
bool due(std::uint32_t now_ms, std::uint32_t at_ms) {
  return static_cast<std::int32_t>(now_ms - at_ms) >= 0;
}

// A millisecond count for the console's 32-bit %ld, held at the ends of its
// range instead of wrapping into a small number.
long printable(std::int64_t ms) {
  if (ms > 2000000000) return 2000000000;
  if (ms < -2000000000) return -2000000000;
  return static_cast<long>(ms);
}

std::uint32_t candidateCount() { return (g_configured != nullptr ? 1u : 0u) + g_dhcp_count; }

void failed(std::uint32_t now_ms) {
  ++g_generation;
  g_state = State::Idle;
  g_next_ms = now_ms + g_retry_s * 1000;
  if (g_retry_s < kRetryMaxS) g_retry_s *= 2;
  ++g_candidate;  // the next server, if there is another
}

void send(std::uint32_t now_ms) {
  g_cookie_hi = static_cast<std::uint32_t>(std::rand()) ^ (micros() << 12);
  g_cookie_lo = static_cast<std::uint32_t>(std::rand()) ^ now_ms;

  struct pbuf* out = pbuf_alloc(PBUF_TRANSPORT, sntp::kPacketBytes, PBUF_RAM);
  if (out == nullptr) {
    failed(now_ms);
    return;
  }
  sntp::buildRequest(static_cast<std::uint8_t*>(out->payload), g_cookie_hi, g_cookie_lo);
  const err_t err = udp_sendto(g_pcb, out, &g_server, sntp::kPort);
  pbuf_free(out);
  if (err != ERR_OK) {
    failed(now_ms);
    return;
  }
  ++g_sent;
  g_sent_ms = millis();
  g_deadline_ms = g_sent_ms + kAnswerTimeoutMs;
  g_state = State::Waiting;
}

void onResolved(const char* /*name*/, const ip_addr_t* addr, void* arg) {
  if (g_state != State::Resolving || reinterpret_cast<std::uintptr_t>(arg) != g_generation) {
    return;
  }
  const std::uint32_t now_ms = millis();
  if (addr == nullptr) {
    failed(now_ms);
    return;
  }
  g_server = *addr;
  send(now_ms);
}

void ask(std::uint32_t now_ms) {
  const std::uint32_t count = candidateCount();
  if (count == 0 || g_pcb == nullptr) {
    g_next_ms = now_ms + kRetryMaxS * 1000;
    return;
  }
  std::uint32_t pick = g_candidate % count;
  g_candidate = pick;
  if (g_configured != nullptr) {
    if (pick == 0) {
      // Handles a dotted address without a query.
      const err_t err = dns_gethostbyname(g_configured, &g_server, onResolved,
                                          reinterpret_cast<void*>(g_generation));
      if (err == ERR_OK) {
        send(now_ms);
      } else if (err == ERR_INPROGRESS) {
        g_state = State::Resolving;
        g_deadline_ms = now_ms + kResolveTimeoutMs;
      } else {
        failed(now_ms);
      }
      return;
    }
    --pick;
  }
  g_server = g_dhcp_servers[pick];
  send(now_ms);
}

void onAnswer(void* /*arg*/, struct udp_pcb* /*pcb*/, struct pbuf* p, const ip_addr_t* addr,
              u16_t port) {
  if (p == nullptr) return;
  std::uint8_t packet[sntp::kPacketBytes];
  const std::size_t len = pbuf_copy_partial(p, packet, sizeof(packet), 0);
  pbuf_free(p);

  if (g_state != State::Waiting) return;
  if (port != sntp::kPort || !ip_addr_cmp(addr, &g_server)) return;

  const std::uint32_t now_ms = millis();
  sntp::Reply reply;
  const sntp::Verdict verdict = sntp::parseReply(packet, len, g_cookie_hi, g_cookie_lo, reply);
  if (verdict == sntp::Verdict::NotOurRequest) return;  // an old answer: keep waiting
  if (verdict != sntp::Verdict::Ok) {
    ++g_rejected;
    if (verdict == sntp::Verdict::KissOfDeath) g_retry_s = kRetryMaxS;
    failed(now_ms);
    return;
  }

  const bool first = !g_clock.isSet();
  g_clock.set(sntp::utcAtArrival(reply, now_ms - g_sent_ms), now_ms);
  ++g_answers;
  g_stratum = reply.stratum;
  ip4addr_ntoa_r(ip_2_ip4(&g_server), g_server_text, sizeof(g_server_text));

  if (first) {
    const CivilTime t = civilFromUnix(g_clock.utcMs(now_ms) / 1000);
    logLine("time: %04d-%02d-%02d %02d:%02d:%02d UTC from %s (stratum %u)", t.year, t.month, t.day,
            t.hour, t.minute, t.second, g_server_text, static_cast<unsigned>(g_stratum));
  } else {
    const std::int64_t step = g_clock.lastStepMs();
    if (step >= kReportStepMs || step <= -kReportStepMs) {
      logLine("time: corrected by %ld ms, tick rate %ld ppm", printable(step),
              static_cast<long>(g_clock.ratePpm()));
    }
  }

  ++g_generation;
  g_state = State::Idle;
  g_next_ms = now_ms + g_poll_s * 1000;
  if (g_poll_s < kPollMaxS) g_poll_s *= 2;
  g_retry_s = kRetryFirstS;
}

}  // namespace

bool timeIsSet() { return g_clock.isSet(); }

std::int64_t utcMilliseconds() { return g_clock.isSet() ? g_clock.utcMs(millis()) : 0; }

std::uint32_t utcSeconds() { return static_cast<std::uint32_t>(utcMilliseconds() / 1000); }

bool utcSecondsAt(std::uint32_t now_ms, std::int64_t& utc_seconds) {
  if (!g_clock.isSet()) return false;
  utc_seconds = g_clock.utcMs(now_ms) / 1000;
  return true;
}

void timeBegin(const char* server) {
  g_configured = (server != nullptr && server[0] != '\0') ? server : nullptr;
  g_pcb = udp_new();
  if (g_pcb == nullptr) {
    raiseFault("time: no UDP socket for the SNTP client");
    return;
  }
  udp_recv(g_pcb, onAnswer, nullptr);
  g_next_ms = millis();
  logLine("time: SNTP server %s, then those offered by DHCP",
          g_configured != nullptr ? g_configured : "(none configured)");
}

void timeService(std::uint32_t now_ms, bool network_ready) {
  g_clock.advance(now_ms);

  if (!network_ready) {
    if (g_network_was_ready) {
      // Drop what was in flight.
      g_network_was_ready = false;
      ++g_generation;
      g_state = State::Idle;
      g_retry_s = kRetryFirstS;
    }
    return;
  }
  if (!g_network_was_ready) {
    // The network is there, at start or again: ask now. Setting the time here
    // and not when the network went away matters after a long outage, when a
    // time set back then could read as "not due yet" (see due()).
    g_network_was_ready = true;
    g_next_ms = now_ms;
  }

  switch (g_state) {
    case State::Idle:
      if (due(now_ms, g_next_ms)) ask(now_ms);
      break;
    case State::Resolving:
      if (due(now_ms, g_deadline_ms)) failed(now_ms);
      break;
    case State::Waiting:
      if (due(now_ms, g_deadline_ms)) {
        ++g_timeouts;
        failed(now_ms);
      }
      break;
  }
}

void timeTickRateChanged() {
  g_clock.forgetRate();
  g_poll_s = kPollFirstS;
  if (g_state == State::Idle) g_next_ms = millis();
}

void timeLogStatus() {
  if (g_clock.isSet()) {
    const CivilTime t = civilFromUnix(utcMilliseconds() / 1000);
    logLine("time: %04d-%02d-%02d %02d:%02d:%02d UTC, last from %s (stratum %u), next poll every "
            "%lu s",
            t.year, t.month, t.day, t.hour, t.minute, t.second, g_server_text,
            static_cast<unsigned>(g_stratum), static_cast<unsigned long>(g_poll_s));
    logLine("time: last correction %ld ms, tick rate %ld ppm", printable(g_clock.lastStepMs()),
            static_cast<long>(g_clock.ratePpm()));
  } else {
    logLine("time: not set yet");
  }
  logLine("time: %lu requests, %lu answers, %lu rejected, %lu timeouts; %u server(s) from DHCP",
          static_cast<unsigned long>(g_sent), static_cast<unsigned long>(g_answers),
          static_cast<unsigned long>(g_rejected), static_cast<unsigned long>(g_timeouts),
          static_cast<unsigned>(g_dhcp_count));
}

}  // namespace platform
}  // namespace netdmd

// LwIP's DHCP client calls this with the time servers the DHCP server offers
// (option 42), because LWIP_DHCP_GET_NTP_SRV is set in STM32lwipopts.h.
extern "C" void dhcp_set_ntp_servers(u8_t count, const ip4_addr_t* servers) {
  using namespace netdmd::platform;
  if (count > LWIP_DHCP_MAX_NTP_SERVERS) count = LWIP_DHCP_MAX_NTP_SERVERS;
  for (u8_t i = 0; i < count; ++i) ip_addr_copy_from_ip4(g_dhcp_servers[i], servers[i]);
  g_dhcp_count = count;
}
