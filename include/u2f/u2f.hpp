#pragma once

// u2fverify: embeddable, zero-dependency C++17 verification core for FIDO U2F
// (CTAP1) raw ISO 7816-4 extended APDU registration and authentication
// responses. SHA-256 is built in; ECDSA P-256 verification is supplied by the
// caller through `EcdsaP256VerifyCallback`.

#include "u2f/base64.hpp"
#include "u2f/bytes.hpp"
#include "u2f/client_data.hpp"
#include "u2f/der.hpp"
#include "u2f/error.hpp"
#include "u2f/sha256.hpp"
#include "u2f/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u2f {

// Flow identifier used by the policy layer and diagnostics.
enum class Flow {
    Registration,
    Authentication,
};

// Inputs for verifying a U2F Registration Response.
//
// `app_id` is the U2F AppID string whose SHA-256 is the application
// parameter in the signed registration message. `expected_challenge` is the
// single-use challenge string the server issued (verbatim value carried in
// clientData.challenge). `expected_origin` is the authorized FacetID / exact
// Origin that clientData.origin must equal.
struct RegistrationOptions {
    std::string_view app_id;
    std::string_view expected_challenge;
    std::string_view expected_origin;
    EcdsaP256VerifyCallback verify = nullptr;
    void* verify_context = nullptr;
};

// Parsed and verified registration material. On failure `error` identifies the
// rejection class; on success all fields are populated and `signature_valid`
// is true.
struct RegistrationResult {
    Error error = Error::Ok;
    std::string detail;

    // User credential public key from the frame (65-byte 0x04 point).
    P256PublicKey user_public_key;

    // Opaque key handle to persist and later present to verify_authentication.
    std::vector<uint8_t> key_handle;

    // Raw DER X.509 attestation certificate as split from the frame.
    std::vector<uint8_t> attestation_certificate;

    // P-256 public key extracted from the attestation certificate; the
    // registration signature was checked against this key via the callback.
    P256PublicKey attestation_public_key;

    Sha256Digest app_id_hash{};
    Sha256Digest client_data_hash{};

    // Exact reconstructed signed message:
    // 0x00 || SHA256(appId) || SHA256(clientData) || keyHandle || userPublicKey
    std::vector<uint8_t> signed_message;

    bool signature_valid = false;

    bool ok() const noexcept { return error == Error::Ok; }
};

// Verify a raw U2F registration APDU response frame together with the exact
// clientData JSON bytes that were signed. The frame includes the trailing
// 0x9000 status word.
RegistrationResult verify_registration(Bytes response_frame,
                                       std::string_view client_data_json,
                                       const RegistrationOptions& options);

// Inputs for verifying a U2F Authentication (getAssertion) Response.
struct AuthenticationOptions {
    std::string_view app_id;
    std::string_view expected_challenge;
    std::string_view expected_origin;

    // The registered user credential public key stored from registration and
    // looked up by the key handle the server sent in the assertion request.
    const P256PublicKey* registered_public_key = nullptr;

    // Last persisted counter for this credential (database value). The frame
    // counter must be strictly greater; equality or regression flags a clone.
    uint32_t last_counter = 0;

    EcdsaP256VerifyCallback verify = nullptr;
    void* verify_context = nullptr;
};

struct AuthenticationResult {
    Error error = Error::Ok;
    std::string detail;

    uint8_t user_presence = 0;
    uint32_t counter = 0;
    std::array<uint8_t, 4> counter_bytes{}; // exact big-endian frame bytes

    P256Signature signature;

    Sha256Digest app_id_hash{};
    Sha256Digest client_data_hash{};

    // Exact reconstructed signed message:
    // SHA256(appId) || userPresence || counter(4 BE) || SHA256(clientData)
    std::vector<uint8_t> signed_message;

    bool signature_valid = false;

    // True when the counter violated strict monotonicity (equal/replay or
    // rollback/clone). The caller must raise the clone alarm and refuse login.
    bool clone_detected = false;

    // Counter to persist only after success.
    uint32_t next_counter = 0;

    bool ok() const noexcept { return error == Error::Ok; }
};

// Verify a raw U2F authentication APDU response frame plus clientData JSON.
AuthenticationResult verify_authentication(Bytes response_frame,
                                           std::string_view client_data_json,
                                           const AuthenticationOptions& options);

// Append a big-endian 32-byte digest to a byte vector.
void append_bytes(std::vector<uint8_t>& output, const uint8_t* data, std::size_t size);

} // namespace u2f
