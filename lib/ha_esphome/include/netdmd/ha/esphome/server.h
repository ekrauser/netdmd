// The display as a Home Assistant device, by speaking the server side of the
// ESPHome native API. Home Assistant's own ESPHome integration connects to
// this server (TCP 6053) and creates the device and its entities.
// docs/home-assistant.md has the reasons and the entity list.
//
// Sans-IO like the protocol sinks: the transport hands each TCP connection on
// the port to accept(), feeds it bytes, and calls poll() from the main loop.
// Nothing here opens a socket, reads a clock or allocates.
//
// Not reentrant: accept(), feed(), closed() and poll() must all be called
// from one context, the main loop. Never from an interrupt.
//
//   static netdmd::ha::Identity identity;      // filled in during start-up
//   static netdmd::ha::EsphomeServer ha(identity, device);
//   listen(EsphomeServer::kPort, ha);          // a StreamSinkFactory
//   loop: ha.poll(now_ms);                     // every few milliseconds
//
// Encryption is optional: enableEncryption() before the first connection
// turns it on. Without a key the server then takes plaintext clients, and
// clients that use the well-known all-zero key, over which Home Assistant
// sends the real one. With a key it takes nothing but that key.
//
// The protocol was implemented from aioesphomeapi's api.proto (MIT) and its
// frame helpers; the doc cites file and line.
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/ha/device.h"
#include "netdmd/ha/esphome/noise.h"
#include "netdmd/io.h"

namespace netdmd {
namespace ha {

class EsphomeServer final : public StreamSinkFactory {
 public:
  static constexpr std::uint16_t kPort = 6053;
  // Home Assistant holds one connection and opens a second one briefly while
  // the device is being added. The rest is room for a command-line client and
  // for a dead connection the transport has not noticed yet.
  static constexpr int kMaxConnections = 4;
  // Largest message accepted. The longest real one is a show_message call
  // with a full-length text. Longer messages are skipped, not an error.
  static constexpr std::size_t kRxBytes = kMaxMessageBytes + 96;
  // Largest message sent. The device description with every string at the
  // length the protocol allows is 622 bytes; the message text as state and
  // the idle screen list (16 names of up to 32 characters) are smaller.
  static constexpr std::size_t kTxBytes = 640;
  // What encryption adds to a message: type and length, and the tag.
  static constexpr std::size_t kNoiseOverhead = 4 + noise::kTagBytes;

  struct Config {
    // Reported in the hello. 14 is the newest revision of the protocol whose
    // obligations this server meets without the capabilities exchange; that
    // exchange is answered all the same if a client asks.
    std::uint8_t api_version_minor = 14;
    // Colour and duration of a message set through the text entity, which
    // has no fields for them. The show_message action carries its own. The
    // colour is the idle clock's (idle::Settings::time_color).
    Rgb message_colour = {255, 96, 0};
    std::uint16_t message_seconds = 0;
    // How often Device::status() is read to notice changes.
    std::uint32_t status_interval_ms = 250;
    // Frames per second is averaged over this window, and sent when it moved
    // by one frame per second or more. Uptime is sent at its own interval.
    // Both are kept slow on purpose: every update is a row in Home
    // Assistant's recorder.
    std::uint32_t fps_window_ms = 10000;
    std::uint32_t uptime_interval_ms = 60000;
    // A client that sent nothing for this long is pinged, and given up on
    // after half as long again. 0 switches this off.
    std::uint32_t keepalive_ms = 60000;
    // After the key changed, every connection is asked to leave this much
    // later. The client that sent the key needs the time to store it: Home
    // Assistant looks for it as soon as it is turned away.
    std::uint32_t rekey_delay_ms = 1000;
  };

  // Counted since start-up, for a status report.
  struct EncryptionStats {
    std::uint32_t handshakes = 0;         // completed
    std::uint32_t bad_keys = 0;           // refused: another key
    std::uint32_t no_random = 0;          // refused: no random numbers
    std::uint32_t plaintext_refused = 0;  // refused: no encryption, with a key set
    std::uint32_t key_changes = 0;        // set, replaced or cleared
    std::uint32_t key_failures = 0;       // KeyStore could not write
  };

  EsphomeServer(const Identity& identity, Device& device);
  EsphomeServer(const Identity& identity, Device& device, const Config& config);

  // Call once, before the first accept(). Both must outlive the server.
  void enableEncryption(KeyStore& keys, Random& random);
  bool encryptionEnabled() const { return keys_ != nullptr; }
  // True if a key is set: only clients that have it get in.
  bool hasKey() const { return have_key_; }
  const EncryptionStats& encryptionStats() const { return stats_; }
  // Forgets the key: for a button on the device, when Home Assistant's copy
  // is lost. Every client is disconnected. False if it could not be stored.
  bool forgetKey();

  // StreamSinkFactory. Null when all kMaxConnections are taken.
  StreamSink* accept(ByteWriter& peer, std::uint32_t now_ms) override;

  // Call from the main loop every few milliseconds. Notices state changes
  // and sends them to subscribed clients, retries output a full transport
  // buffer refused, and keeps connections alive.
  void poll(std::uint32_t now_ms);

  // Connections that completed the hello and are not given up on.
  int clients() const;
  // True once at least one client subscribed to states: Home Assistant is
  // listening. For a status screen.
  bool subscribed() const;

  // The entities, in the order they are listed to the client. Two are
  // listed only if the display can do them: see Device::idleScreenCount()
  // and Device::canShowMessages().
  enum Entity : std::uint8_t {
    kDisplay = 0,    // light: on, off, brightness
    kIdleScreen,     // select; only with at least one idle screen
    kMessage,        // text; only if the display can show messages
    kSource,         // text sensor: idle, stream, pinball, none
    kPinballActive,  // binary sensor
    kFrameRate,      // sensor, fps
    kUptime,         // sensor, s
    kIpAddress,      // text sensor
    kVersion,        // text sensor
    kRestart,        // button
    kEntityCount
  };
  // The key that names an entity on the wire.
  static std::uint32_t key(Entity entity);
  // The key of the show_message action.
  static std::uint32_t showMessageKey();

 private:
  class Connection final : public StreamSink {
   public:
    bool feed(const std::uint8_t* data, std::size_t len, std::uint32_t now_ms) override;
    void closed(std::uint32_t now_ms) override;

    EsphomeServer* server = nullptr;
    ByteWriter* peer = nullptr;
    bool in_use = false;
    // Given up on: nothing more is sent, and the next bytes close it.
    bool dead = false;
    bool hello = false;
    bool want_states = false;
    bool ping_sent = false;

    // Frame parser.
    enum class Parse : std::uint8_t { Preamble, Length, Type, Payload, Skip, NoiseLength, NoiseFrame };
    Parse parse = Parse::Preamble;
    std::uint8_t varint_bytes = 0;
    std::uint32_t varint_value = 0;
    std::uint32_t frame_len = 0;
    std::uint32_t frame_type = 0;
    std::uint32_t frame_got = 0;

    // Transport. The first byte a client sends decides it.
    enum class Mode : std::uint8_t { Unknown, Plain, NoiseHello, NoiseHandshake, Noise };
    Mode mode = Mode::Unknown;
    // key_generation_ when it connected, or at the handshake: a session from
    // before a change of key may not change it again, and is asked to leave.
    std::uint32_t key_generation = 0;
    // The session keys. During the handshake from_client.key holds the
    // handshake hash.
    noise::CipherState from_client;
    noise::CipherState to_client;

    // Output still owed to this client. Bits are cleared when the transport
    // accepted the bytes, so a full buffer only delays a message.
    std::uint16_t replies = 0;
    std::uint16_t list_next = 0;   // next entry of the entity list to send
    std::uint32_t dirty = 0;       // entity states to send, one bit each
    std::uint32_t last_rx_ms = 0;

    std::uint8_t rx[kRxBytes + kNoiseOverhead];
  };

  // Bits of Connection::replies, in the order they are sent.
  enum Reply : std::uint16_t {
    kReplyHello = 1 << 0,
    kReplyPong = 1 << 1,
    kReplyDeviceInfo = 1 << 2,
    kReplyCapabilities = 1 << 3,
    kReplyList = 1 << 4,
    kReplyPing = 1 << 5,
    kReplyKeySet = 1 << 6,      // the key was stored
    kReplyKeyRefused = 1 << 7,  // it was not
  };

  bool onFrame(Connection& c, std::uint32_t type, const std::uint8_t* data,
               std::size_t len, std::uint32_t now_ms);
  bool onNoiseFrame(Connection& c, std::size_t len, std::uint32_t now_ms);
  void onSetKey(Connection& c, const std::uint8_t* data, std::size_t len, std::uint32_t now_ms);
  bool setKey(const std::uint8_t* key);
  void pump(Connection& c);
  bool send(Connection& c, std::uint32_t type, std::size_t payload_len);
  bool sendListEntry(Connection& c, std::uint16_t index);
  bool sendState(Connection& c, Entity entity);
  bool sendDeviceInfo(Connection& c);
  bool sendHello(Connection& c);

  void onLightCommand(const std::uint8_t* data, std::size_t len);
  void onSelectCommand(const std::uint8_t* data, std::size_t len);
  void onTextCommand(const std::uint8_t* data, std::size_t len);
  void onButtonCommand(const std::uint8_t* data, std::size_t len);
  void onExecuteService(const std::uint8_t* data, std::size_t len);
  void showMessage(const std::uint8_t* text, std::size_t len, Rgb colour,
                   std::uint16_t seconds);

  void refresh(std::uint32_t now_ms);
  void markDirty(std::uint32_t entity_bits);
  bool present(Entity entity) const;

  const Identity& id_;
  Device& device_;
  Config cfg_;

  Status status_;
  bool have_status_ = false;
  std::uint32_t last_status_ms_ = 0;

  // Derived values the entities report.
  std::uint32_t now_ms_ = 0;
  bool have_now_ = false;
  std::uint64_t uptime_ms_ = 0;
  std::uint32_t uptime_step_ = 0;
  std::uint32_t fps_mark_ms_ = 0;
  std::uint32_t fps_mark_frames_ = 0;
  std::uint16_t fps_x10_ = 0;
  bool have_fps_ = false;

  // The last message, which is the state of the text entity.
  char message_[kMaxMessageBytes + 1];
  std::size_t message_len_ = 0;

  // Encryption. keys_ is null if it is not enabled.
  KeyStore* keys_ = nullptr;
  Random* random_ = nullptr;
  bool have_key_ = false;
  std::uint8_t key_[noise::kKeyBytes] = {0};  // all zero while there is none
  std::uint32_t key_generation_ = 0;
  bool rekey_pending_ = false;   // connections are to be dropped
  bool rekey_timed_ = false;     // rekey_at_ms_ is set
  std::uint32_t rekey_at_ms_ = 0;
  EncryptionStats stats_;

  // Scratch for one outgoing message: at most seven header bytes, then the
  // payload, then the tag. Used and emptied inside one call.
  static constexpr std::size_t kHeaderRoom = 7;
  std::uint8_t tx_[kHeaderRoom + kTxBytes + noise::kTagBytes];

  Connection conns_[kMaxConnections];
};

}  // namespace ha
}  // namespace netdmd
