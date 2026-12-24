// lib/dhcp_server: what the PC at the other end of the USB cable is told.
#include <unity.h>

#include <cstring>
#include <initializer_list>

#include "netdmd/dhcp_server.h"

using netdmd::dhcp::answer;
using netdmd::dhcp::Config;
using netdmd::dhcp::kReplyBytes;
using netdmd::dhcp::Reply;
using netdmd::dhcp::SendTo;

namespace {

const Config kCfg = {{192, 168, 128, 32}, {192, 168, 128, 33}, {255, 255, 255, 0}, 86400};
const std::uint8_t kOther[4] = {192, 168, 1, 57};

std::uint8_t req[600];
std::size_t req_len = 0;
// The answer between guards.
std::uint8_t area[16 + kReplyBytes + 16];
std::uint8_t* const out = area + 16;

void begin(std::uint8_t type) {
  std::memset(req, 0, sizeof(req));
  req[0] = 1;
  req[1] = 1;
  req[2] = 6;
  const std::uint8_t xid[4] = {0x12, 0x34, 0x56, 0x78};
  std::memcpy(req + 4, xid, 4);
  req[10] = 0x80;  // asks for a broadcast answer
  const std::uint8_t mac[6] = {2, 1, 2, 3, 4, 5};
  std::memcpy(req + 28, mac, 6);
  const std::uint8_t magic[4] = {99, 130, 83, 99};
  std::memcpy(req + 236, magic, 4);
  req_len = 240;
  req[req_len++] = 53;
  req[req_len++] = 1;
  req[req_len++] = type;
}

void option(std::uint8_t code, const std::uint8_t* data, std::uint8_t n) {
  req[req_len++] = code;
  req[req_len++] = n;
  std::memcpy(req + req_len, data, n);
  req_len += n;
}

Reply ask() {
  req[req_len++] = 255;
  return answer(kCfg, req, req_len, out);
}

// The option's data in the answer, or null.
const std::uint8_t* find(std::uint8_t code, std::uint8_t n) {
  std::size_t at = 240;
  while (at < kReplyBytes && out[at] != 255) {
    if (out[at] == 0) {
      ++at;
      continue;
    }
    if (out[at] == code) return out[at + 1] == n ? out + at + 2 : nullptr;
    at += 2u + out[at + 1];
  }
  return nullptr;
}

void expectAddress(const std::uint8_t* want, const std::uint8_t* got) {
  TEST_ASSERT_NOT_NULL(got);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, got, 4);
}

void expectType(std::uint8_t want) {
  const std::uint8_t* const t = find(53, 1);
  TEST_ASSERT_NOT_NULL(t);
  TEST_ASSERT_EQUAL_UINT8(want, *t);
}

void expectLease() {
  const std::uint8_t day[4] = {0x00, 0x01, 0x51, 0x80};
  expectAddress(day, find(51, 4));
}

}  // namespace

void setUp() { std::memset(area, 0xA5, sizeof(area)); }

void tearDown() {
  for (int i = 0; i < 16; ++i) {
    TEST_ASSERT_EQUAL_UINT8(0xA5, area[i]);
    TEST_ASSERT_EQUAL_UINT8(0xA5, area[16 + kReplyBytes + i]);
  }
}

static void test_discover_gets_an_offer() {
  begin(1);
  const Reply r = ask();
  TEST_ASSERT_TRUE(r.to == SendTo::Broadcast);
  TEST_ASSERT_EQUAL_size_t(kReplyBytes, r.bytes);
  TEST_ASSERT_EQUAL_UINT8(2, out[0]);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(req + 4, out + 4, 4);    // transaction
  TEST_ASSERT_EQUAL_UINT8_ARRAY(req + 10, out + 10, 2);  // flags
  TEST_ASSERT_EQUAL_UINT8_ARRAY(req + 28, out + 28, 16);
  expectAddress(kCfg.client, out + 16);
  expectType(2);
  expectAddress(kCfg.server, find(54, 4));
  expectAddress(kCfg.mask, find(1, 4));
  expectLease();
}

// Otherwise the PC would send its internet traffic to the display.
static void test_no_router_and_no_name_server() {
  for (std::uint8_t type : {1, 3, 8}) {
    begin(type);
    std::memcpy(req + 12, kCfg.client, 4);
    TEST_ASSERT_TRUE(ask().to != SendTo::Nobody);
    TEST_ASSERT_NULL(find(3, 4));
    TEST_ASSERT_NULL(find(6, 4));
  }
}

static void test_request_after_the_offer() {
  begin(3);
  option(50, kCfg.client, 4);
  option(54, kCfg.server, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Broadcast);
  expectType(5);
  expectAddress(kCfg.client, out + 16);
  expectLease();
}

static void test_request_for_another_server_is_ignored() {
  begin(3);
  option(50, kCfg.client, 4);
  option(54, kOther, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
}

static void test_remembered_address_of_another_network_is_refused() {
  begin(3);
  option(50, kOther, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Broadcast);
  expectType(6);
  const std::uint8_t none[4] = {0, 0, 0, 0};
  expectAddress(none, out + 16);
  TEST_ASSERT_NULL(find(51, 4));
}

static void test_remembered_address_of_this_link_is_confirmed() {
  begin(3);
  option(50, kCfg.client, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Broadcast);
  expectType(5);
}

static void test_renewal_goes_to_the_client_itself() {
  begin(3);
  std::memcpy(req + 12, kCfg.client, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Client);
  expectType(5);
  expectAddress(kCfg.client, out + 12);
  expectAddress(kCfg.client, out + 16);
  expectLease();
}

static void test_inform_gets_neither_address_nor_lease() {
  begin(8);
  std::memcpy(req + 12, kCfg.client, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Client);
  expectType(5);
  const std::uint8_t none[4] = {0, 0, 0, 0};
  expectAddress(none, out + 16);
  TEST_ASSERT_NULL(find(51, 4));
  expectAddress(kCfg.mask, find(1, 4));

  begin(8);
  std::memcpy(req + 12, kOther, 4);
  TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
}

static void test_what_gets_no_answer() {
  for (std::uint8_t type : {0, 2, 4, 5, 6, 7, 9, 255}) {
    begin(type);
    TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
  }
  begin(1);
  req[0] = 2;  // a server's message
  TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
  begin(1);
  req[2] = 16;
  TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
  begin(1);
  req[236] = 0;
  TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
  begin(1);
  req[24] = 10;  // relayed
  TEST_ASSERT_TRUE(ask().to == SendTo::Nobody);
  TEST_ASSERT_TRUE(answer(kCfg, nullptr, 0, out).to == SendTo::Nobody);
}

// Every way to cut a good request short. The request is copied to the end of
// a block of its exact size, so that a read past it is caught by the sanitizer
// when the tests are built with one.
static void test_cut_short() {
  begin(3);
  option(50, kCfg.client, 4);
  option(54, kCfg.server, 4);
  for (std::size_t n = 0; n < req_len; ++n) {
    std::uint8_t* const exact = new std::uint8_t[n + 1];
    std::memcpy(exact, req, n);
    const Reply r = answer(kCfg, exact, n, out);
    if (n < 243) TEST_ASSERT_TRUE(r.to == SendTo::Nobody);
    delete[] exact;
  }
  // An option that claims more than there is.
  begin(1);
  req[req_len++] = 12;
  req[req_len++] = 200;
  TEST_ASSERT_TRUE(answer(kCfg, req, req_len, out).to == SendTo::Nobody);
  begin(1);
  req[req_len++] = 12;
  TEST_ASSERT_TRUE(answer(kCfg, req, req_len, out).to == SendTo::Nobody);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_discover_gets_an_offer);
  RUN_TEST(test_no_router_and_no_name_server);
  RUN_TEST(test_request_after_the_offer);
  RUN_TEST(test_request_for_another_server_is_ignored);
  RUN_TEST(test_remembered_address_of_another_network_is_refused);
  RUN_TEST(test_remembered_address_of_this_link_is_confirmed);
  RUN_TEST(test_renewal_goes_to_the_client_itself);
  RUN_TEST(test_inform_gets_neither_address_nor_lease);
  RUN_TEST(test_what_gets_no_answer);
  RUN_TEST(test_cut_short);
  return UNITY_END();
}
