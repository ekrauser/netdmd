#include "netdmd/update.h"

#include <cstdio>
#include <cstring>

#include "monocypher-ed25519.h"

namespace netdmd {
namespace update {

using slots::kHeaderBytes;
using slots::SlotHeader;

bool signatureGood(const SlotHeader& h, const std::uint8_t public_key[32]) {
  return crypto_ed25519_check(h.signature, public_key, reinterpret_cast<const std::uint8_t*>(&h),
                              slots::kSignedBytes) == 0;
}

Server::Server(Store& store, Host& host, const std::uint8_t public_key[32])
    : store_(store), host_(host), key_(public_key) {
  for (Session& s : sessions_) s.server = this;
}

StreamSink* Server::accept(ByteWriter& peer, std::uint32_t /*now_ms*/) {
  for (Session& s : sessions_) {
    if (s.used) continue;
    s.used = true;
    s.peer = &peer;
    char line[256];
    const int n = std::snprintf(line, sizeof(line), "netdmd-update 1 ");
    host_.describe(line + n, sizeof(line) - static_cast<std::size_t>(n) - 1);
    const std::size_t len = std::strlen(line);
    line[len] = '\n';
    peer.write(reinterpret_cast<const std::uint8_t*>(line), len + 1);
    return &s;
  }
  return nullptr;
}

bool Server::Session::feed(const std::uint8_t* data, std::size_t len, std::uint32_t now_ms) {
  return server->feed(*this, data, len, now_ms);
}

void Server::Session::closed(std::uint32_t /*now_ms*/) {
  used = false;
  peer = nullptr;
  if (server->active_ != this) return;
  server->active_ = nullptr;
  // Everything is written and checked by then: the restart goes ahead. In
  // any other step the slot is left without a header, so it cannot start.
  if (server->step_ != Step::Restarting) server->step_ = Step::Idle;
}

void Server::say(const char* line) {
  if (active_ == nullptr || active_->peer == nullptr) return;
  active_->peer->write(reinterpret_cast<const std::uint8_t*>(line), std::strlen(line));
}

// Always false: for the return value of feed(), which closes the connection.
bool Server::fail(const char* why) {
  char line[96];
  std::snprintf(line, sizeof(line), "error %s\n", why);
  say(line);
  active_ = nullptr;
  step_ = Step::Idle;
  return false;
}

bool Server::feed(Session& s, const std::uint8_t* data, std::size_t len, std::uint32_t now_ms) {
  if (active_ != &s) {
    const bool free = step_ == Step::Idle ||
                      (step_ != Step::Restarting &&
                       static_cast<std::uint32_t>(now_ms - last_ms_) >= kSilenceMs);
    if (!free) {
      static const char kBusy[] = "error another update is running\n";
      s.peer->write(reinterpret_cast<const std::uint8_t*>(kBusy), sizeof(kBusy) - 1);
      return false;
    }
    // A sender that was replaced finds its connection closed when it speaks.
    active_ = &s;
    step_ = Step::Header;
    have_ = 0;
  }
  last_ms_ = now_ms;

  if (step_ == Step::Header) {
    std::size_t n = kHeaderBytes - have_;
    if (n > len) n = len;
    std::memcpy(reinterpret_cast<std::uint8_t*>(&header_) + have_, data, n);
    have_ += static_cast<std::uint32_t>(n);
    data += n;
    len -= n;
    if (have_ < kHeaderBytes) return true;
    if (!headerComplete()) return false;
  }
  if (len == 0) return true;
  if (step_ != Step::Body) return fail("data before it was asked for");
  return body(data, len);
}

bool Server::headerComplete() {
  if (const char* why = host_.refusal()) return fail(why);
  if (header_.magic != slots::kHeaderMagic) return fail("not a netdmd update");
  if (header_.hardware != slots::kHardware) return fail("for other hardware");
  if (header_.slot != static_cast<std::uint32_t>(store_.slot())) return fail("for the running slot");
  if (!slots::headerFits(header_, store_.slot())) return fail("the header makes no sense");
  // Before anything is erased.
  if (!signatureGood(header_, key_)) return fail("the signature is not good");
  store_.eraseStart(kHeaderBytes + header_.size);
  step_ = Step::Erasing;
  say("ok header\n");
  return true;
}

bool Server::body(const std::uint8_t* data, std::size_t len) {
  if (len > header_.size - have_) return fail("more data than the header says");
  const std::uint32_t before = have_;
  while (len != 0) {
    const std::size_t odd = have_ % 4;
    if (odd != 0 || len < 4) {
      // Collect a whole word.
      std::size_t n = 4 - odd;
      if (n > len) n = len;
      std::memcpy(tail_ + odd, data, n);
      have_ += static_cast<std::uint32_t>(n);
      data += n;
      len -= n;
      if (have_ % 4 == 0 && !store_.program(kHeaderBytes + have_ - 4, tail_, 4)) {
        return fail("the flash could not be written");
      }
      continue;
    }
    const std::size_t n = len & ~static_cast<std::size_t>(3);
    if (!store_.program(kHeaderBytes + have_, data, n)) return fail("the flash could not be written");
    have_ += static_cast<std::uint32_t>(n);
    data += n;
    len -= n;
  }
  if (have_ / kReportEvery != before / kReportEvery) {
    char line[24];
    std::snprintf(line, sizeof(line), "ok %lu\n",
                  static_cast<unsigned long>(have_ / kReportEvery * kReportEvery));
    say(line);
  }
  if (have_ == header_.size) {
    verified_ = 0;
    crypto_blake2b_init(&hash_, sizeof(header_.digest));
    step_ = Step::Verifying;
  }
  return true;
}

void Server::verifySome(std::uint32_t now_ms) {
  const std::uint8_t* body = store_.contents() + kHeaderBytes;
  std::uint32_t n = header_.size - verified_;
  if (n > kVerifyChunk) n = kVerifyChunk;
  crypto_blake2b_update(&hash_, body + verified_, n);
  verified_ += n;
  if (verified_ == header_.size) finish(now_ms);
}

void Server::finish(std::uint32_t now_ms) {
  std::uint8_t digest[32];
  crypto_blake2b_final(&hash_, digest);
  if (crypto_verify32(digest, header_.digest) != 0) {
    fail("what is in the flash is not what was signed");
    return;
  }
  // The bootloader's own test, before it depends on it.
  if (store_.crc(kHeaderBytes, header_.size) != header_.crc) {
    fail("the checksum in the header is wrong");
    return;
  }
  // The header last: only now is this a slot that can start.
  if (!store_.program(0, reinterpret_cast<const std::uint8_t*>(&header_), kHeaderBytes) ||
      std::memcmp(store_.contents(), &header_, kHeaderBytes) != 0) {
    fail("the header could not be written");
    return;
  }
  say("ok written\n");
  if (!store_.activate()) {
    fail("the boot log could not be written");
    return;
  }
  say("ok restarting\n");
  step_ = Step::Restarting;
  last_ms_ = now_ms;
}

void Server::poll(std::uint32_t now_ms) {
  if (step_ == Step::Erasing) {
    switch (store_.erasePoll()) {
      case Store::Erase::Busy:
        break;
      case Store::Erase::Done:
        step_ = Step::Body;
        have_ = 0;
        last_ms_ = now_ms;
        say("ok erased\n");
        break;
      case Store::Erase::Failed:
        fail("the flash could not be erased");
        break;
    }
  } else if (step_ == Step::Verifying) {
    verifySome(now_ms);
  } else if (step_ == Step::Restarting && !restart_told_ &&
             (active_ == nullptr || now_ms - last_ms_ >= kGoodbyeMs)) {
    restart_told_ = true;
    host_.restart();
  }
}

Verdict Trial::judge(std::uint32_t up_ms, bool online, Module module) {
  if (!online) {
    online_ = false;
  } else if (!online_) {
    online_ = true;
    online_since_ = up_ms;
  }
  if (module == Module::Failed || up_ms >= kLongestMs) return Verdict::Reject;
  const bool module_done = module == Module::Matches || module == Module::Absent;
  if (module_done && online_ && up_ms >= kLeastMs && up_ms - online_since_ >= kOnlineMs) {
    return Verdict::Confirm;
  }
  return Verdict::Wait;
}

}  // namespace update
}  // namespace netdmd
