#include "aes128_ref.hpp"
#include "test_framework.hpp"
#include "whart/frames.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

whart::Key test_key(std::uint8_t base) {
  whart::Key key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(base + i);
  }
  return key;
}

}  // namespace

WHART_TEST(dlpdu_roundtrip_and_big_endian_fields) {
  const auto aes = whart_test::make_aes128();
  const auto key = test_key(0x20);
  whart::DlpduSpec spec;
  spec.type = whart::DlpduType::Data;
  spec.asn = 0x000000012345ULL;
  spec.network_id = 0x1ABC;
  spec.dst = whart::Address::from_nickname(0x0001);
  spec.src = whart::Address::from_nickname(0x1234);
  spec.priority = 2;
  spec.secured = true;
  spec.key_type = whart::KeyType::Session;
  spec.payload = {0x01, 0x02, 0x03, 0x04};

  std::vector<std::uint8_t> encoded;
  CHECK(whart::encode_dlpdu(aes, key, spec, encoded) == whart::Status::Ok);
  CHECK_EQ(encoded.size(), 8U + 2U + 2U + 1U + 4U + 4U);
  CHECK_EQ(encoded[0] & 0x07U, 0x03U);  // Data
  CHECK_EQ(encoded[1], 0x00U);
  CHECK_EQ(encoded[5], 0x45U);
  CHECK_EQ(encoded[6], 0x1AU);
  CHECK_EQ(encoded[7], 0xBCU);

  whart::DlpduFrame parsed;
  CHECK(whart::parse_dlpdu(whart::view(encoded), parsed) ==
        whart::Status::Ok);
  CHECK_EQ(parsed.asn, spec.asn);
  CHECK_EQ(parsed.network_id, spec.network_id);
  CHECK_EQ(static_cast<std::uint8_t>(parsed.type), 0x03U);
  CHECK_EQ(parsed.priority, 2U);
  CHECK(parsed.key_type == whart::KeyType::Session);
  CHECK(parsed.dst == spec.dst);
  CHECK(parsed.src == spec.src);
  CHECK_EQ(parsed.payload.size(), spec.payload.size());
}

WHART_TEST(npdu_roundtrip_with_source_route) {
  const auto aes = whart_test::make_aes128();
  const auto key = test_key(0x40);
  whart::NpduSpec spec;
  spec.ttl = 0x7F;
  spec.asn_lsb = 0x2345;
  spec.dst = whart::Address::from_nickname(0x0002);
  spec.src = whart::Address::from_nickname(0x1234);
  spec.route = {0x0010, 0x0020, 0x0030};
  spec.secured = true;
  spec.key_type = whart::KeyType::Session;
  spec.payload = {0xAA, 0xBB, 0xCC};

  std::vector<std::uint8_t> encoded;
  CHECK(whart::encode_npdu(aes, key, 0x000000012345ULL, 0x1ABC, spec,
                           encoded) == whart::Status::Ok);

  whart::NpduFrame parsed;
  CHECK(whart::parse_npdu(whart::view(encoded), parsed) == whart::Status::Ok);
  CHECK_EQ(parsed.ttl, spec.ttl);
  CHECK_EQ(parsed.asn_lsb, spec.asn_lsb);
  CHECK_EQ(parsed.route.size(), spec.route.size());
  for (std::size_t i = 0; i < spec.route.size(); ++i) {
    CHECK_EQ(parsed.route[i], spec.route[i]);
  }
  CHECK(parsed.dst == spec.dst);
  CHECK(parsed.src == spec.src);
  CHECK(parsed.key_type == whart::KeyType::Session);
  CHECK(parsed.has_route);
  CHECK(!whart::route_has_loop(parsed));
}

WHART_TEST(route_loop_detection) {
  whart::NpduFrame frame;
  frame.has_route = true;
  frame.route = {0x0001, 0x0002, 0x0001};
  CHECK(whart::route_has_loop(frame));
  frame.route = {0x0001, 0x0002, 0x0003};
  CHECK(!whart::route_has_loop(frame));
}

WHART_TEST(truncated_frames_are_rejected) {
  std::vector<std::uint8_t> bytes = {0x03, 0x00, 0x00};
  whart::DlpduFrame dl;
  CHECK(whart::parse_dlpdu(whart::view(bytes), dl) ==
        whart::Status::MalformedDlpdu);

  bytes = {0x03, 0x00, 0x00, 0x00};
  whart::NpduFrame np;
  CHECK(whart::parse_npdu(whart::view(bytes), np) ==
        whart::Status::MalformedNpdu);
}

WHART_TEST(reserved_dlpdu_type_is_rejected) {
  std::vector<std::uint8_t> bytes = {0x07, 0x00, 0x00, 0x00, 0x00,
                                     0x00, 0x00, 0x00, 0x00, 0x00,
                                     0x00, 0x00};
  whart::DlpduFrame frame;
  CHECK(whart::parse_dlpdu(whart::view(bytes), frame) ==
        whart::Status::UnsupportedDlpduType);
}
