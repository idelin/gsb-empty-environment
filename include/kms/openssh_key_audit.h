#ifndef KMS_OPENSSH_KEY_AUDIT_H
#define KMS_OPENSSH_KEY_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kms {
namespace openssh {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    ResourceLimit,
    PemTooLarge,
    PemMissingBegin,
    PemMissingEnd,
    PemEmptyBody,
    PemMalformedBoundary,
    PemDuplicateBlock,
    PemTrailingData,
    Base64InvalidCharacter,
    Base64InvalidLength,
    Base64InvalidPadding,
    Base64NonZeroPaddingBits,
    InvalidMagic,
    TruncatedField,
    LengthOutOfBounds,
    TrailingBytes,
    ZeroKeys,
    TooManyKeys,
    UnsupportedKeyType,
    InvalidKeyEncoding,
    InvalidMpint,
    WeakRsaKey,
    InvalidRsaExponent,
    WeakCipher,
    UnencryptedPrivateKey,
    UnsupportedKdf,
    InvalidKdfOptions,
    BcryptSaltTooShort,
    BcryptRoundsTooLow,
    BcryptRoundsTooHigh,
    InvalidBlockSize,
    InvalidPrivateSectionSize,
    CheckIntMismatch,
    PrivateKeyCountMismatch,
    PrivatePublicMismatch,
    InvalidPrivateKeyEncoding,
    InvalidPadding
};

struct AuditError {
    ErrorCode code{ErrorCode::Ok};
    std::size_t offset{0};
    std::string message;

    explicit operator bool() const noexcept
    {
        return code != ErrorCode::Ok;
    }
};

struct AuditPolicy {
    // Production mode forbids unencrypted private-key containers. A caller can
    // explicitly opt in to structural auditing of ciphername="none" material by
    // setting both flags to false/true respectively.
    bool production_mode{true};
    bool allow_plaintext_private{false};

    std::uint32_t min_bcrypt_rounds{16};
    std::uint32_t max_bcrypt_rounds{1000000};
    std::uint32_t min_bcrypt_salt_bytes{16};
    std::uint32_t max_keys{64};

    std::size_t max_pem_bytes{64U * 1024U * 1024U};
    std::size_t max_decoded_bytes{48U * 1024U * 1024U};
    std::size_t max_field_bytes{16U * 1024U * 1024U};
};

enum class PublicKeyType {
    Ed25519,
    Rsa,
    EcdsaP256,
    EcdsaP384
};

struct PublicKey {
    PublicKeyType type{PublicKeyType::Ed25519};
    std::string key_type;
    std::string wire_blob;

    // Ed25519 public key (32 bytes) and ECDSA SEC1 point (uncompressed).
    std::vector<std::uint8_t> public_key;

    // RSA canonical positive mpint values, without the sign-padding byte.
    std::vector<std::uint8_t> rsa_modulus;
    std::vector<std::uint8_t> rsa_exponent;
    unsigned int rsa_modulus_bits{0};

    // ECDSA curve name, e.g. "nistp256".
    std::string ec_curve;
};

struct BcryptOptions {
    std::vector<std::uint8_t> salt;
    std::uint32_t rounds{0};
};

struct KeyEnvelope {
    std::string ciphername;
    std::string kdfname;
    std::vector<std::uint8_t> kdfoptions;
    bool bcrypt_options_present{false};
    BcryptOptions bcrypt_options;
    std::uint32_t number_of_keys{0};
    std::vector<PublicKey> public_keys;
    std::vector<std::uint8_t> private_section_blob;
};

struct PrivateKeyRecord {
    PublicKeyType type{PublicKeyType::Ed25519};
    std::string key_type;
    std::string comment;

    std::vector<std::uint8_t> ed25519_public_key;
    std::vector<std::uint8_t> ed25519_secret_key;

    std::vector<std::uint8_t> rsa_modulus;
    std::vector<std::uint8_t> rsa_exponent;
    std::vector<std::uint8_t> rsa_private_exponent;
    std::vector<std::uint8_t> rsa_iqmp;
    std::vector<std::uint8_t> rsa_prime1;
    std::vector<std::uint8_t> rsa_prime2;

    std::string ec_curve;
    std::vector<std::uint8_t> ec_public_key;
    std::vector<std::uint8_t> ec_private_scalar;
};

struct PrivateSection {
    std::uint32_t checkint1{0};
    std::uint32_t checkint2{0};
    std::vector<PrivateKeyRecord> keys;
    std::size_t padding_length{0};
};

struct AuditReport {
    KeyEnvelope envelope;
    bool private_section_verified{false};
    PrivateSection private_section;
};

std::string_view error_code_name(ErrorCode code) noexcept;

// Returns 0 for an unknown cipher name.
std::size_t cipher_block_size(std::string_view ciphername) noexcept;

// Strict RFC 4648 Base64 decoding. Line breaks are not accepted here; the PEM
// parser removes line endings before calling this routine.
AuditError strict_base64_decode(std::string_view input, std::vector<std::uint8_t>& decoded);
AuditError strict_base64_decode(
    std::string_view input,
    std::size_t max_decoded_bytes,
    std::vector<std::uint8_t>& decoded);

// Requires a single, exact OPENSSH PRIVATE KEY PEM block with no prelude,
// epilogue, duplicate block, blank body line, or whitespace in the body.
AuditError decode_openssh_pem(
    std::string_view pem,
    const AuditPolicy& policy,
    std::vector<std::uint8_t>& decoded);

// Parses and policy-audits an already Base64-decoded openssh-key-v1 container.
// This validates framing, metadata, KDF options, and every outer public key.
AuditError parse_openssh_key_v1(
    std::string_view decoded,
    const AuditPolicy& policy,
    KeyEnvelope& envelope);

// Audits a plaintext private section (for ciphername="none" or after the
// caller has decrypted private_section_blob). block_size must be 8 or 16.
AuditError audit_private_section(
    std::string_view private_section,
    std::size_t block_size,
    const KeyEnvelope& envelope,
    const AuditPolicy& policy,
    PrivateSection& result);

// Metadata audit. For encrypted OpenSSH containers the private section is not
// decrypted by this dependency-free library, so private_section_verified is
// false in the report.
AuditError audit_pem(
    std::string_view pem,
    const AuditPolicy& policy,
    AuditReport& report);

// Full audit with caller-supplied decrypted private section, including
// checkint, public/private binding, key count, and deterministic padding.
AuditError audit_pem(
    std::string_view pem,
    std::string_view decrypted_private_section,
    std::size_t block_size,
    const AuditPolicy& policy,
    AuditReport& report);

// Same as above, deriving the block size from the audited cipher suite.
AuditError audit_pem(
    std::string_view pem,
    std::string_view decrypted_private_section,
    const AuditPolicy& policy,
    AuditReport& report);

} // namespace openssh
} // namespace kms

#endif
