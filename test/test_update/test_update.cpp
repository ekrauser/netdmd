// Updates over the network: which slot starts, what survives a power cut at
// any write, what the receiver accepts, and when a new version is kept.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "monocypher-ed25519.h"
#include "netdmd/slots/boot_log.h"
#include "netdmd/slots/layout.h"
#include "netdmd/update.h"

using namespace netdmd;
using namespace netdmd::slots;
using netdmd::update::Module;
using netdmd::update::Server;
using netdmd::update::Trial;
using netdmd::update::Verdict;

void setUp() {}
void tearDown() {}

namespace {

// ---- the boot log ----------------------------------------------------------

constexpr std::size_t kRecords = 8;

struct Log final : LogFlash {
  std::vector<BootRecord> r{kRecords};
  int writes_left = -1;  // power fails after that many; -1: never
  int erases = 0;
  Log() { std::memset(static_cast<void*>(r.data()), 0xFF, kRecords * sizeof(BootRecord)); }
  std::uint32_t* words() { return reinterpret_cast<std::uint32_t*>(r.data()); }
  bool program(std::size_t word, std::uint32_t value) override {
    if (writes_left == 0) return false;
    if (writes_left > 0) --writes_left;
    TEST_ASSERT_EQUAL_HEX32(kBlank, words()[word]);  // each word once
    words()[word] = value;
    return true;
  }
  bool erase() override {
    if (writes_left == 0) return false;
    if (writes_left > 0) --writes_left;
    ++erases;
    std::memset(static_cast<void*>(r.data()), 0xFF, kRecords * sizeof(BootRecord));
    return true;
  }
};

struct Usable final : SlotCheck {
  bool ok[2] = {true, true};
  bool usable(int slot) override { return ok[slot]; }
};

// What the bootloader does with its decision.
int boot(Log& log, Usable& u) {
  const Decision d = decide(log.r.data(), kRecords, u);
  if (d.record != nullptr) {
    const std::size_t at = static_cast<std::size_t>(d.record - log.r.data()) * 8;
    if (d.reject) log.words()[at + 6] = kRejected;
    if (d.attempt >= 0) log.words()[at + 3 + static_cast<std::size_t>(d.attempt)] = kAttemptMade;
  }
  return d.slot;
}

BootLog app(Log& log, int running) {
  BootLog a(log.r.data(), kRecords, log, running);
  a.begin();
  return a;
}

void test_layout() {
  TEST_ASSERT_EQUAL_HEX32(0x08010000, slotAddress(0));
  TEST_ASSERT_EQUAL_HEX32(0x08110000, slotAddress(1));
  TEST_ASSERT_EQUAL(4, slotFirstSector(0));
  TEST_ASSERT_EQUAL(16, slotFirstSector(1));
  TEST_ASSERT_EQUAL(1, slotSectorsFor(1));
  TEST_ASSERT_EQUAL(1, slotSectorsFor(0x10000));
  TEST_ASSERT_EQUAL(2, slotSectorsFor(0x10001));
  TEST_ASSERT_EQUAL(2, slotSectorsFor(0x30000));
  TEST_ASSERT_EQUAL(3, slotSectorsFor(0x30001));
  TEST_ASSERT_EQUAL(8, slotSectorsFor(kSlotBytes));
}

void test_first_start_after_usb() {
  Log log;
  Usable u;
  TEST_ASSERT_EQUAL(0, boot(log, u));
  BootLog a = app(log, 0);
  TEST_ASSERT_FALSE(a.onTrial());
  TEST_ASSERT_FALSE(a.wentBack());
  TEST_ASSERT_FALSE(a.moduleMatches());
  TEST_ASSERT_TRUE(a.setModuleMatches());
  TEST_ASSERT_TRUE(a.moduleMatches());
  // The next start changes nothing.
  TEST_ASSERT_EQUAL(0, boot(log, u));
  TEST_ASSERT_TRUE(app(log, 0).moduleMatches());
  // With slot A damaged and B whole there is still something to start.
  u.ok[0] = false;
  TEST_ASSERT_EQUAL(1, boot(log, u));
  u.ok[1] = false;
  TEST_ASSERT_EQUAL(-1, boot(log, u));
}

void test_update_that_holds() {
  Log log;
  Usable u;
  boot(log, u);
  TEST_ASSERT_TRUE(app(log, 0).activateOther());
  TEST_ASSERT_EQUAL(1, boot(log, u));
  BootLog b = app(log, 1);
  TEST_ASSERT_TRUE(b.onTrial());
  TEST_ASSERT_FALSE(b.moduleMatches());
  TEST_ASSERT_TRUE(b.setModuleMatches());
  TEST_ASSERT_TRUE(b.confirm());
  TEST_ASSERT_FALSE(b.onTrial());
  for (int i = 0; i < 10; ++i) TEST_ASSERT_EQUAL(1, boot(log, u));
  // And the next update goes to the first slot again.
  TEST_ASSERT_TRUE(app(log, 1).activateOther());
  TEST_ASSERT_EQUAL(0, boot(log, u));
}

void test_update_that_hangs_goes_back() {
  Log log;
  Usable u;
  boot(log, u);
  app(log, 0).activateOther();
  // Three starts that never confirm: the watchdog ends each.
  for (int i = 0; i < kAttempts; ++i) TEST_ASSERT_EQUAL(1, boot(log, u));
  TEST_ASSERT_EQUAL(0, boot(log, u));
  BootLog a = app(log, 0);
  TEST_ASSERT_TRUE(a.wentBack());
  TEST_ASSERT_FALSE(a.onTrial());
  TEST_ASSERT_FALSE(a.moduleMatches());  // the module may run the other one's
  // Settled: later starts stay here and say nothing of it.
  TEST_ASSERT_EQUAL(0, boot(log, u));
  TEST_ASSERT_FALSE(app(log, 0).wentBack());
}

void test_update_that_rejects_itself() {
  Log log;
  Usable u;
  boot(log, u);
  app(log, 0).activateOther();
  TEST_ASSERT_EQUAL(1, boot(log, u));
  TEST_ASSERT_TRUE(app(log, 1).reject());
  TEST_ASSERT_EQUAL(0, boot(log, u));
  TEST_ASSERT_TRUE(app(log, 0).wentBack());
}

void test_update_that_is_damaged_never_starts() {
  Log log;
  Usable u;
  boot(log, u);
  app(log, 0).activateOther();
  u.ok[1] = false;
  TEST_ASSERT_EQUAL(0, boot(log, u));
  TEST_ASSERT_TRUE(app(log, 0).wentBack());
}

void test_nothing_to_go_back_to() {
  Log log;
  Usable u;
  boot(log, u);
  app(log, 0).activateOther();
  u.ok[0] = false;
  for (int i = 0; i < 6; ++i) TEST_ASSERT_EQUAL(1, boot(log, u));
}

void test_log_that_is_full() {
  Log log;
  Usable u;
  int slot = boot(log, u);
  app(log, slot).setModuleMatches();
  for (int i = 0; i < 40; ++i) {
    TEST_ASSERT_TRUE(app(log, slot).activateOther());
    const int next = boot(log, u);
    TEST_ASSERT_EQUAL(1 - slot, next);
    slot = next;
    BootLog a = app(log, slot);
    TEST_ASSERT_TRUE(a.onTrial());
    TEST_ASSERT_TRUE(a.confirm());
  }
  TEST_ASSERT_GREATER_THAN(3, log.erases);
}

// Power fails after every possible number of writes. The next start must be
// the old version or the new one on trial, never nothing.
void test_power_cut_while_activating() {
  for (int used = 0; used < static_cast<int>(kRecords); ++used) {
    for (int cut = 0; cut < 12; ++cut) {
      Log log;
      Usable u;
      int slot = boot(log, u);
      app(log, slot);
      for (int i = 0; i < used; ++i) {
        app(log, slot).activateOther();
        slot = boot(log, u);
        app(log, slot).confirm();
      }
      log.writes_left = cut;
      const bool done = app(log, slot).activateOther();
      log.writes_left = -1;
      const int next = boot(log, u);
      TEST_ASSERT_GREATER_OR_EQUAL(0, next);
      if (done) TEST_ASSERT_EQUAL(1 - slot, next);
      BootLog a = app(log, next);
      // It can be settled and updated again, torn records or not.
      if (a.onTrial()) TEST_ASSERT_TRUE(a.confirm());
      TEST_ASSERT_TRUE(a.activateOther());
      TEST_ASSERT_EQUAL(1 - next, boot(log, u));
    }
  }
}

// ---- the receiver ----------------------------------------------------------

struct FakeStore final : update::Store {
  std::vector<std::uint8_t> flash = std::vector<std::uint8_t>(kSlotBytes, 0x00);
  int erase_polls = 3;
  int pending = 0;
  bool erased = false;
  bool activated = false;
  bool erase_fails = false;
  bool activate_fails = false;
  long flip_at = -1;  // a byte that does not take what is written
  int slot() const override { return 1; }
  void eraseStart(std::uint32_t bytes) override {
    TEST_ASSERT_LESS_OR_EQUAL(kSlotBytes, bytes);
    std::fill(flash.begin(), flash.end(), static_cast<std::uint8_t>(0xFF));
    pending = erase_polls;
    erased = true;
  }
  Erase erasePoll() override {
    if (--pending > 0) return Erase::Busy;
    return erase_fails ? Erase::Failed : Erase::Done;
  }
  bool program(std::uint32_t offset, const std::uint8_t* data, std::size_t len) override {
    TEST_ASSERT_EQUAL(0, offset % 4);
    TEST_ASSERT_EQUAL(0, len % 4);
    TEST_ASSERT_LESS_OR_EQUAL(flash.size(), offset + len);
    for (std::size_t i = 0; i < len; ++i) {
      TEST_ASSERT_EQUAL_HEX8(0xFF, flash[offset + i]);
      flash[offset + i] = data[i];
      if (static_cast<long>(offset + i) == flip_at) flash[offset + i] ^= 0x10;
    }
    return true;
  }
  const std::uint8_t* contents() override { return flash.data(); }
  std::uint32_t crc(std::uint32_t offset, std::uint32_t len) override {
    return crcWords(flash.data() + offset, len);
  }
  bool activate() override {
    activated = !activate_fails;
    return activated;
  }
};

struct FakeHost final : update::Host {
  const char* no = nullptr;
  int restarts = 0;
  void describe(char* out, std::size_t cap) override {
    std::snprintf(out, cap, "running=A state=confirmed");
  }
  const char* refusal() override { return no; }
  void restart() override { ++restarts; }
};

struct Peer final : ByteWriter {
  std::string said;
  bool write(const std::uint8_t* data, std::size_t len) override {
    said.append(reinterpret_cast<const char*>(data), len);
    return true;
  }
  bool has(const char* text) const { return said.find(text) != std::string::npos; }
};

struct Keys {
  std::uint8_t secret[64];
  std::uint8_t open[32];
  explicit Keys(std::uint8_t fill) {
    std::uint8_t seed[32];
    std::memset(seed, fill, sizeof(seed));
    crypto_ed25519_key_pair(secret, open, seed);
  }
};
const Keys& owner() {
  static const Keys k(7);
  return k;
}

struct File {
  SlotHeader h;
  std::vector<std::uint8_t> body;
  explicit File(std::size_t size = 150000, int slot = 1) : body(size) {
    for (std::size_t i = 0; i < size; ++i) body[i] = static_cast<std::uint8_t>(i * 31 + (i >> 8));
    std::memset(static_cast<void*>(&h), 0, sizeof(h));
    h.magic = kHeaderMagic;
    h.format = kHeaderFormat;
    h.slot = static_cast<std::uint32_t>(slot);
    h.hardware = kHardware;
    h.size = static_cast<std::uint32_t>(size);
    h.code_size = 1000;
    h.esp_offset = 1024;
    h.esp_size = h.size - 1024;
    std::strcpy(h.version, "0.2.0-test");
    h.crc = crcWords(body.data(), size);
    crypto_blake2b(h.digest, 32, body.data(), size);
    sign(owner());
  }
  void sign(const Keys& k) {
    crypto_ed25519_sign(h.signature, k.secret, reinterpret_cast<const std::uint8_t*>(&h),
                        kSignedBytes);
  }
};

struct Rig {
  FakeStore store;
  FakeHost host;
  Peer peer;
  Server server{store, host, owner().open};
  StreamSink* sink = nullptr;
  std::uint32_t now = 1000;
  Rig() { sink = server.accept(peer, now); }
  bool header(const File& f, std::size_t chunk = kHeaderBytes) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&f.h);
    for (std::size_t i = 0; i < kHeaderBytes; i += chunk) {
      const std::size_t n = kHeaderBytes - i < chunk ? kHeaderBytes - i : chunk;
      if (!sink->feed(p + i, n, now)) return false;
    }
    return true;
  }
  void polls(int n) {
    for (int i = 0; i < n; ++i) server.poll(now += 5);
  }
  bool body(const File& f, std::size_t chunk) {
    for (std::size_t i = 0; i < f.body.size(); i += chunk) {
      const std::size_t n = f.body.size() - i < chunk ? f.body.size() - i : chunk;
      if (!sink->feed(f.body.data() + i, n, now)) return false;
    }
    return true;
  }
  bool headerInFlash() const { return store.flash[0] == 0x4E && store.flash[1] == 0x44; }
};

void test_whole_update() {
  for (const std::size_t chunk : {1460u, 1u, 3u, 5u, 777u, 200000u}) {
    Rig r;
    File f;
    TEST_ASSERT_EQUAL_STRING("netdmd-update 1 running=A state=confirmed\n", r.peer.said.c_str());
    TEST_ASSERT_TRUE(r.header(f, chunk));
    TEST_ASSERT_TRUE(r.peer.has("ok header\n"));
    TEST_ASSERT_FALSE(r.peer.has("ok erased\n"));
    r.polls(5);
    TEST_ASSERT_TRUE(r.peer.has("ok erased\n"));
    TEST_ASSERT_TRUE(r.body(f, chunk));
    TEST_ASSERT_TRUE(r.peer.has("ok 131072\n"));
    TEST_ASSERT_FALSE(r.headerInFlash());  // not before it is checked
    TEST_ASSERT_TRUE(r.server.busy());
    r.polls(30);
    TEST_ASSERT_TRUE(r.peer.has("ok written\nok restarting\n"));
    TEST_ASSERT_EQUAL_MEMORY(&f.h, r.store.flash.data(), kHeaderBytes);
    TEST_ASSERT_EQUAL_MEMORY(f.body.data(), r.store.flash.data() + kHeaderBytes, f.body.size());
    TEST_ASSERT_TRUE(r.store.activated);
    TEST_ASSERT_FALSE(r.server.busy());
    // The restart waits for the sender to close, and then comes once.
    TEST_ASSERT_EQUAL(0, r.host.restarts);
    r.sink->closed(r.now);
    r.polls(10);
    TEST_ASSERT_EQUAL(1, r.host.restarts);
  }
}

void test_sender_that_never_closes() {
  Rig r;
  File f;
  r.header(f);
  r.polls(5);
  r.body(f, 1460);
  r.polls(30);
  TEST_ASSERT_TRUE(r.peer.has("ok restarting\n"));
  r.polls(500);
  TEST_ASSERT_EQUAL(0, r.host.restarts);
  r.polls(200);
  TEST_ASSERT_EQUAL(1, r.host.restarts);
  // Nobody else gets in between.
  Peer other;
  StreamSink* second = r.server.accept(other, r.now);
  TEST_ASSERT_FALSE(second->feed(reinterpret_cast<const std::uint8_t*>(&f.h), kHeaderBytes, r.now));
}

void refused(File& f, const char* why) {
  Rig r;
  TEST_ASSERT_FALSE(r.header(f));
  TEST_ASSERT_TRUE_MESSAGE(r.peer.has(why), r.peer.said.c_str());
  TEST_ASSERT_FALSE(r.store.erased);
  TEST_ASSERT_FALSE(r.server.busy());
}

void test_headers_that_are_refused_before_anything_is_erased() {
  {
    File f;
    f.sign(Keys(8));
    refused(f, "error the signature is not good\n");
  }
  // Every signed byte counts.
  for (std::size_t at = 44; at < kSignedBytes; at += 13) {
    if (at >= 48 && at < 96) continue;  // the version: tried below
    File f;
    reinterpret_cast<std::uint8_t*>(&f.h)[at] ^= 1;
    refused(f, "error the signature is not good\n");
  }
  {
    File f;
    f.h.version[0] ^= 1;
    refused(f, "error the signature is not good\n");
  }
  {
    File f(150000, 0);
    refused(f, "error for the running slot\n");
  }
  {
    File f;
    f.h.hardware = 1;
    f.sign(owner());
    refused(f, "error for other hardware\n");
  }
  {
    File f;
    f.h.magic = 1;
    f.sign(owner());
    refused(f, "error not a netdmd update\n");
  }
  for (const std::uint32_t size : {0u, 6u, kSlotBytes, 0xFFFFFFFCu}) {
    File f;
    f.h.size = size;
    f.sign(owner());
    refused(f, "error the header makes no sense\n");
  }
  {
    File f;
    f.h.esp_offset = 0xFFFFFFF0u;
    f.sign(owner());
    refused(f, "error the header makes no sense\n");
  }
}

void test_refused_while_pinball_runs() {
  Rig r;
  File f;
  r.host.no = "pinball is running";
  TEST_ASSERT_FALSE(r.header(f));
  TEST_ASSERT_TRUE(r.peer.has("error pinball is running\n"));
  TEST_ASSERT_FALSE(r.store.erased);
}

void test_bodies_that_are_not_what_was_signed() {
  {  // changed on the way
    Rig r;
    File f;
    f.body[70001] ^= 4;
    TEST_ASSERT_TRUE(r.header(f));
    r.polls(5);
    TEST_ASSERT_TRUE(r.body(f, 1460));
    r.polls(30);
    TEST_ASSERT_TRUE(r.peer.has("error what is in the flash is not what was signed\n"));
    TEST_ASSERT_FALSE(r.headerInFlash());
    TEST_ASSERT_FALSE(r.store.activated);
    TEST_ASSERT_EQUAL(0, r.host.restarts);
  }
  {  // changed by the flash
    Rig r;
    File f;
    r.store.flip_at = 99999;
    TEST_ASSERT_TRUE(r.header(f));
    r.polls(5);
    TEST_ASSERT_TRUE(r.body(f, 1460));
    r.polls(30);
    TEST_ASSERT_TRUE(r.peer.has("error what is in the flash is not what was signed\n"));
    TEST_ASSERT_FALSE(r.store.activated);
  }
  {  // too long
    Rig r;
    File f;
    TEST_ASSERT_TRUE(r.header(f));
    r.polls(5);
    f.body.push_back(0);
    TEST_ASSERT_FALSE(r.body(f, 1460));
    TEST_ASSERT_TRUE(r.peer.has("error more data than the header says\n"));
    TEST_ASSERT_FALSE(r.store.activated);
  }
  {  // before the flash is ready
    Rig r;
    File f;
    TEST_ASSERT_TRUE(r.header(f));
    TEST_ASSERT_FALSE(r.body(f, 1460));
    TEST_ASSERT_TRUE(r.peer.has("error data before it was asked for\n"));
  }
  {  // a checksum that the bootloader would not accept
    Rig r;
    File f;
    f.h.crc ^= 1;
    f.sign(owner());
    TEST_ASSERT_TRUE(r.header(f));
    r.polls(5);
    TEST_ASSERT_TRUE(r.body(f, 1460));
    r.polls(30);
    TEST_ASSERT_TRUE(r.peer.has("error the checksum in the header is wrong\n"));
    TEST_ASSERT_FALSE(r.headerInFlash());
  }
}

void test_flash_that_fails() {
  {
    Rig r;
    File f;
    r.store.erase_fails = true;
    r.header(f);
    r.polls(5);
    TEST_ASSERT_TRUE(r.peer.has("error the flash could not be erased\n"));
    TEST_ASSERT_FALSE(r.server.busy());
  }
  {
    Rig r;
    File f;
    r.store.activate_fails = true;
    r.header(f);
    r.polls(5);
    r.body(f, 1460);
    r.polls(30);
    TEST_ASSERT_TRUE(r.peer.has("error the boot log could not be written\n"));
    TEST_ASSERT_EQUAL(0, r.host.restarts);
  }
}

void test_sender_that_goes_away() {
  Rig r;
  File f;
  r.header(f);
  r.polls(5);
  TEST_ASSERT_TRUE(r.sink->feed(f.body.data(), 5000, r.now));
  r.sink->closed(r.now);
  TEST_ASSERT_FALSE(r.server.busy());
  TEST_ASSERT_FALSE(r.headerInFlash());
  // The next one starts from the beginning and gets through.
  Peer again;
  r.sink = r.server.accept(again, r.now);
  TEST_ASSERT_TRUE(r.header(f));
  r.polls(5);
  TEST_ASSERT_TRUE(r.body(f, 1460));
  r.polls(30);
  TEST_ASSERT_TRUE(again.has("ok restarting\n"));
}

void test_two_senders() {
  Rig r;
  File f;
  r.header(f);
  r.polls(5);
  Peer other;
  StreamSink* second = r.server.accept(other, r.now);
  TEST_ASSERT_TRUE(other.has("running=A"));  // asking is always possible
  const auto* p = reinterpret_cast<const std::uint8_t*>(&f.h);
  TEST_ASSERT_FALSE(second->feed(p, kHeaderBytes, r.now));
  TEST_ASSERT_TRUE(other.has("error another update is running\n"));
  second->closed(r.now);
  // The first has gone silent, its connection hangs: the next one may.
  second = r.server.accept(other, r.now);
  r.now += 15000;
  TEST_ASSERT_TRUE(second->feed(p, kHeaderBytes, r.now));
  TEST_ASSERT_TRUE(other.has("ok header\n"));
  // And the first is told when it comes back.
  TEST_ASSERT_FALSE(r.sink->feed(f.body.data(), 100, r.now + 10));
  r.sink->closed(r.now + 10);
  TEST_ASSERT_TRUE(r.server.busy());
}

void test_connections_are_limited() {
  Rig r;
  Peer p;
  TEST_ASSERT_NOT_NULL(r.server.accept(p, 0));
  TEST_ASSERT_NOT_NULL(r.server.accept(p, 0));
  TEST_ASSERT_NULL(r.server.accept(p, 0));
  r.sink->closed(0);
  TEST_ASSERT_NOT_NULL(r.server.accept(p, 0));
}

// RFC 8032, 7.1, test 3: the signature is the standard one that openssl makes.
void test_ed25519_vector() {
  const std::uint8_t open[32] = {0xfc, 0x51, 0xcd, 0x8e, 0x62, 0x18, 0xa1, 0xa3, 0x8d, 0xa4, 0x7e,
                                 0xd0, 0x02, 0x30, 0xf0, 0x58, 0x08, 0x16, 0xed, 0x13, 0xba, 0x33,
                                 0x03, 0xac, 0x5d, 0xeb, 0x91, 0x15, 0x48, 0x90, 0x80, 0x25};
  const std::uint8_t sig[64] = {
      0x62, 0x91, 0xd6, 0x57, 0xde, 0xec, 0x24, 0x02, 0x48, 0x27, 0xe6, 0x9c, 0x3a, 0xbe, 0x01, 0xa3,
      0x0c, 0xe5, 0x48, 0xa2, 0x84, 0x74, 0x3a, 0x44, 0x5e, 0x36, 0x80, 0xd7, 0xdb, 0x5a, 0xc3, 0xac,
      0x18, 0xff, 0x9b, 0x53, 0x8d, 0x16, 0xf2, 0x90, 0xae, 0x67, 0xf7, 0x60, 0x98, 0x4d, 0xc6, 0x59,
      0x4a, 0x7c, 0x15, 0xe9, 0x71, 0x6e, 0xd2, 0x8d, 0xc0, 0x27, 0xbe, 0xce, 0xea, 0x1e, 0xc4, 0x0a};
  const std::uint8_t msg[2] = {0xaf, 0x82};
  TEST_ASSERT_EQUAL(0, crypto_ed25519_check(sig, open, msg, 2));
}

// The CRC of "every byte 0..15" from the algorithm's definition, CRC-32/MPEG-2
// over each word's bytes from high to low.
void test_crc_is_the_chips() {
  const std::uint8_t check[] = {'4', '3', '2', '1', '8', '7', '6', '5'};  // "12345678" by words
  std::uint32_t crc = 0xFFFFFFFFu;
  for (const char* p = "12345678"; *p != 0; ++p) {
    crc ^= static_cast<std::uint32_t>(static_cast<std::uint8_t>(*p)) << 24;
    for (int b = 0; b < 8; ++b) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
  }
  TEST_ASSERT_EQUAL_HEX32(crc, crcWords(check, sizeof(check)));
}

// ---- the trial -------------------------------------------------------------

void test_trial() {
  {  // everything well
    Trial t;
    TEST_ASSERT_TRUE(Verdict::Wait == t.judge(3000, true, Module::Checking));
    TEST_ASSERT_TRUE(Verdict::Wait == t.judge(15000, true, Module::Matches));  // too early
    TEST_ASSERT_TRUE(Verdict::Confirm == t.judge(20000, true, Module::Matches));
  }
  {  // no module on this board
    Trial t;
    t.judge(1000, true, Module::Absent);
    TEST_ASSERT_TRUE(Verdict::Confirm == t.judge(21000, true, Module::Absent));
  }
  {  // a network that comes and goes
    Trial t;
    t.judge(20000, true, Module::Matches);
    t.judge(25000, false, Module::Matches);
    TEST_ASSERT_TRUE(Verdict::Wait == t.judge(31000, true, Module::Matches));
    TEST_ASSERT_TRUE(Verdict::Wait == t.judge(40000, true, Module::Matches));
    TEST_ASSERT_TRUE(Verdict::Confirm == t.judge(41000, true, Module::Matches));
  }
  {  // the module could not be brought along: both go back
    Trial t;
    TEST_ASSERT_TRUE(Verdict::Reject == t.judge(60000, true, Module::Failed));
  }
  {  // never on the network
    Trial t;
    TEST_ASSERT_TRUE(Verdict::Wait == t.judge(299999, false, Module::Matches));
    TEST_ASSERT_TRUE(Verdict::Reject == t.judge(300000, false, Module::Matches));
  }
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_layout);
  RUN_TEST(test_first_start_after_usb);
  RUN_TEST(test_update_that_holds);
  RUN_TEST(test_update_that_hangs_goes_back);
  RUN_TEST(test_update_that_rejects_itself);
  RUN_TEST(test_update_that_is_damaged_never_starts);
  RUN_TEST(test_nothing_to_go_back_to);
  RUN_TEST(test_log_that_is_full);
  RUN_TEST(test_power_cut_while_activating);
  RUN_TEST(test_whole_update);
  RUN_TEST(test_headers_that_are_refused_before_anything_is_erased);
  RUN_TEST(test_refused_while_pinball_runs);
  RUN_TEST(test_bodies_that_are_not_what_was_signed);
  RUN_TEST(test_flash_that_fails);
  RUN_TEST(test_sender_that_goes_away);
  RUN_TEST(test_two_senders);
  RUN_TEST(test_sender_that_never_closes);
  RUN_TEST(test_connections_are_limited);
  RUN_TEST(test_ed25519_vector);
  RUN_TEST(test_crc_is_the_chips);
  RUN_TEST(test_trial);
  return UNITY_END();
}
