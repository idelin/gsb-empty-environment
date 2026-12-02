// Unit tests for the DLMS/COSEM HLS-GMAC (Mechanism 5) verification library.
// No third-party test framework: a tiny registrar + CHECK macros. The crypto
// path is exercised with the self-contained AES-128-GCM backend in
// aes_gcm128.hpp, injected through the library's callback contract.

#include "dlms/dlms.hpp"
#include "aes_gcm128.hpp"
#include "wire_builder.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace dlms;

namespace {

int g_checks = 0;
int g_failures = 0;
std::vector<std::pair<std::string, void (*)()>> g_tests;

struct TestRegistrar {
    TestRegistrar(const char* name, void (*fn)()) { g_tests.emplace_back(name, fn); }
};

#define DLMS_TEST(name)                                                                            \
    static void name();                                                                            \
    static TestRegistrar registrar_##name(#name, &name);                                           \
    static void name()

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(cond)) {                                                                             \
            ++g_failures;                                                                          \
            std::printf("  [CHECK FAILED] %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        ++g_checks;                                                                                \
        auto check_eq_a_ = (a);                                                                    \
        auto check_eq_b_ = (b);                                                                    \
        if (!(check_eq_a_ == check_eq_b_)) {                                                       \
            ++g_failures;                                                                          \
            std::printf("  [CHECK_EQ FAILED] %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b);     \
        }                                                                                          \
    } while (0)

#define CHECK_OK(expr)                                                                             \
    do {                                                                                           \
        ++g_checks;                                                                                \
        auto check_ok_result_ = (expr);                                                            \
        if (!check_ok_result_.ok()) {                                                              \
            ++g_failures;                                                                          \
            std::printf("  [CHECK_OK FAILED] %s:%d: %s -> %s: %s\n", __FILE__, __LINE__, #expr,   \
                        error_code_name(check_ok_result_.error().code),                           \
                        check_ok_result_.error().message.c_str());                                 \
        }                                                                                          \
    } while (0)

#define CHECK_FAIL_CODE(expr, expected_code)                                                       \
    do {                                                                                           \
        ++g_checks;                                                                                \
        auto check_fail_result_ = (expr);                                                          \
        if (check_fail_result_.ok() ||                                                             \
            check_fail_result_.error().code != (expected_code)) {                                  \
            ++g_failures;                                                                          \
            std::printf("  [CHECK_FAIL_CODE FAILED] %s:%d: %s expected %s, got ok=%d code=%s "    \
                        "msg=%s\n",                                                                \
                        __FILE__, __LINE__, #expr, error_code_name((expected_code)),                 \
                        static_cast<int>(check_fail_result_.ok()),                                  \
                        check_fail_result_.ok() ? "-"                                              \
                                                : error_code_name(check_fail_result_.error().code),\
                        check_fail_result_.ok() ? ""                                                \
                                                : check_fail_result_.error().message.c_str());      \
        }                                                                                          \
    } while (0)

struct Fixture {
    testcrypto::AesGcm128 crypto;
    Bytes ct = wire::random_bytes(0xC101, 8);   // client System Title
    Bytes st = wire::random_bytes(0x5202, 8);   // server System Title
    Bytes ak = wire::random_bytes(0xA103, 16);   // authentication key
    Bytes ek = wire::random_bytes(0xE104, 16);  // encryption key
    Bytes ctos = wire::random_bytes(0xC705, 16);
    Bytes stoc = wire::random_bytes(0x5706, 16);

    SessionConfig make_config(IcPersistence* persistence = nullptr) {
        SessionConfig cfg;
        cfg.client_title = ct;
        cfg.server_title = st;
        cfg.suite = 0;
        cfg.authentication_key = ak;
        cfg.encryption_key = ek;
        cfg.persistence = persistence;
        cfg.gcm_open = [this](const GcmRequest& request, Bytes& plaintext) -> bool {
            return crypto(request, plaintext);
        };
        return cfg;
    }

    Bytes aarq_bytes() {
        wire::AarqSpec spec;
        spec.client_title = ct;
        spec.server_title = st;
        spec.ctos = ctos;
        return wire::build_aarq(spec);
    }

    Bytes aare_bytes() {
        wire::AareSpec spec;
        spec.server_title = st;
        spec.stoc = stoc;
        return wire::build_aare(spec);
    }
};

void run_full_four_pass(Fixture& fx, HlsGmacSession& session,
                       std::uint32_t pass3_ic = 1, std::uint32_t pass4_ic = 1) {
    CHECK_OK(session.ingest_aarq(fx.aarq_bytes()));
    CHECK_OK(session.ingest_aare(fx.aare_bytes()));
    Bytes pass3 = wire::build_pass3_frame(fx.ct, fx.ak, fx.ek, fx.stoc, pass3_ic, fx.crypto);
    CHECK_OK(session.ingest_pass3(pass3));
    Bytes pass4 = wire::build_pass4_frame(fx.st, fx.ak, fx.ek, fx.ctos, pass4_ic, fx.crypto);
    CHECK_OK(session.ingest_pass4(pass4));
    CHECK(session.authenticated());
}

IcScope scope_for(const Fixture& fx) {
    IcScope scope;
    scope.client_title = fx.ct;
    scope.server_title = fx.st;
    scope.suite = 0;
    return scope;
}

}  // namespace

// ---------------------------------------------------------------------------
// Primitive / BER / OID tests
// ---------------------------------------------------------------------------

DLMS_TEST(test_hex_and_big_endian) {
    Bytes decoded;
    CHECK(hex_decode("48656c6c6f", decoded));
    CHECK_EQ(decoded, Bytes({'H', 'e', 'l', 'l', 'o'}));
    CHECK_EQ(hex_encode(Bytes{0xDE, 0xAD, 0xBE, 0xEF}, false), "deadbeef");
    CHECK(!hex_decode("zz", decoded));
    CHECK(!hex_decode("abc", decoded));  // odd length
    Bytes be;
    write_be32(be, 0x01020304u);
    CHECK_EQ(be, Bytes({0x01, 0x02, 0x03, 0x04}));
    CHECK_EQ(read_be32(be.data()), 0x01020304u);
}

DLMS_TEST(test_known_oid_constants_encoding) {
    // LN_referencing_with_ciphering = 2.16.756.5.8.1.2
    Bytes expected_ctx_tlv = hex_decode_or_empty("060760857405080102");
    auto oid = ber::Oid::from_dotted(constants::kOidLnWithCiphering);
    CHECK_OK(oid);
    CHECK_EQ(oid.value().encode_tlv(), expected_ctx_tlv);

    auto parsed = ber::Oid::parse_content(ByteView(expected_ctx_tlv).sub(2, 7));
    CHECK_OK(parsed);
    CHECK(parsed.value().equals_dotted("2.16.756.5.8.1.2"));

    // HLS-GMAC mechanism 5 = 2.16.756.5.8.2.5
    Bytes expected_mech_tlv = hex_decode_or_empty("060760857405080205");
    auto mech = ber::Oid::from_dotted(constants::kOidHlsGmacMechanism5);
    CHECK_OK(mech);
    CHECK_EQ(mech.value().encode_tlv(), expected_mech_tlv);
    CHECK_EQ(classify_application_context(constants::kOidLnWithCiphering),
             ApplicationContextKind::LnWithCiphering);
    CHECK_EQ(classify_application_context(constants::kOidLnNoCiphering),
             ApplicationContextKind::LnNoCiphering);
    CHECK_EQ(classify_mechanism(constants::kOidHlsGmacMechanism5),
             MechanismKind::HlsGmacMechanism5);
    CHECK_EQ(classify_mechanism(constants::kOidHlsGmacLegacyAlias),
             MechanismKind::HlsGmacMechanism5);
}

DLMS_TEST(test_strict_ber_rejects_noncanonical_lengths) {
    // Long form encoding a value < 128 (must be short form).
    Bytes long_short = hex_decode_or_empty("6081050102030405");
    CHECK_FAIL_CODE(parse_aarq(long_short), ErrorCode::NonCanonicalLength);

    // Long form with leading zero length octet.
    Bytes leading_zero = hex_decode_or_empty("60820005010203040506");
    CHECK_FAIL_CODE(parse_aarq(leading_zero), ErrorCode::NonCanonicalLength);

    // Indefinite length is forbidden.
    Bytes indefinite = hex_decode_or_empty("6080A10302010000");
    CHECK_FAIL_CODE(parse_aarq(indefinite), ErrorCode::IndefiniteLength);

    // Declared length exceeds buffer.
    Bytes truncated = hex_decode_or_empty("60100102");
    CHECK_FAIL_CODE(parse_aarq(truncated), ErrorCode::Truncated);

    // Valid canonical TLV parses.
    Bytes valid = hex_decode_or_empty("6002AABB");
    std::size_t pos = 0;
    ber::Tlv tlv;
    ErrorInfo err;
    CHECK(ber::read_tlv(ByteView(valid), pos, tlv, err));
    CHECK_EQ(tlv.tag, 0x60);
    CHECK_EQ(tlv.content.size(), 2u);
    CHECK_EQ(pos, valid.size());
}

// ---------------------------------------------------------------------------
// AARQ / AARE decoding and association validation
// ---------------------------------------------------------------------------

DLMS_TEST(test_aarq_aare_parse_explicit_and_implicit) {
    Fixture fx;
    Bytes aarq = fx.aarq_bytes();
    auto a = parse_aarq(aarq);
    CHECK_OK(a);
    CHECK_EQ(a.value().data.application_context_oid, constants::kOidLnWithCiphering);
    CHECK_EQ(a.value().data.mechanism_oid, constants::kOidHlsGmacMechanism5);
    CHECK_EQ(a.value().data.calling_ap_title, fx.ct);
    CHECK_EQ(a.value().data.called_ap_title, fx.st);
    CHECK_EQ(a.value().data.calling_authentication_value, fx.ctos);

    Bytes aare = fx.aare_bytes();
    auto r = parse_aare(aare);
    CHECK_OK(r);
    CHECK(r.value().data.has_result);
    CHECK_EQ(r.value().data.association_result, 0ULL);
    CHECK_EQ(r.value().data.responding_ap_title, fx.st);
    CHECK_EQ(r.value().data.responding_authentication_value, fx.stoc);

    // IMPLICIT-tagged variant must decode identically.
    wire::AarqSpec implicit_aarq_spec;
    implicit_aarq_spec.client_title = fx.ct;
    implicit_aarq_spec.server_title = fx.st;
    implicit_aarq_spec.ctos = fx.ctos;
    implicit_aarq_spec.explicit_wrappers = false;
    auto a2 = parse_aarq(wire::build_aarq(implicit_aarq_spec));
    CHECK_OK(a2);
    CHECK_EQ(a2.value().data.calling_ap_title, fx.ct);
    CHECK_EQ(a2.value().data.called_ap_title, fx.st);
    CHECK_EQ(a2.value().data.calling_authentication_value, fx.ctos);

    wire::AareSpec implicit_aare_spec;
    implicit_aare_spec.server_title = fx.st;
    implicit_aare_spec.stoc = fx.stoc;
    implicit_aare_spec.explicit_wrappers = false;
    auto r2 = parse_aare(wire::build_aare(implicit_aare_spec));
    CHECK_OK(r2);
    CHECK_EQ(r2.value().data.responding_ap_title, fx.st);
    CHECK_EQ(r2.value().data.responding_authentication_value, fx.stoc);
}

DLMS_TEST(test_plaintext_context_downgrade_rejected) {
    Fixture fx;

    // AARQ advertising the plaintext LN context.
    wire::AarqSpec plain_aarq;
    plain_aarq.client_title = fx.ct;
    plain_aarq.server_title = fx.st;
    plain_aarq.ctos = fx.ctos;
    plain_aarq.app_oid = constants::kOidLnNoCiphering;
    HlsGmacSession session(fx.make_config());
    CHECK_FAIL_CODE(session.ingest_aarq(wire::build_aarq(plain_aarq)),
                    ErrorCode::PlaintextContextDowngrade);
    CHECK_EQ(session.phase(), HlsPhase::Created);

    // A valid AARQ followed by an AARE that downgrades the context.
    HlsGmacSession session2(fx.make_config());
    CHECK_OK(session2.ingest_aarq(fx.aarq_bytes()));
    wire::AareSpec plain_aare;
    plain_aare.server_title = fx.st;
    plain_aare.stoc = fx.stoc;
    plain_aare.app_oid = constants::kOidLnNoCiphering;
    CHECK_FAIL_CODE(session2.ingest_aare(wire::build_aare(plain_aare)),
                    ErrorCode::PlaintextContextDowngrade);
}

DLMS_TEST(test_wrong_mechanism_rejected) {
    Fixture fx;
    wire::AarqSpec bad_mech;
    bad_mech.client_title = fx.ct;
    bad_mech.server_title = fx.st;
    bad_mech.ctos = fx.ctos;
    bad_mech.mechanism_oid = "1.3.6.1.1.1";
    HlsGmacSession session(fx.make_config());
    CHECK_FAIL_CODE(session.ingest_aarq(wire::build_aarq(bad_mech)),
                    ErrorCode::UnsupportedMechanism);
}

DLMS_TEST(test_challenge_length_boundaries) {
    Fixture fx;

    wire::AarqSpec short_ctos;
    short_ctos.client_title = fx.ct;
    short_ctos.server_title = fx.st;
    short_ctos.ctos = wire::random_bytes(0x77, 7);
    HlsGmacSession s1(fx.make_config());
    CHECK_FAIL_CODE(s1.ingest_aarq(wire::build_aarq(short_ctos)), ErrorCode::WeakChallenge);

    wire::AarqSpec long_ctos;
    long_ctos.client_title = fx.ct;
    long_ctos.server_title = fx.st;
    long_ctos.ctos = wire::random_bytes(0x88, 65);
    HlsGmacSession s2(fx.make_config());
    CHECK_FAIL_CODE(s2.ingest_aarq(wire::build_aarq(long_ctos)), ErrorCode::ChallengeTooLong);

    for (std::size_t len : {kMinChallengeSize, kMaxChallengeSize}) {
        wire::AarqSpec boundary;
        boundary.client_title = fx.ct;
        boundary.server_title = fx.st;
        boundary.ctos = wire::random_bytes(0x99, len);
        HlsGmacSession s(fx.make_config());
        CHECK_OK(s.ingest_aarq(wire::build_aarq(boundary)));
    }

    // Short StoC in AARE.
    HlsGmacSession s3(fx.make_config());
    CHECK_OK(s3.ingest_aarq(fx.aarq_bytes()));
    wire::AareSpec short_stoc;
    short_stoc.server_title = fx.st;
    short_stoc.stoc = wire::random_bytes(0xAA, 6);
    CHECK_FAIL_CODE(s3.ingest_aare(wire::build_aare(short_stoc)), ErrorCode::WeakChallenge);
}

DLMS_TEST(test_bad_system_title_length) {
    Fixture fx;
    wire::AarqSpec short_title;
    short_title.client_title = wire::random_bytes(0x01, 7);
    short_title.server_title = fx.st;
    short_title.ctos = fx.ctos;
    HlsGmacSession s1(fx.make_config());
    CHECK_FAIL_CODE(s1.ingest_aarq(wire::build_aarq(short_title)),
                    ErrorCode::BadSystemTitleLength);

    wire::AarqSpec missing_called;
    missing_called.client_title = fx.ct;
    missing_called.server_title = fx.st;
    missing_called.ctos = fx.ctos;
    missing_called.include_called_title = false;
    HlsGmacSession s2(fx.make_config());
    CHECK_FAIL_CODE(s2.ingest_aarq(wire::build_aarq(missing_called)),
                    ErrorCode::BadSystemTitleLength);
}

DLMS_TEST(test_title_binding_and_equal_challenges) {
    Fixture fx;
    SessionConfig cfg = fx.make_config();
    cfg.client_title = wire::random_bytes(0xDE, 8);  // mismatch with AARQ
    HlsGmacSession s1(cfg);
    CHECK_FAIL_CODE(s1.ingest_aarq(fx.aarq_bytes()), ErrorCode::TitleMismatch);

    HlsGmacSession s2(fx.make_config());
    CHECK_OK(s2.ingest_aarq(fx.aarq_bytes()));
    wire::AareSpec wrong_responder;
    wrong_responder.server_title = wire::random_bytes(0xBE, 8);
    wrong_responder.stoc = fx.stoc;
    CHECK_FAIL_CODE(s2.ingest_aare(wire::build_aare(wrong_responder)),
                    ErrorCode::TitleMismatch);

    // CtoS == StoC must abort.
    HlsGmacSession s3(fx.make_config());
    CHECK_OK(s3.ingest_aarq(fx.aarq_bytes()));
    wire::AareSpec equal;
    equal.server_title = fx.st;
    equal.stoc = fx.ctos;
    CHECK_FAIL_CODE(s3.ingest_aare(wire::build_aare(equal)), ErrorCode::EqualChallenges);
}

// ---------------------------------------------------------------------------
// Security header / glo frame / IV / AAD
// ---------------------------------------------------------------------------

DLMS_TEST(test_glo_frame_parse_iv_aad) {
    Fixture fx;
    const std::uint8_t sc = 0x30;
    const std::uint32_t ic = 0x01020304u;
    Bytes plaintext = {0x10, 0x20, 0x30};
    Bytes aad = build_gcm_aad(sc, fx.ak);
    Bytes iv = build_gcm_iv(fx.ct, ic).value();
    Bytes expected_iv = fx.ct;
    write_be32(expected_iv, ic);
    CHECK_EQ(iv, expected_iv);
    Bytes expected_aad;
    expected_aad.push_back(sc);
    expected_aad.insert(expected_aad.end(), fx.ak.begin(), fx.ak.end());
    CHECK_EQ(aad, expected_aad);

    wire::GloFrameSpec spec;
    spec.tag = constants::kGloActionRequest;
    spec.sc = sc;
    spec.ic = ic;
    spec.sender_title = ByteView(fx.ct);
    spec.gcm_key = ByteView(fx.ek);
    spec.aad = ByteView(aad);
    spec.plaintext = ByteView(plaintext);
    spec.crypto = &fx.crypto;
    Bytes frame = wire::build_glo_frame(spec);

    auto parsed = parse_glo_frame(frame);
    CHECK_OK(parsed);
    CHECK_EQ(parsed.value().apdu_tag, constants::kGloActionRequest);
    CHECK_EQ(parsed.value().ic, ic);
    CHECK_EQ(parsed.value().control.raw, sc);
    CHECK(parsed.value().control.authentication);
    CHECK(parsed.value().control.encryption);
    CHECK_EQ(parsed.value().control.suite, 0);
    CHECK_EQ(parsed.value().payload.size(), plaintext.size());
    CHECK_EQ(parsed.value().tag.size(), kGmacTagSize);

    // The injected callback verifies the parsed tag with reconstructed IV/AAD.
    Bytes recovered;
    CHECK(fx.crypto.open(ByteView(fx.ek), ByteView(iv), ByteView(aad),
                          parsed.value().payload, parsed.value().tag, recovered));
    CHECK_EQ(recovered, plaintext);

    // Other glo tags are preserved and accepted.
    for (std::uint8_t tag : {constants::kGloInitiateRequest, constants::kGloActionResponse,
                              constants::kGloWriteRequest}) {
        wire::GloFrameSpec tspec = spec;
        tspec.tag = tag;
        Bytes tframe = wire::build_glo_frame(tspec);
        auto tp = parse_glo_frame(tframe);
        CHECK_OK(tp);
        CHECK_EQ(tp.value().apdu_tag, tag);
        CHECK(is_known_glo_tag(tag));
    }

    // Truncated security header.
    Bytes too_short = hex_decode_or_empty("CB05300000");
    CHECK_FAIL_CODE(parse_glo_frame(too_short), ErrorCode::Truncated);

    // Suite id 3 is rejected.
    Bytes bad_suite_content;
    bad_suite_content.push_back(0x13);  // suite 3 + auth bit
    write_be32(bad_suite_content, 1);
    bad_suite_content.insert(bad_suite_content.end(), 12, 0x00);
    Bytes bad_suite_frame = wire::ber_tlv(constants::kGloActionRequest, bad_suite_content);
    CHECK_FAIL_CODE(parse_glo_frame(bad_suite_frame), ErrorCode::UnsupportedSecuritySuite);
}

DLMS_TEST(test_aes_gcm_backend_nist_vectors) {
    testcrypto::AesGcm128 crypto;
    Bytes key(16, 0x00);
    Bytes iv(12, 0x00);
    Bytes empty;

    // NIST SP 800-38D case 1 (GMAC, empty plaintext/AAD).
    Bytes tag1;
    Bytes ct1 = crypto.seal(ByteView(key), ByteView(iv), ByteView{}, ByteView{}, tag1);
    CHECK(ct1.empty());
    CHECK_EQ(hex_encode(tag1, false), "58e2fccefa7e3061367f1d57");

    // NIST case 2: 16 zero plaintext bytes.
    Bytes pt2(16, 0x00);
    Bytes tag2;
    Bytes ct2 = crypto.seal(ByteView(key), ByteView(iv), ByteView{}, ByteView(pt2), tag2);
    CHECK_EQ(hex_encode(ct2, false), "0388dace60b6a392f328c2b971b2fe78");
    CHECK_EQ(hex_encode(tag2, false), "ab6e47d42cec13bdf53a67b2");

    Bytes recovered;
    CHECK(crypto.open(ByteView(key), ByteView(iv), ByteView{}, ByteView(ct2),
                      ByteView(tag2), recovered));
    CHECK_EQ(recovered, pt2);

    Bytes tampered_tag = tag2;
    tampered_tag[0] ^= 0x01;
    CHECK(!crypto.open(ByteView(key), ByteView(iv), ByteView{}, ByteView(ct2),
                       ByteView(tampered_tag), recovered));
}

// ---------------------------------------------------------------------------
// Required end-to-end scenarios
// ---------------------------------------------------------------------------

DLMS_TEST(test_full_four_pass_hls_gmac_mutual_authentication) {
    Fixture fx;
    HlsGmacSession session(fx.make_config());
    run_full_four_pass(fx, session);

    CHECK_EQ(session.phase(), HlsPhase::Authenticated);
    CHECK(session.authenticated());

    IcScope scope = scope_for(fx);
    CHECK_EQ(session.ic_tracker().high_water(scope, Direction::ClientToServer).value(), 1u);
    CHECK_EQ(session.ic_tracker().high_water(scope, Direction::ServerToClient).value(), 1u);

    // Post-auth protected breaker disconnect command (IC=2, client direction).
    Bytes trip = wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 2, fx.crypto, true);
    auto authorized = session.authorize_client_request(trip);
    CHECK_OK(authorized);
    CHECK_EQ(authorized.value().apdu_tag, constants::kGloActionRequest);
    CHECK_EQ(authorized.value().class_id, constants::kClassIdDisconnectControl);
    CHECK(ByteView(authorized.value().obis).equals(ByteView(constants::kObisDisconnectControl, 6)));
    CHECK_EQ(authorized.value().method_id, constants::kMethodRemoteDisconnect);
    CHECK_EQ(authorized.value().ic, 2u);

    // Reconnect command (IC=3, method 2 remote reconnect).
    Bytes reconnect =
        wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 3, fx.crypto, false, 0x30, 0x03,
                                         constants::kMethodRemoteReconnect);
    auto reconnect_result = session.authorize_client_request(reconnect);
    CHECK_OK(reconnect_result);
    CHECK_EQ(reconnect_result.value().method_id, constants::kMethodRemoteReconnect);
}

DLMS_TEST(test_forged_stoc_tag_rejected) {
    Fixture fx;
    HlsGmacSession session(fx.make_config());
    CHECK_OK(session.ingest_aarq(fx.aarq_bytes()));
    CHECK_OK(session.ingest_aare(fx.aare_bytes()));

    // (a) Valid outer frame, but the f(StoC) token T is forged (flipped bit).
    Bytes token = wire::build_hls_token(0x30, 1, fx.ak, fx.ct, fx.stoc, fx.crypto);
    CHECK_EQ(token.size(), 17u);
    token[16] ^= 0x01;  // corrupt last GMAC tag byte
    Bytes param = wire::axdr_octet_string(token);
    Bytes inner = wire::build_action_request(0x01, constants::kClassIdAssociationLn,
                                             constants::kObisAssociationLn,
                                             constants::kMethodReplyToHlsAuthentication, param);
    Bytes aad = build_gcm_aad(0x30, fx.ak);
    wire::GloFrameSpec spec;
    spec.tag = constants::kGloActionRequest;
    spec.sc = 0x30;
    spec.ic = 1;
    spec.sender_title = ByteView(fx.ct);
    spec.gcm_key = ByteView(fx.ek);
    spec.aad = ByteView(aad);
    spec.plaintext = ByteView(inner);
    spec.crypto = &fx.crypto;
    Bytes forged_token_frame = wire::build_glo_frame(spec);
    CHECK_FAIL_CODE(session.ingest_pass3(forged_token_frame), ErrorCode::ChallengeTagMismatch);
    CHECK_EQ(session.phase(), HlsPhase::AareValidated);
    // Failed verification must not consume the IC.
    CHECK(!session.ic_tracker().high_water(scope_for(fx), Direction::ClientToServer).has_value());

    // (b) Token SC/IC not bound to the enclosing frame.
    Bytes mismatched_token =
        wire::build_hls_token(0x31, 1, fx.ak, fx.ct, fx.stoc, fx.crypto);
    Bytes param2 = wire::axdr_octet_string(mismatched_token);
    Bytes inner2 = wire::build_action_request(0x01, constants::kClassIdAssociationLn,
                                              constants::kObisAssociationLn,
                                              constants::kMethodReplyToHlsAuthentication, param2);
    spec.plaintext = ByteView(inner2);
    Bytes binding_frame = wire::build_glo_frame(spec);
    CHECK_FAIL_CODE(session.ingest_pass3(binding_frame), ErrorCode::TokenBindingMismatch);

    // (c) Outer ciphertext tampered -> frame GMAC/GCM verification fails.
    Bytes tampered_frame = wire::build_pass3_frame(fx.ct, fx.ak, fx.ek, fx.stoc, 2, fx.crypto);
    tampered_frame[tampered_frame.size() - 20] ^= 0xFF;
    CHECK_FAIL_CODE(session.ingest_pass3(tampered_frame), ErrorCode::CryptoVerifyFailed);
}

DLMS_TEST(test_unauthenticated_action_obis_blocked) {
    Fixture fx;
    Bytes trip = wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 1, fx.crypto, true);

    // No association at all.
    HlsGmacSession s0(fx.make_config());
    CHECK_FAIL_CODE(s0.authorize_client_request(trip), ErrorCode::AuthIncomplete);

    // Only Pass 1 (AARQ).
    HlsGmacSession s1(fx.make_config());
    CHECK_OK(s1.ingest_aarq(fx.aarq_bytes()));
    CHECK_FAIL_CODE(s1.authorize_client_request(trip), ErrorCode::AuthIncomplete);

    // Pass 1 + Pass 2 only (challenges exchanged, no response tags).
    HlsGmacSession s2(fx.make_config());
    CHECK_OK(s2.ingest_aarq(fx.aarq_bytes()));
    CHECK_OK(s2.ingest_aare(fx.aare_bytes()));
    CHECK_FAIL_CODE(s2.authorize_client_request(trip), ErrorCode::AuthIncomplete);

    // Pass 3 verified but Pass 4 (server f(CtoS)) missing: still blocked.
    HlsGmacSession s3(fx.make_config());
    CHECK_OK(s3.ingest_aarq(fx.aarq_bytes()));
    CHECK_OK(s3.ingest_aare(fx.aare_bytes()));
    Bytes pass3 = wire::build_pass3_frame(fx.ct, fx.ak, fx.ek, fx.stoc, 1, fx.crypto);
    CHECK_OK(s3.ingest_pass3(pass3));
    CHECK_EQ(s3.phase(), HlsPhase::Pass3Verified);
    Bytes trip_ic2 = wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 2, fx.crypto, true);
    CHECK_FAIL_CODE(s3.authorize_client_request(trip_ic2), ErrorCode::AuthIncomplete);
}

DLMS_TEST(test_ic_replay_rollback_and_saturation) {
    Fixture fx;
    HlsGmacSession session(fx.make_config());
    run_full_four_pass(fx, session);

    Bytes trip10 = wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 10, fx.crypto, true);
    auto first = session.authorize_client_request(trip10);
    CHECK_OK(first);

    // Exact historical replay of the same glo_actionRequest bytes.
    CHECK_FAIL_CODE(session.authorize_client_request(trip10), ErrorCode::IcDuplicate);

    // Older IC (rollback) with freshly valid crypto.
    Bytes trip9 = wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 9, fx.crypto, true);
    CHECK_FAIL_CODE(session.authorize_client_request(trip9), ErrorCode::IcRollback);

    // Saturation sentinel 0xFFFFFFFF is rejected.
    Bytes trip_sat =
        wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, kIcSaturation, fx.crypto, true);
    CHECK_FAIL_CODE(session.authorize_client_request(trip_sat), ErrorCode::IcSaturation);

    // Tracker-level boundary and per-direction independence.
    MemoryIcStore store;
    IcTracker tracker(&store);
    IcScope scope = scope_for(fx);
    CHECK_OK(tracker.check_and_commit(scope, Direction::ClientToServer, 0xFFFFFFFEu));
    CHECK_FAIL_CODE(tracker.check(scope, Direction::ClientToServer, kIcSaturation),
                    ErrorCode::IcSaturation);
    CHECK_FAIL_CODE(tracker.check_and_commit(scope, Direction::ClientToServer, kIcSaturation),
                    ErrorCode::IcSaturation);
    CHECK_FAIL_CODE(tracker.check(scope, Direction::ClientToServer, 0xFFFFFFFEu),
                    ErrorCode::IcDuplicate);
    CHECK_FAIL_CODE(tracker.check(scope, Direction::ClientToServer, 0x00000001u),
                    ErrorCode::IcRollback);

    // Server direction has its own sequence starting at 1 despite client at high water.
    CHECK_OK(tracker.check_and_commit(scope, Direction::ServerToClient, 1u));
    CHECK_FAIL_CODE(tracker.check(scope, Direction::ServerToClient, 1u), ErrorCode::IcDuplicate);
}

DLMS_TEST(test_security_downgrade_auth_only_blocked) {
    Fixture fx;

    // Post-authentication attacker downgrades a control frame to auth-only SC.
    HlsGmacSession session(fx.make_config());
    run_full_four_pass(fx, session);

    const std::uint8_t auth_only_sc = constants::kScAuthentication;  // 0x10, suite 0
    Bytes plaintext = wire::build_action_request(
        0x05, constants::kClassIdDisconnectControl, constants::kObisDisconnectControl,
        constants::kMethodRemoteDisconnect, wire::axdr_octet_string(Bytes{0x01}));
    Bytes aad = build_gcm_aad(auth_only_sc, fx.ak);
    wire::GloFrameSpec spec;
    spec.tag = constants::kGloActionRequest;
    spec.sc = auth_only_sc;
    spec.ic = 5;
    spec.sender_title = ByteView(fx.ct);
    spec.gcm_key = ByteView(fx.ek);
    spec.aad = ByteView(aad);
    spec.plaintext = ByteView(plaintext);
    spec.crypto = &fx.crypto;
    Bytes downgraded = wire::build_glo_frame(spec);
    CHECK_FAIL_CODE(session.authorize_client_request(downgraded), ErrorCode::SecurityDowngrade);

    // The same downgrade is blocked during Pass 3 intake (policy first).
    HlsGmacSession early(fx.make_config());
    CHECK_OK(early.ingest_aarq(fx.aarq_bytes()));
    CHECK_OK(early.ingest_aare(fx.aare_bytes()));
    spec.ic = 1;
    Bytes early_downgrade = wire::build_glo_frame(spec);
    CHECK_FAIL_CODE(early.ingest_pass3(early_downgrade), ErrorCode::SecurityDowngrade);
}

DLMS_TEST(test_missing_crypto_callback_rejected) {
    Fixture fx;
    SessionConfig cfg = fx.make_config();
    cfg.gcm_open = nullptr;
    HlsGmacSession session(cfg);
    CHECK_OK(session.ingest_aarq(fx.aarq_bytes()));
    CHECK_OK(session.ingest_aare(fx.aare_bytes()));
    Bytes pass3 = wire::build_pass3_frame(fx.ct, fx.ak, fx.ek, fx.stoc, 1, fx.crypto);
    CHECK_FAIL_CODE(session.ingest_pass3(pass3), ErrorCode::MissingCryptoCallback);
}

DLMS_TEST(test_persistent_ic_survives_restart_and_blocks_history_replay) {
    Fixture fx;
    const char* tmpdir = std::getenv("TMPDIR");
    std::string dir = (tmpdir != nullptr && *tmpdir != '\0') ? std::string(tmpdir) : ".";
    std::string store_path =
        dir + "/dlms_hls_ic_store_" +
        std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".dat";

    // First "boot": complete auth and send a breaker trip at IC=5.
    {
        FileIcStore store(store_path);
        HlsGmacSession session(fx.make_config(&store));
        run_full_four_pass(fx, session, /*pass3_ic=*/1, /*pass4_ic=*/1);
        Bytes trip_ic5 =
            wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 5, fx.crypto, true);
        CHECK_OK(session.authorize_client_request(trip_ic5));
    }

    // Simulate meter/gateway restart: fresh store object reads the file,
    // fresh session re-establishes association with continuing ICs.
    FileIcStore restarted_store(store_path);
    HlsGmacSession restarted(fx.make_config(&restarted_store));
    run_full_four_pass(fx, restarted, /*pass3_ic=*/6, /*pass4_ic=*/2);

    Bytes trip_ic7 =
        wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 7, fx.crypto, true);
    CHECK_OK(restarted.authorize_client_request(trip_ic7));

    // The pre-restart historical trip frame (IC=5) is now a rollback and is
    // blocked even though its crypto tag is valid.
    Bytes historical_trip =
        wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 5, fx.crypto, true);
    CHECK_FAIL_CODE(restarted.authorize_client_request(historical_trip), ErrorCode::IcRollback);

    // Replaying the newest frame byte-for-byte is a duplicate.
    CHECK_FAIL_CODE(restarted.authorize_client_request(trip_ic7), ErrorCode::IcDuplicate);

    // Persistence file actually contains records.
    std::ifstream probe(store_path);
    CHECK(probe.good());
    std::string content((std::istreambuf_iterator<char>(probe)),
                        std::istreambuf_iterator<char>());
    CHECK(content.find("dir=0") != std::string::npos);
}

DLMS_TEST(test_suite_selector_is_part_of_ic_context) {
    Fixture fx;
    // Suite 1 frames carry SC low nibble 1; the session binds suite=1 and the
    // IC scope is independent from the suite-0 context.
    SessionConfig cfg = fx.make_config();
    cfg.suite = 1;
    HlsGmacSession session(cfg);

    wire::AarqSpec aarq_spec;
    aarq_spec.client_title = fx.ct;
    aarq_spec.server_title = fx.st;
    aarq_spec.ctos = fx.ctos;
    // OIDs stay the same; only SC suite nibble changes in protected frames.
    CHECK_OK(session.ingest_aarq(wire::build_aarq(aarq_spec)));
    wire::AareSpec aare_spec;
    aare_spec.server_title = fx.st;
    aare_spec.stoc = fx.stoc;
    CHECK_OK(session.ingest_aare(wire::build_aare(aare_spec)));

    const std::uint8_t sc_suite1 = 0x31;  // suite 1 | auth | enc
    Bytes p3 = wire::build_pass3_frame(fx.ct, fx.ak, fx.ek, fx.stoc, 1, fx.crypto, sc_suite1);
    CHECK_OK(session.ingest_pass3(p3));
    Bytes p4 = wire::build_pass4_frame(fx.st, fx.ak, fx.ek, fx.ctos, 1, fx.crypto, sc_suite1);
    CHECK_OK(session.ingest_pass4(p4));
    CHECK(session.authenticated());

    // A suite-0 SC on a suite-1 session is rejected as a header mismatch.
    Bytes wrong_suite =
        wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 2, fx.crypto, true, 0x30);
    CHECK_FAIL_CODE(session.authorize_client_request(wrong_suite),
                    ErrorCode::BadSecurityControl);
}

DLMS_TEST(test_malformed_and_random_inputs_never_crash) {
    Fixture fx;
    // Deterministic pseudo-random blobs of varied lengths.
    for (std::uint32_t seed = 1; seed <= 120; ++seed) {
        std::size_t len = static_cast<std::size_t>(seed % 40);
        Bytes blob = wire::random_bytes(seed * 7919u + 13u, len);

        auto aarq = parse_aarq(ByteView(blob));
        (void)aarq;  // must return a Result, never throw/crash
        auto aare = parse_aare(ByteView(blob));
        (void)aare;
        auto glo = parse_glo_frame(ByteView(blob));
        (void)glo;
        auto oid = ber::Oid::parse_content(ByteView(blob));
        (void)oid;

        HlsGmacSession session(fx.make_config());
        Status s1 = session.ingest_aarq(ByteView(blob));
        (void)s1;
        Status s2 = session.ingest_aare(ByteView(blob));
        (void)s2;
        auto auth = session.authorize_client_request(ByteView(blob));
        (void)auth;
    }

    // Truncations of a valid full flow frame at every prefix length.
    Bytes valid_aarq = fx.aarq_bytes();
    for (std::size_t cut = 0; cut <= valid_aarq.size(); ++cut) {
        Bytes prefix(valid_aarq.begin(), valid_aarq.begin() + static_cast<std::ptrdiff_t>(cut));
        auto r = parse_aarq(ByteView(prefix));
        CHECK(!r.ok() || r.value().tag == 0x60);
    }
    Bytes trip = wire::build_breaker_action_frame(fx.ct, fx.ak, fx.ek, 1, fx.crypto, true);
    for (std::size_t cut = 0; cut <= trip.size(); ++cut) {
        Bytes prefix(trip.begin(), trip.begin() + static_cast<std::ptrdiff_t>(cut));
        auto r = parse_glo_frame(ByteView(prefix));
        CHECK(!r.ok() || r.value().apdu_tag == constants::kGloActionRequest);
    }

    // BER length edge bytes directly.
    Bytes weird1 = hex_decode_or_empty("6081");  // long length, no octet
    CHECK(!parse_aarq(weird1).ok());
    Bytes weird2 = hex_decode_or_empty("608400000005");  // 4-byte len w/ leading zero
    CHECK_FAIL_CODE(parse_aarq(weird2), ErrorCode::NonCanonicalLength);
    Bytes weird3 = hex_decode_or_empty("CB820010");  // long len with leading zero
    CHECK_FAIL_CODE(parse_glo_frame(weird3), ErrorCode::NonCanonicalLength);
    Bytes weird4 = hex_decode_or_empty("CB820100");  // declares 256 content bytes, absent
    CHECK_FAIL_CODE(parse_glo_frame(weird4), ErrorCode::Truncated);
}

int main() {
    std::printf("DLMS HLS-GMAC verification library test suite\n");
    std::printf("Registered %zu tests\n", g_tests.size());
    for (const auto& [name, fn] : g_tests) {
        std::printf("[ RUN  ] %s\n", name.c_str());
        int failures_before = g_failures;
        try {
            fn();
        } catch (const std::exception& ex) {
            ++g_failures;
            std::printf("  [EXCEPTION] %s: %s\n", name.c_str(), ex.what());
        } catch (...) {
            ++g_failures;
            std::printf("  [EXCEPTION] %s: unknown\n", name.c_str());
        }
        std::printf("[ %s ] %s\n", g_failures == failures_before ? "PASS" : "FAIL",
                    name.c_str());
    }
    std::printf("\n%d assertion checks, %d failures, %zu tests\n", g_checks, g_failures,
                g_tests.size());
    return g_failures == 0 ? 0 : 1;
}
