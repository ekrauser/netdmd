// Updates over the network: one signed file that holds the board's firmware
// and the WiFi module's. Portable; the board's flash and the restart come in
// through the interfaces below. docs/updates.md.
//
// The conversation on TCP port 3240, the display's side in lines of text:
//
//   display  netdmd-update 1 running=A state=confirmed module=ok ... \n
//   sender   the 512-byte slot header for the slot that is not running
//   display  ok header\n        signature checked; the slot is being erased
//   display  ok erased\n
//   sender   the body, as many bytes as the header says
//   display  ok 65536\n ...     written so far
//   display  ok written\n       read back and compared with the header
//   display  ok restarting\n
//   sender   closes; the display restarts then, or three seconds later
//
// or, at any point, "error <reason>\n" and the connection closes. A sender
// that only wants the first line closes after it.
#pragma once

#include <cstddef>
#include <cstdint>

#include "monocypher.h"
#include "netdmd/io.h"
#include "netdmd/slots/layout.h"

namespace netdmd {
namespace update {

constexpr std::uint16_t kPort = 3240;

// The slot that is not running.
class Store {
 public:
  virtual ~Store() = default;
  virtual int slot() const = 0;
  enum class Erase : std::uint8_t { Busy, Done, Failed };
  // Erases what a slot of that many bytes, header included, needs. In the
  // background: ask until it is not Busy.
  virtual void eraseStart(std::uint32_t bytes) = 0;
  virtual Erase erasePoll() = 0;
  // Offsets from the start of the slot. offset and len are multiples of 4.
  virtual bool program(std::uint32_t offset, const std::uint8_t* data, std::size_t len) = 0;
  // What is in the flash now.
  virtual const std::uint8_t* contents() = 0;
  virtual std::uint32_t crc(std::uint32_t offset, std::uint32_t len) = 0;
  // The slot is to be started, on trial, from the next restart on.
  virtual bool activate() = 0;
};

class Host {
 public:
  virtual ~Host() = default;
  // The rest of the first line, without the line end.
  virtual void describe(char* out, std::size_t cap) = 0;
  // Why there can be no update right now, or null.
  virtual const char* refusal() = 0;
  // Called once, when the sender has the last line or has had its time.
  virtual void restart() = 0;
};

// Whether the header was signed with the key that belongs to public_key.
bool signatureGood(const slots::SlotHeader& h, const std::uint8_t public_key[32]);

class Server final : public StreamSinkFactory {
 public:
  Server(Store& store, Host& host, const std::uint8_t public_key[32]);

  StreamSink* accept(ByteWriter& peer, std::uint32_t now_ms) override;
  // Call on every pass of the main loop.
  void poll(std::uint32_t now_ms);
  // An update is being written.
  bool busy() const { return step_ != Step::Idle && step_ != Step::Restarting; }

 private:
  class Session final : public StreamSink {
   public:
    bool feed(const std::uint8_t* data, std::size_t len, std::uint32_t now_ms) override;
    void closed(std::uint32_t now_ms) override;
    Server* server = nullptr;
    ByteWriter* peer = nullptr;
    bool used = false;
  };

  enum class Step : std::uint8_t {
    Idle,
    Header,
    Erasing,
    Body,
    Verifying,
    Restarting,
  };

  bool feed(Session& s, const std::uint8_t* data, std::size_t len, std::uint32_t now_ms);
  bool headerComplete();
  bool body(const std::uint8_t* data, std::size_t len);
  void verifySome(std::uint32_t now_ms);
  void finish(std::uint32_t now_ms);
  bool fail(const char* why);
  void say(const char* line);

  static constexpr int kSessions = 3;
  // A sender that has been silent this long loses its place to the next.
  static constexpr std::uint32_t kSilenceMs = 15000;
  static constexpr std::uint32_t kReportEvery = 65536;
  static constexpr std::uint32_t kVerifyChunk = 8192;
  // A restart takes unsent data with it, and on WiFi the last line may have
  // to be sent more than once.
  static constexpr std::uint32_t kGoodbyeMs = 3000;

  Store& store_;
  Host& host_;
  const std::uint8_t* key_;
  Session sessions_[kSessions];
  Session* active_ = nullptr;
  Step step_ = Step::Idle;
  std::uint32_t last_ms_ = 0;
  std::uint32_t have_ = 0;      // bytes of the header, then of the body
  std::uint32_t verified_ = 0;
  bool restart_told_ = false;
  std::uint8_t tail_[4] = {};   // of the body, until there is a whole word
  slots::SlotHeader header_ = {};
  crypto_blake2b_ctx hash_;
};

// ---- after the restart -----------------------------------------------------

enum class Module : std::uint8_t {
  Checking,
  Matches,  // runs the firmware this version carries
  Absent,   // nothing there answers, not even its boot loader
  Failed,   // it is there and could not be brought to this version
};

enum class Verdict : std::uint8_t { Wait, Confirm, Reject };

// Decides about a new version that is on trial: it has to be on the network,
// where the next update would come from, and the WiFi module has to match.
class Trial {
 public:
  static constexpr std::uint32_t kLeastMs = 20000;
  static constexpr std::uint32_t kOnlineMs = 10000;
  static constexpr std::uint32_t kLongestMs = 5 * 60 * 1000;
  Verdict judge(std::uint32_t up_ms, bool online, Module module);

 private:
  bool online_ = false;
  std::uint32_t online_since_ = 0;
};

}  // namespace update
}  // namespace netdmd
