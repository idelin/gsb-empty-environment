#include "bgpsec/bgpsec.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using bgpsec::BgpsecPath;
using bgpsec::Errc;
using bgpsec::HopVerification;
using bgpsec::MpReachNlri;
using bgpsec::ParsedUpdate;
using bgpsec::PeerPolicy;
using bgpsec::Prefix;
using bgpsec::SecurePathSegment;
using bgpsec::SignatureBlock;
using bgpsec::Span;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                          \
  do {                                                            \
    ++g_checks;                                                   \
    if (!(condition)) {                                           \
      ++g_failures;                                               \
      std::cerr << "CHECK failed: " #condition " (" << __FILE__   \
                << ":" << __LINE__ << ")\n";                      \
    }                                                             \
  } while (false)

#define CHECK_EC(expression, expected)                                \
  do {                                                                \
    ++g_checks;                                                       \
    std::error_code actual_error = (expression);                      \
    Errc expected_code = (expected);                                  \
    if (actual_error.value() != static_cast<int>(expected_code)) {    \
      ++g_failures;                                                   \
      std::cerr << "CHECK_EC failed: expected "                       \
                << static_cast<int>(expected_code) << " got "         \
                << actual_error.value() << " ("                       \
                << actual_error.message() << ") at " << __FILE__      \
                << ":" << __LINE__ << "\n";                           \
    }                                                                 \
  } while (false)

void put_be16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value & 0xff));
}

void put_be32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 24));
  out.push_back(static_cast<std::uint8_t>(value >> 16));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value & 0xff));
}

std::array<std::uint8_t, bgpsec::kSkiLength> ski_for_as(
    std::uint32_t asn) {
  std::array<std::uint8_t, bgpsec::kSkiLength> ski{};
  ski[0] = 0x53;
  ski[1] = 0x4b;
  ski[16] = static_cast<std::uint8_t>(asn >> 24);
  ski[17] = static_cast<std::uint8_t>(asn >> 16);
  ski[18] = static_cast<std::uint8_t>(asn >> 8);
  ski[19] = static_cast<std::uint8_t>(asn);
  return ski;
}

std::uint32_t fnv1a32(const std::uint8_t* data, std::size_t length,
                      std::uint32_t asn) {
  std::uint32_t hash = 0x811c9dc5u ^ asn;
  for (std::size_t index = 0; index < length; ++index) {
    hash ^= data[index];
    hash *= 0x01000193u;
  }
  return hash;
}

std::vector<std::uint8_t> mock_sign(
    std::uint32_t asn,
    const std::vector<std::uint8_t>& to_be_signed) {
  std::uint32_t digest =
      fnv1a32(to_be_signed.data(), to_be_signed.size(), asn);
  std::vector<std::uint8_t> signature;
  signature.push_back(0x30);
  signature.push_back(0x08);
  signature.push_back(0x02);
  signature.push_back(0x02);
  signature.push_back(static_cast<std::uint8_t>(digest >> 24));
  signature.push_back(static_cast<std::uint8_t>(digest >> 16));
  signature.push_back(0x02);
  signature.push_back(0x02);
  signature.push_back(static_cast<std::uint8_t>(digest >> 8));
  signature.push_back(static_cast<std::uint8_t>(digest));
  return signature;
}

bool mock_verify(const HopVerification& verification,
                 std::string* detail) {
  if (verification.ski_length != bgpsec::kSkiLength) {
    if (detail != nullptr) {
      *detail = "bad SKI length";
    }
    return false;
  }
  auto expected_ski = ski_for_as(verification.signing_as);
  if (std::memcmp(verification.ski, expected_ski.data(),
                  bgpsec::kSkiLength) != 0) {
    if (detail != nullptr) {
      *detail = "SKI does not bind to AS";
    }
    return false;
  }
  std::vector<std::uint8_t> expected =
      mock_sign(verification.signing_as, *verification.to_be_signed);
  if (verification.signature_length != expected.size() ||
      std::memcmp(verification.signature, expected.data(),
                  expected.size()) != 0) {
    if (detail != nullptr) {
      *detail = "signature mismatch";
    }
    return false;
  }
  return true;
}

bool always_accept(const HopVerification&, std::string*) { return true; }

class FrameBuilder {
 public:
  std::vector<std::uint8_t> body;

  void add_attribute(std::uint8_t flags, std::uint8_t type,
                     const std::vector<std::uint8_t>& value) {
    body.push_back(flags);
    body.push_back(type);
    if ((flags & 0x10) != 0) {
      put_be16(body, static_cast<std::uint16_t>(value.size()));
    } else {
      body.push_back(static_cast<std::uint8_t>(value.size()));
    }
    body.insert(body.end(), value.begin(), value.end());
  }

  std::vector<std::uint8_t> finalize(
      const std::vector<std::uint8_t>& trailing_nlri = {}) {
    std::vector<std::uint8_t> frame(16, 0xff);
    std::size_t total = 23 + body.size() + trailing_nlri.size();
    put_be16(frame, static_cast<std::uint16_t>(total));
    frame.push_back(2);
    put_be16(frame, 0);
    put_be16(frame, static_cast<std::uint16_t>(body.size()));
    frame.insert(frame.end(), body.begin(), body.end());
    frame.insert(frame.end(), trailing_nlri.begin(), trailing_nlri.end());
    return frame;
  }

  static std::vector<std::uint8_t> mp_reach_value(
      std::uint16_t afi, std::uint8_t safi,
      const std::vector<std::uint8_t>& next_hop,
      std::uint8_t prefix_length,
      const std::vector<std::uint8_t>& prefix_bytes) {
    std::vector<std::uint8_t> value;
    put_be16(value, afi);
    value.push_back(safi);
    value.push_back(static_cast<std::uint8_t>(next_hop.size()));
    value.insert(value.end(), next_hop.begin(), next_hop.end());
    value.push_back(0);
    value.push_back(prefix_length);
    value.insert(value.end(), prefix_bytes.begin(), prefix_bytes.end());
    return value;
  }

  static std::vector<std::uint8_t> as_path_value() {
    std::vector<std::uint8_t> value;
    value.push_back(2);
    value.push_back(1);
    put_be32(value, 65001);
    return value;
  }

  static std::vector<std::uint8_t> nlri(std::uint8_t prefix_length,
                                        std::uint8_t a, std::uint8_t b,
                                        std::uint8_t c, std::uint8_t d) {
    std::vector<std::uint8_t> out;
    out.push_back(prefix_length);
    std::array<std::uint8_t, 4> raw = {a, b, c, d};
    std::size_t count =
        (static_cast<std::size_t>(prefix_length) + 7u) / 8u;
    out.insert(out.end(), raw.begin(), raw.begin() + count);
    return out;
  }
};

std::vector<std::uint8_t> secure_path_bytes(
    const std::vector<SecurePathSegment>& segments) {
  std::vector<std::uint8_t> out;
  put_be16(out, static_cast<std::uint16_t>(segments.size() * 6));
  for (const SecurePathSegment& segment : segments) {
    out.push_back(static_cast<std::uint8_t>(segment.pcount));
    out.push_back(segment.flags);
    put_be32(out, segment.as_number);
  }
  return out;
}

std::vector<std::uint8_t> bgpsec_value(
    const std::vector<SecurePathSegment>& segments,
    const std::vector<SignatureBlock>& blocks) {
  std::vector<std::uint8_t> out = secure_path_bytes(segments);
  for (const SignatureBlock& block : blocks) {
    std::size_t length = 26 + block.signature.size();
    put_be16(out, static_cast<std::uint16_t>(length));
    out.push_back(block.algorithm_suite);
    out.push_back(block.sequence_number);
    out.insert(out.end(), block.ski.begin(), block.ski.end());
    out.push_back(static_cast<std::uint8_t>(block.signature.size() >> 8));
    out.push_back(static_cast<std::uint8_t>(block.signature.size() & 0xff));
    out.insert(out.end(), block.signature.begin(), block.signature.end());
  }
  return out;
}

Prefix make_prefix(std::uint16_t afi, std::uint8_t length,
                   std::vector<std::uint8_t> address) {
  Prefix prefix;
  prefix.afi = afi;
  prefix.prefix_length = length;
  prefix.address = std::move(address);
  return prefix;
}

struct SignedPath {
  std::vector<SecurePathSegment> segments;
  std::vector<SignatureBlock> blocks;
};

SignedPath sign_path(const std::vector<std::uint32_t>& asns,
                     const Prefix& prefix, std::uint16_t afi,
                     std::uint8_t safi, std::uint32_t target_as) {
  SignedPath result;
  BgpsecPath partial;
  for (std::size_t index = 0; index < asns.size(); ++index) {
    SecurePathSegment segment;
    segment.pcount = static_cast<std::uint8_t>(index);
    segment.flags = 0;
    segment.as_number = asns[index];
    partial.secure_segments.push_back(segment);

    SignatureBlock block;
    block.algorithm_suite = bgpsec::kAlgSuiteEcdsaP256Sha256;
    block.sequence_number = static_cast<std::uint8_t>(segment.pcount);
    block.ski = ski_for_as(asns[index]);

    std::vector<std::uint8_t> tbs;
    std::uint32_t hop_target =
        (index + 1 < asns.size()) ? asns[index + 1] : target_as;
    std::error_code error =
        build_tbs(partial, hop_target, prefix, afi, safi, index, tbs);
    if (error) {
      throw std::runtime_error(error.message());
    }
    block.signature = mock_sign(asns[index], tbs);
    partial.signature_blocks.push_back(block);
  }
  result.segments = partial.secure_segments;
  result.blocks = partial.signature_blocks;
  return result;
}

void test_valid_multihop_ipv4() {
  std::vector<std::uint32_t> asns = {64496, 64497, 64498};
  Prefix prefix = make_prefix(1, 24, {192, 0, 2});
  SignedPath signed_path = sign_path(asns, prefix, 1, 1, 64499);

  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 24, {192, 0, 2});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(signed_path.segments,
                                     signed_path.blocks));
  std::vector<std::uint8_t> frame = builder.finalize();

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(frame), update), Errc::Ok);
  CHECK(update.bgpsec_path.has_value());
  CHECK(update.mp_reach.has_value());
  CHECK(!update.has_as_path);
  CHECK(update.bgpsec_path->secure_segments.size() == 3);
  CHECK(update.bgpsec_path->signature_blocks.size() == 3);

  PeerPolicy policy;
  policy.local_as = 64499;
  policy.expect_bgpsec = true;
  std::vector<HopVerification> hops;
  CHECK_EC(validate_update(update, policy, mock_verify, &hops), Errc::Ok);
  CHECK(hops.size() == 3);
  CHECK(hops[0].signing_as == 64498);
  CHECK(hops[2].signing_as == 64496);
  CHECK(hops[0].to_be_signed->size() >= hops[2].to_be_signed->size());
  CHECK(hops[0].to_be_signed->size() > hops[2].to_be_signed->size() ||
        hops[0].hop > hops[2].hop);
  CHECK(hops[0].hop == 2);
  CHECK(hops[2].hop == 0);
}

void test_valid_multihop_ipv6() {
  std::vector<std::uint32_t> asns = {64496, 64497};
  Prefix prefix =
      make_prefix(2, 64, {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0});
  SignedPath signed_path = sign_path(asns, prefix, 2, 1, 64499);

  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      2, 1, std::vector<std::uint8_t>(16, 0), 64,
      {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(signed_path.segments,
                                     signed_path.blocks));
  std::vector<std::uint8_t> frame = builder.finalize();

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(frame), update), Errc::Ok);
  PeerPolicy policy;
  policy.local_as = 64499;
  CHECK_EC(validate_update(update, policy, mock_verify), Errc::Ok);
}

void test_valid_legacy_nlri() {
  std::vector<std::uint32_t> asns = {64496};
  Prefix prefix = make_prefix(1, 24, {198, 51, 100});
  SignedPath signed_path = sign_path(asns, prefix, 1, 1, 64499);

  FrameBuilder builder;
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(signed_path.segments,
                                     signed_path.blocks));
  std::vector<std::uint8_t> frame =
      builder.finalize(FrameBuilder::nlri(24, 198, 51, 100, 0));

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(frame), update), Errc::Ok);
  CHECK(update.legacy_nlri.has_value());
  PeerPolicy policy;
  policy.local_as = 64499;
  CHECK_EC(validate_update(update, policy, mock_verify), Errc::Ok);
}

void test_pcount_zero_non_confed_injection() {
  std::vector<SecurePathSegment> segments;
  segments.push_back({0, 0, 64496});
  segments.push_back({0, 0, 64497});
  std::vector<SignatureBlock> blocks;
  for (const SecurePathSegment& segment : segments) {
    SignatureBlock block;
    block.algorithm_suite = bgpsec::kAlgSuiteEcdsaP256Sha256;
    block.sequence_number = static_cast<std::uint8_t>(segment.pcount);
    block.ski = ski_for_as(segment.as_number);
    block.signature = mock_sign(segment.as_number, {1, 2, 3});
    blocks.push_back(block);
  }

  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 24, {192, 0, 2});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(segments, blocks));

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(builder.finalize()), update),
           Errc::Ok);
  PeerPolicy policy;
  policy.local_as = 64499;
  CHECK_EC(validate_update(update, policy, always_accept),
           Errc::PcountZeroOutsideConfed);
}

void test_confederation_pcount_zero_allowed() {
  std::vector<SecurePathSegment> segments;
  segments.push_back({0, bgpsec::kConfedSegmentFlag, 64496});
  segments.push_back({0, bgpsec::kConfedSegmentFlag, 64497});
  segments.push_back({0, 0, 64498});
  std::vector<SignatureBlock> blocks;
  for (const SecurePathSegment& segment : segments) {
    SignatureBlock block;
    block.algorithm_suite = bgpsec::kAlgSuiteEcdsaP256Sha256;
    block.sequence_number = static_cast<std::uint8_t>(segment.pcount);
    block.ski = ski_for_as(segment.as_number);
    block.signature = mock_sign(segment.as_number, {9});
    blocks.push_back(block);
  }

  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 24, {192, 0, 2});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(segments, blocks));

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(builder.finalize()), update),
           Errc::Ok);
  PeerPolicy policy;
  policy.local_as = 64499;
  CHECK_EC(validate_update(update, policy, always_accept), Errc::Ok);
}

void test_as_path_mixing_rejected() {
  std::vector<std::uint32_t> asns = {64496, 64497};
  Prefix prefix = make_prefix(1, 24, {192, 0, 2});
  SignedPath signed_path = sign_path(asns, prefix, 1, 1, 64499);

  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 24, {192, 0, 2});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x40, bgpsec::kPathAttributeAsPath,
                        FrameBuilder::as_path_value());
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(signed_path.segments,
                                     signed_path.blocks));

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(builder.finalize()), update),
           Errc::Ok);
  PeerPolicy policy;
  policy.local_as = 64499;
  CHECK_EC(validate_update(update, policy, mock_verify),
           Errc::AsPathAndBgpsecMixed);
}

void test_target_as_tamper_rejected() {
  std::vector<std::uint32_t> asns = {64496, 64497};
  Prefix prefix = make_prefix(1, 24, {192, 0, 2});
  SignedPath signed_path = sign_path(asns, prefix, 1, 1, 64499);

  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 24, {192, 0, 2});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec,
                        bgpsec_value(signed_path.segments,
                                     signed_path.blocks));

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(builder.finalize()), update),
           Errc::Ok);
  PeerPolicy policy;
  policy.local_as = 65500;
  CHECK_EC(validate_update(update, policy, mock_verify),
           Errc::SignatureVerificationFailed);
}

void test_downgrade_stripping_rejected() {
  FrameBuilder builder;
  std::vector<std::uint8_t> mp_value = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 24, {192, 0, 2});
  builder.add_attribute(0x80, bgpsec::kPathAttributeMpReach, mp_value);
  builder.add_attribute(0x40, bgpsec::kPathAttributeAsPath,
                        FrameBuilder::as_path_value());

  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(builder.finalize()), update),
           Errc::Ok);
  PeerPolicy strict_policy;
  strict_policy.expect_bgpsec = true;
  CHECK_EC(validate_update(update, strict_policy, mock_verify),
           Errc::DowngradeFromBgpsecPeer);

  PeerPolicy legacy_policy;
  legacy_policy.expect_bgpsec = false;
  CHECK_EC(validate_update(update, legacy_policy, mock_verify), Errc::Ok);
}

void test_length_out_of_bounds_and_trailing_bytes() {
  std::vector<std::uint32_t> asns = {64496};
  Prefix prefix = make_prefix(1, 24, {192, 0, 2});
  SignedPath signed_path = sign_path(asns, prefix, 1, 1, 64499);
  std::vector<std::uint8_t> value =
      bgpsec_value(signed_path.segments, signed_path.blocks);

  BgpsecPath parsed;
  CHECK_EC(parse_bgpsec_path(Span<const std::uint8_t>(value.data(), 1), parsed),
           Errc::TruncatedBgpsecPath);

  std::vector<std::uint8_t> short_block = value;
  short_block[8] = 0;
  short_block[9] = 4;
  BgpsecPath short_block_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(short_block.data(),
                                        short_block.size()),
               short_block_path),
           Errc::MalformedAttribute);

  std::vector<std::uint8_t> oversized = value;
  oversized[8] = static_cast<std::uint8_t>(0x01);
  oversized[9] = static_cast<std::uint8_t>(0x00);
  BgpsecPath oversized_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(oversized.data(), oversized.size()),
               oversized_path),
           Errc::TruncatedBgpsecPath);

  std::vector<std::uint8_t> dangling = value;
  dangling.push_back(0x00);
  BgpsecPath dangling_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(dangling.data(), dangling.size()),
               dangling_path),
           Errc::TruncatedBgpsecPath);

  std::vector<std::uint8_t> extra_block = value;
  extra_block.insert(extra_block.end(), value.begin() + 8, value.end());
  BgpsecPath extra_block_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(extra_block.data(),
                                        extra_block.size()),
               extra_block_path),
           Errc::SignatureBlockCountMismatch);

  std::vector<std::uint8_t> frame_value = value;
  FrameBuilder builder;
  builder.add_attribute(0x80, bgpsec::kPathAttributeBgpsec, frame_value);
  std::vector<std::uint8_t> frame = builder.finalize();
  frame.pop_back();
  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(frame.data(), frame.size()),
                        update),
           Errc::MalformedMessage);
}

void test_reserved_flags_and_block_count() {
  std::vector<SecurePathSegment> segments = {{0, 0x01, 64496}};
  std::vector<SignatureBlock> blocks;
  SignatureBlock block;
  block.algorithm_suite = bgpsec::kAlgSuiteEcdsaP256Sha256;
  block.sequence_number = 0;
  block.ski = ski_for_as(64496);
  block.signature = mock_sign(64496, {1});
  blocks.push_back(block);

  BgpsecPath bad_flags_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(
                   bgpsec_value(segments, blocks).data(),
                   bgpsec_value(segments, blocks).size()),
               bad_flags_path),
           Errc::ReservedFlagNonZero);

  std::vector<SecurePathSegment> clean_segments = {{0, 0, 64496}};
  std::vector<SignatureBlock> two_blocks = blocks;
  two_blocks.push_back(block);
  BgpsecPath mismatch_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(
                   bgpsec_value(clean_segments, two_blocks).data(),
                   bgpsec_value(clean_segments, two_blocks).size()),
               mismatch_path),
           Errc::SignatureBlockCountMismatch);

  block.algorithm_suite = 2;
  std::vector<SignatureBlock> bad_suite = {block};
  BgpsecPath suite_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(
                   bgpsec_value(clean_segments, bad_suite).data(),
                   bgpsec_value(clean_segments, bad_suite).size()),
               suite_path),
           Errc::UnsupportedAlgorithmSuite);
}

void test_as_loop_and_private_asn() {
  std::vector<SecurePathSegment> loop_segments = {
      {0, 0, 64496}, {1, 0, 64497}, {2, 0, 64496}};
  std::vector<SignatureBlock> loop_blocks;
  for (const SecurePathSegment& segment : loop_segments) {
    SignatureBlock block;
    block.algorithm_suite = bgpsec::kAlgSuiteEcdsaP256Sha256;
    block.sequence_number = static_cast<std::uint8_t>(segment.pcount);
    block.ski = ski_for_as(segment.as_number);
    block.signature = mock_sign(segment.as_number, {2});
    loop_blocks.push_back(block);
  }
  BgpsecPath loop_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(
                   bgpsec_value(loop_segments, loop_blocks).data(),
                   bgpsec_value(loop_segments, loop_blocks).size()),
               loop_path),
           Errc::Ok);
  PeerPolicy policy;
  policy.public_peer = true;
  CHECK_EC(validate_secure_path(loop_path, policy), Errc::AsLoopDetected);

  std::vector<SecurePathSegment> private_segments = {{0, 0, 65000}};
  std::vector<SignatureBlock> private_blocks;
  SignatureBlock private_block;
  private_block.algorithm_suite = bgpsec::kAlgSuiteEcdsaP256Sha256;
  private_block.sequence_number = 0;
  private_block.ski = ski_for_as(65000);
  private_block.signature = mock_sign(65000, {3});
  private_blocks.push_back(private_block);
  BgpsecPath private_path;
  CHECK_EC(parse_bgpsec_path(
               Span<const std::uint8_t>(
                   bgpsec_value(private_segments, private_blocks).data(),
                   bgpsec_value(private_segments, private_blocks).size()),
               private_path),
           Errc::Ok);
  CHECK_EC(validate_secure_path(private_path, policy),
           Errc::PrivateAsnOnPublicPeer);

  PeerPolicy private_peer_policy;
  private_peer_policy.public_peer = false;
  CHECK_EC(validate_secure_path(private_path, private_peer_policy), Errc::Ok);
}

void test_prefix_validation() {
  std::vector<std::uint8_t> bad_length = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 33, {192, 0, 2, 0, 0});
  MpReachNlri bad_afi_nlri;
  CHECK_EC(parse_mp_reach(
               Span<const std::uint8_t>(bad_length.data(), bad_length.size()),
               bad_afi_nlri),
           Errc::InvalidPrefixLength);

  std::vector<std::uint8_t> host_bits = FrameBuilder::mp_reach_value(
      1, 1, {10, 0, 0, 1}, 20, {192, 0, 17});
  MpReachNlri host_nlri;
  CHECK_EC(parse_mp_reach(
               Span<const std::uint8_t>(host_bits.data(), host_bits.size()),
               host_nlri),
           Errc::MalformedPrefix);

  std::vector<std::uint8_t> bad_safi = FrameBuilder::mp_reach_value(
      1, 128, {10, 0, 0, 1}, 24, {192, 0, 2});
  MpReachNlri safi_nlri;
  CHECK_EC(parse_mp_reach(
               Span<const std::uint8_t>(bad_safi.data(), bad_safi.size()),
               safi_nlri),
           Errc::UnsupportedSafi);
}

void test_tbs_golden_layout() {
  std::vector<std::uint32_t> asns = {64496};
  Prefix prefix = make_prefix(1, 24, {198, 51, 100});
  SignedPath signed_path = sign_path(asns, prefix, 1, 1, 64499);

  std::vector<std::uint8_t> tbs;
  CHECK_EC(build_tbs(BgpsecPath{signed_path.segments, signed_path.blocks},
                     64499, prefix, 1, 1, 0, tbs),
           Errc::Ok);

  CHECK(tbs.size() == 26);
  CHECK(tbs[0] == 0 && tbs[1] == 0 && tbs[2] == 0xfb && tbs[3] == 0xf3);
  CHECK(tbs[4] == 0 && tbs[5] == 0 && tbs[6] == 0xfb && tbs[7] == 0xf0);
  CHECK(tbs[8] == 0 && tbs[9] == 0);
  CHECK(tbs[10] == 0 && tbs[11] == 6);
  CHECK(tbs[12] == 0);
  CHECK(tbs[13] == 0);
  CHECK(tbs[14] == 0 && tbs[15] == 0 && tbs[16] == 0xfb && tbs[17] == 0xf0);
  CHECK(tbs[18] == bgpsec::kAlgSuiteEcdsaP256Sha256);
  CHECK(tbs[19] == 0 && tbs[20] == 1);
  CHECK(tbs[21] == 1);
  CHECK(tbs[22] == 24);
  CHECK(tbs[23] == 198 && tbs[24] == 51 && tbs[25] == 100);
}

void test_malformed_frame() {
  std::vector<std::uint8_t> frame(19, 0);
  ParsedUpdate update;
  CHECK_EC(parse_update(Span<const std::uint8_t>(frame.data(), frame.size()),
                        update),
           Errc::MalformedMessage);

  std::vector<std::uint8_t> short_frame(10, 0xff);
  CHECK_EC(parse_update(
               Span<const std::uint8_t>(short_frame.data(),
                                        short_frame.size()),
               update),
           Errc::TruncatedMessage);
}

}  // namespace

int main() {
  test_valid_multihop_ipv4();
  test_valid_multihop_ipv6();
  test_valid_legacy_nlri();
  test_pcount_zero_non_confed_injection();
  test_confederation_pcount_zero_allowed();
  test_as_path_mixing_rejected();
  test_target_as_tamper_rejected();
  test_downgrade_stripping_rejected();
  test_length_out_of_bounds_and_trailing_bytes();
  test_reserved_flags_and_block_count();
  test_as_loop_and_private_asn();
  test_prefix_validation();
  test_tbs_golden_layout();
  test_malformed_frame();

  std::cout << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
