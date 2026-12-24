// The mDNS responder, fed datagrams directly. tools/ha/check_mdns.py checks
// it against the zeroconf library Home Assistant uses; these tests cover the
// packet shapes that library does not send on demand.
#include <unity.h>

#include <cstring>

#include "netdmd/ha/mdns.h"

using namespace netdmd;
using namespace netdmd::ha;

namespace {

constexpr std::uint16_t kA = 1, kPtr = 12, kTxt = 16, kAaaa = 28, kSrv = 33, kAny = 255;

class FakeDevice final : public Device {
 public:
  Status st;
  void status(Status& out, std::uint32_t) override { out = st; }
  std::uint8_t idleScreenCount() const override { return 1; }
  const char* idleScreenName(std::uint8_t) const override { return "Clock"; }
  bool canShowMessages() const override { return true; }
  void setPower(bool) override {}
  void setBrightness(std::uint8_t) override {}
  bool setIdleScreen(std::uint8_t) override { return true; }
  bool showMessage(const Message&) override { return true; }
  void restart() override {}
};

class Net final : public ByteWriter {
 public:
  std::uint8_t buf[1500];
  std::size_t len = 0;
  int packets = 0;
  bool refuse = false;
  bool write(const std::uint8_t* data, std::size_t n) override {
    if (refuse) return false;
    TEST_ASSERT_TRUE(n <= sizeof(buf));
    std::memcpy(buf, data, n);
    len = n;
    ++packets;
    return true;
  }
};

// Builds a query packet.
struct Query {
  std::uint8_t buf[512];
  std::size_t len = 12;
  Query() { std::memset(buf, 0, sizeof(buf)); }

  // "a.b.c" as labels. Returns the offset the name starts at.
  std::size_t name(const char* dotted) {
    const std::size_t at = len;
    const char* p = dotted;
    while (*p != 0) {
      const char* dot = std::strchr(p, '.');
      const std::size_t n = dot != nullptr ? static_cast<std::size_t>(dot - p) : std::strlen(p);
      buf[len++] = static_cast<std::uint8_t>(n);
      std::memcpy(buf + len, p, n);
      len += n;
      p += n;
      if (*p == '.') ++p;
    }
    buf[len++] = 0;
    return at;
  }
  void pointer(std::size_t to) {
    buf[len++] = static_cast<std::uint8_t>(0xC0 | (to >> 8));
    buf[len++] = static_cast<std::uint8_t>(to);
  }
  void be16(std::uint16_t v) {
    buf[len++] = static_cast<std::uint8_t>(v >> 8);
    buf[len++] = static_cast<std::uint8_t>(v);
  }
  void be32(std::uint32_t v) {
    be16(static_cast<std::uint16_t>(v >> 16));
    be16(static_cast<std::uint16_t>(v));
  }
  void question(const char* dotted, std::uint16_t type, std::uint16_t cls = 1) {
    name(dotted);
    be16(type);
    be16(cls);
    ++buf[5];
  }
  // A PTR record in the answer section: "I already know this".
  void knownPtr(const char* owner, const char* target, std::uint32_t ttl) {
    name(owner);
    be16(kPtr);
    be16(1);
    be32(ttl);
    const std::size_t rdlen_at = len;
    be16(0);
    const std::size_t start = len;
    name(target);
    buf[rdlen_at] = static_cast<std::uint8_t>((len - start) >> 8);
    buf[rdlen_at + 1] = static_cast<std::uint8_t>(len - start);
    ++buf[7];
  }
};

struct Record {
  char name[128];
  std::uint16_t type;
  std::uint16_t cls;
  std::uint32_t ttl;
  const std::uint8_t* rdata;
  std::size_t rdlen;
  bool additional;
};

Record g_records[12];
int g_answers = 0;

// Reads a name without compression (the responder does not compress).
std::size_t readName(const std::uint8_t* p, std::size_t len, std::size_t off, char* out,
                     std::size_t cap) {
  std::size_t o = 0;
  for (;;) {
    TEST_ASSERT_TRUE(off < len);
    const std::uint8_t n = p[off++];
    if (n == 0) break;
    TEST_ASSERT_TRUE((n & 0xC0) == 0);
    TEST_ASSERT_TRUE(off + n <= len && o + n + 2 < cap);
    if (o != 0) out[o++] = '.';
    std::memcpy(out + o, p + off, n);
    o += n;
    off += n;
  }
  out[o] = 0;
  return off;
}

// Parses a response into g_records. Returns the record count.
int parse(const Net& net) {
  const std::uint8_t* p = net.buf;
  TEST_ASSERT_TRUE(net.len >= 12);
  TEST_ASSERT_EQUAL_HEX8(0x00, p[0]);  // id 0
  TEST_ASSERT_EQUAL_HEX8(0x00, p[1]);
  TEST_ASSERT_EQUAL_HEX8(0x84, p[2]);  // response, authoritative
  TEST_ASSERT_EQUAL_HEX8(0x00, p[3]);
  TEST_ASSERT_EQUAL(0, (p[4] << 8) | p[5]);  // no questions
  g_answers = (p[6] << 8) | p[7];
  const int additional = (p[10] << 8) | p[11];
  const int total = g_answers + additional;
  TEST_ASSERT_TRUE(total <= 12);
  std::size_t off = 12;
  for (int i = 0; i < total; ++i) {
    Record& r = g_records[i];
    off = readName(p, net.len, off, r.name, sizeof(r.name));
    TEST_ASSERT_TRUE(off + 10 <= net.len);
    r.type = static_cast<std::uint16_t>((p[off] << 8) | p[off + 1]);
    r.cls = static_cast<std::uint16_t>((p[off + 2] << 8) | p[off + 3]);
    r.ttl = (static_cast<std::uint32_t>(p[off + 4]) << 24) | (p[off + 5] << 16) |
            (p[off + 6] << 8) | p[off + 7];
    r.rdlen = static_cast<std::size_t>((p[off + 8] << 8) | p[off + 9]);
    r.rdata = p + off + 10;
    r.additional = i >= g_answers;
    off += 10 + r.rdlen;
    TEST_ASSERT_TRUE(off <= net.len);
  }
  TEST_ASSERT_EQUAL(net.len, off);  // nothing after the last record
  return total;
}

const Record* record(int count, std::uint16_t type, const char* name = nullptr) {
  for (int i = 0; i < count; ++i) {
    if (g_records[i].type == type && (name == nullptr || std::strcmp(g_records[i].name, name) == 0)) {
      return &g_records[i];
    }
  }
  return nullptr;
}

bool txtHas(const Record& txt, const char* entry) {
  std::size_t i = 0;
  while (i < txt.rdlen) {
    const std::size_t n = txt.rdata[i];
    if (n == std::strlen(entry) && std::memcmp(txt.rdata + i + 1, entry, n) == 0) return true;
    i += 1 + n;
  }
  return false;
}

struct Fixture {
  Identity id;
  FakeDevice device;
  Net net;
  MdnsResponder mdns;
  Fixture() : id(makeIdentity()), mdns(id, device) {
    const std::uint8_t ip[4] = {192, 168, 1, 50};
    std::memcpy(device.st.ip, ip, 4);
  }
  static Identity makeIdentity() {
    Identity i;
    i.name = "netdmd";
    i.friendly_name = "Dot matrix";
    const std::uint8_t mac[6] = {0xAC, 0xBC, 0x32, 0x89, 0x0E, 0xA9};
    std::memcpy(i.mac, mac, 6);
    i.version = "1.2.3";
    return i;
  }
  int ask(Query& q, std::uint32_t now = 0) {
    net.len = 0;
    const int before = net.packets;
    mdns.datagram(q.buf, q.len, &net, now);
    return net.packets - before;
  }
};

const char kType[] = "_esphomelib._tcp.local";
const char kInstance[] = "netdmd._esphomelib._tcp.local";
const char kHost[] = "netdmd.local";

}  // namespace

void setUp() {}
void tearDown() {}

static void test_browse_gets_everything_in_one_reply() {
  Fixture f;
  Query q;
  q.question(kType, kPtr);
  TEST_ASSERT_EQUAL(1, f.ask(q));
  const int n = parse(f.net);
  TEST_ASSERT_EQUAL(4, n);
  TEST_ASSERT_EQUAL(1, g_answers);

  const Record* ptr = record(n, kPtr, kType);
  TEST_ASSERT_NOT_NULL(ptr);
  TEST_ASSERT_FALSE(ptr->additional);
  TEST_ASSERT_EQUAL_HEX16(0x0001, ptr->cls);  // shared record: no cache-flush bit
  TEST_ASSERT_EQUAL_UINT32(4500, ptr->ttl);
  char target[128];
  Net view;
  std::memcpy(view.buf, ptr->rdata, ptr->rdlen);
  readName(view.buf, ptr->rdlen, 0, target, sizeof(target));
  TEST_ASSERT_EQUAL_STRING(kInstance, target);

  const Record* srv = record(n, kSrv, kInstance);
  TEST_ASSERT_NOT_NULL(srv);
  TEST_ASSERT_TRUE(srv->additional);
  TEST_ASSERT_EQUAL_HEX16(0x8001, srv->cls);  // unique record: cache-flush
  TEST_ASSERT_EQUAL_UINT32(120, srv->ttl);
  TEST_ASSERT_EQUAL(6053, (srv->rdata[4] << 8) | srv->rdata[5]);
  std::memcpy(view.buf, srv->rdata + 6, srv->rdlen - 6);
  readName(view.buf, srv->rdlen - 6, 0, target, sizeof(target));
  TEST_ASSERT_EQUAL_STRING(kHost, target);

  const Record* txt = record(n, kTxt, kInstance);
  TEST_ASSERT_NOT_NULL(txt);
  TEST_ASSERT_TRUE(txtHas(*txt, "mac=acbc32890ea9"));
  TEST_ASSERT_TRUE(txtHas(*txt, "friendly_name=Dot matrix"));
  TEST_ASSERT_TRUE(txtHas(*txt, "version=2026.12.2"));
  TEST_ASSERT_TRUE(txtHas(*txt, "project_name=netdmd.128x32 DMD"));
  TEST_ASSERT_TRUE(txtHas(*txt, "project_version=1.2.3"));
  // Not offered, so not announced: Home Assistant would ask for a key.
  for (std::size_t i = 0; i + 14 <= txt->rdlen; ++i) {
    TEST_ASSERT_TRUE(std::memcmp(txt->rdata + i, "api_encryption", 14) != 0);
  }

  const Record* a = record(n, kA, kHost);
  TEST_ASSERT_NOT_NULL(a);
  TEST_ASSERT_EQUAL(4, a->rdlen);
  const std::uint8_t ip[4] = {192, 168, 1, 50};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ip, a->rdata, 4);
  TEST_ASSERT_EQUAL_HEX16(0x8001, a->cls);
}

static void test_other_services_get_no_reply() {
  Fixture f;
  Query q;
  q.question("_http._tcp.local", kPtr);
  q.question("_esphomelib._udp.local", kPtr);
  q.question("other._esphomelib._tcp.local", kSrv);
  q.question("netdmd2.local", kA);
  q.question("local", kPtr);
  q.question("_esphomelib._tcp.local.extra", kPtr);
  TEST_ASSERT_EQUAL(0, f.ask(q));
}

static void test_names_match_without_regard_to_case() {
  Fixture f;
  Query q;
  q.question("_ESPHomeLib._TCP.Local", kPtr);
  TEST_ASSERT_EQUAL(1, f.ask(q));
  Query h;
  h.question("NetDMD.LOCAL", kA);
  TEST_ASSERT_EQUAL(1, f.ask(h));
}

static void test_one_of_many_questions_with_compression() {
  // The way a browser asks: many service types in one packet, sharing
  // "_tcp.local" through compression pointers.
  Fixture f;
  Query q;
  q.question("_http._tcp.local", kPtr);
  const std::size_t tcp_local = 12 + 6;  // behind the "_http" label
  q.buf[q.len++] = 11;
  std::memcpy(q.buf + q.len, "_esphomelib", 11);
  q.len += 11;
  q.pointer(tcp_local);
  q.be16(kPtr);
  q.be16(1);
  ++q.buf[5];
  q.question("_wled._tcp.local", kPtr);
  TEST_ASSERT_EQUAL(1, f.ask(q));
  const int n = parse(f.net);
  TEST_ASSERT_NOT_NULL(record(n, kPtr, kType));
}

static void test_direct_questions() {
  Fixture f;
  {
    Query q;
    q.question(kInstance, kSrv);
    TEST_ASSERT_EQUAL(1, f.ask(q));
    const int n = parse(f.net);
    TEST_ASSERT_EQUAL(2, n);
    TEST_ASSERT_FALSE(record(n, kSrv)->additional);
    TEST_ASSERT_TRUE(record(n, kA)->additional);  // the address rides along
  }
  {
    Query q;
    q.question(kInstance, kTxt);
    TEST_ASSERT_EQUAL(1, f.ask(q));
    TEST_ASSERT_EQUAL(1, parse(f.net));
    TEST_ASSERT_NOT_NULL(record(1, kTxt));
  }
  {
    Query q;
    q.question(kHost, kA);
    TEST_ASSERT_EQUAL(1, f.ask(q));
    TEST_ASSERT_EQUAL(1, parse(f.net));
    TEST_ASSERT_NOT_NULL(record(1, kA));
  }
  {
    Query q;
    q.question(kInstance, kAny);
    TEST_ASSERT_EQUAL(1, f.ask(q));
    const int n = parse(f.net);
    TEST_ASSERT_EQUAL(3, n);
    TEST_ASSERT_EQUAL(2, g_answers);  // SRV and TXT; A as additional
  }
  {
    Query q;  // no IPv6 address to give
    q.question(kHost, kAaaa);
    TEST_ASSERT_EQUAL(0, f.ask(q));
  }
  {
    Query q;  // a host name question of the wrong type
    q.question(kHost, kSrv);
    TEST_ASSERT_EQUAL(0, f.ask(q));
  }
}

static void test_service_type_enumeration() {
  Fixture f;
  Query q;
  q.question("_services._dns-sd._udp.local", kPtr);
  TEST_ASSERT_EQUAL(1, f.ask(q));
  const int n = parse(f.net);
  TEST_ASSERT_EQUAL(1, n);
  char target[128];
  Net view;
  std::memcpy(view.buf, g_records[0].rdata, g_records[0].rdlen);
  readName(view.buf, g_records[0].rdlen, 0, target, sizeof(target));
  TEST_ASSERT_EQUAL_STRING(kType, target);
}

static void test_unicast_bit_and_class() {
  Fixture f;
  Query qu;
  qu.question(kType, kPtr, 0x8001);  // "QU": answered, to the group
  TEST_ASSERT_EQUAL(1, f.ask(qu));
  Query any_class;
  any_class.question(kType, kPtr, 255);
  TEST_ASSERT_EQUAL(1, f.ask(any_class));
  Query chaos;
  chaos.question(kType, kPtr, 3);
  TEST_ASSERT_EQUAL(0, f.ask(chaos));
}

static void test_known_answer_is_not_repeated() {
  Fixture f;
  Query fresh;
  fresh.question(kType, kPtr);
  fresh.knownPtr(kType, kInstance, 4000);  // more than half of 4500 left
  TEST_ASSERT_EQUAL(0, f.ask(fresh));

  Query stale;
  stale.question(kType, kPtr);
  stale.knownPtr(kType, kInstance, 2000);  // less than half: refresh it
  TEST_ASSERT_EQUAL(1, f.ask(stale));

  Query other;  // knows another instance, not this one
  other.question(kType, kPtr);
  other.knownPtr(kType, "kitchen._esphomelib._tcp.local", 4500);
  TEST_ASSERT_EQUAL(1, f.ask(other));

  Query both;  // the PTR is known, the address is asked for as well
  both.question(kType, kPtr);
  both.question(kHost, kA);
  both.knownPtr(kType, kInstance, 4500);
  TEST_ASSERT_EQUAL(1, f.ask(both));
  TEST_ASSERT_EQUAL(1, parse(f.net));
  TEST_ASSERT_NOT_NULL(record(1, kA));
}

static void test_not_a_query_is_ignored() {
  Fixture f;
  Query response;
  response.question(kType, kPtr);
  response.buf[2] = 0x84;  // a response, like the responder's own
  TEST_ASSERT_EQUAL(0, f.ask(response));
  Query update;
  update.question(kType, kPtr);
  update.buf[2] = 0x28;  // opcode 5
  TEST_ASSERT_EQUAL(0, f.ask(update));
  Query q;
  q.question(kType, kPtr);
  f.net.len = 0;
  f.mdns.datagram(q.buf, q.len, nullptr, 0);  // nowhere to answer to
  TEST_ASSERT_EQUAL(0, f.net.packets);
}

static void test_malformed_packets_are_ignored() {
  Fixture f;
  Query q;
  q.question(kType, kPtr);
  // Every truncation of a valid query: no crash, and no reply either,
  // because the one question is incomplete.
  for (std::size_t len = 0; len < q.len; ++len) {
    f.mdns.datagram(q.buf, len, &f.net, 0);
    TEST_ASSERT_EQUAL(0, f.net.packets);
  }
  // A name that points at itself.
  std::uint8_t loop[] = {0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0xC0, 12, 0, 12, 0, 1};
  f.mdns.datagram(loop, sizeof(loop), &f.net, 0);
  // A pointer past the end, a label running off the end, a reserved label type.
  std::uint8_t past[] = {0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0xC1, 0xFF, 0, 12, 0, 1};
  f.mdns.datagram(past, sizeof(past), &f.net, 0);
  std::uint8_t runoff[] = {0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 40, 'a', 'b', 0, 12, 0, 1};
  f.mdns.datagram(runoff, sizeof(runoff), &f.net, 0);
  std::uint8_t reserved[] = {0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0x80, 0, 0, 12, 0, 1};
  f.mdns.datagram(reserved, sizeof(reserved), &f.net, 0);
  TEST_ASSERT_EQUAL(0, f.net.packets);
  // A known-answer section cut short does not stop the answer.
  Query cut;
  cut.question(kType, kPtr);
  cut.knownPtr(kType, kInstance, 4500);
  f.mdns.datagram(cut.buf, cut.len - 5, &f.net, 0);
  TEST_ASSERT_EQUAL(1, f.net.packets);
}

static void test_a_datagram_cut_short_is_answered_as_far_as_it_was_read() {
  // The board's receive buffer may be smaller than a browser's query. The
  // questions that fit are answered; the cut one and the rest are lost.
  Fixture f;
  Query q;
  q.question("_http._tcp.local", kPtr);
  q.question(kType, kPtr);
  const std::size_t two = q.len;
  q.question("_wled._tcp.local", kPtr);
  q.question(kHost, kA);
  f.mdns.datagram(q.buf, two + 7, &f.net, 0);  // inside the third question
  TEST_ASSERT_EQUAL(1, f.net.packets);
  const int n = parse(f.net);
  TEST_ASSERT_NOT_NULL(record(n, kPtr, kType));
  TEST_ASSERT_EQUAL(1, g_answers);  // the address question never arrived

  // More questions promised than present: the same case.
  Fixture g;
  Query lie;
  lie.question(kType, kPtr);
  lie.buf[5] = 9;
  g.mdns.datagram(lie.buf, lie.len, &g.net, 0);
  TEST_ASSERT_EQUAL(1, g.net.packets);
}

static void test_silent_without_an_address() {
  Fixture f;
  std::memset(f.device.st.ip, 0, 4);
  Query q;
  q.question(kType, kPtr);
  TEST_ASSERT_EQUAL(0, f.ask(q));
  f.mdns.poll(0, f.net);
  f.mdns.poll(5000, f.net);
  TEST_ASSERT_EQUAL(0, f.net.packets);
}

static void test_announces_twice_when_the_address_arrives() {
  Fixture f;
  std::memset(f.device.st.ip, 0, 4);
  f.mdns.poll(0, f.net);
  const std::uint8_t ip[4] = {10, 0, 0, 7};
  std::memcpy(f.device.st.ip, ip, 4);
  f.mdns.poll(1000, f.net);
  TEST_ASSERT_EQUAL(1, f.net.packets);
  const int n = parse(f.net);
  TEST_ASSERT_EQUAL(5, n);
  TEST_ASSERT_EQUAL(5, g_answers);  // an announcement is all answers
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ip, record(n, kA)->rdata, 4);

  f.mdns.poll(1500, f.net);
  TEST_ASSERT_EQUAL(1, f.net.packets);  // the second one a second later
  f.mdns.poll(2000, f.net);
  TEST_ASSERT_EQUAL(2, f.net.packets);
  for (std::uint32_t t = 2100; t < 20000; t += 100) f.mdns.poll(t, f.net);
  TEST_ASSERT_EQUAL(2, f.net.packets);  // and no more

  // A new lease with another address: announced again.
  f.device.st.ip[3] = 8;
  for (std::uint32_t t = 20000; t < 25000; t += 100) f.mdns.poll(t, f.net);
  TEST_ASSERT_EQUAL(4, f.net.packets);
  TEST_ASSERT_EQUAL_UINT8(8, record(parse(f.net), kA)->rdata[3]);
}

static void test_announcement_is_retried_when_the_transport_is_full() {
  Fixture f;
  f.net.refuse = true;
  f.mdns.poll(0, f.net);
  f.mdns.poll(100, f.net);
  f.net.refuse = false;
  f.mdns.poll(200, f.net);
  TEST_ASSERT_EQUAL(1, f.net.packets);
  f.mdns.poll(1200, f.net);
  TEST_ASSERT_EQUAL(2, f.net.packets);
}

// Home Assistant keeps the address it knows while it takes the connection for
// alive, and does not react to an announcement that repeats what it has heard.
static void test_leaves_and_returns_until_a_client_connects() {
  Fixture f;
  f.mdns.poll(0, f.net, false);
  f.mdns.poll(1000, f.net, false);
  TEST_ASSERT_EQUAL(2, f.net.packets);
  f.mdns.poll(4900, f.net, false);
  TEST_ASSERT_EQUAL(2, f.net.packets);

  f.mdns.poll(5000, f.net, false);  // the goodbye: the one pointer, at zero
  TEST_ASSERT_EQUAL(3, f.net.packets);
  int n = parse(f.net);
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_NOT_NULL(record(n, kPtr, kType));
  TEST_ASSERT_EQUAL_UINT32(0, g_records[0].ttl);

  // A client that connects in between does not keep the service away.
  f.mdns.poll(6900, f.net, true);
  TEST_ASSERT_EQUAL(3, f.net.packets);
  f.mdns.poll(7000, f.net, true);
  TEST_ASSERT_EQUAL(4, f.net.packets);
  n = parse(f.net);
  TEST_ASSERT_EQUAL(5, n);
  TEST_ASSERT_TRUE(record(n, kPtr, kType)->ttl > 0);

  for (std::uint32_t t = 7100; t < 900000; t += 100) f.mdns.poll(t, f.net, true);
  TEST_ASSERT_EQUAL(4, f.net.packets);

  // The client is gone: from the start again.
  f.mdns.poll(900000, f.net, false);
  f.mdns.poll(904900, f.net, false);
  TEST_ASSERT_EQUAL(4, f.net.packets);
  f.mdns.poll(905000, f.net, false);
  TEST_ASSERT_EQUAL(5, f.net.packets);
}

static void test_returns_are_spaced_out_and_end() {
  Fixture f;
  std::uint32_t goodbyes[20] = {};
  int count = 0;
  int seen = 0;
  for (std::uint32_t t = 0; t < 1500000; t += 100) {
    f.mdns.poll(t, f.net, false);
    if (f.net.packets == seen) continue;
    seen = f.net.packets;
    if (parse(f.net) == 1 && count < 20) goodbyes[count++] = t;
  }
  TEST_ASSERT_EQUAL(12, count);
  TEST_ASSERT_EQUAL(2 + 2 * 12, f.net.packets);
  const std::uint32_t first[5] = {5000, 15000, 35000, 75000, 135000};
  for (int i = 0; i < 5; ++i) TEST_ASSERT_EQUAL_UINT32(first[i], goodbyes[i]);

  // Another address: it all starts over.
  f.device.st.ip[3] ^= 1;
  for (std::uint32_t t = 1500000; t < 1506000; t += 100) f.mdns.poll(t, f.net, false);
  TEST_ASSERT_EQUAL(2 + 2 * 12 + 3, f.net.packets);
}

static void test_reply_rate_is_bounded() {
  Fixture f;
  Query q;
  q.question(kType, kPtr);
  int replies = 0;
  for (int i = 0; i < 100; ++i) replies += f.ask(q, 5000 + static_cast<std::uint32_t>(i));
  TEST_ASSERT_EQUAL(10, replies);
  TEST_ASSERT_EQUAL(1, f.ask(q, 6100));  // a second later it answers again
}

static void test_clock_wrap() {
  Fixture f;
  Query q;
  q.question(kType, kPtr);
  std::uint32_t now = 0xFFFFFF00u;
  f.mdns.poll(now, f.net);  // first announcement
  TEST_ASSERT_EQUAL(1, f.net.packets);
  for (int i = 0; i < 30; ++i) f.mdns.poll(now += 100, f.net);  // across the wrap
  TEST_ASSERT_EQUAL(2, f.net.packets);
  TEST_ASSERT_EQUAL(1, f.ask(q, now));
}

static void test_alias_host_name() {
  Fixture base;
  Query q;
  q.question("zedmd-wifi.local", kA);
  TEST_ASSERT_EQUAL(0, base.ask(q));  // off unless configured

  const Identity id = Fixture::makeIdentity();
  MdnsResponder::Service svc;
  svc.alias = "zedmd-wifi";
  MdnsResponder mdns(id, base.device, svc);
  base.net.len = 0;
  mdns.datagram(q.buf, q.len, &base.net, 0);
  TEST_ASSERT_EQUAL(1, base.net.packets);
  int n = parse(base.net);
  TEST_ASSERT_EQUAL(1, n);
  const Record* a = record(n, kA, "zedmd-wifi.local");
  TEST_ASSERT_NOT_NULL(a);
  const std::uint8_t ip[4] = {192, 168, 1, 50};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ip, a->rdata, 4);
  TEST_ASSERT_EQUAL_HEX16(0x8001, a->cls);

  // Windows asks with the unicast bit and in mixed case.
  Query w;
  w.question("ZeDMD-WiFi.local", kA, 0x8001);
  mdns.datagram(w.buf, w.len, &base.net, 10);
  TEST_ASSERT_EQUAL(2, base.net.packets);

  // The device's own name still works, and the announcement names both.
  Query own;
  own.question(kHost, kA);
  mdns.datagram(own.buf, own.len, &base.net, 20);
  TEST_ASSERT_EQUAL(3, base.net.packets);
  TEST_ASSERT_NOT_NULL(record(parse(base.net), kA, kHost));
  mdns.poll(30, base.net);
  TEST_ASSERT_EQUAL(4, base.net.packets);
  n = parse(base.net);
  TEST_ASSERT_EQUAL(6, n);
  TEST_ASSERT_NOT_NULL(record(n, kA, kHost));
  TEST_ASSERT_NOT_NULL(record(n, kA, "zedmd-wifi.local"));
}

static void test_encryption_is_announced() {
  static const char kNeeded[] = "api_encryption=Noise_NNpsk0_25519_ChaChaPoly_SHA256";
  static const char kOffered[] = "api_encryption_supported=Noise_NNpsk0_25519_ChaChaPoly_SHA256";
  Fixture f;
  f.mdns.setEncryption(MdnsResponder::Encryption::Supported);
  f.mdns.poll(0, f.net);
  f.mdns.poll(1000, f.net);
  TEST_ASSERT_EQUAL(2, f.net.packets);
  const Record* txt = record(parse(f.net), kTxt);
  TEST_ASSERT_NOT_NULL(txt);
  TEST_ASSERT_TRUE(txtHas(*txt, kOffered));
  TEST_ASSERT_FALSE(txtHas(*txt, kNeeded));
  // The key arrived: said twice more, at once.
  f.mdns.setEncryption(MdnsResponder::Encryption::Required);
  f.mdns.setEncryption(MdnsResponder::Encryption::Required);
  f.mdns.poll(5000, f.net);
  f.mdns.poll(6000, f.net);
  f.mdns.poll(7000, f.net);
  TEST_ASSERT_EQUAL(4, f.net.packets);
  txt = record(parse(f.net), kTxt);
  TEST_ASSERT_TRUE(txtHas(*txt, kNeeded));
  TEST_ASSERT_FALSE(txtHas(*txt, kOffered));
}

static void test_longest_strings_fit_and_are_cut() {
  // Every string at, and one past, the length the ESPHome protocol allows:
  // the announcement still fits one packet, and each value is cut.
  Fixture base;
  Identity id = Fixture::makeIdentity();
  id.name = "a-device-name-of-31-characters0";
  static char friendly[130], model[140], version[140], maker[30];
  std::memset(friendly, 'F', sizeof(friendly) - 1);
  std::memset(model, 'M', sizeof(model) - 1);
  std::memset(version, 'V', sizeof(version) - 1);
  std::memset(maker, 'K', sizeof(maker) - 1);
  id.friendly_name = friendly;
  id.model = model;
  id.version = version;
  id.manufacturer = maker;
  static char alias[64];  // the longest label DNS allows
  std::memset(alias, 'z', 63);
  MdnsResponder::Service svc;
  svc.alias = alias;
  MdnsResponder mdns(id, base.device, svc);
  mdns.setEncryption(MdnsResponder::Encryption::Supported);
  mdns.poll(0, base.net);
  TEST_ASSERT_EQUAL(1, base.net.packets);
  const int n = parse(base.net);
  TEST_ASSERT_EQUAL(6, n);
  TEST_ASSERT_TRUE(base.net.len <= MdnsResponder::kTxBytes);
  const Record* txt = record(n, kTxt);
  TEST_ASSERT_NOT_NULL(txt);
  // Lengths of the six strings: key plus the cut value.
  const std::size_t want[] = {4 + 12, 14 + 120, 8 + 9, 13 + 20 + 1 + 127, 16 + 127, 25 + 36};
  std::size_t i = 0;
  for (const std::size_t w : want) {
    TEST_ASSERT_TRUE(i < txt->rdlen);
    TEST_ASSERT_EQUAL(w, txt->rdata[i]);
    i += 1u + txt->rdata[i];
  }
  TEST_ASSERT_EQUAL(txt->rdlen, i);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_browse_gets_everything_in_one_reply);
  RUN_TEST(test_other_services_get_no_reply);
  RUN_TEST(test_names_match_without_regard_to_case);
  RUN_TEST(test_one_of_many_questions_with_compression);
  RUN_TEST(test_direct_questions);
  RUN_TEST(test_service_type_enumeration);
  RUN_TEST(test_unicast_bit_and_class);
  RUN_TEST(test_known_answer_is_not_repeated);
  RUN_TEST(test_not_a_query_is_ignored);
  RUN_TEST(test_malformed_packets_are_ignored);
  RUN_TEST(test_a_datagram_cut_short_is_answered_as_far_as_it_was_read);
  RUN_TEST(test_silent_without_an_address);
  RUN_TEST(test_announces_twice_when_the_address_arrives);
  RUN_TEST(test_announcement_is_retried_when_the_transport_is_full);
  RUN_TEST(test_leaves_and_returns_until_a_client_connects);
  RUN_TEST(test_returns_are_spaced_out_and_end);
  RUN_TEST(test_reply_rate_is_bounded);
  RUN_TEST(test_clock_wrap);
  RUN_TEST(test_alias_host_name);
  RUN_TEST(test_encryption_is_announced);
  RUN_TEST(test_longest_strings_fit_and_are_cut);
  return UNITY_END();
}
