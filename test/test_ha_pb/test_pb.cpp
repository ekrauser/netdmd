// Protocol Buffers wire format. Expected bytes are from the encoding guide,
// https://protobuf.dev/programming-guides/encoding/, where it gives them.
#include <unity.h>

#include <cstring>

#include "netdmd/ha/esphome/pb.h"

using namespace netdmd::ha;

void setUp() {}
void tearDown() {}

static void test_varint_matches_the_guide() {
  std::uint8_t b[10];
  TEST_ASSERT_EQUAL(1, pb::putVarint(b, 1));
  TEST_ASSERT_EQUAL_HEX8(0x01, b[0]);
  // 150 is 0x96 0x01 in the guide.
  TEST_ASSERT_EQUAL(2, pb::putVarint(b, 150));
  TEST_ASSERT_EQUAL_HEX8(0x96, b[0]);
  TEST_ASSERT_EQUAL_HEX8(0x01, b[1]);
  TEST_ASSERT_EQUAL(10, pb::putVarint(b, 0xFFFFFFFFFFFFFFFFull));
}

static void test_field_150_matches_the_guide() {
  // message Test1 { int32 a = 1; } with a = 150 encodes as 08 96 01.
  std::uint8_t buf[8];
  pb::Writer w(buf, sizeof(buf));
  w.uint32(1, 150);
  TEST_ASSERT_TRUE(w.ok());
  const std::uint8_t want[] = {0x08, 0x96, 0x01};
  TEST_ASSERT_EQUAL(sizeof(want), w.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof(want));
}

static void test_string_matches_the_guide() {
  // message Test2 { string b = 2; } with b = "testing": 12 07 74 65 ...
  std::uint8_t buf[16];
  pb::Writer w(buf, sizeof(buf));
  w.string(2, "testing");
  const std::uint8_t want[] = {0x12, 0x07, 't', 'e', 's', 't', 'i', 'n', 'g'};
  TEST_ASSERT_EQUAL(sizeof(want), w.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof(want));
}

static void test_nested_message_matches_the_guide() {
  // message Test3 { Test1 c = 3; } with c.a = 150: 1a 03 08 96 01.
  std::uint8_t buf[16];
  pb::Writer w(buf, sizeof(buf));
  const std::size_t mark = w.begin(3);
  w.uint32(1, 150);
  w.end(mark);
  const std::uint8_t want[] = {0x1a, 0x03, 0x08, 0x96, 0x01};
  TEST_ASSERT_TRUE(w.ok());
  TEST_ASSERT_EQUAL(sizeof(want), w.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof(want));
}

static void test_defaults_are_left_out() {
  std::uint8_t buf[16];
  pb::Writer w(buf, sizeof(buf));
  w.uint32(1, 0);
  w.sint32(2, 0);
  w.boolean(3, false);
  w.float32(4, 0.0f);
  w.string(5, "");
  w.string(6, nullptr);
  w.bytes(7, "x", 0);
  TEST_ASSERT_TRUE(w.ok());
  TEST_ASSERT_EQUAL(0, w.size());
  // A key is sent even when zero.
  w.fixed32(8, 0);
  TEST_ASSERT_EQUAL(5, w.size());
}

static void test_zigzag() {
  // The guide's table: 0 -> 0, -1 -> 1, 1 -> 2, -2 -> 3, 2147483647 ->
  // 4294967294, -2147483648 -> 4294967295.
  const std::int32_t values[] = {-1, 1, -2, 2147483647, static_cast<std::int32_t>(-2147483647 - 1)};
  const std::uint32_t encoded[] = {1, 2, 3, 4294967294u, 4294967295u};
  for (int i = 0; i < 5; ++i) {
    std::uint8_t buf[8];
    pb::Writer w(buf, sizeof(buf));
    w.sint32(1, values[i]);
    pb::Reader r(buf, w.size());
    TEST_ASSERT_TRUE(r.next());
    TEST_ASSERT_EQUAL_UINT32(encoded[i], static_cast<std::uint32_t>(r.varint()));
    TEST_ASSERT_EQUAL_INT32(values[i], r.sint32());
  }
}

static void test_round_trip_all_types() {
  std::uint8_t buf[64];
  pb::Writer w(buf, sizeof(buf));
  w.fixed32(1, 0xDEADBEEF);
  w.boolean(2, true);
  w.float32(3, 0.5f);
  w.string(4, "hi");
  w.uint32(600, 70000);  // a two-byte tag
  TEST_ASSERT_TRUE(w.ok());

  pb::Reader r(buf, w.size());
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL_UINT32(1, r.field());
  TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, r.fixed32());
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_TRUE(r.boolean());
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL_FLOAT(0.5f, r.float32());
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL(2, r.length());
  TEST_ASSERT_EQUAL_MEMORY("hi", r.bytes(), 2);
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL_UINT32(600, r.field());
  TEST_ASSERT_EQUAL_UINT32(70000, static_cast<std::uint32_t>(r.varint()));
  TEST_ASSERT_FALSE(r.next());
  TEST_ASSERT_FALSE(r.failed());
}

static void test_accessor_of_the_wrong_type_is_zero() {
  std::uint8_t buf[16];
  pb::Writer w(buf, sizeof(buf));
  w.uint32(1, 7);
  pb::Reader r(buf, w.size());
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL_UINT32(0, r.fixed32());
  TEST_ASSERT_NULL(r.bytes());
  TEST_ASSERT_EQUAL(0, r.length());
}

static void test_writer_overflow_is_sticky_and_bounded() {
  std::uint8_t buf[8];
  std::memset(buf, 0xAA, sizeof(buf));
  pb::Writer w(buf, 4);
  w.string(1, "abcdefgh");
  TEST_ASSERT_FALSE(w.ok());
  w.boolean(2, true);
  TEST_ASSERT_FALSE(w.ok());
  for (int i = 4; i < 8; ++i) TEST_ASSERT_EQUAL_HEX8(0xAA, buf[i]);
}

static void test_nested_longer_than_127_fails() {
  static std::uint8_t buf[300];
  static char text[140];
  std::memset(text, 'x', sizeof(text) - 1);
  text[sizeof(text) - 1] = 0;
  pb::Writer w(buf, sizeof(buf));
  const std::size_t mark = w.begin(1);
  w.string(1, text);
  w.end(mark);
  TEST_ASSERT_FALSE(w.ok());
}

static void test_reader_skips_fixed64() {
  const std::uint8_t msg[] = {0x09, 1, 2, 3, 4, 5, 6, 7, 8, 0x10, 0x05};
  pb::Reader r(msg, sizeof(msg));
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL_UINT8(pb::kFixed64, r.wire());
  TEST_ASSERT_TRUE(r.next());
  TEST_ASSERT_EQUAL_UINT32(2, r.field());
  TEST_ASSERT_EQUAL_UINT32(5, static_cast<std::uint32_t>(r.varint()));
  TEST_ASSERT_FALSE(r.next());
  TEST_ASSERT_FALSE(r.failed());
}

static void expect_failure(const std::uint8_t* msg, std::size_t len) {
  pb::Reader r(msg, len);
  int guard = 0;
  while (r.next() && guard < 100) ++guard;
  TEST_ASSERT_TRUE(r.failed());
}

static void test_reader_rejects_malformed_input() {
  const std::uint8_t truncated_varint[] = {0x08, 0x96};
  expect_failure(truncated_varint, sizeof(truncated_varint));
  const std::uint8_t length_past_end[] = {0x12, 0x05, 'a', 'b'};
  expect_failure(length_past_end, sizeof(length_past_end));
  const std::uint8_t truncated_fixed32[] = {0x0d, 1, 2, 3};
  expect_failure(truncated_fixed32, sizeof(truncated_fixed32));
  const std::uint8_t truncated_fixed64[] = {0x09, 1, 2, 3, 4};
  expect_failure(truncated_fixed64, sizeof(truncated_fixed64));
  const std::uint8_t group[] = {0x0b};
  expect_failure(group, sizeof(group));
  const std::uint8_t field_zero[] = {0x00, 0x01};
  expect_failure(field_zero, sizeof(field_zero));
  const std::uint8_t endless_varint[] = {0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                         0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
  expect_failure(endless_varint, sizeof(endless_varint));
  const std::uint8_t huge_length[] = {0x12, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F};
  expect_failure(huge_length, sizeof(huge_length));
}

static void test_reader_empty_message() {
  pb::Reader r(nullptr, 0);
  TEST_ASSERT_FALSE(r.next());
  TEST_ASSERT_FALSE(r.failed());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_varint_matches_the_guide);
  RUN_TEST(test_field_150_matches_the_guide);
  RUN_TEST(test_string_matches_the_guide);
  RUN_TEST(test_nested_message_matches_the_guide);
  RUN_TEST(test_defaults_are_left_out);
  RUN_TEST(test_zigzag);
  RUN_TEST(test_round_trip_all_types);
  RUN_TEST(test_accessor_of_the_wrong_type_is_zero);
  RUN_TEST(test_writer_overflow_is_sticky_and_bounded);
  RUN_TEST(test_nested_longer_than_127_fails);
  RUN_TEST(test_reader_skips_fixed64);
  RUN_TEST(test_reader_rejects_malformed_input);
  RUN_TEST(test_reader_empty_message);
  return UNITY_END();
}
