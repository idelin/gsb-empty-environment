// Unit tests for the zero-dependency CBKE/P-256 library.
// Build via CMake (target cbke_tests) or:
//   clang++ -std=c++17 -O2 -Iinclude tests/test_cbke.cpp src/*.cpp -o cbke_tests

#include "cbke/cbke.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace cbke;
using namespace cbke::p256;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(condition)) {                                                              \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d CHECK(%s)\n", __FILE__, __LINE__, #condition);   \
        }                                                                                 \
    } while (0)

#define CHECK_EQ(actual, expected)                                                        \
    do {                                                                                  \
        auto _actual = (actual);                                                          \
        auto _expected = (expected);                                                     \
        ++g_checks;                                                                       \
        if (!(_actual == _expected)) {                                                    \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d CHECK_EQ(%s, %s)\n", __FILE__, __LINE__, #actual, \
                        #expected);                                                       \
        }                                                                                 \
    } while (0)

#define CHECK_OK(expression)                                                              \
    do {                                                                                  \
        auto _result = (expression);                                                      \
        ++g_checks;                                                                       \
        if (!_result.ok()) {                                                             \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d %s -> %s\n", __FILE__, __LINE__, #expression,    \
                        error_string(_result.error()));                                   \
        }                                                                                 \
    } while (0)

#define CHECK_ERROR(expression, expected_error)                                          \
    do {                                                                                  \
        auto _result = (expression);                                                      \
        ++g_checks;                                                                       \
        if (_result.ok() || _result.error() != Error::expected_error) {                  \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d %s: expected %s, got %s\n", __FILE__, __LINE__,  \
                        #expression, #expected_error,                                     \
                        _result.ok() ? "ok" : error_string(_result.error()));              \
        }                                                                                 \
    } while (0)

#define CHECK_STATUS(expression, expected_error)                                         \
    do {                                                                                  \
        Error _status = (expression);                                                     \
        ++g_checks;                                                                       \
        if (_status != Error::expected_error) {                                           \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d %s: expected %s, got %s\n", __FILE__, __LINE__,  \
                        #expression, #expected_error, error_string(_status));              \
        }                                                                                 \
    } while (0)

void check_hex(const char* label, const std::string& actual,
              const std::string& expected) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::printf("  [FAIL] %s: got      %s\n         expected %s\n", label,
                    actual.c_str(), expected.c_str());
    }
}

constexpr const char* P_HEX =
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff";
constexpr const char* N_HEX =
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551";
constexpr const char* GX_HEX =
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296";
constexpr const char* GY_HEX =
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5";

AffinePoint point_from_hex(const std::string& x_hex, const std::string& y_hex) {
    Bytes wire = hex_decode("04" + x_hex + y_hex);
    Result<AffinePoint> point = decode_point(wire);
    CHECK(point.ok());
    return point.value();
}

/// 65-byte uncompressed point encoding with x = y = 1 (off the P-256 curve).
Bytes raw_point_xy_one() {
    Bytes point(p256::UNCOMPRESSED_POINT_BYTES, 0);
    point[0] = 0x04;
    point[32] = 0x01; // X least significant byte
    point[64] = 0x01; // Y least significant byte
    return point;
}

/// 65-byte uncompressed encoding with X = p (out of field range), Y = 1.
Bytes raw_point_x_equals_p() {
    Bytes point(p256::UNCOMPRESSED_POINT_BYTES, 0);
    point[0] = 0x04;
    Bytes p_bytes = hex_decode(P_HEX);
    std::memcpy(point.data() + 1, p_bytes.data(), COORD_BYTES);
    point[64] = 0x01;
    return point;
}

Scalar scalar_pattern(std::uint8_t start) {
    std::array<std::uint8_t, 32> bytes{};
    for (int i = 0; i < 32; ++i) {
        bytes[static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(start + static_cast<std::uint8_t>(i));
    }
    return scalar_from_bytes(bytes.data());
}

std::vector<ecqv::Extension> default_extensions() {
    ecqv::Extension suite;
    suite.tag = ecqv::EXT_CBKE_SUITE;
    suite.value = hex_decode("0002");

    ecqv::Extension profile;
    profile.tag = ecqv::EXT_PROFILE_ATTRIBUTES;
    profile.value = Bytes(10, 0x5a);

    ecqv::Extension caps;
    caps.tag = ecqv::EXT_DEVICE_CAPABILITIES;
    caps.value = Bytes{0x03};
    return {suite, profile, caps};
}

struct World {
    Eui64 ca_eui = eui64_from_hex("cafe000000000001");
    Eui64 initiator_eui = eui64_from_hex("0011223344556677");
    Eui64 responder_eui = eui64_from_hex("8899aabbccddeeff");
    Bytes initiator_serial = hex_decode("0102030405060708");
    Bytes responder_serial = hex_decode("1112131415161718");
    p256::Scalar ca_private = scalar_from_u64(1); // Q_CA = G
    ecqv::TrustStore trust;
    ecqv::RevocationList revocation;
    ecqv::IssuedCertificate initiator_cert;
    ecqv::IssuedCertificate responder_cert;
};

World build_world() {
    World world;
    CHECK_EQ(world.trust.add_anchor(world.ca_eui, generator()), Error::Ok);

    world.initiator_cert = ecqv::issue_certificate(
        world.ca_eui, world.ca_private, world.initiator_eui,
        world.initiator_serial, scalar_from_u64(2), default_extensions());
    world.responder_cert = ecqv::issue_certificate(
        world.ca_eui, world.ca_private, world.responder_eui,
        world.responder_serial, scalar_from_u64(3), default_extensions());

    CHECK(world.initiator_cert.subject_public ==
          ecqv::verify_certificate(world.initiator_cert.wire, world.trust,
                                   nullptr)
              .value()
              .subject_public);
    return world;
}

EndpointConfig initiator_config(const World& world) {
    EndpointConfig config;
    config.role = Role::Initiator;
    config.static_private = world.initiator_cert.subject_private;
    config.own_certificate = world.initiator_cert.wire;
    config.trust = &world.trust;
    config.revocation = &world.revocation;
    return config;
}

EndpointConfig responder_config(const World& world) {
    EndpointConfig config;
    config.role = Role::Responder;
    config.static_private = world.responder_cert.subject_private;
    config.own_certificate = world.responder_cert.wire;
    config.trust = &world.trust;
    config.revocation = &world.revocation;
    return config;
}

struct DeterministicScalarRng {
    std::uint64_t state;
    explicit DeterministicScalarRng(std::uint64_t seed) : state(seed) {}

    p256::Scalar next() {
        for (;;) {
            std::array<std::uint8_t, 32> bytes{};
            for (std::size_t offset = 0; offset < 32; offset += 8) {
                state ^= state << 13;
                state ^= state >> 7;
                state ^= state << 17;
                store_be64(bytes.data() + offset, state);
            }
            p256::Scalar scalar = scalar_from_bytes(bytes.data());
            if (scalar_is_valid(scalar)) {
                return scalar;
            }
        }
    }
};

void test_sha256_hmac_vectors() {
    std::printf("[run] SHA-256 / HMAC-SHA-256 known-answer vectors\n");
    check_hex("sha256(\"\")", hex_encode(sha256(Bytes{})),
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check_hex("sha256(\"abc\")", hex_encode(sha256(bytes_from_string("abc"))),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    Bytes key(20, 0x0b);
    Bytes message = bytes_from_string("Hi There");
    check_hex("HMAC-SHA256 RFC4231 case 1",
              hex_encode(hmac_sha256(key, message)),
              "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    Bytes tag = hmac_sha256(key, message);
    CHECK(hmac_sha256_verify(key, message, tag));
    Bytes bad_tag = tag;
    bad_tag[0] ^= 0x01;
    CHECK(!hmac_sha256_verify(key, message, bad_tag));
    CHECK(!hmac_sha256_verify(key, message, Bytes(31, 0)));

    Bytes a = hex_decode("00112233445566778899aabbccddeeff");
    Bytes b = a;
    Bytes c = a;
    c[3] ^= 0xff;
    CHECK(ct_equal(a.data(), b.data(), a.size()));
    CHECK(!ct_equal(a.data(), c.data(), a.size()));
}

void test_p256_known_answers() {
    std::printf("[run] P-256 known-answer, compression and Jacobian scalar mul\n");
    AffinePoint g = generator();
    CHECK(!g.infinity);
    check_hex("Gx", hex_encode(g.x.data(), g.x.size()), GX_HEX);
    check_hex("Gy", hex_encode(g.y.data(), g.y.size()), GY_HEX);

    Bytes compressed_g = encode_compressed(g);
    check_hex("compressed G (prefix 03 + Gx)", hex_encode(compressed_g),
              std::string("03") + GX_HEX);
    Result<AffinePoint> rebuilt_g = decode_point(compressed_g);
    CHECK_OK(rebuilt_g);
    CHECK(rebuilt_g.value() == g);

    const char* nist_d_hex =
        "c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721";
    Scalar nist_d = scalar_from_bytes(hex_decode(nist_d_hex));
    AffinePoint nist_q = scalar_mul(g, nist_d.be.data());
    check_hex("NIST d*G Qx", hex_encode(nist_q.x.data(), 32),
              "60fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb6");
    check_hex("NIST d*G Qy", hex_encode(nist_q.y.data(), 32),
              "7903fe1008b8bc99a41ae9e95628bc64f2f1b20c2d7e9f5177a3c294d4462299");
    CHECK(is_on_curve(nist_q));

    AffinePoint two_g = scalar_mul(g, scalar_from_u64(2).be.data());
    check_hex("2G x", hex_encode(two_g.x.data(), 32),
              "7cf27b188d034f7e8a52380304b51ac3c08969e277f21b35a60b48fc47669978");
    check_hex("2G y", hex_encode(two_g.y.data(), 32),
              "07775510db8ed040293d9ac69f7430dbba7dade63ce982299e04b79d227873d1");

    AffinePoint n_g = scalar_mul(g, scalar_from_bytes(hex_decode(N_HEX)).be.data());
    CHECK(n_g.infinity);

    std::string n_minus_1_hex = std::string(N_HEX);
    n_minus_1_hex.back() = '0';
    AffinePoint n_minus_1_g =
        scalar_mul(g, scalar_from_bytes(hex_decode(n_minus_1_hex)).be.data());
    CHECK(point_add(g, n_minus_1_g).infinity);

    Scalar a = scalar_pattern(0x10);
    Scalar b = scalar_pattern(0x30);
    AffinePoint ag = scalar_mul(g, a.be.data());
    AffinePoint bg = scalar_mul(g, b.be.data());
    Scalar ab = scalar_add_mod_n(a, b);
    AffinePoint abg = scalar_mul(g, ab.be.data());
    CHECK(point_add(ag, bg) == abg);

    for (std::uint8_t start : {std::uint8_t(0x01), std::uint8_t(0x55),
                               std::uint8_t(0xa0), std::uint8_t(0xff)}) {
        Scalar scalar = scalar_pattern(start);
        AffinePoint point = scalar_mul(g, scalar.be.data());
        Bytes compressed = encode_compressed(point);
        Result<AffinePoint> restored = decode_point(compressed);
        CHECK_OK(restored);
        CHECK(restored.value() == point);
        Bytes uncompressed = encode_uncompressed(point);
        Result<AffinePoint> restored_un = decode_point(uncompressed);
        CHECK_OK(restored_un);
        CHECK(restored_un.value() == point);
    }
}

void test_p256_point_rejection() {
    std::printf("[run] illegal point encoding / range / curve rejection\n");
    Bytes out_of_range = raw_point_x_equals_p();
    CHECK_ERROR(decode_point(out_of_range), PointOutOfRange);

    Bytes off_curve = raw_point_xy_one();
    CHECK_ERROR(decode_point(off_curve), PointNotOnCurve);

    Bytes bad_prefix_compressed = hex_decode(std::string("04") + GX_HEX);
    CHECK_EQ(bad_prefix_compressed.size(), 33u);
    CHECK_ERROR(decode_point(bad_prefix_compressed), BadPointEncoding);

    Bytes truncated = hex_decode(std::string("04") + GX_HEX);
    truncated.resize(64);
    CHECK_ERROR(decode_point(truncated), BadPointEncoding);

    Bytes bad_uncompressed_prefix = hex_decode(
        std::string("02") + GX_HEX + GY_HEX);
    CHECK_EQ(bad_uncompressed_prefix.size(), 65u);
    CHECK_ERROR(decode_point(bad_uncompressed_prefix), BadPointEncoding);
}

void test_ecmqv_reference_vector() {
    std::printf("[run] ECMQV against independent BigInt reference vector\n");
    Scalar d_i = scalar_pattern(0x00);
    Scalar e_i = scalar_pattern(0x20);
    Scalar d_r = scalar_pattern(0x40);
    Scalar e_r = scalar_pattern(0x60);

    AffinePoint q_i = point_from_hex(
        "7a593180860c4037c83c12749845c8ee1424dd297fadcb895e358255d2c7d2b2",
        "a8ca25580f2626fe579062ff1b99ff91c24a0da06fb32b5be20148c9249f5650");
    AffinePoint e_pub_i = point_from_hex(
        "c6559d416dfb56af714f146d917c24abf818b2fb121604129649848230a2d258",
        "b2a6d82dc6c6734cf092ffaa9fc012f10f7008d3952a08d5797e85feaba5d977");
    AffinePoint q_r = point_from_hex(
        "68ec7cf08cd4106e43b14de895426522bd0a45150c027e45c7953434d747e7ba",
        "e3af39a88ebbee8679bb61e7845c3a89cb9b5a3237c3fdb0b0587dbaf415118d");
    AffinePoint e_pub_r = point_from_hex(
        "bf97d0ee1866aac6f80826ebadc42f3d81e1b6b8f298f5d3ebe7542b7cb483a7",
        "de8f14ddde9aa2e765b2e60ece60cfa1b095683a8f6f62af8bacee7f4dfa18ea");

    Result<Bytes> z_initiator = ecmqv::shared_secret(
        e_i, d_i, e_pub_i, e_pub_r, q_r);
    Result<Bytes> z_responder = ecmqv::shared_secret(
        e_r, d_r, e_pub_r, e_pub_i, q_i);
    CHECK_OK(z_initiator);
    CHECK_OK(z_responder);
    check_hex("ECMQV Z (initiator)", hex_encode(z_initiator.value()),
              "63d46027148ed7795b09f5b7040b4b176580e3c667d8f4656fe5d42640bae182");
    check_hex("ECMQV Z (responder)", hex_encode(z_responder.value()),
              "63d46027148ed7795b09f5b7040b4b176580e3c667d8f4656fe5d42640bae182");
    CHECK(z_initiator.value() == z_responder.value());
}

void test_ecqv_certificate_reconstruction() {
    std::printf("[run] ECQV parse, extension TLVs and Q_U = e*P_U + Q_CA\n");
    World world = build_world();
    const Bytes& wire = world.initiator_cert.wire;

    Result<ecqv::EcqvCertificate> parsed = ecqv::parse_certificate(wire);
    CHECK_OK(parsed);
    const ecqv::EcqvCertificate& cert = parsed.value();
    CHECK_EQ(cert.format_version, ecqv::CERT_FORMAT_VERSION);
    CHECK_EQ(cert.cert_type, ecqv::CERT_TYPE_ECQV_IMPLICIT);
    CHECK_EQ(cert.curve_id, p256::CURVE_ID_P256);
    CHECK_EQ(cert.hash_id, p256::HASH_ID_SHA256);
    CHECK(cert.issuer_eui == world.ca_eui);
    CHECK(cert.subject_eui == world.initiator_eui);
    CHECK_EQ(cert.serial, world.initiator_serial);
    CHECK_EQ(cert.extensions.size(), 3u);
    const Bytes* suite_ext = ecqv::find_extension(cert, ecqv::EXT_CBKE_SUITE);
    CHECK(suite_ext != nullptr && *suite_ext == hex_decode("0002"));
    const Bytes* profile_ext =
        ecqv::find_extension(cert, ecqv::EXT_PROFILE_ATTRIBUTES);
    CHECK(profile_ext != nullptr && profile_ext->size() == 10);
    CHECK(cert.encoded == wire);

    Bytes e = sha256(wire);
    AffinePoint expected_qu = point_add(
        scalar_mul(cert.reconstruction_point, e.data()), generator());
    CHECK(expected_qu == world.initiator_cert.subject_public);
    CHECK(!expected_qu.infinity && is_on_curve(expected_qu));

    AffinePoint private_public =
        scalar_mul(generator(), world.initiator_cert.subject_private.be.data());
    CHECK(private_public == world.initiator_cert.subject_public);

    Result<ecqv::VerifiedCertificate> verified =
        ecqv::verify_certificate(wire, world.trust, nullptr);
    CHECK_OK(verified);
    CHECK(verified.value().subject_public == expected_qu);
    CHECK_EQ(verified.value().reconstruction_hash, e);

    ecqv::RevocationList revoked_serial;
    revoked_serial.revoke_serial(world.initiator_serial);
    CHECK_ERROR(ecqv::verify_certificate(wire, world.trust, &revoked_serial),
                CertificateRevoked);

    ecqv::RevocationList revoked_subject;
    revoked_subject.revoke_subject(world.initiator_eui);
    CHECK_ERROR(ecqv::verify_certificate(wire, world.trust, &revoked_subject),
                CertificateRevoked);

    ecqv::TrustStore empty_trust;
    CHECK_ERROR(ecqv::verify_certificate(wire, empty_trust, nullptr),
                UntrustedIssuer);

    ecqv::TrustStore other_anchor;
    Eui64 other_eui = eui64_from_hex("0000000000000099");
    CHECK_EQ(other_anchor.add_anchor(other_eui, generator()), Error::Ok);
    CHECK_ERROR(ecqv::verify_certificate(wire, other_anchor, nullptr),
                UntrustedIssuer);

    Bytes truncated = wire;
    truncated.resize(wire.size() - 4);
    CHECK_ERROR(ecqv::parse_certificate(truncated), BadCertificate);

    Bytes trailing = wire;
    trailing.push_back(0x00);
    CHECK_ERROR(ecqv::parse_certificate(trailing), BadCertificate);

    Bytes bad_curve = wire;
    bad_curve[2] = 0x00;
    CHECK_ERROR(ecqv::parse_certificate(bad_curve), UnsupportedSuite);

    Bytes bad_ext_length = wire;
    std::uint16_t ext_len = load_be16(wire.data() + ecqv::FIXED_HEADER_BYTES - 2);
    store_be16(bad_ext_length.data() + ecqv::FIXED_HEADER_BYTES - 2,
               static_cast<std::uint16_t>(ext_len + 1));
    CHECK_ERROR(ecqv::parse_certificate(bad_ext_length), BadCertificate);
}

void test_bad_cert_point_prefix() {
    std::printf("[run] certificate carrying illegal compressed P_U prefix\n");
    World world = build_world();
    Bytes bad_prefix = world.initiator_cert.wire;
    bad_prefix[37] = 0x04; // OFF_PU = 37, claims 65-byte form inside 33 slots
    CHECK_ERROR(ecqv::parse_certificate(bad_prefix), BadPointEncoding);
}

void test_handshake_happy_path() {
    std::printf("[run] four-step CBKE ECMQV handshake consistency\n");
    World world = build_world();
    EndpointConfig i_cfg = initiator_config(world);
    EndpointConfig r_cfg = responder_config(world);
    Scalar e_i = scalar_pattern(0x20);
    Scalar e_r = scalar_pattern(0x60);

    HandshakeConfig handshake{i_cfg, r_cfg, e_i, e_r};
    Result<HandshakeOutcome> outcome = run_handshake(handshake);
    CHECK_OK(outcome);
    if (!outcome.ok()) {
        return;
    }

    const HandshakeOutcome& out = outcome.value();
    CHECK_EQ(out.initiate_wire.size(),
             4 + world.initiator_cert.wire.size() + 65);
    CHECK_EQ(out.ephemeral_wire.size(),
             4 + world.responder_cert.wire.size() + 65);
    CHECK_EQ(out.confirm_u_wire.size(), ecmqv::CONFIRM_MAC_BYTES);
    CHECK_EQ(out.confirm_v_wire.size(), ecmqv::CONFIRM_MAC_BYTES);
    CHECK_EQ(out.initiator_keys.mac_key.size(), ecmqv::MAC_KEY_BYTES);
    CHECK_EQ(out.initiator_keys.key_data.size(), ecmqv::KEY_DATA_BYTES);
    CHECK(out.initiator_keys.mac_key == out.responder_keys.mac_key);
    CHECK(out.initiator_keys.key_data == out.responder_keys.key_data);
    CHECK(out.initiator_mac_u.size() == 32);
    CHECK(out.responder_mac_v.size() == 32);
    CHECK(out.initiator_mac_u != out.responder_mac_v);

    auto initiator = CbkeEndpoint::create(i_cfg);
    auto responder = CbkeEndpoint::create(r_cfg);
    CHECK_OK(initiator);
    CHECK_OK(responder);

    Result<Bytes> m1 = initiator.value().build_initiate_with_ephemeral(e_i);
    CHECK_OK(m1);
    CHECK_EQ(initiator.value().state(), CbkeState::InitiateSent);
    CHECK_EQ(responder.value().handle_initiate(m1.value()), Error::Ok);
    CHECK_EQ(responder.value().state(), CbkeState::InitiateReceived);
    CHECK(responder.value().peer_eui() == world.initiator_eui);

    Result<Bytes> m2 = responder.value().build_ephemeral_with_ephemeral(e_r);
    CHECK_OK(m2);
    CHECK_EQ(responder.value().state(), CbkeState::EphemeralSent);
    CHECK_EQ(initiator.value().key_material().error(), Error::StateViolation);

    Result<Bytes> m3 = initiator.value().handle_ephemeral(m2.value());
    CHECK_OK(m3);
    CHECK_EQ(initiator.value().state(), CbkeState::ConfirmUSent);
    CHECK_EQ(initiator.value().key_material().error(), Error::StateViolation);

    Result<Bytes> m4 = responder.value().handle_confirm_u(m3.value());
    CHECK_OK(m4);
    CHECK_EQ(responder.value().state(), CbkeState::Established);
    Result<ecmqv::KeyMaterial> r_keys = responder.value().key_material();
    CHECK_OK(r_keys);

    CHECK_EQ(initiator.value().handle_confirm_v(m4.value()), Error::Ok);
    CHECK_EQ(initiator.value().state(), CbkeState::Established);
    Result<ecmqv::KeyMaterial> i_keys = initiator.value().key_material();
    CHECK_OK(i_keys);
    CHECK(i_keys.value().key_data == r_keys.value().key_data);
    CHECK(i_keys.value().mac_key == r_keys.value().mac_key);
    CHECK(initiator.value().mac_u() == m3.value());
    CHECK(responder.value().mac_v() == m4.value());
}

void test_randomized_handshakes() {
    std::printf("[run] 24 randomized ECQV+ECMQV handshakes\n");
    DeterministicScalarRng rng(0xCB9E20261208ULL);
    Eui64 ca_eui = eui64_from_hex("ca010000000000aa");
    p256::Scalar ca_private = rng.next();
    ecqv::TrustStore trust;
    CHECK_EQ(trust.add_anchor(ca_eui, scalar_mul(generator(), ca_private.be.data())),
             Error::Ok);

    for (int iteration = 0; iteration < 24; ++iteration) {
        Eui64 i_eui = eui64_from_hex(
            std::string("02") + hex_encode(Bytes{static_cast<std::uint8_t>(iteration)
                                                 , 0x11, 0x22, 0x33, 0x44, 0x55, 0x66}));
        Eui64 r_eui = eui64_from_hex(
            std::string("02") + hex_encode(Bytes{static_cast<std::uint8_t>(0x80 + iteration)
                                                 , 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee}));
        Bytes i_serial = hex_decode(
            hex_encode(Bytes{static_cast<std::uint8_t>(iteration + 1), 2, 3, 4, 5, 6, 7, 8}));
        Bytes r_serial = hex_decode(
            hex_encode(Bytes{9, 10, 11, 12, 13, 14, 15,
                              static_cast<std::uint8_t>(iteration + 0x20)}));

        ecqv::IssuedCertificate ci = ecqv::issue_certificate(
            ca_eui, ca_private, i_eui, i_serial, rng.next(),
            default_extensions());
        ecqv::IssuedCertificate cr = ecqv::issue_certificate(
            ca_eui, ca_private, r_eui, r_serial, rng.next(),
            default_extensions());

        EndpointConfig i_cfg;
        i_cfg.role = Role::Initiator;
        i_cfg.static_private = ci.subject_private;
        i_cfg.own_certificate = ci.wire;
        i_cfg.trust = &trust;
        EndpointConfig r_cfg;
        r_cfg.role = Role::Responder;
        r_cfg.static_private = cr.subject_private;
        r_cfg.own_certificate = cr.wire;
        r_cfg.trust = &trust;

        HandshakeConfig hc{i_cfg, r_cfg, rng.next(), rng.next()};
        Result<HandshakeOutcome> outcome = run_handshake(hc);
        if (!outcome.ok()) {
            ++g_failures;
            std::printf("  [FAIL] randomized handshake %d: %s\n", iteration,
                        error_string(outcome.error()));
            continue;
        }
        CHECK(outcome.value().initiator_keys.key_data ==
              outcome.value().responder_keys.key_data);
        CHECK(outcome.value().initiator_keys.mac_key ==
              outcome.value().responder_keys.mac_key);
    }
}

void test_reflection_attack() {
    std::printf("[run] reflection attack (peer echoes our ephemeral key)\n");
    World world = build_world();
    EndpointConfig i_cfg = initiator_config(world);
    EndpointConfig r_cfg = responder_config(world);
    Scalar e_i = scalar_pattern(0x20);

    auto initiator = CbkeEndpoint::create(i_cfg).value();
    auto responder = CbkeEndpoint::create(r_cfg).value();

    Result<Bytes> m1 = initiator.build_initiate_with_ephemeral(e_i);
    CHECK_OK(m1);
    CHECK_EQ(responder.handle_initiate(m1.value()), Error::Ok);

    // Malicious/buggy responder sends E_R = E_I (the initiator's own key).
    Result<Bytes> echoed = responder.build_ephemeral_with_ephemeral(e_i);
    CHECK_OK(echoed);
    Result<Bytes> verdict = initiator.handle_ephemeral(echoed.value());
    CHECK_ERROR(verdict, ReflectionAttack);
    CHECK_EQ(initiator.state(), CbkeState::Failed);
    CHECK_EQ(initiator.last_error(), Error::ReflectionAttack);
    CHECK_ERROR(initiator.key_material(), StateViolation);
}

void test_invalid_ephemeral_points() {
    std::printf("[run] invalid / out-of-range / off-curve ephemeral points\n");
    World world = build_world();
    EndpointConfig i_cfg = initiator_config(world);
    EndpointConfig r_cfg = responder_config(world);
    Scalar e_i = scalar_pattern(0x20);
    Scalar e_r = scalar_pattern(0x60);

    auto initiator = CbkeEndpoint::create(i_cfg).value();
    auto responder = CbkeEndpoint::create(r_cfg).value();
    Bytes m1 = initiator.build_initiate_with_ephemeral(e_i).value();
    CHECK_EQ(responder.handle_initiate(m1), Error::Ok);
    Bytes m2 = responder.build_ephemeral_with_ephemeral(e_r).value();
    const std::size_t point_offset = m2.size() - 65;

    Bytes range_point = raw_point_x_equals_p();
    Bytes mutated_range = m2;
    std::memcpy(mutated_range.data() + point_offset, range_point.data(), 65);
    auto i_range = CbkeEndpoint::create(i_cfg).value();
    i_range.build_initiate_with_ephemeral(e_i);
    CHECK_ERROR(i_range.handle_ephemeral(mutated_range), PointOutOfRange);

    Bytes curve_point = raw_point_xy_one();
    Bytes mutated_curve = m2;
    std::memcpy(mutated_curve.data() + point_offset, curve_point.data(), 65);
    auto i_curve = CbkeEndpoint::create(i_cfg).value();
    i_curve.build_initiate_with_ephemeral(e_i);
    CHECK_ERROR(i_curve.handle_ephemeral(mutated_curve), PointNotOnCurve);

    Bytes mutated_prefix = m2;
    mutated_prefix[point_offset] = 0x02;
    auto i_prefix = CbkeEndpoint::create(i_cfg).value();
    i_prefix.build_initiate_with_ephemeral(e_i);
    CHECK_ERROR(i_prefix.handle_ephemeral(mutated_prefix), BadPointEncoding);

    // Invalid ephemeral point carried in step 1 (Initiate) as well.
    Bytes bad_initiate = m1;
    std::size_t initiate_point_offset = bad_initiate.size() - 65;
    std::memcpy(bad_initiate.data() + initiate_point_offset, curve_point.data(), 65);
    auto r_bad = CbkeEndpoint::create(r_cfg).value();
    CHECK_STATUS(r_bad.handle_initiate(bad_initiate), PointNotOnCurve);
}

void test_untrusted_issuer_and_revocation_handshake() {
    std::printf("[run] untrusted issuer and revoked certificate interception\n");
    World world = build_world();

    // A second, evil CA with its own anchor absent from the responder store.
    Eui64 evil_ca_eui = eui64_from_hex("dead00000000beef");
    p256::Scalar evil_ca_priv = scalar_from_u64(0x42);
    ecqv::IssuedCertificate evil_i = ecqv::issue_certificate(
        evil_ca_eui, evil_ca_priv, world.initiator_eui,
        world.initiator_serial, scalar_from_u64(7), default_extensions());

    EndpointConfig r_cfg = responder_config(world);
    auto responder = CbkeEndpoint::create(r_cfg).value();

    cbke_wire::InitiateMessage evil_message;
    evil_message.certificate = evil_i.wire;
    evil_message.ephemeral = generator();
    Bytes evil_initiate = cbke_wire::encode_initiate(evil_message).value();
    CHECK_STATUS(responder.handle_initiate(evil_initiate), UntrustedIssuer);
    CHECK_EQ(responder.state(), CbkeState::Failed);

    // Revoked initiator certificate against the trusted CA.
    ecqv::RevocationList revocation;
    revocation.revoke_serial(world.initiator_serial);
    EndpointConfig r_rev = responder_config(world);
    r_rev.revocation = &revocation;
    auto r_revoked = CbkeEndpoint::create(r_rev).value();
    EndpointConfig i_cfg = initiator_config(world);
    auto initiator = CbkeEndpoint::create(i_cfg).value();
    Bytes m1 = initiator.build_initiate_with_ephemeral(scalar_pattern(0x20)).value();
    CHECK_STATUS(r_revoked.handle_initiate(m1), CertificateRevoked);
}

void test_eui_tamper_and_mac_binding() {
    std::printf("[run] EUI-64 tampering / unknown-key-share MAC binding\n");
    World world = build_world();
    EndpointConfig i_cfg = initiator_config(world);
    EndpointConfig r_cfg = responder_config(world);
    Scalar e_i = scalar_pattern(0x20);
    Scalar e_r = scalar_pattern(0x60);

    auto initiator = CbkeEndpoint::create(i_cfg).value();
    auto responder = CbkeEndpoint::create(r_cfg).value();
    Bytes m1 = initiator.build_initiate_with_ephemeral(e_i).value();

    // Flip the first subject-EUI byte inside the certificate embedded in m1
    // (payload: u16 suite + u16 cert_len; cert subject EUI at cert offset 20).
    Bytes tampered_m1 = m1;
    std::size_t subject_eui_offset = 4 + 20;
    tampered_m1[subject_eui_offset] ^= 0xff;
    CHECK(tampered_m1[subject_eui_offset] != m1[subject_eui_offset]);

    CHECK_EQ(responder.handle_initiate(tampered_m1), Error::Ok);
    CHECK(responder.peer_eui() != world.initiator_eui);

    Bytes m2 = responder.build_ephemeral_with_ephemeral(e_r).value();
    Result<Bytes> m3_result = initiator.handle_ephemeral(m2);
    CHECK_OK(m3_result);

    // Responder derives a different transcript/Z because the EUI and the
    // hashed certificate bytes were altered; MacU cannot validate.
    Result<Bytes> verdict = responder.handle_confirm_u(m3_result.value());
    CHECK_ERROR(verdict, MacVerificationFailed);
    CHECK_EQ(responder.state(), CbkeState::Failed);
    CHECK_ERROR(responder.key_material(), StateViolation);

    // Tag tampering on an otherwise honest flow.
    World honest = build_world();
    auto i2 = CbkeEndpoint::create(initiator_config(honest)).value();
    auto r2 = CbkeEndpoint::create(responder_config(honest)).value();
    Bytes h1 = i2.build_initiate_with_ephemeral(e_i).value();
    CHECK_EQ(r2.handle_initiate(h1), Error::Ok);
    Bytes h2 = r2.build_ephemeral_with_ephemeral(e_r).value();
    Bytes h3 = i2.handle_ephemeral(h2).value();
    Bytes bad_mac_u = h3;
    bad_mac_u[10] ^= 0x01;
    CHECK_ERROR(r2.handle_confirm_u(bad_mac_u), MacVerificationFailed);

    // Direction labels separate MacU from MacV: feeding MacU as MacV fails.
    auto i3 = CbkeEndpoint::create(initiator_config(honest)).value();
    auto r3 = CbkeEndpoint::create(responder_config(honest)).value();
    Bytes k1 = i3.build_initiate_with_ephemeral(e_i).value();
    CHECK_EQ(r3.handle_initiate(k1), Error::Ok);
    Bytes k2 = r3.build_ephemeral_with_ephemeral(e_r).value();
    Bytes k3 = i3.handle_ephemeral(k2).value(); // MacU
    CHECK_STATUS(i3.handle_confirm_v(k3), MacVerificationFailed);
    CHECK_EQ(i3.state(), CbkeState::Failed);
}

void test_state_machine_transitions() {
    std::printf("[run] state-machine ordering and early key export guards\n");
    World world = build_world();
    EndpointConfig i_cfg = initiator_config(world);
    EndpointConfig r_cfg = responder_config(world);
    Scalar e_i = scalar_pattern(0x20);
    Scalar e_r = scalar_pattern(0x60);
    Bytes dummy_mac(32, 0x00);

    // Out-of-order / wrong-role probes on disposable guard endpoints.
    auto guard_i = CbkeEndpoint::create(i_cfg).value();
    auto guard_r = CbkeEndpoint::create(r_cfg).value();

    CHECK_ERROR(guard_i.key_material(), StateViolation);
    CHECK_ERROR(guard_r.key_material(), StateViolation);
    CHECK_STATUS(guard_i.handle_confirm_v(dummy_mac), StateViolation);
    CHECK_STATUS(guard_i.handle_initiate(Bytes{}), StateViolation);
    CHECK_ERROR(guard_r.handle_confirm_u(dummy_mac), StateViolation);
    CHECK_ERROR(guard_r.handle_ephemeral(Bytes{}), StateViolation);
    CHECK_ERROR(guard_i.key_material(), StateViolation);
    CHECK_ERROR(guard_r.key_material(), StateViolation);

    // Ordered happy flow on fresh endpoints; key export stays gated until
    // the local party has verified the peer confirmation.
    auto i = CbkeEndpoint::create(i_cfg).value();
    auto r = CbkeEndpoint::create(r_cfg).value();
    CHECK_EQ(i.state(), CbkeState::Idle);
    CHECK_EQ(r.state(), CbkeState::Idle);
    CHECK_ERROR(i.key_material(), StateViolation);
    CHECK_ERROR(r.key_material(), StateViolation);

    Bytes m1 = i.build_initiate_with_ephemeral(e_i).value();
    CHECK_ERROR(i.key_material(), StateViolation);
    CHECK_ERROR(i.build_initiate_with_ephemeral(e_i), StateViolation);

    CHECK_EQ(r.handle_initiate(m1), Error::Ok);
    CHECK_ERROR(r.key_material(), StateViolation);
    CHECK_ERROR(r.handle_confirm_u(dummy_mac), StateViolation);

    Bytes m2 = r.build_ephemeral_with_ephemeral(e_r).value();
    CHECK_ERROR(r.key_material(), StateViolation);

    Bytes m3 = i.handle_ephemeral(m2).value();
    CHECK_EQ(i.state(), CbkeState::ConfirmUSent);
    CHECK_ERROR(i.key_material(), StateViolation);

    Bytes m4 = r.handle_confirm_u(m3).value();
    CHECK_EQ(r.state(), CbkeState::Established);
    CHECK_OK(r.key_material());

    CHECK_EQ(i.handle_confirm_v(m4), Error::Ok);
    CHECK_EQ(i.state(), CbkeState::Established);
    Result<ecmqv::KeyMaterial> keys = i.key_material();
    CHECK_OK(keys);
    CHECK_EQ(keys.value().key_data.size(), 16u);

    // Terminal states reject further transitions.
    CHECK_STATUS(i.handle_confirm_v(m4), StateViolation);
    CHECK_ERROR(r.handle_confirm_u(m3), StateViolation);
}

void test_wire_codec_and_framing() {
    std::printf("[run] binary wire codecs and framing\n");
    World world = build_world();
    AffinePoint ephemeral = generator();
    cbke_wire::InitiateMessage initiate;
    initiate.certificate = world.initiator_cert.wire;
    initiate.ephemeral = ephemeral;
    Result<Bytes> initiate_wire = cbke_wire::encode_initiate(initiate);
    CHECK_OK(initiate_wire);
    Result<cbke_wire::InitiateMessage> decoded_initiate =
        cbke_wire::decode_initiate(initiate_wire.value());
    CHECK_OK(decoded_initiate);
    CHECK(decoded_initiate.value().certificate == initiate.certificate);
    CHECK(decoded_initiate.value().ephemeral == ephemeral);
    CHECK_EQ(decoded_initiate.value().suite, ecqv::CBKE_SUITE_P256_SHA256);

    cbke_wire::EphemeralMessage ephemeral_message;
    ephemeral_message.certificate = world.responder_cert.wire;
    ephemeral_message.ephemeral = scalar_mul(generator(),
                                            scalar_pattern(0x60).be.data());
    Result<Bytes> ephemeral_wire = cbke_wire::encode_ephemeral(ephemeral_message);
    CHECK_OK(ephemeral_wire);
    Result<cbke_wire::EphemeralMessage> decoded_ephemeral =
        cbke_wire::decode_ephemeral(ephemeral_wire.value());
    CHECK_OK(decoded_ephemeral);
    CHECK(decoded_ephemeral.value().ephemeral == ephemeral_message.ephemeral);

    Bytes mac(32, 0x77);
    CHECK(cbke_wire::decode_confirm(cbke_wire::encode_confirm(mac)).value() == mac);
    CHECK_ERROR(cbke_wire::decode_confirm(Bytes(31, 0)), InvalidEncoding);

    for (auto type : {cbke_wire::WireType::Initiate, cbke_wire::WireType::Ephemeral,
                      cbke_wire::WireType::ConfirmU, cbke_wire::WireType::ConfirmV}) {
        Bytes payload = hex_decode("01020304");
        Bytes framed = cbke_wire::frame_message(type, payload);
        Result<cbke_wire::FramedMessage> decoded = cbke_wire::unframe_message(framed);
        CHECK_OK(decoded);
        CHECK(decoded.value().type == type);
        CHECK(decoded.value().payload == payload);
    }
    CHECK_ERROR(cbke_wire::unframe_message(Bytes{0x01, 0x00}), InvalidEncoding);
    Bytes bad_frame = cbke_wire::frame_message(cbke_wire::WireType::ConfirmU,
                                               Bytes(10, 0x00));
    bad_frame.pop_back();
    CHECK_ERROR(cbke_wire::unframe_message(bad_frame), InvalidEncoding);

    CHECK_EQ(eui64_to_hex(world.ca_eui), "cafe000000000001");
}

} // namespace

int main() {
    std::printf("CBKE C++17 library unit tests\n");
    test_sha256_hmac_vectors();
    test_p256_known_answers();
    test_p256_point_rejection();
    test_ecmqv_reference_vector();
    test_ecqv_certificate_reconstruction();
    test_bad_cert_point_prefix();
    test_handshake_happy_path();
    test_randomized_handshakes();
    test_reflection_attack();
    test_invalid_ephemeral_points();
    test_untrusted_issuer_and_revocation_handshake();
    test_eui_tamper_and_mac_binding();
    test_state_machine_transitions();
    test_wire_codec_and_framing();

    std::printf("\n========================================\n");
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    std::printf("========================================\n");
    return g_failures == 0 ? 0 : 1;
}
