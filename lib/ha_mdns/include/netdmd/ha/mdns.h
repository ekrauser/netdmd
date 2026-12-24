// Announces the display on the local network (mDNS and DNS-SD, RFC 6762 and
// RFC 6763) so that Home Assistant finds it by itself: its ESPHome
// integration browses for "_esphomelib._tcp.local." and offers the device it
// finds. docs/home-assistant.md has the records and where they come from.
//
// Sans-IO: the transport joins the group 224.0.0.251 on UDP port 5353, hands
// every datagram it receives there to datagram(), and sends whatever is
// written to the reply writer to 224.0.0.251 port 5353. poll() sends the
// announcements nobody asked for (start-up, address change). Both must be
// called from one context, the main loop.
//
// It is a responder for one service on one host name, nothing more: it does
// not probe for or defend its name (the host name has to be unique on the
// network, which Home Assistant needs anyway), answers on IPv4 only, and
// always answers to the group, so one-shot unicast queries get no reply.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/ha/device.h"
#include "netdmd/io.h"

namespace netdmd {
namespace ha {

class MdnsResponder final : public DatagramSink {
 public:
  static constexpr std::uint16_t kPort = 5353;
  // Largest datagram it sends: all six records, with every string at the
  // length the ESPHome protocol allows and the longest alias, come to about
  // 1035 bytes.
  static constexpr std::size_t kTxBytes = 1072;

  struct Service {
    // The DNS-SD service, "_esphomelib._tcp" by default: what Home
    // Assistant's ESPHome integration browses for.
    const char* type = "_esphomelib";
    const char* protocol = "_tcp";
    std::uint16_t port = 6053;
    // The "version" text record: the release of the protocol the API server
    // speaks, the same value it reports as the ESPHome version.
    const char* version = "2026.12.2";
    // A second host name that gets the same address, without ".local".
    // Null for none. For the pinball hosts, which look for the display as
    // "zedmd-wifi.local" when no address is configured (docs/pinball.md).
    const char* alias = nullptr;
    // Time to live: host name records, then the others (RFC 6762, 10).
    std::uint32_t host_ttl_s = 120;
    std::uint32_t other_ttl_s = 4500;
    // Never more replies than this in any one second.
    std::uint8_t max_replies_per_s = 10;
  };

  MdnsResponder(const Identity& identity, Device& device);
  MdnsResponder(const Identity& identity, Device& device, const Service& service);

  // What the discovery record says about encryption of the API. Home
  // Assistant connects without a key unless it reads "required".
  enum class Encryption : std::uint8_t { None, Supported, Required };
  // Announces the service again if this is a change.
  void setEncryption(Encryption encryption);

  // DatagramSink. reply goes to the group; a null reply means no answer.
  void datagram(const std::uint8_t* data, std::size_t len, ByteWriter* reply,
                std::uint32_t now_ms) override;

  // Call from the main loop. Announces the service twice, one second apart,
  // once the device has an address and again whenever the address changes.
  //
  // client_connected: whether a client of the service is connected. While none
  // is, the service signs off and comes back (RFC 6762, 10.1) after 5, 15, 35
  // and 75 seconds and then every minute, 12 times in all. Home Assistant needs
  // that after a change of address: it ignores an announcement while it still
  // takes the old connection for alive, which can last two minutes, and it does
  // not react to one that repeats what it has already heard. Without this it
  // keeps trying the old address.
  void poll(std::uint32_t now_ms, ByteWriter& group, bool client_connected = true);

 private:
  enum Record : std::uint8_t {
    kPtrServices = 1 << 0,  // _services._dns-sd._udp.local -> service type
    kPtrType = 1 << 1,      // service type -> this instance
    kSrv = 1 << 2,          // instance -> host and port
    kTxt = 1 << 3,          // instance -> mac, friendly_name, version, ...
    kA = 1 << 4,            // host -> IPv4 address
    kAliasA = 1 << 5,       // Service::alias -> the same address
  };

  bool haveAddress() const;
  void readAddress(std::uint32_t now_ms);
  std::size_t build(std::uint8_t answers, std::uint8_t additionals, bool goodbye = false);
  bool allowReply(std::uint32_t now_ms);

  const Identity& id_;
  Device& device_;
  Service svc_;

  Encryption encryption_ = Encryption::None;

  std::uint8_t ip_[4] = {0, 0, 0, 0};
  bool have_read_ = false;
  std::uint32_t last_read_ms_ = 0;

  std::uint8_t announce_left_ = 0;
  std::uint32_t announce_at_ms_ = 0;

  bool alone_ = false;  // no client, and the times below are running
  std::uint8_t return_left_ = 0;
  std::uint32_t return_wait_ms_ = 0;
  std::uint32_t return_at_ms_ = 0;

  std::uint32_t window_start_ms_ = 0;
  std::uint8_t window_replies_ = 0;
  bool have_window_ = false;

  std::uint8_t tx_[kTxBytes];
};

}  // namespace ha
}  // namespace netdmd
