#include "test_framework.hpp"

#include "nvme_dhchap/nvme_dhchap.hpp"

#include <array>

using namespace nvme_dhchap;

namespace {

const NqnPair kNqns{"nqn.2014-08.org.nvmexpress:uuid:11111111-1111-1111-1111-111111111111",
                    "nqn.2026-12.example:storage-controller-0"};

Bytes pattern_bytes(std::size_t n, std::uint8_t start) {
  Bytes out(n);
  for (std::size_t i = 0; i < n; ++i) out[i] = static_cast<std::uint8_t>(start + i);
  return out;
}

Policy default_policy() { return Policy{}; }

} // namespace

TEST_CASE("negotiate wire layout matches NVMe descriptor offsets") {
  const std::uint16_t tid = 0x1234;
  Bytes wire = build_negotiate(
      tid, 0x00,
      {HashId::Sha256, HashId::Sha384, HashId::Sha512},
      {DhGroupId::Null, DhGroupId::Ffdhe2048, DhGroupId::Ffdhe3072,
       DhGroupId::Ffdhe4096, DhGroupId::Ffdhe6144, DhGroupId::Ffdhe8192});

  CHECK_EQ(wire.size(), 8u + 64u);
  CHECK_EQ(wire[0], 0x01); // auth_type == DH-HMAC-CHAP
  CHECK_EQ(wire[1], 0x00); // AUTH_Negotiate
  CHECK_EQ(wire[2], 0x00);
  CHECK_EQ(wire[3], 0x00);
  CHECK_EQ(wire[4], 0x34); // t_id little endian
  CHECK_EQ(wire[5], 0x12);
  CHECK_EQ(wire[6], 0x00); // sc_c
  CHECK_EQ(wire[7], 0x01); // napd

  // Descriptor at offset 8.
  CHECK_EQ(wire[8], 0x01);  // authid = DH-HMAC-CHAP protocol
  CHECK_EQ(wire[9], 0x00);  // descriptor reserved
  CHECK_EQ(wire[10], 0x03); // halen
  CHECK_EQ(wire[11], 0x06); // dhlen
  CHECK_EQ(wire[12], 0x01); // SHA-256
  CHECK_EQ(wire[13], 0x02); // SHA-384
  CHECK_EQ(wire[14], 0x03); // SHA-512
  // DH list lives in the second 30-byte array at descriptor offset 34
  // (absolute 8 + 34 = 42).
  CHECK_EQ(wire[42], 0x00); // NULL
  CHECK_EQ(wire[43], 0x01); // ffdhe2048
  CHECK_EQ(wire[44], 0x02); // ffdhe3072
  CHECK_EQ(wire[45], 0x03); // ffdhe4096
  CHECK_EQ(wire[46], 0x04); // ffdhe6144
  CHECK_EQ(wire[47], 0x05); // ffdhe8192
  // Unused tail of the fixed lists is zero.
  CHECK_EQ(wire[15], 0x00);
  CHECK_EQ(wire[48], 0x00);

  auto parsed = parse_negotiate(wire);
  CHECK(parsed.ok());
  const NegotiateMessage& n = parsed.value();
  CHECK_EQ(n.t_id, tid);
  CHECK_EQ(n.sc_c, 0x00);
  CHECK_EQ(n.napd, 1);
  CHECK_EQ(n.descriptors.size(), 1u);
  CHECK_EQ(n.descriptors[0].hash_ids.size(), 3u);
  CHECK_EQ(n.descriptors[0].dh_groups.size(), 6u);
  CHECK_EQ(n.descriptors[0].dh_groups[0], DhGroupId::Null);
  CHECK_EQ(n.descriptors[0].dh_groups[5], DhGroupId::Ffdhe8192);

  // Round-trip through the struct builder.
  CHECK_EQ(build_negotiate(n), wire);
}

TEST_CASE("negotiate parser rejects malformed and downgrade-shaped lists") {
  Bytes valid = build_negotiate(
      0x0001, 0x00, {HashId::Sha256, HashId::Sha384, HashId::Sha512},
      {DhGroupId::Null, DhGroupId::Ffdhe2048});

  auto expect_error = [&](Bytes mutated, Error expected) {
    auto result = parse_negotiate(mutated);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error(), expected);
  };

  Bytes bad_auth_type = valid;
  bad_auth_type[0] = 0x02;
  expect_error(bad_auth_type, Error::BadAuthType);

  Bytes reserved = valid;
  reserved[2] = 0x01;
  expect_error(reserved, Error::ReservedBitsNonZero);

  Bytes truncated = valid;
  truncated.resize(valid.size() - 1);
  expect_error(truncated, Error::TruncatedMessage);

  Bytes too_short_header = Bytes{0x01, 0x00, 0x00};
  expect_error(too_short_header, Error::TruncatedMessage);

  Bytes no_descriptor = valid;
  no_descriptor[7] = 0;
  expect_error(no_descriptor, Error::MissingDescriptor);

  Bytes bad_protocol = valid;
  bad_protocol[8] = 0x02;
  expect_error(bad_protocol, Error::UnknownProtocolId);

  Bytes desc_reserved = valid;
  desc_reserved[9] = 0x01;
  expect_error(desc_reserved, Error::ReservedBitsNonZero);

  Bytes halen_zero = valid;
  halen_zero[10] = 0;
  expect_error(halen_zero, Error::EmptyIdList);

  Bytes dhlen_zero = valid;
  dhlen_zero[11] = 0;
  expect_error(dhlen_zero, Error::EmptyIdList);

  Bytes halen_too_big = valid;
  halen_too_big[10] = 31;
  expect_error(halen_too_big, Error::BadDescriptorLength);

  Bytes unknown_hash = valid;
  unknown_hash[12] = 0x09;
  expect_error(unknown_hash, Error::UnknownHashId);

  Bytes duplicate_hash = valid;
  duplicate_hash[13] = 0x01; // list becomes [1,1,3]
  expect_error(duplicate_hash, Error::DuplicateHashId);

  Bytes unknown_dh = valid;
  unknown_dh[42] = 0x09;
  expect_error(unknown_dh, Error::UnknownDhGroupId);

  Bytes duplicate_dh = valid;
  duplicate_dh[43] = 0x00; // list becomes [0,0,1]
  expect_error(duplicate_dh, Error::DuplicateDhGroupId);

  // Feeding a different message class to the Negotiate parser.
  ChallengeMessage challenge;
  challenge.t_id = 1;
  challenge.hl = 32;
  challenge.hash_id = HashId::Sha256;
  challenge.dh_group_id = DhGroupId::Ffdhe2048;
  challenge.c1 = pattern_bytes(32, 1);
  Bytes challenge_wire = build_challenge(challenge);
  expect_error(challenge_wire, Error::UnknownMessageType);

  // Unknown top-level message id.
  Bytes unknown_msg = valid;
  unknown_msg[1] = 0x0a;
  expect_error(unknown_msg, Error::UnknownMessageType);
}

TEST_CASE("challenge reply success failure wire layouts round-trip") {
  ChallengeMessage challenge;
  challenge.t_id = 0xBEEF;
  challenge.hl = 32;
  challenge.hash_id = HashId::Sha256;
  challenge.dh_group_id = DhGroupId::Ffdhe2048;
  challenge.dhvlen = 4;
  challenge.seqnum = 0x01020304;
  challenge.c1 = pattern_bytes(32, 0x01);
  challenge.dhv_c = {0xAA, 0xBB, 0xCC, 0xDD};
  Bytes ch_wire = build_challenge(challenge);
  CHECK_EQ(ch_wire.size(), 16u + 32u + 4u);
  CHECK_EQ(ch_wire[1], 0x01);
  CHECK_EQ(ch_wire[4], 0xEF);
  CHECK_EQ(ch_wire[5], 0xBE);
  CHECK_EQ(ch_wire[6], 32);
  CHECK_EQ(ch_wire[8], 0x01); // SHA-256
  CHECK_EQ(ch_wire[9], 0x01); // ffdhe2048
  CHECK_EQ(ch_wire[10], 0x04);
  CHECK_EQ(ch_wire[11], 0x00);
  CHECK_EQ(ch_wire[12], 0x04);
  CHECK_EQ(ch_wire[13], 0x03);
  CHECK_EQ(ch_wire[14], 0x02);
  CHECK_EQ(ch_wire[15], 0x01);
  CHECK_EQ(ch_wire[16], 0x01); // C1 first byte
  CHECK_EQ(ch_wire[48], 0xAA); // DH public first byte
  auto ch_parsed = parse_challenge(ch_wire);
  CHECK(ch_parsed.ok());
  CHECK_EQ(ch_parsed.value().c1, challenge.c1);
  CHECK_EQ(ch_parsed.value().dhv_c, challenge.dhv_c);
  CHECK_EQ(ch_parsed.value().seqnum, 0x01020304u);

  ReplyMessage reply;
  reply.t_id = 0xCAFE;
  reply.hl = 32;
  reply.cvalid = 1;
  reply.dhvlen = 4;
  reply.seqnum = 0x11223344;
  reply.r = pattern_bytes(32, 0x10);
  reply.dhv_h = {0x11, 0x22, 0x33, 0x44};
  reply.c2 = pattern_bytes(32, 0x40);
  Bytes rp_wire = build_reply(reply);
  CHECK_EQ(rp_wire.size(), 16u + 32u + 4u + 32u);
  CHECK_EQ(rp_wire[1], 0x02);
  CHECK_EQ(rp_wire[8], 0x01); // cvalid
  CHECK_EQ(rp_wire[12], 0x44); // seqnum LE
  CHECK_EQ(rp_wire[16], 0x10); // R first byte
  CHECK_EQ(rp_wire[48], 0x11); // host DH public
  CHECK_EQ(rp_wire[52], 0x40); // C2 first byte
  auto rp_parsed = parse_reply(rp_wire);
  CHECK(rp_parsed.ok());
  CHECK_EQ(rp_parsed.value().r, reply.r);
  CHECK_EQ(rp_parsed.value().dhv_h, reply.dhv_h);
  CHECK_EQ(rp_parsed.value().c2, reply.c2);
  CHECK_EQ(rp_parsed.value().cvalid, 1);

  // Unidirectional reply: cvalid=0 and no C2 tail.
  ReplyMessage uni = reply;
  uni.cvalid = 0;
  uni.c2.clear();
  Bytes uni_wire = build_reply(uni);
  auto uni_parsed = parse_reply(uni_wire);
  CHECK(uni_parsed.ok());
  CHECK_EQ(uni_parsed.value().c2.empty(), true);
  CHECK_EQ(uni_wire.size(), 16u + 32u + 4u);

  Success1Message s1;
  s1.t_id = 0x0707;
  s1.hl = 48;
  s1.rvalid = 1;
  s1.r2 = pattern_bytes(48, 0x50);
  Bytes s1_wire = build_success1(s1);
  CHECK_EQ(s1_wire.size(), 16u + 48u);
  CHECK_EQ(s1_wire[1], 0x03);
  CHECK_EQ(s1_wire[8], 1);
  CHECK_EQ(s1_wire[16], 0x50);
  auto s1_parsed = parse_success1(s1_wire);
  CHECK(s1_parsed.ok());
  CHECK_EQ(s1_parsed.value().r2, s1.r2);

  Success1Message no_r2;
  no_r2.t_id = 0x0707;
  no_r2.hl = 32;
  no_r2.rvalid = 0;
  auto no_r2_parsed = parse_success1(build_success1(no_r2));
  CHECK(no_r2_parsed.ok());
  CHECK_EQ(no_r2_parsed.value().r2.empty(), true);

  Bytes s2_wire = build_success2(0x1234);
  CHECK_EQ(s2_wire.size(), 8u);
  CHECK_EQ(s2_wire[1], 0x04);
  CHECK_EQ(s2_wire[4], 0x34);
  CHECK_EQ(s2_wire[5], 0x12);
  auto s2_parsed = parse_success2(s2_wire);
  CHECK(s2_parsed.ok());
  CHECK_EQ(s2_parsed.value().t_id, 0x1234);

  Bytes f1 = build_failure(MsgType::Failure1, 0x5678,
                           FailureReason::DhGroupUnusable, 0x09);
  CHECK_EQ(f1.size(), 16u);
  CHECK_EQ(f1[1], 0x05);
  CHECK_EQ(f1[4], 0x78);
  CHECK_EQ(f1[5], 0x56);
  CHECK_EQ(f1[6], static_cast<std::uint8_t>(FailureReason::DhGroupUnusable));
  CHECK_EQ(f1[7], 0x09);
  auto f1_parsed = parse_failure(f1);
  CHECK(f1_parsed.ok());
  CHECK_EQ(f1_parsed.value().kind, MsgType::Failure1);
  CHECK_EQ(f1_parsed.value().reason,
           static_cast<std::uint8_t>(FailureReason::DhGroupUnusable));

  Bytes f2 = build_failure(MsgType::Failure2, 0x5678,
                           FailureReason::IncorrectPayload);
  auto f2_parsed = parse_failure(f2);
  CHECK(f2_parsed.ok());
  CHECK_EQ(f2_parsed.value().kind, MsgType::Failure2);
}

TEST_CASE("truncated payloads are rejected for every message class") {
  ChallengeMessage challenge;
  challenge.t_id = 1;
  challenge.hl = 32;
  challenge.hash_id = HashId::Sha256;
  challenge.dh_group_id = DhGroupId::Ffdhe2048;
  challenge.dhvlen = 8;
  challenge.c1 = pattern_bytes(32, 1);
  challenge.dhv_c = pattern_bytes(8, 2);
  Bytes ch = build_challenge(challenge);
  for (std::size_t cut = 0; cut < ch.size(); cut += 7) {
    Bytes t(ch.begin(), ch.begin() + static_cast<std::ptrdiff_t>(cut));
    auto r = parse_challenge(t);
    if (cut >= 16 + 32 + 8) {
      CHECK(r.ok());
    } else {
      CHECK_FALSE(r.ok());
      CHECK_EQ(r.error(), Error::TruncatedMessage);
    }
  }

  ReplyMessage reply;
  reply.t_id = 1;
  reply.hl = 32;
  reply.cvalid = 1;
  reply.dhvlen = 8;
  reply.r = pattern_bytes(32, 1);
  reply.dhv_h = pattern_bytes(8, 2);
  reply.c2 = pattern_bytes(32, 3);
  Bytes rp = build_reply(reply);
  auto short_reply = Bytes(rp.begin(), rp.begin() + 20);
  CHECK_EQ(parse_reply(short_reply).error(), Error::TruncatedMessage);
}

TEST_CASE("algorithm helpers and NQN validation") {
  CHECK_EQ(hash_length(HashId::Sha256), 32u);
  CHECK_EQ(hash_length(HashId::Sha384), 48u);
  CHECK_EQ(hash_length(HashId::Sha512), 64u);
  CHECK_EQ(std::string(hash_name(HashId::Sha256)), "SHA-256");
  CHECK_EQ(std::string(dh_group_name(DhGroupId::Null)), "NULL");
  CHECK_EQ(std::string(dh_group_name(DhGroupId::Ffdhe8192)), "ffdhe8192");
  CHECK_EQ(dh_group_prime_bytes(DhGroupId::Ffdhe2048), 256u);
  CHECK_EQ(dh_group_prime_bytes(DhGroupId::Ffdhe8192), 1024u);
  CHECK_TRUE(valid_nqn(kNqns.host));
  CHECK_TRUE(valid_nqn(kNqns.controller));
  CHECK_FALSE(valid_nqn(""));
  CHECK_FALSE(valid_nqn(std::string(300, 'a')));
  CHECK_FALSE(valid_nqn(std::string("nqn.bad\0nqn", 11)));

  HashId hid;
  DhGroupId gid;
  CHECK_TRUE(hash_id_from_value(1, hid));
  CHECK_EQ(hid, HashId::Sha256);
  CHECK_FALSE(hash_id_from_value(4, hid));
  CHECK_TRUE(dh_group_id_from_value(5, gid));
  CHECK_EQ(gid, DhGroupId::Ffdhe8192);
  CHECK_FALSE(dh_group_id_from_value(6, gid));

  Bytes raw = {0x00, 0x01, 0xab, 0xcd, 0xff};
  CHECK_EQ(to_hex(raw), std::string("0001abcdff"));
  CHECK_EQ(from_hex("0001abcdff"), raw);
  CHECK_EQ(from_hex("0xDEADBEEF"), Bytes({0xde, 0xad, 0xbe, 0xef}));
}

TEST_CASE("policy selection enforces downgrade and strength") {
  // Default secure policy rejects an offer containing only NULL DH.
  Bytes null_only = build_negotiate(0x100, 0, {HashId::Sha256},
                                    {DhGroupId::Null});
  auto null_negotiate = parse_negotiate(null_only).value();
  auto selection = select_algorithms(null_negotiate, default_policy());
  CHECK_FALSE(selection.ok());
  CHECK_EQ(selection.error(), Error::NullDhForbidden);

  // Explicitly allowing NULL accepts it.
  Policy allow_null = default_policy();
  allow_null.allow_null_dh = true;
  auto null_sel = select_algorithms(null_negotiate, allow_null);
  CHECK(null_sel.ok());
  CHECK_EQ(null_sel.value().dh_group, DhGroupId::Null);
  CHECK_EQ(null_sel.value().hash, HashId::Sha256);

  // Weak-hash policy floor rejects SHA-256-only offers.
  Bytes sha256_only = build_negotiate(0x101, 0, {HashId::Sha256},
                                      {DhGroupId::Ffdhe2048});
  auto sha_n = parse_negotiate(sha256_only).value();
  Policy strong_hash = default_policy();
  strong_hash.min_hash = HashId::Sha384;
  auto hash_sel = select_algorithms(sha_n, strong_hash);
  CHECK_FALSE(hash_sel.ok());
  CHECK_EQ(hash_sel.error(), Error::UnsupportedHash);

  // Full offer under default policy selects the strongest pair.
  Bytes full = build_negotiate(
      0x102, 0, {HashId::Sha256, HashId::Sha384, HashId::Sha512},
      {DhGroupId::Null, DhGroupId::Ffdhe2048, DhGroupId::Ffdhe3072,
       DhGroupId::Ffdhe4096, DhGroupId::Ffdhe6144, DhGroupId::Ffdhe8192});
  auto full_n = parse_negotiate(full).value();
  auto full_sel = select_algorithms(full_n, default_policy());
  CHECK(full_sel.ok());
  CHECK_EQ(full_sel.value().hash, HashId::Sha512);
  CHECK_EQ(full_sel.value().dh_group, DhGroupId::Ffdhe8192);

  // Restricted gateway allowlist pins SHA-256 + ffdhe2048 even when the
  // peer proposes stronger algorithms.
  Policy pinned;
  pinned.allowed_hashes = {HashId::Sha256};
  pinned.allowed_dh_groups = {DhGroupId::Ffdhe2048};
  auto pinned_sel = select_algorithms(full_n, pinned);
  CHECK(pinned_sel.ok());
  CHECK_EQ(pinned_sel.value().hash, HashId::Sha256);
  CHECK_EQ(pinned_sel.value().dh_group, DhGroupId::Ffdhe2048);

  // Peer proposes only groups the gateway does not allow (and no NULL).
  Bytes weird = build_negotiate(0x103, 0, {HashId::Sha256},
                                {DhGroupId::Ffdhe8192});
  auto weird_n = parse_negotiate(weird).value();
  Policy no_groups = default_policy();
  no_groups.allowed_dh_groups = {DhGroupId::Ffdhe2048};
  auto weird_sel = select_algorithms(weird_n, no_groups);
  CHECK_FALSE(weird_sel.ok());
  CHECK_EQ(weird_sel.error(), Error::UnsupportedDhGroup);
}
