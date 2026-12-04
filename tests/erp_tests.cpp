// Unit tests for the erp6696 RFC 6696 EAP-ERP server engine.
//
// Minimal self-contained test harness (no third-party test framework).
// Build: ctest / erp_tests; exit code is non-zero if any check fails.

#include "erp6696/erp6696.hpp"

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

using namespace erp6696;

namespace {

int g_checks = 0;
int g_failures = 0;
int g_tests_run = 0;
int g_tests_failed = 0;

#define ERP_CHECK(cond)                                                     \
  do {                                                                      \
    ++g_checks;                                                             \
    if (!(cond)) {                                                          \
      ++g_failures;                                                        \
      std::printf("    CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                       \
  } while (0)

#define ERP_CHECK_EQ(actual, expected)                                      \
  do {                                                                      \
    auto erp_actual_ = (actual);                                            \
    auto erp_expected_ = (expected);                                        \
    ++g_checks;                                                             \
    if (!(erp_actual_ == erp_expected_)) {                                  \
      ++g_failures;                                                        \
      std::printf("    CHECK_EQ FAILED %s:%d: %s != %s\n", __FILE__,       \
                  __LINE__, #actual, #expected);                           \
    }                                                                       \
  } while (0)

void run_test(const char *name, void (*fn)()) {
  ++g_tests_run;
  const int failures_before = g_failures;
  std::printf("[ RUN  ] %s\n", name);
  try {
    fn();
  } catch (const std::exception &ex) {
    ++g_failures;
    std::printf("    UNCAUGHT EXCEPTION: %s\n", ex.what());
  } catch (...) {
    ++g_failures;
    std::printf("    UNCAUGHT NON-STD EXCEPTION\n");
  }
  if (g_failures == failures_before) {
    std::printf("[ PASS ] %s\n", name);
  } else {
    ++g_tests_failed;
    std::printf("[ FAIL ] %s\n", name);
  }
}

Bytes bytes_of(std::initializer_list<unsigned int> values) {
  Bytes out;
  out.reserve(values.size());
  for (unsigned int v : values) {
    out.push_back(static_cast<std::uint8_t>(v));
  }
  return out;
}

Bytes fixed_key(std::uint8_t seed) {
  Bytes key(kKeyLength);
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(seed + static_cast<std::uint8_t>(i));
  }
  return key;
}

void put_u16_be(Bytes &b, std::size_t offset, std::uint16_t value) {
  b[offset] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
  b[offset + 1] = static_cast<std::uint8_t>(value & 0xffU);
}

// Build a signed Code 5 Initiate for the given NAI/SEQ/flags using rIK.
Bytes build_initiate(const std::string &nai, std::uint16_t seq,
                     std::uint8_t flags, const Bytes &rik,
                     Cryptosuite suite = Cryptosuite::HmacSha256_128,
                     std::uint8_t identifier = 0x10) {
  PacketBuilder builder(kCodeInitiateReauth, identifier, flags, seq);
  builder.add_key_name_nai(nai);
  return builder.build(rik, suite);
}

void register_peer(ErpServer &server, const std::string &key_name,
                   const std::string &realm, const Bytes &emsk) {
  server.register_peer(PeerCredential{key_name, realm, emsk});
}

// --- Independent golden vectors produced with Node.js crypto (RFC 5295 PRF+)
// and the wire layout defined in RFC 6696.  They anchor the C++ crypto and
// parser against an independent HMAC-SHA256 implementation.
constexpr const char *kGoldenEmsk =
    "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
constexpr const char *kGoldenDsrk =
    "ae424512c739d10ea96434e87f50cf461973f56d6a51ecb4f614c00123e750be";
constexpr const char *kGoldenRrk =
    "7ea4b81b310ad4f3070b828f11632de790b6ef0bf670c27985f4a1f8e6a9dca5";
constexpr const char *kGoldenRik128 =
    "970feebffac6a1eda3c834724f3fe88f327d01df647545d78a387047d62aadf7";
constexpr const char *kGoldenRmsk =
    "9b1dd33175308d5f187a5af2fc7c71b1ad9717550c98e3cad02654f4398c3151";
constexpr const char *kGoldenRik64 =
    "dbefd912f52607fea97c3ce94d009ea3b32143c48dbd803782e5728095799f8f";

// 50-byte valid Initiate: Code=5 Id=0x42 Len=50 Flags=0 SEQ=1,
// keyName-NAI TLV "erp-key-0001@example.com", Cryptosuite=2, tag(16).
constexpr const char *kGoldenPkt128 =
    "0542003200000101186572702d6b65792d30303031406578616d706c652e636f6d"
    "02cd62b55d8c602dbfeda9e43c3ab9f44b";

// 42-byte downgrade-framed Initiate using Cryptosuite=1 (HMAC-SHA256-64,
// 8-byte tag) signed with the cs=1-derived rIK.
constexpr const char *kGoldenPkt64 =
    "0542002a00000101186572702d6b65792d30303031406578616d706c652e636f6d"
    "01ff4438710e7cb4d1";

constexpr const char *kGoldenNai = "erp-key-0001@example.com";

// ---------------------------------------------------------------------------
// Crypto known-answer tests
// ---------------------------------------------------------------------------

void test_sha256_known_vectors() {
  ERP_CHECK_EQ(to_hex(sha256(Bytes{})),
               std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  const std::string abc = "abc";
  ERP_CHECK_EQ(to_hex(sha256(reinterpret_cast<const uint8_t *>(abc.data()), abc.size())),
               std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const std::string fox = "The quick brown fox jumps over the lazy dog";
  ERP_CHECK_EQ(to_hex(sha256(reinterpret_cast<const uint8_t *>(fox.data()), fox.size())),
               std::string("d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592"));
  // Multi-block padding path (56+ bytes).
  const std::string long_input(200, 'x');
  ERP_CHECK_EQ(to_hex(sha256(reinterpret_cast<const uint8_t *>(long_input.data()),
                            long_input.size())),
               std::string("aa20c23e3201834050679e1d88941b9a6fed0557c9a705cb2c315e2e63fd486d"));

  // Lengths that exercise the one-block and two-block SHA-256 padding paths
  // (length mod 64 in 55..63 forces an extra padding block).  Vectors from an
  // independent SHA-256 implementation over sequential byte input.
  struct PaddingVector {
    std::size_t length;
    const char *digest;
  };
  const PaddingVector padding_vectors[] = {
      {55, "463eb28e72f82e0a96c0a4cc53690c571281131f672aa229e0d45ae59b598b59"},
      {56, "da2ae4d6b36748f2a318f23e7ab1dfdf45acdc9d049bd80e59de82a60895f562"},
      {57, "2fe741af801cc238602ac0ec6a7b0c3a8a87c7fc7d7f02a3fe03d1c12eac4d8f"},
      {63, "29af2686fd53374a36b0846694cc342177e428d1647515f078784d69cdb9e488"},
      {64, "fdeab9acf3710362bd2658cdc9a29e8f9c757fcf9811603a8c447cd1d9151108"},
      {119, "da18797ed7c3a777f0847f429724a2d8cd5138e6ed2895c3fa1a6d39d18f7ec6"},
      {120, "f52b23db1fbb6ded89ef42a23ce0c8922c45f25c50b568a93bf1c075420bbb7c"},
      {128, "471fb943aa23c511f6f72f8d1652d9c880cfa392ad80503120547703e56a2be5"},
      {255, "3f8591112c6bbe5c963965954e293108b7208ed2af893e500d859368c654eabe"},
  };
  for (const PaddingVector &vector : padding_vectors) {
    Bytes input(vector.length);
    for (std::size_t i = 0; i < input.size(); ++i) {
      input[i] = static_cast<std::uint8_t>(i & 0xffU);
    }
    ERP_CHECK_EQ(to_hex(sha256(input)), std::string(vector.digest));
  }
}

void test_hmac_sha256_rfc4231() {
  // RFC 4231 case 1.
  const Bytes key1(20, 0x0b);
  const std::string data1 = "Hi There";
  ERP_CHECK_EQ(to_hex(hmac_sha256(key1,
              Bytes(data1.data(), data1.data() + data1.size()))),
               std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
  // RFC 4231 case 2.
  const Bytes key2 = bytes_of({0x4a, 0x65, 0x66, 0x65}); // "Jefe"
  const std::string data2 = "what do ya want for nothing?";
  ERP_CHECK_EQ(to_hex(hmac_sha256(key2,
              Bytes(data2.data(), data2.data() + data2.size()))),
               std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
  // RFC 4231 case 3 (key 0xaa * 20, data 0xdd * 50).
  const Bytes key3(20, 0xaa);
  const Bytes data3(50, 0xdd);
  ERP_CHECK_EQ(to_hex(hmac_sha256(key3, data3)),
               std::string("773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));
  // Key longer than the hash block is hashed first.
  const Bytes long_key(100, 0x01);
  const Bytes msg(10, 0x02);
  ERP_CHECK(hmac_sha256(long_key, msg).size() == 32);
}

void test_kdf_golden_chain_and_domain_separation() {
  const Bytes emsk = from_hex(kGoldenEmsk);
  ERP_CHECK(emsk.size() == kKeyLength);

  ERP_CHECK_EQ(to_hex(derive_dsrk(emsk, "example.com")), std::string(kGoldenDsrk));
  const Bytes dsrk = derive_dsrk(emsk, "example.com");
  ERP_CHECK_EQ(to_hex(derive_rrk(dsrk)), std::string(kGoldenRrk));
  const Bytes rrk = derive_rrk(dsrk);
  ERP_CHECK_EQ(to_hex(derive_rik(rrk, Cryptosuite::HmacSha256_128)),
               std::string(kGoldenRik128));
  ERP_CHECK_EQ(to_hex(derive_rmsk(rrk, 1)), std::string(kGoldenRmsk));
  ERP_CHECK_EQ(to_hex(derive_rik(rrk, Cryptosuite::HmacSha256_64)),
               std::string(kGoldenRik64));

  // The full hierarchy helper agrees with the granular steps.
  const KeyHierarchy keys =
      derive_key_hierarchy(emsk, "example.com", 1, Cryptosuite::HmacSha256_128);
  ERP_CHECK_EQ(to_hex(keys.rmsk), std::string(kGoldenRmsk));

  // Determinism.
  ERP_CHECK_EQ(to_hex(derive_rrk(dsrk)), to_hex(derive_rrk(dsrk)));

  // Domain separation: a different realm yields a different DSRK and therefore
  // a completely different rRK/rIK/rMSK chain (cross-domain key isolation).
  const Bytes other_dsrk = derive_dsrk(emsk, "other.example");
  ERP_CHECK(other_dsrk != dsrk);
  ERP_CHECK(derive_rrk(other_dsrk) != rrk);

  // SEQ binding: different SEQ yields different rMSK only.
  ERP_CHECK(derive_rmsk(rrk, 1) != derive_rmsk(rrk, 2));
  ERP_CHECK_EQ(derive_rik(rrk, Cryptosuite::HmacSha256_128),
               derive_rik(rrk, Cryptosuite::HmacSha256_128));
}

// ---------------------------------------------------------------------------
// Wire parsing / builder golden conformance
// ---------------------------------------------------------------------------

void test_golden_packet_roundtrip_and_bytes() {
  const Bytes emsk = from_hex(kGoldenEmsk);
  const KeyHierarchy keys =
      derive_key_hierarchy(emsk, "example.com", 1, Cryptosuite::HmacSha256_128);

  // Our builder must reproduce the independently generated golden packet
  // byte-for-byte (wire layout + length + HMAC truncation).
  PacketBuilder builder(kCodeInitiateReauth, 0x42, 0x00, 1);
  builder.add_key_name_nai(kGoldenNai);
  const Bytes built = builder.build(keys.rik, Cryptosuite::HmacSha256_128);
  ERP_CHECK_EQ(to_hex(built), std::string(kGoldenPkt128));

  // The golden packet parses into the expected fields and its tag verifies.
  const Bytes golden = from_hex(kGoldenPkt128);
  const ParseResult parsed = parse_packet(golden);
  ERP_CHECK(parsed.ok);
  if (!parsed.ok) {
    std::printf("    parse error: %s (%s)\n", error_string(parsed.error),
                parsed.detail.c_str());
    return;
  }
  const Packet &p = parsed.packet;
  ERP_CHECK_EQ(int(p.code), int(kCodeInitiateReauth));
  ERP_CHECK_EQ(int(p.identifier), 0x42);
  ERP_CHECK_EQ(int(p.flags), 0);
  ERP_CHECK_EQ(int(p.length), 50);
  ERP_CHECK_EQ(int(p.seq), 1);
  ERP_CHECK_EQ(int(p.cryptosuite), 2);
  ERP_CHECK_EQ(p.tlvs.size(), 1U);
  ERP_CHECK_EQ(int(p.tlvs[0].type), 1);
  ERP_CHECK_EQ(p.key_name_nai().value_or(""), std::string(kGoldenNai));
  ERP_CHECK_EQ(p.authentication_tag.size(), 16U);
  ERP_CHECK(verify_authentication_tag(p, keys.rik));
  ERP_CHECK(!verify_authentication_tag(p, fixed_key(0x00)));

  // The cs=1 golden frame is also structurally parseable with its 8-byte tag.
  const Bytes golden64 = from_hex(kGoldenPkt64);
  const ParseResult parsed64 = parse_packet(golden64);
  ERP_CHECK(parsed64.ok);
  ERP_CHECK_EQ(int(parsed64.packet.cryptosuite), 1);
  ERP_CHECK_EQ(parsed64.packet.authentication_tag.size(), 8U);
  const Bytes rik64 = derive_rik(keys.rrk, Cryptosuite::HmacSha256_64);
  ERP_CHECK(verify_authentication_tag(parsed64.packet, rik64));
}

void test_structural_header_errors() {
  ERP_CHECK(!parse_packet(Bytes{5, 1}).ok); // too short

  const Bytes bad_code = bytes_of({4, 0x42, 0x00, 0x18, 0x00, 0x00, 0x01});
  ParseResult bc = parse_packet(bad_code);
  ERP_CHECK(!bc.ok);
  ERP_CHECK_EQ(int(bc.error), int(ErpError::BadCode));

  // Declared Length far beyond the supplied buffer.
  Bytes too_long = from_hex(kGoldenPkt128);
  too_long[2] = 0xff;
  too_long[3] = 0xff;
  ParseResult tl = parse_packet(too_long);
  ERP_CHECK(!tl.ok);
  ERP_CHECK_EQ(int(tl.error), int(ErpError::TruncatedPacket));

  // Declared Length below the fixed header.
  const Bytes tiny_len = bytes_of({5, 1, 0x00, 0x03, 0x00, 0x00, 0x01});
  ParseResult tiny = parse_packet(tiny_len);
  ERP_CHECK(!tiny.ok);
  ERP_CHECK_EQ(int(tiny.error), int(ErpError::TruncatedPacket));
}

void test_tlv_length_out_of_bounds() {
  // TLV declares 255 value octets but the TLV region only holds a handful.
  Bytes overrun;
  overrun = bytes_of({5, 7, 0x00, 0x00, 0x00, 0x00, 0x01, 1, 255});
  for (int i = 0; i < 10; ++i) overrun.push_back(0x41);
  overrun.push_back(2); // Cryptosuite at canonical position
  for (int i = 0; i < 16; ++i) overrun.push_back(0x00); // tag
  put_u16_be(overrun, 2, static_cast<std::uint16_t>(overrun.size()));
  ParseResult r1 = parse_packet(overrun);
  ERP_CHECK(!r1.ok);
  ERP_CHECK_EQ(int(r1.error), int(ErpError::TlvLengthOutOfBounds));

  // TLV declares 20 value octets with only 5 present before the trailer.
  Bytes truncated = bytes_of({5, 7, 0x00, 0x00, 0x00, 0x00, 0x01, 1, 20});
  for (int i = 0; i < 5; ++i) truncated.push_back(0x42);
  truncated.push_back(2);
  for (int i = 0; i < 16; ++i) truncated.push_back(0x00);
  put_u16_be(truncated, 2, static_cast<std::uint16_t>(truncated.size()));
  ParseResult r2 = parse_packet(truncated);
  ERP_CHECK(!r2.ok);
  ERP_CHECK_EQ(int(r2.error), int(ErpError::TlvLengthOutOfBounds));

  // A stray byte inside the TLV region makes the sequence non-canonical.
  Bytes stray;
  stray = bytes_of({5, 7, 0x00, 0x00, 0x00, 0x00, 0x01, 1, 3, 'a', 'b', 'c',
                   0x99});
  stray.push_back(2);
  for (int i = 0; i < 16; ++i) stray.push_back(0x00);
  put_u16_be(stray, 2, static_cast<std::uint16_t>(stray.size()));
  ParseResult r3 = parse_packet(stray);
  ERP_CHECK(!r3.ok);
  ERP_CHECK_EQ(int(r3.error), int(ErpError::TlvLengthOutOfBounds));

  // A well-formed keyName TLV frame parses (control case).
  const Bytes good = from_hex(kGoldenPkt128);
  ERP_CHECK(parse_packet(good).ok);
}

void test_flag_combinations() {
  const Bytes emsk = from_hex(kGoldenEmsk);
  const Bytes rik = derive_rik(derive_rrk(derive_dsrk(emsk, "example.com")),
                               Cryptosuite::HmacSha256_128);

  // Code 5 with the R/0x80 position set is illegal (R is the Code 6 Result
  // flag; the Initiate 0x80 bit is reserved).
  Bytes r_bit = build_initiate(kGoldenNai, 1, kFlagResult, rik);
  ParseResult pr = parse_packet(r_bit);
  ERP_CHECK(!pr.ok);
  ERP_CHECK_EQ(int(pr.error), int(ErpError::IllegalFlags));

  // B|L plus a reserved low bit (0x01) is illegal.
  Bytes combo = build_initiate(kGoldenNai, 1,
                               kFlagBootstrapping | kFlagLifetime | 0x01, rik);
  ERP_CHECK_EQ(int(parse_packet(combo).error), int(ErpError::IllegalFlags));

  // The RFC 6630 E=0x10 early-auth bit is unsupported by this profile.
  Bytes e_bit = build_initiate(kGoldenNai, 1, kFlagEarlyAuth, rik);
  ERP_CHECK_EQ(int(parse_packet(e_bit).error), int(ErpError::IllegalFlags));

  // Code 6 carrying B (or any non-R bit) is illegal.
  PacketBuilder finish_builder(kCodeFinishReauth, 0x10, kFlagBootstrapping, 1);
  finish_builder.add_key_name_nai(kGoldenNai);
  const Bytes bad_finish = finish_builder.build(rik);
  ERP_CHECK_EQ(int(parse_packet(bad_finish).error), int(ErpError::IllegalFlags));

  // Legal Code 5 combinations parse: plain re-auth, L request, B bootstrap,
  // B+L bootstrap with lifetime request.
  for (std::uint8_t flags :
       {std::uint8_t(0x00), kFlagLifetime, kFlagBootstrapping,
        std::uint8_t(kFlagBootstrapping | kFlagLifetime)}) {
    Bytes pkt = build_initiate(kGoldenNai, 1, flags, rik);
    ParseResult ok = parse_packet(pkt);
    ERP_CHECK(ok.ok);
    ERP_CHECK_EQ(int(ok.packet.flags), int(flags));
  }

  // A legal success Finish (R=0) and failure Finish (R=1) both parse.
  PacketBuilder ok_finish(kCodeFinishReauth, 0x42, 0x00, 1);
  const Bytes f_ok = ok_finish.build(rik);
  ERP_CHECK(parse_packet(f_ok).ok);
  PacketBuilder fail_finish(kCodeFinishReauth, 0x42, kFlagResult, 1);
  const Bytes f_fail = fail_finish.build(rik);
  ParseResult pf = parse_packet(f_fail);
  ERP_CHECK(pf.ok);
  ERP_CHECK_EQ(int(pf.packet.flags), int(kFlagResult));
}

void test_key_name_nai_parser() {
  KeyNameNai nai;
  ERP_CHECK(parse_key_name_nai("erp-key-0001@example.com", nai));
  ERP_CHECK_EQ(nai.key_name, std::string("erp-key-0001"));
  ERP_CHECK_EQ(nai.realm, std::string("example.com"));

  ERP_CHECK(!parse_key_name_nai("no-at-sign", nai));
  ERP_CHECK(!parse_key_name_nai("@realm.com", nai));
  ERP_CHECK(!parse_key_name_nai("user@", nai));
  ERP_CHECK(!parse_key_name_nai("a@b@c", nai));
  ERP_CHECK(!parse_key_name_nai("user @realm.com", nai));
  ERP_CHECK(!parse_key_name_nai("", nai));
  ERP_CHECK(!parse_key_name_nai(std::string(256, 'a') + "@r", nai));
  // Maximum TLV value length (255) is accepted syntactically.
  ERP_CHECK(parse_key_name_nai(std::string(240, 'k') + "@" + std::string(14, 'r'), nai));
}

// ---------------------------------------------------------------------------
// Headline scenario 1: normal fast re-authentication
// ---------------------------------------------------------------------------

void test_normal_fast_reauth_golden_vector() {
  ErpServer server;
  register_peer(server, "erp-key-0001", "example.com", from_hex(kGoldenEmsk));

  const Bytes golden = from_hex(kGoldenPkt128);
  ServerProcessResult result = server.process(golden);
  ERP_CHECK(result.accepted);
  if (!result.accepted) {
    std::printf("    process failed: %s (%s)\n", error_string(result.error),
                result.detail.c_str());
    return;
  }
  ERP_CHECK_EQ(int(result.error), int(ErpError::Ok));
  ERP_CHECK_EQ(to_hex(result.keys.rmsk), std::string(kGoldenRmsk));
  ERP_CHECK_EQ(result.key_name_nai, std::string(kGoldenNai));
  ERP_CHECK_EQ(int(result.seq), 1);
  ERP_CHECK(result.finish_packet.size() >= 24U);

  // The emitted Finish/Re-auth is a well-formed Code 6 success packet whose
  // tag verifies under the response rIK (suite 2).
  const ParseResult finish = parse_packet(result.finish_packet);
  ERP_CHECK(finish.ok);
  ERP_CHECK_EQ(int(finish.packet.code), int(kCodeFinishReauth));
  ERP_CHECK_EQ(int(finish.packet.identifier), 0x42); // EAP Id echoed
  ERP_CHECK_EQ(int(finish.packet.flags), 0x00);      // R=0 success
  ERP_CHECK_EQ(int(finish.packet.seq), 1);           // SEQ echoed
  ERP_CHECK_EQ(int(finish.packet.cryptosuite), 2);
  const Bytes response_rik =
      derive_rik(result.keys.rrk, Cryptosuite::HmacSha256_128);
  ERP_CHECK(verify_authentication_tag(finish.packet, response_rik));
}

void test_normal_reauth_lifetime_and_bootstrap() {
  const std::string nai = "roam-user@ac-lab.test";
  const Bytes emsk = fixed_key(0x5a);
  ErpServer server; // default lifetimes: rRK=86400, rMSK=600
  register_peer(server, "roam-user", "ac-lab.test", emsk);

  const KeyHierarchy keys =
      derive_key_hierarchy(emsk, "ac-lab.test", 7, Cryptosuite::HmacSha256_128);

  // L flag set: the server must return rRK/rMSK lifetime TLVs.
  const Bytes request_l = build_initiate(nai, 7, kFlagLifetime, keys.rik);
  ServerProcessResult rl = server.process(request_l);
  ERP_CHECK(rl.accepted);
  if (rl.accepted) {
    ERP_CHECK_EQ(rl.rrk_lifetime_seconds, 86400U);
    ERP_CHECK_EQ(rl.rmsk_lifetime_seconds, 600U);
    const ParseResult fr = parse_packet(rl.finish_packet);
    ERP_CHECK(fr.ok);
    const Tlv *rrk_life = fr.packet.find_tlv(TlvType::RrkLifetime);
    const Tlv *rmsk_life = fr.packet.find_tlv(TlvType::RmskLifetime);
    ERP_CHECK(rrk_life != nullptr);
    ERP_CHECK(rmsk_life != nullptr);
    if (rrk_life && rmsk_life) {
      ERP_CHECK_EQ(rrk_life->value.size(), 4U);
      ERP_CHECK_EQ(rmsk_life->value.size(), 4U);
      std::uint32_t rrk_v = (std::uint32_t(rrk_life->value[0]) << 24) |
                            (std::uint32_t(rrk_life->value[1]) << 16) |
                            (std::uint32_t(rrk_life->value[2]) << 8) |
                            std::uint32_t(rrk_life->value[3]);
      std::uint32_t rmsk_v = (std::uint32_t(rmsk_life->value[0]) << 24) |
                             (std::uint32_t(rmsk_life->value[1]) << 16) |
                             (std::uint32_t(rmsk_life->value[2]) << 8) |
                             std::uint32_t(rmsk_life->value[3]);
      ERP_CHECK_EQ(rrk_v, 86400U);
      ERP_CHECK_EQ(rmsk_v, 600U);
    }
    // rMSK is the per-SEQ session key and is delivered to the authenticator.
    ERP_CHECK_EQ(rl.keys.rmsk.size(), kKeyLength);
  }

  // B+L bootstrap-style request on a freshly provisioned credential is accepted
  // and also carries lifetimes.
  ErpServer bootstrap_server;
  register_peer(bootstrap_server, "roam-user", "ac-lab.test", emsk);
  const Bytes request_bl = build_initiate(nai, 1,
                                         kFlagBootstrapping | kFlagLifetime,
                                         keys.rik);
  ServerProcessResult rb = bootstrap_server.process(request_bl);
  ERP_CHECK(rb.accepted);
  if (rb.accepted) {
    ERP_CHECK(parse_packet(rb.finish_packet).packet.find_tlv(
                  TlvType::RrkLifetime) != nullptr);
  }

  // Plain request without L yields a Finish with no lifetime TLVs.
  ErpServer plain_server;
  register_peer(plain_server, "roam-user", "ac-lab.test", emsk);
  const KeyHierarchy keys1 =
      derive_key_hierarchy(emsk, "ac-lab.test", 1, Cryptosuite::HmacSha256_128);
  const Bytes request_plain = build_initiate(nai, 1, 0x00, keys1.rik);
  ServerProcessResult rp = plain_server.process(request_plain);
  ERP_CHECK(rp.accepted);
  if (rp.accepted) {
    const ParseResult fp = parse_packet(rp.finish_packet);
    ERP_CHECK(fp.packet.find_tlv(TlvType::RrkLifetime) == nullptr);
    ERP_CHECK(fp.packet.find_tlv(TlvType::RmskLifetime) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// Headline scenario 2: SEQ replay / rollback
// ---------------------------------------------------------------------------

void test_seq_replay_and_rollback() {
  const std::string nai = "seq-user@seq.test";
  const Bytes emsk = fixed_key(0x77);
  ErpServer server;
  register_peer(server, "seq-user", "seq.test", emsk);

  const KeyHierarchy k1 =
      derive_key_hierarchy(emsk, "seq.test", 1, Cryptosuite::HmacSha256_128);
  const Bytes pkt1 = build_initiate(nai, 1, 0x00, k1.rik);
  ERP_CHECK(server.process(pkt1).accepted);

  // Exact duplicate replay of the same signed packet is blocked.
  ServerProcessResult replay = server.process(pkt1);
  ERP_CHECK(!replay.accepted);
  ERP_CHECK_EQ(int(replay.error), int(ErpError::SeqReplay));

  // A lower SEQ (0 after watermark 1), even with a valid tag, is rollback.
  const KeyHierarchy k0 =
      derive_key_hierarchy(emsk, "seq.test", 0, Cryptosuite::HmacSha256_128);
  const Bytes pkt0 = build_initiate(nai, 0, 0x00, k0.rik);
  ServerProcessResult rollback = server.process(pkt0);
  ERP_CHECK(!rollback.accepted);
  ERP_CHECK_EQ(int(rollback.error), int(ErpError::SeqRollback));

  // Strict forward progress (SEQ=2) is accepted.
  const KeyHierarchy k2 =
      derive_key_hierarchy(emsk, "seq.test", 2, Cryptosuite::HmacSha256_128);
  const Bytes pkt2 = build_initiate(nai, 2, 0x00, k2.rik);
  ERP_CHECK(server.process(pkt2).accepted);

  // Replaying SEQ=2 after acceptance is a duplicate.
  ERP_CHECK_EQ(int(server.process(pkt2).error), int(ErpError::SeqReplay));

  // Wrap-around: 65535 -> 0 is a forward move; revisiting 65535 is rollback.
  const std::string wrap_nai = "wrap-user@wrap.test";
  const Bytes wrap_emsk = fixed_key(0x33);
  ErpServer wrap_server;
  register_peer(wrap_server, "wrap-user", "wrap.test", wrap_emsk);
  const KeyHierarchy k65535 =
      derive_key_hierarchy(wrap_emsk, "wrap.test", 65535,
                           Cryptosuite::HmacSha256_128);
  const Bytes pkt_max = build_initiate(wrap_nai, 65535, 0x00, k65535.rik);
  ERP_CHECK(wrap_server.process(pkt_max).accepted);
  const KeyHierarchy k_wrap0 =
      derive_key_hierarchy(wrap_emsk, "wrap.test", 0,
                           Cryptosuite::HmacSha256_128);
  const Bytes pkt_wrap0 = build_initiate(wrap_nai, 0, 0x00, k_wrap0.rik);
  ERP_CHECK(wrap_server.process(pkt_wrap0).accepted);
  ERP_CHECK_EQ(int(wrap_server.process(pkt_max).error),
               int(ErpError::SeqRollback));
}

void test_seq_windows_are_per_peer() {
  ErpServer server;
  register_peer(server, "user-a", "domain-a.test", fixed_key(0x11));
  register_peer(server, "user-b", "domain-b.test", fixed_key(0x22));

  const Bytes emsk_a = fixed_key(0x11);
  const Bytes emsk_b = fixed_key(0x22);
  const Bytes rik_a = derive_rik(derive_rrk(derive_dsrk(emsk_a, "domain-a.test")),
                                Cryptosuite::HmacSha256_128);
  const Bytes rik_b = derive_rik(derive_rrk(derive_dsrk(emsk_b, "domain-b.test")),
                                Cryptosuite::HmacSha256_128);

  // Advance A's window to SEQ=5.
  const Bytes a5 = build_initiate("user-a@domain-a.test", 5, 0, rik_a);
  ERP_CHECK(server.process(a5).accepted);
  // B starts at SEQ=1 independently and is accepted despite A's watermark.
  const Bytes b1 = build_initiate("user-b@domain-b.test", 1, 0, rik_b);
  ERP_CHECK(server.process(b1).accepted);
  // A replay is still caught on A's window.
  ERP_CHECK_EQ(int(server.process(a5).error), int(ErpError::SeqReplay));
}

// ---------------------------------------------------------------------------
// Headline scenario 3: Cryptosuite downgrade / disabled algorithm
// ---------------------------------------------------------------------------

void test_cryptosuite_downgrade_blocked() {
  ErpServer server; // default allow-list = {HMAC-SHA256-128} only
  register_peer(server, "erp-key-0001", "example.com", from_hex(kGoldenEmsk));

  // A correctly framed HMAC-SHA256-64 (suite 1, 8-byte tag) packet is a
  // downgrade to the weak/disabled 64-bit suite and must be refused.
  const Bytes pkt64 = from_hex(kGoldenPkt64);
  ServerProcessResult downgrade = server.process(pkt64);
  ERP_CHECK(!downgrade.accepted);
  ERP_CHECK_EQ(int(downgrade.error), int(ErpError::UnsupportedCryptosuite));

  // Flipping the suite byte of a valid suite-2 packet to Reserved (0) or an
  // unknown value (5) is blocked by the policy.
  for (std::uint8_t bad_suite : {std::uint8_t(0), std::uint8_t(5)}) {
    Bytes mutated = from_hex(kGoldenPkt128);
    const ParseResult original = parse_packet(mutated);
    ERP_CHECK(original.ok);
    mutated[original.packet.tag_offset - 1] = bad_suite;
    ServerProcessResult r = server.process(mutated);
    ERP_CHECK(!r.accepted);
    ERP_CHECK_EQ(int(r.error), int(ErpError::UnsupportedCryptosuite));
  }

  // A validly signed HMAC-SHA256-256 (suite 3) packet is outside the strict
  // default profile and is rejected as well (no algorithm negotiation hole).
  const Bytes emsk = fixed_key(0x44);
  ErpServer other;
  register_peer(other, "strong-user", "strong.test", emsk);
  const Bytes rrk = derive_rrk(derive_dsrk(emsk, "strong.test"));
  const Bytes rik256 = derive_rik(rrk, Cryptosuite::HmacSha256_256);
  PacketBuilder builder(kCodeInitiateReauth, 9, 0, 3);
  builder.add_key_name_nai("strong-user@strong.test");
  const Bytes pkt256 = builder.build(rik256, Cryptosuite::HmacSha256_256);
  ServerProcessResult r256 = other.process(pkt256);
  ERP_CHECK(!r256.accepted);
  ERP_CHECK_EQ(int(r256.error), int(ErpError::UnsupportedCryptosuite));
}

void test_cryptosuite_policy_can_enable_other_suites() {
  ServerConfig config;
  config.enabled_cryptosuites = {1, 2, 3};
  ErpServer server(config);
  register_peer(server, "erp-key-0001", "example.com", from_hex(kGoldenEmsk));

  // The golden suite-1 packet is now accepted end-to-end; the rMSK (which is
  // derived from rRK + SEQ, independent of the rIK suite context) matches.
  ServerProcessResult r64 = server.process(from_hex(kGoldenPkt64));
  ERP_CHECK(r64.accepted);
  if (r64.accepted) {
    ERP_CHECK_EQ(to_hex(r64.keys.rmsk), std::string(kGoldenRmsk));
    const ParseResult finish = parse_packet(r64.finish_packet);
    ERP_CHECK(finish.ok);
    ERP_CHECK_EQ(int(finish.packet.cryptosuite), 2); // response uses suite 2
  }

  // Suite 3 with a 32-byte tag also verifies under a permissive policy.
  const Bytes emsk = from_hex(kGoldenEmsk);
  const Bytes rrk = derive_rrk(derive_dsrk(emsk, "example.com"));
  const Bytes rik256 = derive_rik(rrk, Cryptosuite::HmacSha256_256);
  PacketBuilder builder(kCodeInitiateReauth, 0x42, 0, 2);
  builder.add_key_name_nai(kGoldenNai);
  const Bytes pkt256 = builder.build(rik256, Cryptosuite::HmacSha256_256);
  ServerProcessResult r256 = server.process(pkt256);
  ERP_CHECK(r256.accepted);
}

// ---------------------------------------------------------------------------
// Headline scenario 4: cross-domain / keyName-NAI confusion
// ---------------------------------------------------------------------------

void test_cross_domain_binding_blocks_confusion() {
  ErpServer server;
  const Bytes emsk_a = fixed_key(0x11);
  const Bytes emsk_b = fixed_key(0x22);
  register_peer(server, "userA", "domain-a.test", emsk_a);
  register_peer(server, "userB", "domain-b.test", emsk_b);

  const KeyHierarchy keys_a =
      derive_key_hierarchy(emsk_a, "domain-a.test", 1, Cryptosuite::HmacSha256_128);
  const KeyHierarchy keys_b =
      derive_key_hierarchy(emsk_b, "domain-b.test", 1, Cryptosuite::HmacSha256_128);

  // Both legitimate domains authenticate and derive distinct session keys.
  const Bytes pkt_a = build_initiate("userA@domain-a.test", 1, 0, keys_a.rik);
  ServerProcessResult ra = server.process(pkt_a);
  ERP_CHECK(ra.accepted);
  const Bytes pkt_b = build_initiate("userB@domain-b.test", 1, 0, keys_b.rik);
  ServerProcessResult rb = server.process(pkt_b);
  ERP_CHECK(rb.accepted);
  if (ra.accepted && rb.accepted) {
    ERP_CHECK(ra.keys.rmsk != rb.keys.rmsk);
    ERP_CHECK(ra.keys.dsrk != rb.keys.dsrk);
  }

  // Cross-domain key confusion: claim B's NAI but sign with domain A's rIK.
  const Bytes confusion_ab =
      build_initiate("userB@domain-b.test", 2, 0, keys_a.rik);
  ServerProcessResult rc1 = server.process(confusion_ab);
  ERP_CHECK(!rc1.accepted);
  ERP_CHECK_EQ(int(rc1.error), int(ErpError::AuthTagMismatch));

  // Reverse confusion: claim A's NAI but sign with B's rIK.
  const Bytes confusion_ba =
      build_initiate("userA@domain-a.test", 2, 0, keys_b.rik);
  ServerProcessResult rc2 = server.process(confusion_ba);
  ERP_CHECK(!rc2.accepted);
  ERP_CHECK_EQ(int(rc2.error), int(ErpError::AuthTagMismatch));

  // Forged keyName-NAI in a realm with no provisioned credential.
  const Bytes forged =
      build_initiate("attacker@evil.example", 1, 0, keys_a.rik);
  ServerProcessResult rf = server.process(forged);
  ERP_CHECK(!rf.accepted);
  ERP_CHECK_EQ(int(rf.error), int(ErpError::UnknownPeer));

  // Byte-level NAI substitution: take a valid A packet and rewrite the NAI to B
  // (same length) without re-signing; the tag no longer matches B's rIK.
  Bytes substituted = pkt_a;
  const ParseResult pa = parse_packet(substituted);
  ERP_CHECK(pa.ok);
  const Tlv *nai_tlv = pa.packet.find_tlv(TlvType::KeyNameNai);
  ERP_CHECK(nai_tlv != nullptr);
  // NAI value starts right after Type+Length header at offset 9.
  const std::string rewritten = "userB@domain-b.test";
  ERP_CHECK_EQ(rewritten.size(), nai_tlv->value.size());
  for (std::size_t i = 0; i < rewritten.size(); ++i) {
    substituted[9 + i] = static_cast<std::uint8_t>(rewritten[i]);
  }
  ServerProcessResult rs = server.process(substituted);
  ERP_CHECK(!rs.accepted);
  ERP_CHECK(rs.error == ErpError::UnknownPeer ||
             rs.error == ErpError::AuthTagMismatch);

  // Malformed NAI encoding is rejected before any lookup.
  PacketBuilder malformed(kCodeInitiateReauth, 1, 0, 1);
  malformed.add_tlv(TlvType::KeyNameNai, Bytes{'n', 'o', '-', 'a', 't'});
  const Bytes malformed_pkt = malformed.build(keys_a.rik);
  ServerProcessResult rm = server.process(malformed_pkt);
  ERP_CHECK(!rm.accepted);
  ERP_CHECK_EQ(int(rm.error), int(ErpError::BadKeyNameNai));

  // Missing keyName-NAI TLV entirely.
  PacketBuilder no_nai(kCodeInitiateReauth, 1, 0, 1);
  no_nai.add_lifetime_tlv(TlvType::RrkLifetime, 100);
  const Bytes no_nai_pkt = no_nai.build(keys_a.rik);
  ServerProcessResult rn = server.process(no_nai_pkt);
  ERP_CHECK(!rn.accepted);
  ERP_CHECK_EQ(int(rn.error), int(ErpError::MissingKeyName));
}

void test_tag_tamper_detection() {
  ErpServer server;
  register_peer(server, "erp-key-0001", "example.com", from_hex(kGoldenEmsk));

  // Flip one Authentication Tag byte.
  Bytes tampered_tag = from_hex(kGoldenPkt128);
  tampered_tag[tampered_tag.size() - 1] ^= 0x01;
  ServerProcessResult r1 = server.process(tampered_tag);
  ERP_CHECK(!r1.accepted);
  ERP_CHECK_EQ(int(r1.error), int(ErpError::AuthTagMismatch));

  // Flip a covered header byte (SEQ) without updating the tag.
  Bytes tampered_seq = from_hex(kGoldenPkt128);
  tampered_seq[6] ^= 0x01; // SEQ low byte
  ServerProcessResult r2 = server.process(tampered_seq);
  ERP_CHECK(!r2.accepted);
  ERP_CHECK_EQ(int(r2.error), int(ErpError::AuthTagMismatch));

  // A packet presenting Code 6 to the server entry point is rejected.
  const Bytes finish_like =
      PacketBuilder(kCodeFinishReauth, 1, 0, 1).build(from_hex(kGoldenRik128));
  ServerProcessResult r3 = server.process(finish_like);
  ERP_CHECK(!r3.accepted);
  ERP_CHECK_EQ(int(r3.error), int(ErpError::UnexpectedCode));
}

// ---------------------------------------------------------------------------
// Parser/engine robustness against arbitrary and mutated inputs
// ---------------------------------------------------------------------------

struct Xorshift {
  std::uint32_t state = 0x12345678U;
  std::uint32_t next_u32() {
    std::uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
  }
  std::uint8_t next_u8() { return static_cast<std::uint8_t>(next_u32() & 0xffU); }
};

void test_random_input_robustness() {
  Xorshift rng;
  ErpServer server;
  register_peer(server, "erp-key-0001", "example.com", from_hex(kGoldenEmsk));
  const Bytes golden = from_hex(kGoldenPkt128);

  for (int iteration = 0; iteration < 3000; ++iteration) {
    Bytes input;
    const int kind = static_cast<int>(rng.next_u32() % 4U);
    if (kind == 0) {
      // Completely random datagram of random length.
      const std::size_t len = rng.next_u32() % 160U;
      input.resize(len);
      for (std::uint8_t &b : input) b = rng.next_u8();
    } else if (kind == 1) {
      // Golden packet with random byte mutations.
      input = golden;
      const int mutations = 1 + static_cast<int>(rng.next_u32() % 5U);
      for (int m = 0; m < mutations; ++m) {
        const std::size_t pos = rng.next_u32() % input.size();
        input[pos] = rng.next_u8();
      }
    } else if (kind == 2) {
      // Truncated golden packet.
      const std::size_t cut = rng.next_u32() % (golden.size() + 1U);
      input.assign(golden.begin(),
                   golden.begin() + static_cast<std::ptrdiff_t>(cut));
    } else {
      // Golden packet with random trailing bytes.
      input = golden;
      const std::size_t extra = rng.next_u32() % 32U;
      for (std::size_t i = 0; i < extra; ++i) input.push_back(rng.next_u8());
    }

    // Neither the parser nor the engine may throw or access out of bounds.
    const ParseResult parsed = parse_packet(input);
    const ServerProcessResult result = server.process(input);
    if (parsed.ok) {
      ERP_CHECK(parsed.packet.raw.size() >= 7U);
      ERP_CHECK(parsed.packet.tag_offset <= parsed.packet.raw.size());
    }
    if (result.accepted) {
      // A random/mutated input can only be accepted if it still is the exact
      // valid golden exchange; its response must always be parseable.
      const ParseResult finish = parse_packet(result.finish_packet);
      ERP_CHECK(finish.ok);
      ERP_CHECK_EQ(int(finish.packet.code), int(kCodeFinishReauth));
    } else {
      ERP_CHECK(result.error != ErpError::Ok);
    }
  }
}

} // namespace

int main() {
  std::printf("erp6696 RFC 6696 unit test suite\n");
  std::printf("=================================\n");

  run_test("sha256 known-answer vectors", test_sha256_known_vectors);
  run_test("hmac-sha256 RFC 4231 vectors", test_hmac_sha256_rfc4231);
  run_test("RFC5295 KDF golden chain + domain separation",
           test_kdf_golden_chain_and_domain_separation);
  run_test("golden packet wire conformance", test_golden_packet_roundtrip_and_bytes);
  run_test("structural header errors", test_structural_header_errors);
  run_test("TLV length out-of-bounds", test_tlv_length_out_of_bounds);
  run_test("flag combination validation", test_flag_combinations);
  run_test("keyName-NAI parser", test_key_name_nai_parser);
  run_test("normal fast re-auth (golden vector)",
           test_normal_fast_reauth_golden_vector);
  run_test("normal re-auth lifetimes + bootstrap",
           test_normal_reauth_lifetime_and_bootstrap);
  run_test("SEQ replay/rollback/wrap", test_seq_replay_and_rollback);
  run_test("per-peer SEQ windows", test_seq_windows_are_per_peer);
  run_test("cryptosuite downgrade blocked", test_cryptosuite_downgrade_blocked);
  run_test("cryptosuite policy enablement",
           test_cryptosuite_policy_can_enable_other_suites);
  run_test("cross-domain keyName-NAI binding",
           test_cross_domain_binding_blocks_confusion);
  run_test("authentication tag tamper detection", test_tag_tamper_detection);
  run_test("random/mutated input robustness", test_random_input_robustness);

  std::printf("=================================\n");
  std::printf("tests: %d run, %d failed; checks: %d, failures: %d\n",
              g_tests_run, g_tests_failed, g_checks, g_failures);
  if (g_failures != 0 || g_tests_failed != 0) {
    std::printf("RESULT: FAIL\n");
    return 1;
  }
  std::printf("RESULT: ALL TESTS PASSED\n");
  return 0;
}
