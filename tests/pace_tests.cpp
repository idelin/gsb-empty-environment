// Self-contained C++17 test suite for the PACE state machine.
//
// The tests drive the real PcdPace state machine against a FakePICC oracle
// that implements the chip side using the same injected cryptographic
// provider (real SHA-256 / AES-CBC / AES-CMAC / secp256r1 reference code in
// fake_crypto.cpp).  Covered scenarios:
//   - full legal 4-step PACE-ECDH-GM-AES-CBC-CMAC handshake for 128/192/256
//   - primitive known-answer tests (SHA-256, AES, CMAC RFC 4493, P-256
//     ECDH cross-checked against a LibreSSL-generated vector)
//   - OID whitelist and explicit 3DES downgrade rejection
//   - strict DER / non-canonical 7C rejection
//   - illegal / infinity curve point rejection and G' == infinity abort
//   - reflection public key rejection (84 == 83)
//   - T_PICC tampering and bad token length
//   - step reordering and post-completion reuse
//   - wrong password (K_pi mismatch) token failure
//   - replay guard and per-session key freshness

#include "fake_crypto.hpp"
#include "mini_test.hpp"

#include "pace/pace.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace pace;
using pace_test::TestCrypto;

namespace {

Bytes H(const std::string& hex) {
    return hex_decode(hex);
}

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes result;
    std::size_t total = 0;
    for (const Bytes& part : parts) {
        total += part.size();
    }
    result.reserve(total);
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

const std::string kPassword123456 = "313233343536";  // "123456"
const std::string kPassword654321 = "363534333231";  // "654321"

const char* kP256OrderHex =
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551";
const char* kP256MinusOneHex =
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550";

std::vector<AuthField> one_field(std::uint8_t tag, Bytes value) {
    std::vector<AuthField> fields;
    fields.emplace_back(tag, std::move(value));
    return fields;
}

// ---------------------------------------------------------------------------
// Fake PICC (chip side) oracle
// ---------------------------------------------------------------------------

struct FakePicc {
    TestCrypto* crypto;
    CryptoCallbacks* cb;
    Bytes oid;
    std::size_t key_len;
    Bytes k_pi;

    Bytes nonce_s;
    Bytes encrypted_nonce;
    Bytes map_sk;
    Bytes map_pk;
    Bytes eph_sk;
    Bytes eph_pk;
    Bytes ks_enc;
    Bytes ks_mac;
    Bytes token_picc;
    bool pcd_token_verified = false;

    FakePicc(TestCrypto* c, CryptoCallbacks* callbacks, Bytes oid_,
             std::size_t key_length, Bytes k_pi_)
        : crypto(c),
          cb(callbacks),
          oid(std::move(oid_)),
          key_len(key_length),
          k_pi(std::move(k_pi_)) {}

    Bytes step1(const Bytes& command_7c) {
        AuthData auth;
        if (parse_auth_message(command_7c, auth) != PaceError::Ok ||
            !auth.fields.empty()) {
            return Bytes();
        }
        nonce_s.assign(16, 0);
        crypto->random_bytes(nonce_s.data(), nonce_s.size());
        encrypted_nonce.resize(16);
        const std::uint8_t zero_iv[16] = {};
        if (!cb->aes_cbc_encrypt(k_pi.data(), k_pi.size(), zero_iv,
                                 nonce_s.data(), nonce_s.size(),
                                 encrypted_nonce.data(), cb->user)) {
            return Bytes();
        }
        return encode_auth_message(one_field(kTagEncryptedNonce,
                                             encrypted_nonce));
    }

    Bytes step2(const Bytes& command_7c) {
        AuthData auth;
        if (parse_auth_message(command_7c, auth) != PaceError::Ok) {
            return Bytes();
        }
        const Bytes* pcd_map_key = auth.find(kTagMappingKeyPcd);
        if (pcd_map_key == nullptr ||
            !crypto->point_check(pcd_map_key->data(), pcd_map_key->size())) {
            return Bytes();
        }

        map_sk = crypto->random_scalar32();
        map_pk = crypto->multiply(map_sk);  // SK * G
        Bytes shared_h = crypto->multiply(map_sk, *pcd_map_key);
        Bytes s_g = crypto->multiply(nonce_s);
        Bytes mapped_base = crypto->add_points(s_g, shared_h);
        if (mapped_base.empty()) {
            return Bytes();
        }

        eph_sk = crypto->random_scalar32();
        eph_pk = crypto->multiply(eph_sk, mapped_base);  // SK2 * G'
        return encode_auth_message(one_field(kTagMappingKeyPicc, map_pk));
    }

    Bytes step3(const Bytes& command_7c) {
        AuthData auth;
        if (parse_auth_message(command_7c, auth) != PaceError::Ok) {
            return Bytes();
        }
        const Bytes* pcd_eph_key = auth.find(kTagEphemeralKeyPcd);
        if (pcd_eph_key == nullptr ||
            !crypto->point_check(pcd_eph_key->data(), pcd_eph_key->size())) {
            return Bytes();
        }
        if (*pcd_eph_key == eph_pk) {
            return Bytes();  // reflection
        }

        Bytes shared_point = crypto->multiply(eph_sk, *pcd_eph_key);
        if (shared_point.size() != 65) {
            return Bytes();
        }
        // Standard ECDH shared secret is the x-coordinate only (SEC1 point
        // is 0x04 || X(32) || Y(32) for P-256).
        Bytes shared_x(shared_point.begin() + 1,
                       shared_point.begin() + 1 + 32);
        PaceError error = derive_session_keys(*cb, shared_x, nonce_s, key_len,
                                              ks_enc, ks_mac);
        if (error != PaceError::Ok) {
            return Bytes();
        }
        // T_PICC is computed over the 7F49 DO containing the OID and the
        // ephemeral key received from the PCD (tag 83).
        error = compute_auth_token(*cb, ks_mac, oid, *pcd_eph_key,
                                   token_picc);
        if (error != PaceError::Ok) {
            return Bytes();
        }
        return encode_auth_message(one_field(kTagEphemeralKeyPicc, eph_pk));
    }

    Bytes step4(const Bytes& command_7c) {
        AuthData auth;
        if (parse_auth_message(command_7c, auth) != PaceError::Ok) {
            return Bytes();
        }
        const Bytes* pcd_token = auth.find(kTagAuthTokenPcd);
        if (pcd_token == nullptr || pcd_token->size() != 8) {
            return Bytes();
        }
        // The PCD built T_PCD over the key the PICC sent (tag 84 = eph_pk).
        PaceError error = verify_auth_token(*cb, ks_mac, oid, eph_pk,
                                             *pcd_token);
        pcd_token_verified = (error == PaceError::Ok);
        return encode_auth_message(one_field(kTagAuthTokenPicc, token_picc));
    }
};

// ---------------------------------------------------------------------------
// Driver owning the crypto backend, callbacks, PCD session and PICC oracle.
// ---------------------------------------------------------------------------

struct Driver {
    TestCrypto crypto;
    CryptoCallbacks cb;
    Bytes oid;
    std::size_t key_len;
    Bytes password;
    Bytes k_pi;
    std::unique_ptr<PcdPace> pcd;
    std::unique_ptr<FakePicc> picc;

    Bytes c1;
    Bytes r1;
    Bytes c2;
    Bytes r2;
    Bytes c3;
    Bytes r3;
    Bytes c4;
    Bytes r4;

    Driver(Bytes oid_, std::size_t key_length, Bytes password_)
        : oid(std::move(oid_)),
          key_len(key_length),
          password(std::move(password_)) {
        cb = crypto.callbacks();
        PaceError error = PaceError::Ok;
        k_pi = derive_kpi(cb, password, key_len, error);
        PACE_CHECK_EQ(static_cast<int>(error),
                      static_cast<int>(PaceError::Ok));

        PcdConfig config;
        config.oid_content = oid;
        config.k_pi = k_pi;
        config.curve_coord_bytes = 32;
        config.crypto = &cb;
        pcd = std::make_unique<PcdPace>(config, error);
        PACE_CHECK_EQ(static_cast<int>(error),
                      static_cast<int>(PaceError::Ok));
        picc = std::make_unique<FakePicc>(&crypto, &cb, oid, key_len, k_pi);
    }

    void run_step1() {
        c1 = pcd->initial_command();
        r1 = picc->step1(c1);
        PACE_CHECK(!r1.empty());
        PaceError error = pcd->process_response(r1, c2);
        PACE_CHECK_EQ(static_cast<int>(error),
                      static_cast<int>(PaceError::Ok));
    }

    void run_step2() {
        r2 = picc->step2(c2);
        PACE_CHECK(!r2.empty());
        PaceError error = pcd->process_response(r2, c3);
        PACE_CHECK_EQ(static_cast<int>(error),
                      static_cast<int>(PaceError::Ok));
    }

    void run_step3() {
        r3 = picc->step3(c3);
        PACE_CHECK(!r3.empty());
        PaceError error = pcd->process_response(r3, c4);
        PACE_CHECK_EQ(static_cast<int>(error),
                      static_cast<int>(PaceError::Ok));
    }

    void run_step4() {
        r4 = picc->step4(c4);
        PACE_CHECK(picc->pcd_token_verified);
        Bytes done;
        PaceError error = pcd->process_response(r4, done);
        PACE_CHECK_EQ(static_cast<int>(error),
                      static_cast<int>(PaceError::Ok));
        PACE_CHECK(pcd->completed());
        PACE_CHECK(done.empty());
    }
};

void check_every_message_canonical(const Driver& driver) {
    const Bytes* messages[] = {&driver.c1, &driver.r1, &driver.c2,
                               &driver.r2, &driver.c3, &driver.r3,
                               &driver.c4, &driver.r4};
    for (const Bytes* message : messages) {
        AuthData auth;
        PACE_CHECK(parse_auth_message(*message, auth) == PaceError::Ok);
    }
}

void run_happy_suite(const Bytes& oid, std::size_t key_len,
                     const std::string& password_hex) {
    Driver driver(oid, key_len, H(password_hex));
    driver.run_step1();
    driver.run_step2();
    driver.run_step3();
    driver.run_step4();
    check_every_message_canonical(driver);

    PACE_CHECK(driver.pcd->completed());
    PACE_CHECK(driver.picc->pcd_token_verified);
    PACE_CHECK_EQ(driver.pcd->ks_enc().size(), key_len);
    PACE_CHECK_EQ(driver.pcd->ks_mac().size(), key_len);
    PACE_CHECK(driver.pcd->ks_enc() == driver.picc->ks_enc);
    PACE_CHECK(driver.pcd->ks_mac() == driver.picc->ks_mac);

    // The two directional tokens must differ because each is bound to the
    // other party's ephemeral key in the 7F49 template.
    AuthData token_command;
    PACE_CHECK(parse_auth_message(driver.c4, token_command) ==
               PaceError::Ok);
    const Bytes* t_pcd = token_command.find(kTagAuthTokenPcd);
    PACE_CHECK(t_pcd != nullptr && t_pcd->size() == 8);
    PACE_CHECK(driver.picc->token_picc.size() == 8);
    PACE_CHECK(*t_pcd != driver.picc->token_picc);

    // Session keys must not be retrievable from a fresh failed session.
    Driver failed(oid, key_len, H(password_hex));
    PACE_CHECK(!failed.pcd->completed());
    PACE_CHECK(failed.pcd->ks_mac().empty());
}

}  // namespace

// ---------------------------------------------------------------------------
// Primitive known-answer tests (prove the injected reference crypto is real)
// ---------------------------------------------------------------------------

PACE_TEST(primitive_known_answers) {
    TestCrypto crypto;

    std::uint8_t digest[32];
    const std::uint8_t empty_byte = 0;
    crypto.sha256(&empty_byte, 0, digest);
    PACE_CHECK(hex_encode(digest, 32) ==
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const char* abc = "abc";
    crypto.sha256(reinterpret_cast<const std::uint8_t*>(abc), 3, digest);
    PACE_CHECK(hex_encode(digest, 32) ==
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const std::uint8_t zero_iv[16] = {};
    Bytes aes128_key = H("000102030405060708090a0b0c0d0e0f");
    Bytes aes_block = H("00112233445566778899aabbccddeeff");
    Bytes aes_ct(16);
    PACE_CHECK(crypto.aes_cbc_encrypt(aes128_key.data(), 16, zero_iv,
                                      aes_block.data(), 16, aes_ct.data()));
    PACE_CHECK(hex_encode(aes_ct) == "69c4e0d86a7b0430d8cdb78070b4c55a");
    Bytes aes_pt(16);
    PACE_CHECK(crypto.aes_cbc_decrypt(aes128_key.data(), 16, zero_iv,
                                     aes_ct.data(), 16, aes_pt.data()));
    PACE_CHECK(aes_pt == aes_block);

    Bytes aes256_key =
        H("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    Bytes aes256_ct(16);
    PACE_CHECK(crypto.aes_cbc_encrypt(aes256_key.data(), 32, zero_iv,
                                      aes_block.data(), 16,
                                      aes256_ct.data()));
    PACE_CHECK(hex_encode(aes256_ct) == "8ea2b7ca516745bfeafc49904b496089");

    Bytes cmac_key = H("2b7e151628aed2a6abf7158809cf4f3c");
    std::uint8_t mac[16];
    crypto.cmac(cmac_key.data(), 16, nullptr, 0, mac);
    PACE_CHECK(hex_encode(mac, 16) ==
               "bb1d6929e95937287fa37d129b756746");  // RFC 4493 len = 0
    Bytes cmac_msg16 = H("6bc1bee22e409f96e93d7e117393172a");
    crypto.cmac(cmac_key.data(), 16, cmac_msg16.data(), cmac_msg16.size(),
                mac);
    PACE_CHECK(hex_encode(mac, 16) == "070a16b46b4d4144f79bdd9dd04a287c");
    Bytes cmac_msg40 = H(
        "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    crypto.cmac(cmac_key.data(), 16, cmac_msg40.data(), cmac_msg40.size(),
                mac);
    PACE_CHECK(hex_encode(mac, 16) == "dfa66747de9ae63030ca32611497c827");

    // secp256r1 generator is on curve and has order n.
    Bytes generator = TestCrypto::generator_point();
    PACE_CHECK(generator.size() == 65 && generator[0] == 0x04);
    PACE_CHECK(crypto.point_check(generator.data(), generator.size()));
    Bytes order = H(kP256OrderHex);
    PACE_CHECK(crypto.multiply(order).empty());

    // ECDH cross-check against a vector produced by LibreSSL (openssl pkeyutl).
    Bytes da = H("03d3d1e309539bf11169f16f04c00dab9e95e4275783d8f5118ca3ae5910"
                 "bef2");
    Bytes qa = H(
        "04e18df45dc65421ab3f46d45c9fbf817a5fea40cd40ef57c1782feac43b4a4"
        "6816af1e48a9b7ae83b8e58531ea32aa3dbc0237293102cf4ccb0b2a48d4967"
        "8f80");
    PACE_CHECK(crypto.multiply(da) == qa);

    Bytes db = H("00f678510f015cb7f82ceb4aa53795a41950345e27f5d81636d61f22b510"
                 "56cb8a");
    Bytes qb = H(
        "04da9b96f488eec729a85808f177db0dd7f91c5de737f1626964433def040ea7"
        "67"
        "e64802d99b35c79d9f947dd16370a6a9decd0b3ffcb517e658e9722d4d7ad973");
    Bytes ecdh_ab = crypto.multiply(da, qb);
    PACE_CHECK(ecdh_ab.size() == 65);
    PACE_CHECK(hex_encode(ecdh_ab.data() + 1, 32) ==
               "65769baef2e49119e38a1724f4482fb24709e60baf3d2456117837ac7371"
               "4782");
    Bytes ecdh_ba = crypto.multiply(db, qa);
    PACE_CHECK(ecdh_ba == ecdh_ab);
}

// ---------------------------------------------------------------------------
// OID whitelist / downgrade
// ---------------------------------------------------------------------------

PACE_TEST(oid_whitelist_and_3des_downgrade) {
    std::size_t key_len = 0;
    PACE_CHECK(is_allowed_pace_oid(oids::ecdh_gm_aes_cbc_cmac_128(),
                                    &key_len) &&
               key_len == 16);
    PACE_CHECK(is_allowed_pace_oid(oids::ecdh_gm_aes_cbc_cmac_192(),
                                    &key_len) &&
               key_len == 24);
    PACE_CHECK(is_allowed_pace_oid(oids::ecdh_gm_aes_cbc_cmac_256(),
                                    &key_len) &&
               key_len == 32);

    SuiteInfo weak = classify_pace_oid(oids::ecdh_gm_3des_cbc_cbc());
    PACE_CHECK(weak.cls == SuiteInfo::Class::Forbidden3Des);
    PACE_CHECK(!is_allowed_pace_oid(oids::ecdh_gm_3des_cbc_cbc()));

    // Any OID in the BSI 3DES branch is recognized as a downgrade.
    Bytes other_3des = H("04007f000702020101");  // ...2.2.1.1 DH-GM-3DES
    PACE_CHECK(classify_pace_oid(other_3des).cls ==
              SuiteInfo::Class::Forbidden3Des);

    // An unrelated OID is simply not whitelisted.
    Bytes sha256_oid = H("608648016503040201");  // 2.16.840.1.101.3.4.2.1
    PACE_CHECK(classify_pace_oid(sha256_oid).cls ==
              SuiteInfo::Class::Other);
    PACE_CHECK(!is_allowed_pace_oid(sha256_oid));

    std::vector<std::uint32_t> arcs;
    PACE_CHECK(oid_decode_content(oids::ecdh_gm_aes_cbc_cmac_128(), arcs) ==
               PaceError::Ok);
    PACE_CHECK(oid_to_string(oids::ecdh_gm_aes_cbc_cmac_128()) ==
               "0.4.0.127.0.7.2.2.4.2.2");
    PACE_CHECK(oid_encode_arcs(arcs) == oids::ecdh_gm_aes_cbc_cmac_128());

    PACE_CHECK(oid_decode_content(Bytes(), arcs) == PaceError::OidMalformed);
    PACE_CHECK(oid_decode_content(H("048001"), arcs) ==
               PaceError::OidMalformed);  // non-minimal base-128 group
}

PACE_TEST(oid_downgrade_session_rejected) {
    TestCrypto crypto;
    CryptoCallbacks cb = crypto.callbacks();

    PcdConfig config;
    config.oid_content = oids::ecdh_gm_3des_cbc_cbc();
    config.k_pi = Bytes(24, 0x11);  // length matches a 3DES key on purpose
    config.curve_coord_bytes = 32;
    config.crypto = &cb;
    PaceError error = PaceError::Ok;
    PcdPace pcd(config, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::OidDowngradeRejected));
    PACE_CHECK(pcd.failed());

    // Allowed OID but K_pi length mismatch.
    config.oid_content = oids::ecdh_gm_aes_cbc_cmac_128();
    config.k_pi = Bytes(24, 0x22);
    PcdPace mismatched(config, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::OidKeyLengthMismatch));

    // Missing callback provider.
    PcdConfig no_crypto;
    no_crypto.oid_content = oids::ecdh_gm_aes_cbc_cmac_128();
    no_crypto.k_pi = Bytes(16, 0x33);
    no_crypto.crypto = nullptr;
    PcdPace empty_cb(no_crypto, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::CallbackMissing));
}

PACE_TEST(zero_decrypted_nonce_rejected) {
    TestCrypto crypto;
    CryptoCallbacks cb = crypto.callbacks();
    Bytes k_pi(16, 0x5A);
    PcdConfig config{oids::ecdh_gm_aes_cbc_cmac_128(), k_pi, 32, &cb};
    PaceError error = PaceError::Ok;
    PcdPace pcd(config, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));

    // Encrypt an all-zero nonce with the correct K_pi; the library must
    // decrypt it and refuse the degenerate s == 0 mapping input.
    const std::uint8_t zero_iv[16] = {};
    Bytes zero_nonce(16, 0);
    Bytes encrypted_nonce(16);
    PACE_CHECK(cb.aes_cbc_encrypt(k_pi.data(), k_pi.size(), zero_iv,
                                  zero_nonce.data(), zero_nonce.size(),
                                  encrypted_nonce.data(), cb.user));
    Bytes message =
        encode_auth_message(one_field(kTagEncryptedNonce, encrypted_nonce));
    Bytes next;
    error = pcd.process_response(message, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::NonceZero));
    PACE_CHECK(pcd.failed());
}

// ---------------------------------------------------------------------------
// Strict DER / non-canonical 7C
// ---------------------------------------------------------------------------

PACE_TEST(strict_der_and_canonical_7c) {
    Bytes nonce = H("00112233445566778899aabbccddeeff");
    Bytes message = encode_auth_message(one_field(kTagEncryptedNonce, nonce));
    PACE_CHECK(message == H("7c12801000112233445566778899aabbccddeeff"));

    AuthData auth;
    PACE_CHECK(parse_auth_message(message, auth) == PaceError::Ok);
    const Bytes* parsed_nonce = auth.find(kTagEncryptedNonce);
    PACE_CHECK(parsed_nonce != nullptr && *parsed_nonce == nonce);

    // Indefinite outer length (7C 80 ... 00 00).
    Bytes inner = der::encode_tlv(der::context_tag(kTagEncryptedNonce), nonce);
    Bytes indefinite = concat({H("7c80"), inner, H("0000")});
    PACE_CHECK(parse_auth_message(indefinite, auth) ==
               PaceError::DerIndefiniteLength);

    // Non-minimal outer length: 7C 82 00 12 <18 content octets>.
    PACE_CHECK_EQ(inner.size(), 18u);
    Bytes non_minimal = concat({H("7c820012"), inner});
    PACE_CHECK(parse_auth_message(non_minimal, auth) ==
               PaceError::DerNonMinimalLength);

    // Trailing dirty bytes.
    PACE_CHECK(parse_auth_message(concat({message, H("aa")}), auth) ==
               PaceError::DerTrailingBytes);

    // Truncated TLV.
    PACE_CHECK(parse_auth_message(Bytes(message.begin(), message.end() - 3),
                                  auth) != PaceError::Ok);

    // Duplicate tag.
    Bytes duplicate = encode_auth_message(
        {AuthField{kTagEncryptedNonce, nonce},
         AuthField{kTagEncryptedNonce, nonce}});
    PACE_CHECK(parse_auth_message(duplicate, auth) ==
               PaceError::AuthDataDuplicateTag);

    // Tag outside the allowed 0x80..0x86 range.
    Bytes unknown_tag = encode_auth_message(one_field(0x87, nonce));
    PACE_CHECK(parse_auth_message(unknown_tag, auth) ==
               PaceError::AuthDataUnexpectedTag);

    // Wrong outer DO tag.
    PACE_CHECK(parse_auth_message(H("7b00"), auth) ==
               PaceError::AuthDataMalformed);

    // Canonical 7F49 public key DO layout pinned to the spec encoding.
    Bytes generator = TestCrypto::generator_point();
    Bytes template_do = build_public_key_do(oids::ecdh_gm_aes_cbc_cmac_128(),
                                           generator);
    PACE_CHECK_EQ(template_do.size(), 82u);
    PACE_CHECK(hex_encode(template_do).rfind(
                   "7f494f060a04007f00070202040202864104", 0) == 0);
    Bytes oid_content;
    Bytes point;
    PACE_CHECK(parse_public_key_do(template_do, oid_content, point) ==
               PaceError::Ok);
    PACE_CHECK(oid_content == oids::ecdh_gm_aes_cbc_cmac_128());
    PACE_CHECK(point == generator);
}

// ---------------------------------------------------------------------------
// Legal handshakes for all three whitelisted AES suites
// ---------------------------------------------------------------------------

PACE_TEST(handshake_aes128_gm_ecdh) {
    run_happy_suite(oids::ecdh_gm_aes_cbc_cmac_128(), 16,
                    kPassword123456);
}

PACE_TEST(handshake_aes192_gm_ecdh) {
    run_happy_suite(oids::ecdh_gm_aes_cbc_cmac_192(), 24,
                    kPassword123456);
}

PACE_TEST(handshake_aes256_gm_ecdh) {
    run_happy_suite(oids::ecdh_gm_aes_cbc_cmac_256(), 32,
                    kPassword123456);
}

// ---------------------------------------------------------------------------
// Attack: illegal / infinity curve points
// ---------------------------------------------------------------------------

PACE_TEST(illegal_curve_point_rejected) {
    Driver driver(oids::ecdh_gm_aes_cbc_cmac_128(), 16, H(kPassword123456));
    driver.c1 = driver.pcd->initial_command();
    driver.r1 = driver.picc->step1(driver.c1);
    PaceError error = driver.pcd->process_response(driver.r1, driver.c2);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));

    // 04 || 32 zero bytes || 32 zero bytes = point (0,0), not on P-256.
    Bytes bad_point(65, 0);
    bad_point[0] = 0x04;
    Bytes bad_r2 =
        encode_auth_message(one_field(kTagMappingKeyPicc, bad_point));
    Bytes next;
    error = driver.pcd->process_response(bad_r2, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::PointNotOnCurve));
    PACE_CHECK(driver.pcd->failed());
    PACE_CHECK(driver.pcd->ks_mac().empty());

    // A failed session refuses further processing and stays scrubbed.
    error = driver.pcd->process_response(driver.r1, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::SessionFailed));

    // Truncated / wrong-prefix point encoding.
    Driver malformed(oids::ecdh_gm_aes_cbc_cmac_128(), 16,
                     H(kPassword123456));
    malformed.c1 = malformed.pcd->initial_command();
    malformed.r1 = malformed.picc->step1(malformed.c1);
    PACE_CHECK(malformed.pcd->process_response(malformed.r1, malformed.c2) ==
               PaceError::Ok);
    Bytes malformed_r2 =
        encode_auth_message(one_field(kTagMappingKeyPicc, H("040102")));
    error = malformed.pcd->process_response(malformed_r2, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::PointEncodingInvalid));

    // Explicit infinity encoding (zero-length 82 value).
    Driver infinity(oids::ecdh_gm_aes_cbc_cmac_128(), 16,
                    H(kPassword123456));
    infinity.c1 = infinity.pcd->initial_command();
    infinity.r1 = infinity.picc->step1(infinity.c1);
    PACE_CHECK(infinity.pcd->process_response(infinity.r1, infinity.c2) ==
               PaceError::Ok);
    Bytes infinity_r2 =
        encode_auth_message(one_field(kTagMappingKeyPicc, Bytes()));
    error = infinity.pcd->process_response(infinity_r2, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::PointInfinity));
}

PACE_TEST(mapped_base_infinity_aborts) {
    TestCrypto crypto;
    CryptoCallbacks cb = crypto.callbacks();

    // Force the PCD mapping scalar to 1 so tag 81 equals the generator G.
    Bytes scalar_one(32, 0);
    scalar_one[31] = 0x01;
    crypto.queue_scripted_random(scalar_one);

    Bytes k_pi(16, 0x42);
    PcdConfig config{oids::ecdh_gm_aes_cbc_cmac_128(), k_pi, 32, &cb};
    PaceError error = PaceError::Ok;
    PcdPace pcd(config, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));

    Bytes c1 = pcd.initial_command();
    PACE_CHECK(c1 == H("7c00"));

    // Malicious PICC nonce s = 1 (non-zero) encrypted under K_pi.
    Bytes s(16, 0);
    s[15] = 0x01;
    Bytes encrypted_s(16);
    const std::uint8_t zero_iv[16] = {};
    PACE_CHECK(cb.aes_cbc_encrypt(k_pi.data(), k_pi.size(), zero_iv,
                                  s.data(), s.size(), encrypted_s.data(),
                                  cb.user));
    Bytes r1 = encode_auth_message(one_field(kTagEncryptedNonce, encrypted_s));
    Bytes c2;
    error = pcd.process_response(r1, c2);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));

    AuthData c2_auth;
    PACE_CHECK(parse_auth_message(c2, c2_auth) == PaceError::Ok);
    const Bytes* pcd_map_key = c2_auth.find(kTagMappingKeyPcd);
    PACE_CHECK(pcd_map_key != nullptr);
    PACE_CHECK(*pcd_map_key == TestCrypto::generator_point());

    // Attacker chooses PK_PICC1 = (n-1)*G = -G.  With SK_PCD1 = 1 the shared
    // point H = -s*G = -G, hence G' = s*G + H = G - G = infinity.
    Bytes negative_g = crypto.multiply(H(kP256MinusOneHex));
    PACE_CHECK(!negative_g.empty() && negative_g[0] == 0x04);
    Bytes evil_r2 =
        encode_auth_message(one_field(kTagMappingKeyPicc, negative_g));
    Bytes c3;
    error = pcd.process_response(evil_r2, c3);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::MappingBaseInfinity));
    PACE_CHECK(pcd.failed());
}

// ---------------------------------------------------------------------------
// Attack: reflection / second-round illegal point
// ---------------------------------------------------------------------------

PACE_TEST(reflection_public_key_rejected) {
    Driver driver(oids::ecdh_gm_aes_cbc_cmac_128(), 16, H(kPassword123456));
    driver.run_step1();
    driver.run_step2();

    AuthData c3_auth;
    PACE_CHECK(parse_auth_message(driver.c3, c3_auth) == PaceError::Ok);
    const Bytes* pcd_eph = c3_auth.find(kTagEphemeralKeyPcd);
    PACE_CHECK(pcd_eph != nullptr && pcd_eph->size() == 65);

    // Peer echoes our own 83 public key back as 84.
    Bytes evil_r3 =
        encode_auth_message(one_field(kTagEphemeralKeyPicc, *pcd_eph));
    Bytes c4;
    PaceError error = driver.pcd->process_response(evil_r3, c4);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::ReflectionPublicKey));
    PACE_CHECK(driver.pcd->failed());
}

PACE_TEST(second_round_illegal_point_rejected) {
    Driver driver(oids::ecdh_gm_aes_cbc_cmac_128(), 16, H(kPassword123456));
    driver.run_step1();
    driver.run_step2();

    Bytes bad_point(65, 0x01);  // invalid curve point
    bad_point[0] = 0x04;
    Bytes evil_r3 =
        encode_auth_message(one_field(kTagEphemeralKeyPicc, bad_point));
    Bytes c4;
    PaceError error = driver.pcd->process_response(evil_r3, c4);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::PointNotOnCurve));
    PACE_CHECK(driver.pcd->failed());
}

// ---------------------------------------------------------------------------
// Attack: T_PICC token tampering / wrong length
// ---------------------------------------------------------------------------

PACE_TEST(tpicc_token_tamper_rejected) {
    Driver driver(oids::ecdh_gm_aes_cbc_cmac_128(), 16, H(kPassword123456));
    driver.run_step1();
    driver.run_step2();
    driver.run_step3();
    PACE_CHECK(driver.pcd->last_error() == PaceError::Ok);
    PACE_CHECK(driver.picc->token_picc.size() == 8);

    Bytes tampered = driver.picc->token_picc;
    tampered[0] ^= 0x01;
    Bytes evil_r4 =
        encode_auth_message(one_field(kTagAuthTokenPicc, tampered));
    Bytes done;
    PaceError error = driver.pcd->process_response(evil_r4, done);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::TokenMismatch));
    PACE_CHECK(driver.pcd->failed());
    PACE_CHECK(driver.pcd->ks_mac().empty());  // session state scrubbed

    // Truncated token (7 bytes) is rejected before CMAC verification.
    Driver short_driver(oids::ecdh_gm_aes_cbc_cmac_128(), 16,
                        H(kPassword123456));
    short_driver.run_step1();
    short_driver.run_step2();
    short_driver.run_step3();
    Bytes short_r4 =
        encode_auth_message(one_field(kTagAuthTokenPicc, Bytes(7, 0xAB)));
    error = short_driver.pcd->process_response(short_r4, done);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::TokenLengthInvalid));
    PACE_CHECK(short_driver.pcd->failed());
}

// ---------------------------------------------------------------------------
// Attack: step reordering / replay ordering
// ---------------------------------------------------------------------------

PACE_TEST(step_reordering_rejected) {
    // A later-step message (82) delivered as the very first response.
    Driver early(oids::ecdh_gm_aes_cbc_cmac_128(), 16, H(kPassword123456));
    Bytes generator = TestCrypto::generator_point();
    Bytes early_r1 =
        encode_auth_message(one_field(kTagMappingKeyPicc, generator));
    Bytes next;
    PaceError error = early.pcd->process_response(early_r1, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::StepOutOfOrder));
    PACE_CHECK(early.pcd->failed());

    // Replaying the step-1 nonce message after the handshake advanced.
    Driver replay(oids::ecdh_gm_aes_cbc_cmac_128(), 16, H(kPassword123456));
    replay.run_step1();  // phase now AwaitMapPeer
    error = replay.pcd->process_response(replay.r1, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::StepOutOfOrder));

    // A completed session rejects further input.
    Driver done_driver(oids::ecdh_gm_aes_cbc_cmac_128(), 16,
                       H(kPassword123456));
    done_driver.run_step1();
    done_driver.run_step2();
    done_driver.run_step3();
    done_driver.run_step4();
    error = done_driver.pcd->process_response(done_driver.r4, next);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::SessionCompleted));
}

// ---------------------------------------------------------------------------
// Wrong password (K_pi mismatch) must fail token verification
// ---------------------------------------------------------------------------

PACE_TEST(wrong_password_fails_authentication) {
    TestCrypto crypto;
    CryptoCallbacks cb = crypto.callbacks();
    const Bytes oid = oids::ecdh_gm_aes_cbc_cmac_128();

    PaceError error = PaceError::Ok;
    Bytes k_pi_card = derive_kpi(cb, H(kPassword123456), 16, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));
    Bytes k_pi_reader = derive_kpi(cb, H(kPassword654321), 16, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));

    PcdConfig config;
    config.oid_content = oid;
    config.k_pi = k_pi_reader;  // gate host used the wrong MRZ/CAN
    config.curve_coord_bytes = 32;
    config.crypto = &cb;
    PcdPace pcd(config, error);
    PACE_CHECK_EQ(static_cast<int>(error),
                  static_cast<int>(PaceError::Ok));
    FakePicc picc(&crypto, &cb, oid, 16, k_pi_card);

    Bytes c1 = pcd.initial_command();
    Bytes r1 = picc.step1(c1);
    Bytes c2;
    PACE_CHECK(pcd.process_response(r1, c2) == PaceError::Ok);
    Bytes r2 = picc.step2(c2);
    Bytes c3;
    PACE_CHECK(pcd.process_response(r2, c3) == PaceError::Ok);
    Bytes r3 = picc.step3(c3);
    Bytes c4;
    PACE_CHECK(pcd.process_response(r3, c4) == PaceError::Ok);
    Bytes r4 = picc.step4(c4);
    // The chip-side token check also fails because its keys differ.
    PACE_CHECK(!picc.pcd_token_verified);
    Bytes done;
    PaceError final_error = pcd.process_response(r4, done);
    PACE_CHECK(final_error == PaceError::TokenMismatch ||
               final_error == PaceError::CryptoCallbackFailed);
    PACE_CHECK(pcd.failed());
}

// ---------------------------------------------------------------------------
// Replay guard, freshness and constant-time comparison
// ---------------------------------------------------------------------------

PACE_TEST(replay_guard_and_session_freshness) {
    ReplayGuard guard;
    Bytes nonce_a = H("000102030405060708090a0b0c0d0e0f");
    Bytes nonce_b = H("f0e0d0c0b0a09080706050403020100");
    PACE_CHECK(guard.check_and_record(nonce_a));
    PACE_CHECK(!guard.check_and_record(nonce_a));  // replay
    PACE_CHECK(guard.check_and_record(nonce_b));
    PACE_CHECK_EQ(guard.size(), 2u);
    guard.clear();
    PACE_CHECK_EQ(guard.size(), 0u);
    PACE_CHECK(guard.check_and_record(nonce_a));

    TestCrypto crypto;
    CryptoCallbacks cb = crypto.callbacks();
    const Bytes oid = oids::ecdh_gm_aes_cbc_cmac_128();

    auto run_one_session = [&]() -> Bytes {
        PaceError error = PaceError::Ok;
        Bytes k_pi = derive_kpi(cb, H(kPassword123456), 16, error);
        PcdConfig config;
        config.oid_content = oid;
        config.k_pi = k_pi;
        config.curve_coord_bytes = 32;
        config.crypto = &cb;
        PcdPace pcd(config, error);
        FakePicc picc(&crypto, &cb, oid, 16, k_pi);
        Bytes c1 = pcd.initial_command();
        Bytes r1 = picc.step1(c1);
        Bytes c2;
        if (pcd.process_response(r1, c2) != PaceError::Ok) return Bytes();
        Bytes r2 = picc.step2(c2);
        Bytes c3;
        if (pcd.process_response(r2, c3) != PaceError::Ok) return Bytes();
        Bytes r3 = picc.step3(c3);
        Bytes c4;
        if (pcd.process_response(r3, c4) != PaceError::Ok) return Bytes();
        Bytes r4 = picc.step4(c4);
        Bytes done;
        if (pcd.process_response(r4, done) != PaceError::Ok) return Bytes();
        return pcd.ks_mac();
    };

    Bytes mac_first = run_one_session();
    Bytes mac_second = run_one_session();
    PACE_CHECK(!mac_first.empty() && !mac_second.empty());
    PACE_CHECK(mac_first != mac_second);  // fresh ephemeral randomness
}

PACE_TEST(constant_time_compare_basic) {
    Bytes a = H("0102030405060708");
    Bytes b = H("0102030405060708");
    Bytes c = H("0102030405060709");
    PACE_CHECK(constant_time_equal(a, b));
    PACE_CHECK(!constant_time_equal(a, c));
    PACE_CHECK(!constant_time_equal(a, Bytes(8, 0)));
}

namespace minitest {

std::vector<Case>& cases() {
    static std::vector<Case> registry;
    return registry;
}

void add_case(const char* name, std::function<void()> function) {
    cases().push_back(Case{name, std::move(function)});
}

int g_checks = 0;
int g_failures = 0;

int run_all() {
    std::printf("PACE library test suite (C++17, zero third-party deps)\n");
    for (const Case& test_case : cases()) {
        int failures_before = g_failures;
        std::printf("[ RUN  ] %s\n", test_case.name.c_str());
        try {
            test_case.function();
        } catch (const std::exception& exception) {
            ++g_failures;
            std::printf("    [EXCEPTION] %s: %s\n", test_case.name.c_str(),
                        exception.what());
        } catch (...) {
            ++g_failures;
            std::printf("    [EXCEPTION] %s: unknown\n", test_case.name.c_str());
        }
        std::printf("[ %s ] %s\n",
                    g_failures == failures_before ? "PASS" : "FAIL",
                    test_case.name.c_str());
    }
    std::printf("\n==== %d checks, %d failures across %zu tests ====\n",
                g_checks, g_failures, cases().size());
    return g_failures == 0 ? 0 : 1;
}

}  // namespace minitest

int main() {
    return minitest::run_all();
}
