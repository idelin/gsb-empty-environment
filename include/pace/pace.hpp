// SPDX-License-Identifier: MIT
//
// pace.hpp - Pure C++17 PACE (ICAO 9303 / BSI TR-03110) PCD-side state
// machine and message verification library.
//
// The library implements the protocol logic only: strict DER handling of the
// Dynamic Authentication Data object (tag 7C), OID whitelist enforcement for
// id-PACE-ECDH-GM-AES-CBC-CMAC-128/192/256, Generic Mapping point safety,
// the second ephemeral key exchange, and 7F49-bound AES-CMAC token
// verification.  AES-CBC, AES-CMAC, SHA-256, randomness and elliptic-curve
// point operations (the ECDH provider) are injected through CryptoCallbacks;
// the library itself contains no cryptographic primitives and no third-party
// dependencies.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pace {

// ---------------------------------------------------------------------------
// Basic byte container and helpers
// ---------------------------------------------------------------------------

using Bytes = std::vector<std::uint8_t>;

Bytes hex_decode(const std::string& hex);
std::string hex_encode(const Bytes& value);
std::string hex_encode(const std::uint8_t* data, std::size_t length);

// Best-effort scrubbing of sensitive memory.  The volatile write prevents the
// compiler from eliding the zeroing store.
void secure_zero(void* pointer, std::size_t length) noexcept;

// Constant-time byte comparison.  Returns true iff all n bytes are equal.
bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                         std::size_t n) noexcept;
bool constant_time_equal(const Bytes& a, const Bytes& b) noexcept;

// ---------------------------------------------------------------------------
// Error codes
// ---------------------------------------------------------------------------

enum class PaceError {
    Ok = 0,
    InvalidArgument,
    CallbackMissing,
    CryptoCallbackFailed,
    RandomFailed,

    // DER / ASN.1
    DerTruncated,
    DerBadTag,
    DerIndefiniteLength,
    DerNonMinimalLength,
    DerLengthOverflow,
    DerTrailingBytes,

    // OID
    OidMalformed,
    OidNotWhitelisted,
    OidDowngradeRejected,
    OidKeyLengthMismatch,

    // 7C Dynamic Authentication Data
    AuthDataMalformed,
    AuthDataMissingTag,
    AuthDataDuplicateTag,
    AuthDataUnexpectedTag,
    AuthDataWrongLength,

    // Protocol / cryptographic checks
    NonceZero,
    PointEncodingInvalid,
    PointNotOnCurve,
    PointInfinity,
    MappingBaseInfinity,
    ReflectionPublicKey,
    TokenLengthInvalid,
    TokenMismatch,
    StepOutOfOrder,
    SessionCompleted,
    SessionFailed,
};

const char* error_message(PaceError error) noexcept;

// ---------------------------------------------------------------------------
// Strict DER (X.690 distinguished encoding rules) reader/writer
// ---------------------------------------------------------------------------

namespace der {

// Encode a TLV given the already-encoded tag bytes (e.g. {0x7C} or
// {0x7F, 0x49}) and the value.  Length is always the minimal DER form.
Bytes encode_tlv(const Bytes& tag, const Bytes& value);
Bytes encode_tlv(std::uint8_t tag_byte, const Bytes& value);
Bytes encode_length(std::size_t length);

// Parse exactly one TLV covering the whole buffer.  Any trailing byte is an
// error (DerTrailingBytes).  On success `tag` holds the encoded tag octets and
// `value` a copy of the value octets.
PaceError parse_single_tlv(const Bytes& message, Bytes& tag, Bytes& value);

// Parse a concatenation of DER TLVs (the content of a constructed DO such as
// 7C or 7F49).  Enforces minimal lengths and bounds; rejects indefinite
// length encodings.
PaceError parse_tlv_list(const Bytes& content,
                         std::vector<std::pair<Bytes, Bytes>>& fields);

const Bytes& tag_dynamic_auth_data();  // 0x7C
const Bytes& tag_object_identifier();  // 0x06
const Bytes& tag_public_key_do();      // 0x7F 0x49
Bytes context_tag(std::uint8_t context_number);  // 0x80 + n

}  // namespace der

// ---------------------------------------------------------------------------
// OID handling and PACE suite whitelist
// ---------------------------------------------------------------------------

struct SuiteInfo {
    enum class Class {
        Allowed128,
        Allowed192,
        Allowed256,
        Forbidden3Des,  // known weak / downgrade suite
        Other,
    };

    Class cls = Class::Other;
    std::size_t aes_key_bytes = 0;  // 16 / 24 / 32 for allowed AES suites
    const char* name = nullptr;
};

// Decode the *content* octets of a DER OBJECT IDENTIFIER into arcs.
// Enforces DER minimal base-128 encoding.
PaceError oid_decode_content(const Bytes& content,
                             std::vector<std::uint32_t>& arcs);

// Encode arcs into OID content octets (no tag/length).
Bytes oid_encode_arcs(const std::vector<std::uint32_t>& arcs);

// Wrap OID content in a full DER OID TLV (06 <len> <content>).
Bytes oid_der(const Bytes& content);

// Render OID content as dotted decimal ("0.4.0.127...").
std::string oid_to_string(const Bytes& content);

// Classify a PACE protocol OID against the allow/deny tables.
SuiteInfo classify_pace_oid(const Bytes& oid_content);

// True only for the three whitelisted id-PACE-ECDH-GM-AES-CBC-CMAC suites.
// When non-null, *aes_key_bytes receives 16/24/32.
bool is_allowed_pace_oid(const Bytes& oid_content,
                          std::size_t* aes_key_bytes = nullptr);

namespace oids {

// id-PACE-ECDH-GM-AES-CBC-CMAC-128 = 0.4.0.127.0.7.2.2.4.2.2
const Bytes& ecdh_gm_aes_cbc_cmac_128();
// id-PACE-ECDH-GM-AES-CBC-CMAC-192 = 0.4.0.127.0.7.2.2.4.2.3
const Bytes& ecdh_gm_aes_cbc_cmac_192();
// id-PACE-ECDH-GM-AES-CBC-CMAC-256 = 0.4.0.127.0.7.2.2.4.2.4
const Bytes& ecdh_gm_aes_cbc_cmac_256();
// id-PACE-ECDH-GM-3DES-CBC-CBC       = 0.4.0.127.0.7.2.2.1.3 (forbidden)
const Bytes& ecdh_gm_3des_cbc_cbc();

}  // namespace oids

// ---------------------------------------------------------------------------
// 7C Dynamic Authentication Data and 7F49 Public Key Data Object
// ---------------------------------------------------------------------------

// Context-specific tags carried inside the 7C wrapper (BSI TR-03110 /
// ICAO 9303-11).  Odd tags are PCD->PICC, even tags PICC->PCD.
constexpr std::uint8_t kTagEncryptedNonce = 0x80;   // step 1: encrypted s
constexpr std::uint8_t kTagMappingKeyPcd = 0x81;    // step 2: mapping PK_PCD
constexpr std::uint8_t kTagMappingKeyPicc = 0x82;   // step 2: mapping PK_PICC
constexpr std::uint8_t kTagEphemeralKeyPcd = 0x83;  // step 3: ephemeral PK_PCD
constexpr std::uint8_t kTagEphemeralKeyPicc = 0x84; // step 3: ephemeral PK_PICC
constexpr std::uint8_t kTagAuthTokenPcd = 0x85;      // step 4: T_PCD
constexpr std::uint8_t kTagAuthTokenPicc = 0x86;    // step 4: T_PICC

// Inside the 7F49 Public Key Data Object the EC public point field uses the
// TR-03110 context tag 0x86 and carries the SEC1 uncompressed point
// (0x04 || X || Y), without domain parameters.
constexpr std::uint8_t kPkDoPublicPointTag = 0x86;

using AuthField = std::pair<std::uint8_t, Bytes>;

struct AuthData {
    // Fields in wire order; tag bytes are the single context octet (0x80..0x86).
    std::vector<std::pair<Bytes, Bytes>> fields;

    // Return the value of the first field whose tag equals context_number,
    // or nullptr when absent.
    const Bytes* find(std::uint8_t context_number) const;
};

// Strictly parse a complete 7C Dynamic Authentication Data message:
//   * outer tag must be exactly 0x7C and the whole buffer must be consumed;
//   * every inner TLV must use minimal DER lengths and be fully bounded;
//   * only tags 0x80..0x86 are accepted and each may appear at most once.
PaceError parse_auth_message(const Bytes& message, AuthData& out);

// Build a canonical 7C message from context-tagged fields.
Bytes encode_auth_message(const std::vector<AuthField>& fields);

// Build the canonical 7F49 Public Key Data Object authenticated by the token:
//   7F 49 <len> { 06 <OID DER> 86 <uncompressed peer ephemeral point> }
// `oid_content` is the OID *content* octets (see oid_decode_content).
Bytes build_public_key_do(const Bytes& oid_content,
                          const Bytes& uncompressed_point);

// Parse a 7F49 Public Key Data Object produced by build_public_key_do.
PaceError parse_public_key_do(const Bytes& message, Bytes& oid_content,
                              Bytes& uncompressed_point);

// ---------------------------------------------------------------------------
// Injectable cryptography / curve callbacks
// ---------------------------------------------------------------------------

// All primitives are supplied by the host application.  The library never
// links a crypto provider.  Every callback returns true on success.
struct CryptoCallbacks {
    void* user = nullptr;

    // SHA-256 one-shot; writes exactly 32 bytes.
    bool (*sha256)(const std::uint8_t* data, std::size_t length,
                   std::uint8_t out[32], void* user) = nullptr;

    // Raw AES-CBC (no padding).  `iv` is always a 16-byte buffer;
    // input/output lengths are positive multiples of the AES block size.
    bool (*aes_cbc_encrypt)(const std::uint8_t* key, std::size_t key_length,
                             const std::uint8_t iv[16],
                             const std::uint8_t* input, std::size_t input_length,
                             std::uint8_t* output, void* user) = nullptr;
    bool (*aes_cbc_decrypt)(const std::uint8_t* key, std::size_t key_length,
                             const std::uint8_t iv[16],
                             const std::uint8_t* input, std::size_t input_length,
                             std::uint8_t* output, void* user) = nullptr;

    // AES-CMAC (RFC 4493); writes the full 16-byte MAC.  PACE carries the
    // most significant 8 bytes as the authentication token.
    bool (*cmac)(const std::uint8_t* key, std::size_t key_length,
                 const std::uint8_t* message, std::size_t message_length,
                 std::uint8_t out[16], void* user) = nullptr;

    // Cryptographically secure random bytes for ephemeral scalars.
    bool (*random_bytes)(std::uint8_t* output, std::size_t length,
                         void* user) = nullptr;

    // ---- Elliptic curve / ECDH provider (SEC1 uncompressed points) ----
    // Validate encoding (0x04 || X || Y with the curve's coordinate size)
    // and that the point lies on the curve and is not the point at infinity.
    bool (*point_check)(const std::uint8_t* point, std::size_t length,
                        void* user) = nullptr;

    // Scalar multiplication: out = scalar * base.  When `base` is empty the
    // curve generator G is used.  `scalar` is big-endian (any length up to
    // the coordinate size).  A result at infinity is reported as *out_len=0
    // with a true return.  The caller provides a 256-byte output capacity.
    bool (*point_mul)(const std::uint8_t* scalar, std::size_t scalar_length,
                      const std::uint8_t* base, std::size_t base_length,
                      std::uint8_t* output, std::size_t output_capacity,
                      std::size_t* output_length, void* user) = nullptr;

    // Point addition; infinity is reported as *out_len=0.
    bool (*point_add)(const std::uint8_t* a, std::size_t a_length,
                      const std::uint8_t* b, std::size_t b_length,
                      std::uint8_t* output, std::size_t output_capacity,
                      std::size_t* output_length, void* user) = nullptr;
};

bool callbacks_complete(const CryptoCallbacks& callbacks) noexcept;

// Derive K_pi from a textual password (MRZ/CAN/PIN) as the first key_length
// bytes of SHA-256(password).  `key_length` must be 16, 24 or 32.
Bytes derive_kpi(const CryptoCallbacks& callbacks, const Bytes& password,
                 std::size_t key_length, PaceError& error);

// BSI-style SHA-256 counter KDF over the ECDH shared x-coordinate and the
// mapping nonce s.  Produces KS_Enc || KS_MAC (each key_length bytes).
PaceError derive_session_keys(const CryptoCallbacks& callbacks,
                              const Bytes& shared_x, const Bytes& nonce_s,
                              std::size_t key_length, Bytes& ks_enc,
                              Bytes& ks_mac);

// Compute the 8-byte PACE authentication token:
//   T = CMAC(KS_MAC, 7F49{ OID, template_point })[0..7]
// `template_point` is the ephemeral public key *received from the peer* for
// the token being generated (per TR-03110 / ICAO 9303-11 section 4.5).
PaceError compute_auth_token(const CryptoCallbacks& callbacks,
                             const Bytes& ks_mac, const Bytes& oid_content,
                             const Bytes& template_point, Bytes& token8);

// Recompute the expected token and compare it with `token8` in constant time.
// `template_point` is the key that the token sender used as its received key
// (for verifying T_PICC on the PCD this is the PCD's own ephemeral key 83).
PaceError verify_auth_token(const CryptoCallbacks& callbacks,
                            const Bytes& ks_mac, const Bytes& oid_content,
                            const Bytes& template_point, const Bytes& token8);

// ---------------------------------------------------------------------------
// PCD (reader / gate host) PACE state machine
// ---------------------------------------------------------------------------

struct PcdConfig {
    // Negotiated PACE suite OID content bytes (from EF.CardAccess PACEInfo).
    Bytes oid_content;
    // Password-derived key K_pi; its length must match the OID suite.
    Bytes k_pi;
    // Coordinate length in bytes of the negotiated curve (e.g. 32 P-256,
    // 48 P-384, 32 brainpoolP256r1).
    std::size_t curve_coord_bytes = 32;
    // Injected crypto provider; must outlive the session.
    const CryptoCallbacks* crypto = nullptr;
};

// One PCD-side PACE-ECDH-GM-AES-CBC-CMAC handshake.
//
// Drive sequence (each call feeds the inbound 7C response and returns the
// outbound 7C command for the next General Authenticate):
//   initial_command()                 -> 7C 00                       (GA #1)
//   process_response(7C{80})        -> 7C{81}                      (GA #2)
//   process_response(7C{82})         -> 7C{83}                      (GA #3)
//   process_response(7C{84})        -> 7C{85}                      (GA #4)
//   process_response(7C{86})        -> empty; completed() == true
//
// Any protocol/check failure moves the session to Failed and scrubs all
// session secrets; the caller must start a fresh session to retry.
class PcdPace {
public:
    PcdPace(const PcdConfig& config, PaceError& error);
    ~PcdPace();

    PcdPace(const PcdPace&) = delete;
    PcdPace& operator=(const PcdPace&) = delete;

    // First General Authenticate payload: an empty canonical 7C wrapper.
    Bytes initial_command() const;

    // Advance the handshake by one inbound 7C message.  On PaceError::Ok the
    // next command is written to `next_command` (empty once completed).
    PaceError process_response(const Bytes& message_7c, Bytes& next_command_7c);

    bool completed() const noexcept;
    bool failed() const noexcept;
    PaceError last_error() const noexcept;

    // Session keys are available only after successful completion; copies
    // are returned so the internal state stays owned by the session.
    Bytes ks_enc() const;
    Bytes ks_mac() const;

    // Decrypted mapping nonce s (useful for a host-side replay cache).
    const Bytes& nonce_s() const noexcept;
    const Bytes& oid_content() const noexcept;

    // Explicitly scrub all key material and terminate the session.
    void zeroize() noexcept;

private:
    enum class Phase {
        AwaitNonce,      // expecting 80
        AwaitMapPeer,    // expecting 82
        AwaitEphPeer,   // expecting 84
        AwaitTokenPeer, // expecting 86
        Completed,
        Failed,
    };

    PaceError fail(PaceError error);
    PaceError step_nonce(const AuthData& auth, Bytes& next);
    PaceError step_mapping(const AuthData& auth, Bytes& next);
    PaceError step_ephemeral(const AuthData& auth, Bytes& next);
    PaceError step_token(const AuthData& auth, Bytes& next);

    PaceError curve_mul(const Bytes& scalar, const Bytes& base,
                        Bytes& output) const;
    PaceError curve_add(const Bytes& a, const Bytes& b, Bytes& output) const;
    PaceError check_uncompressed_point(const Bytes& point) const;
    PaceError random_scalar(Bytes& scalar) const;
    void wipe_secrets() noexcept;

    PcdConfig config_;
    Phase phase_ = Phase::AwaitNonce;
    PaceError last_error_ = PaceError::Ok;
    bool completed_ = false;

    Bytes nonce_s_;
    Bytes map_sk_pcd_;
    Bytes map_pk_pcd_;
    Bytes mapped_base_;  // G'
    Bytes eph_sk_pcd_;
    Bytes eph_pk_pcd_;
    Bytes ks_enc_;
    Bytes ks_mac_;
};

// ---------------------------------------------------------------------------
// Host-side replay guard for historical encrypted nonces
// ---------------------------------------------------------------------------

// Small bounded-set helper so the gate host can reject a replayed PACE nonce
// within its replay window.  `check_and_record` returns true for a fresh
// nonce and false when the same nonce was already seen.
class ReplayGuard {
public:
    bool check_and_record(const Bytes& nonce);
    void clear() noexcept;
    std::size_t size() const noexcept;

private:
    struct BytesHash {
        std::size_t operator()(const Bytes& value) const noexcept {
            std::uint64_t hash = 0xcbf29ce484222325ULL;  // FNV-1a offset basis
            for (std::uint8_t octet : value) {
                hash ^= octet;
                hash *= 0x100000001b3ULL;
            }
            return static_cast<std::size_t>(hash);
        }
    };

    std::unordered_set<Bytes, BytesHash> seen_;
};

}  // namespace pace
