// netdmd answering as a ZeDMD that is reached by address.
//
// Stock pinball software drives a network ZeDMD through one host library,
// libzedmd, which dmd-extensions (dmdext) and libdmdutil both bundle. This
// module is the device end of that conversation. It does no I/O: the platform
// opens the ports and passes bytes in, the module passes complete frames to a
// FrameTarget as Source::Pinball.
//
// What the platform has to open (docs/pinball.md, "Ports"):
//
//   TCP 80                 http()       always. The host fetches /handshake
//                                       here before anything else.
//   TCP stream_port (3333) stream()     when Settings::transport is Tcp
//   UDP stream_port (3333) datagrams()  when Settings::transport is Udp
//
// and call poll() every few milliseconds. The protocol, with the upstream
// file and line for every rule, is in docs/zedmd.md.
//
// A Device holds one Frame per session and must not live on the stack:
// declare it static or as a member of a long-lived object. It is not
// thread-safe: call everything from one context.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/config.h"
#include "netdmd/frame.h"
#include "netdmd/frame_target.h"
#include "netdmd/io.h"

// How many hosts can be connected at once, each with its own picture. With 2,
// a host that connects while another is showing (a game started from a
// front-end that keeps its own connection) takes the display, and the earlier
// host's picture comes back when the later one leaves. With 1, the later host
// replaces the earlier one, whose connection is closed. Each session costs
// one Frame plus about 1.2 KB.
#ifndef NETDMD_ZEDMD_SESSIONS
#define NETDMD_ZEDMD_SESSIONS 2
#endif

namespace netdmd {
namespace zedmd {

// libzedmd asks for the handshake on port 80 and nowhere else.
constexpr std::uint16_t kHttpPort = 80;

// Largest payload of one command. The real firmware refuses anything larger,
// and the host never sends more.
constexpr std::size_t kMaxPayload = 1152;
// Room for one decompressed zone chunk, as in the real firmware.
constexpr std::size_t kInflateBytes = 2048;
// Scratch memory for the decompressor (checked against miniz in inflate.cpp).
constexpr std::size_t kInflaterStateBytes = 8448;

constexpr int kSessions = NETDMD_ZEDMD_SESSIONS;
// TCP connections the platform may hold open on each port before accept()
// refuses. More than kSessions, because a connection that was replaced stays
// counted until the platform reports it closed.
constexpr int kStreamConnections = 8;
constexpr int kHttpConnections = 4;

// How frames travel after the handshake. The device announces one of the two
// and the host obeys. The values are libzedmd's own numbers for them.
enum class Transport : std::uint8_t {
  Udp = 1,
  Tcp = 2,
};

struct Settings {
  Transport transport = Transport::Tcp;
  std::uint16_t stream_port = config::kZeDmdPort;

  // Reported to the host as the ZeDMD firmware version. No current host
  // checks it; dmdext's notes ask for 5.1.4 or later. Must outlive the Device
  // (a string literal).
  const char* firmware_version = "6.1.4";
  // Reported as the device ID, which hosts print as four hex digits.
  std::uint16_t device_id = 0x4E44;
  // UDP only: the pause the host makes between datagrams, in milliseconds.
  std::uint8_t udp_delay_ms = 1;
  // Brightness reported until a host sets one, on ZeDMD's scale of 0 to 15.
  std::uint8_t brightness = 15;

  // A host that has sent nothing for this long is treated as gone. The real
  // firmware uses 5 seconds; a host sends a keep-alive every 100 ms on TCP
  // and every 3 s on UDP.
  std::uint32_t host_timeout_ms = 5000;
  // While its host is alive, an unchanged picture is submitted again this
  // often, so the compositor's Pinball timeout does not end a game that
  // shows a still image. Keep it below that timeout.
  std::uint32_t refresh_ms = 2000;
  // Sessions in use, 1 to kSessions. Lower values exist for tests.
  int sessions = kSessions;
};

// Counters since construction. For the simulator, the test harness and a
// status page; nothing depends on them.
struct Stats {
  std::uint32_t http_requests = 0;
  std::uint32_t handshakes = 0;       // GET /handshake answered
  std::uint32_t connections = 0;      // stream connections accepted
  std::uint32_t refused = 0;          // stream connections refused
  std::uint32_t replaced = 0;         // sessions closed to make room
  std::uint32_t frames = 0;           // pictures shown on RenderFrame
  std::uint32_t clears = 0;           // pictures shown on ClearScreen
  std::uint32_t refreshes = 0;        // unchanged pictures submitted again
  std::uint32_t hidden = 0;           // pictures drawn by a host that does not own the display
  std::uint32_t zone_chunks = 0;      // zone commands applied
  std::uint32_t zones = 0;            // zones written or cleared
  std::uint32_t compressed_chunks = 0;
  std::uint32_t keepalives = 0;
  std::uint32_t other_commands = 0;   // understood and not acted on
  std::uint32_t bad_chunks = 0;       // would not decompress, or cut short
  std::uint32_t oversize = 0;         // payload larger than kMaxPayload
  std::uint32_t resyncs = 0;          // UDP: a datagram was lost mid-command
  std::uint32_t ignored_datagrams = 0;
  std::uint32_t releases = 0;         // times the display was given back
};

class Device {
 public:
  explicit Device(FrameTarget& target);
  Device(FrameTarget& target, const Settings& settings);

  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

  // TCP port 80.
  StreamSinkFactory& http() { return http_factory_; }
  // TCP stream_port. Refuses every connection unless transport is Tcp.
  StreamSinkFactory& stream() { return stream_factory_; }
  // UDP stream_port. Ignores every datagram unless transport is Udp.
  DatagramSink& datagrams() { return datagram_sink_; }

  // Call often. Gives the display back when the host that owns it has gone
  // silent, and hands it to another connected host if there is one.
  void poll(std::uint32_t now_ms);

  // True while a host owns the display (between its first picture and
  // release).
  bool showing() const { return owner_ >= 0; }
  // The brightness the host last asked for, 0 to 15, or Settings::brightness.
  // The sink does not act on it: the platform may map it to the panel.
  std::uint8_t brightness() const { return brightness_; }

  const Settings& settings() const { return settings_; }
  const Stats& stats() const { return stats_; }

 private:
  enum class State : std::uint8_t {
    Hunt,      // looking for the five characters "ZeDMD"
    Command,
    SizeHigh,
    SizeLow,
    Flag,
    Payload,   // collecting size_ bytes into payload
    Skip,      // passing over size_ bytes nobody needs
  };

  // One host's side of the conversation: where its byte stream stands and
  // the picture it has drawn so far.
  struct Session {
    Frame frame;
    std::uint8_t payload[kMaxPayload];
    std::uint32_t last_rx_ms = 0;
    std::uint32_t order = 0;     // which connection came later
    std::uint16_t size = 0;      // payload size of the command being read
    std::uint16_t have = 0;      // payload bytes read or skipped so far
    State state = State::Hunt;
    std::uint8_t matched = 0;    // characters of "ZeDMD" seen
    std::uint8_t command = 0;
    bool compressed = false;
    bool in_use = false;
    bool drawn = false;          // frame holds a picture the host asked to show
  };

  class StreamConn final : public StreamSink {
   public:
    bool feed(const std::uint8_t* data, std::size_t len,
              std::uint32_t now_ms) override;
    void closed(std::uint32_t now_ms) override;

    Device* dev = nullptr;
    int session = -1;  // -1: replaced, close at the next chance
    bool used = false;
  };

  class HttpConn final : public StreamSink {
   public:
    bool feed(const std::uint8_t* data, std::size_t len,
              std::uint32_t now_ms) override;
    void closed(std::uint32_t now_ms) override;

    Device* dev = nullptr;
    ByteWriter* peer = nullptr;
    std::uint16_t total = 0;
    std::uint8_t line_len = 0;
    bool used = false;
    bool done = false;
    bool in_headers = false;
    bool line_empty = true;
    char line[72];  // the request line; longer ones are cut and get a 404
  };

  class StreamFactory final : public StreamSinkFactory {
   public:
    explicit StreamFactory(Device& d) : dev_(d) {}
    StreamSink* accept(ByteWriter& peer, std::uint32_t now_ms) override;

   private:
    Device& dev_;
  };

  class HttpFactory final : public StreamSinkFactory {
   public:
    explicit HttpFactory(Device& d) : dev_(d) {}
    StreamSink* accept(ByteWriter& peer, std::uint32_t now_ms) override;

   private:
    Device& dev_;
  };

  class Datagrams final : public DatagramSink {
   public:
    explicit Datagrams(Device& d) : dev_(d) {}
    void datagram(const std::uint8_t* data, std::size_t len, ByteWriter* reply,
                  std::uint32_t now_ms) override;

   private:
    Device& dev_;
  };

  // device.cpp
  int sessionLimit() const;
  void startSession(int s, std::uint32_t now_ms);
  void endSession(int s, std::uint32_t now_ms);
  int sessionToReplace(std::uint32_t now_ms) const;
  bool silent(const Session& s, std::uint32_t now_ms) const;
  void consume(int s, const std::uint8_t* data, std::size_t len,
               std::uint32_t now_ms);
  void dispatch(int s, std::uint32_t now_ms);
  void applyZones(Session& s, bool rgb888);
  bool mayTake(int s, std::uint32_t now_ms) const;
  void drew(int s, std::uint32_t now_ms);
  void submit(int s, std::uint32_t now_ms);
  void handOver(std::uint32_t now_ms);

  // http.cpp
  void respond(HttpConn& conn);
  int httpBody(const char* target, char* out, std::size_t cap);

  FrameTarget& target_;
  Settings settings_;
  Stats stats_;

  Session sessions_[kSessions];
  StreamConn stream_conns_[kStreamConnections];
  HttpConn http_conns_[kHttpConnections];

  StreamFactory stream_factory_;
  HttpFactory http_factory_;
  Datagrams datagram_sink_;

  int owner_ = -1;                 // session that owns the display, or -1
  std::uint32_t next_order_ = 1;
  std::uint32_t last_submit_ms_ = 0;
  std::uint8_t brightness_;

  // Shared by all sessions: used only inside one call.
  std::uint8_t inflated_[kInflateBytes];
  alignas(8) std::uint8_t inflater_[kInflaterStateBytes];
};

}  // namespace zedmd
}  // namespace netdmd
