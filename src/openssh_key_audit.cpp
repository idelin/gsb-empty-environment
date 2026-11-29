#include "kms/openssh_key_audit.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace kms {
namespace openssh {
namespace {

constexpr std::string_view kPemBegin{"-----BEGIN OPENSSH PRIVATE KEY-----"};
constexpr std::string_view kPemEnd{"-----END OPENSSH PRIVATE KEY-----"};
constexpr std::string_view kMagic{"openssh-key-v1\0", 15};

AuditError make_error(ErrorCode code, std::size_t offset, std::string message)
{
    AuditError error;
    error.code = code;
    error.offset = offset;
    error.message = std::move(message);
    return error;
}

bool validate_policy(const AuditPolicy& policy, AuditError& error)
{
    if (policy.max_keys == 0U) {
        error = make_error(ErrorCode::InvalidArgument, 0, "max_keys must be at least 1");
        return false;
    }
    if (policy.min_bcrypt_rounds > policy.max_bcrypt_rounds) {
        error = make_error(
            ErrorCode::InvalidArgument,
            0,
            "min_bcrypt_rounds must not exceed max_bcrypt_rounds");
        return false;
    }
    if (policy.max_pem_bytes == 0U || policy.max_decoded_bytes == 0U ||
        policy.max_field_bytes == 0U) {
        error = make_error(ErrorCode::InvalidArgument, 0, "size limits must be nonzero");
        return false;
    }
    return true;
}

int base64_value(char character)
{
    const unsigned char value = static_cast<unsigned char>(character);
    if (value >= static_cast<unsigned char>('A') &&
        value <= static_cast<unsigned char>('Z')) {
        return static_cast<int>(value - static_cast<unsigned char>('A'));
    }
    if (value >= static_cast<unsigned char>('a') &&
        value <= static_cast<unsigned char>('z')) {
        return static_cast<int>(value - static_cast<unsigned char>('a')) + 26;
    }
    if (value >= static_cast<unsigned char>('0') &&
        value <= static_cast<unsigned char>('9')) {
        return static_cast<int>(value - static_cast<unsigned char>('0')) + 52;
    }
    if (value == static_cast<unsigned char>('+')) {
        return 62;
    }
    if (value == static_cast<unsigned char>('/')) {
        return 63;
    }
    return -1;
}

class WireReader {
public:
    explicit WireReader(std::string_view data)
        : data_(data)
    {
    }

    std::size_t offset() const noexcept
    {
        return position_;
    }

    std::size_t remaining() const noexcept
    {
        return data_.size() - position_;
    }

    bool at_end() const noexcept
    {
        return position_ == data_.size();
    }

    std::string_view remaining_view() const noexcept
    {
        return data_.substr(position_);
    }

    bool read_u32(std::uint32_t& value, AuditError& error)
    {
        if (remaining() < 4U) {
            error = make_error(
                ErrorCode::TruncatedField,
                position_,
                "truncated 32-bit length or integer field");
            return false;
        }

        const auto first = static_cast<std::uint32_t>(
            static_cast<unsigned char>(data_[position_]));
        const auto second = static_cast<std::uint32_t>(
            static_cast<unsigned char>(data_[position_ + 1U]));
        const auto third = static_cast<std::uint32_t>(
            static_cast<unsigned char>(data_[position_ + 2U]));
        const auto fourth = static_cast<std::uint32_t>(
            static_cast<unsigned char>(data_[position_ + 3U]));
        value = (first << 24U) | (second << 16U) | (third << 8U) | fourth;
        position_ += 4U;
        return true;
    }

    bool read_string(
        std::string_view& value,
        std::size_t max_field_bytes,
        AuditError& error)
    {
        const std::size_t length_offset = position_;
        std::uint32_t length = 0;
        if (!read_u32(length, error)) {
            return false;
        }

        const auto length64 = static_cast<std::uint64_t>(length);
        if (length64 > static_cast<std::uint64_t>(
                std::numeric_limits<std::size_t>::max())) {
            error = make_error(
                ErrorCode::ResourceLimit,
                length_offset,
                "length-prefixed field cannot be represented in size_t");
            return false;
        }
        const std::size_t length_as_size = static_cast<std::size_t>(length64);
        if (length_as_size > data_.size() - position_) {
            error = make_error(
                ErrorCode::LengthOutOfBounds,
                length_offset,
                "length-prefixed field extends past the input buffer");
            return false;
        }
        if (length_as_size > max_field_bytes) {
            error = make_error(
                ErrorCode::ResourceLimit,
                length_offset,
                "length-prefixed field exceeds policy size limit");
            return false;
        }

        value = data_.substr(position_, length_as_size);
        position_ += length_as_size;
        return true;
    }

private:
    std::string_view data_;
    std::size_t position_{0};
};

bool read_line(
    std::string_view input,
    std::size_t& position,
    std::string_view& line,
    bool& had_eol)
{
    if (position >= input.size()) {
        return false;
    }

    const std::size_t newline = input.find('\n', position);
    if (newline == std::string_view::npos) {
        line = input.substr(position);
        position = input.size();
        had_eol = false;
        return true;
    }

    line = input.substr(position, newline - position);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    position = newline + 1U;
    had_eol = true;
    return true;
}

bool is_cipher_whitelisted(std::string_view ciphername)
{
    return ciphername == "aes256-ctr" ||
        ciphername == "aes256-gcm@openssh.com" ||
        ciphername == "chacha20-poly1305@openssh.com";
}

bool normalize_mpint(
    std::string_view encoded,
    std::vector<std::uint8_t>& value,
    std::size_t offset,
    AuditError& error)
{
    value.clear();
    if (encoded.empty()) {
        return true;
    }

    const auto first = static_cast<std::uint8_t>(
        static_cast<unsigned char>(encoded[0]));
    if ((first & 0x80U) != 0U) {
        error = make_error(ErrorCode::InvalidMpint, offset, "negative SSH mpint");
        return false;
    }

    std::size_t start = 0;
    if (first == 0U) {
        if (encoded.size() == 1U) {
            error = make_error(
                ErrorCode::InvalidMpint,
                offset,
                "non-canonical single-byte zero mpint");
            return false;
        }
        const auto second = static_cast<std::uint8_t>(
            static_cast<unsigned char>(encoded[1]));
        if ((second & 0x80U) == 0U) {
            error = make_error(
                ErrorCode::InvalidMpint,
                offset,
                "non-canonical redundant leading zero in mpint");
            return false;
        }
        start = 1U;
    }

    value.assign(encoded.begin() + static_cast<std::ptrdiff_t>(start), encoded.end());
    return true;
}

bool read_mpint(
    WireReader& reader,
    std::size_t max_field_bytes,
    std::vector<std::uint8_t>& value,
    AuditError& error)
{
    const std::size_t offset = reader.offset();
    std::string_view encoded;
    if (!reader.read_string(encoded, max_field_bytes, error)) {
        return false;
    }
    return normalize_mpint(encoded, value, offset, error);
}

unsigned int bit_length(std::uint8_t value)
{
    unsigned int bits = 0;
    while (value != 0U) {
        ++bits;
        value = static_cast<std::uint8_t>(value >> 1U);
    }
    return bits;
}

bool rsa_exponent_is_acceptable(const std::vector<std::uint8_t>& exponent)
{
    if (exponent.empty() || (exponent.back() & 1U) == 0U) {
        return false;
    }

    constexpr std::uint8_t minimum[] = {0x01U, 0x00U, 0x01U};
    if (exponent.size() < sizeof(minimum)) {
        return false;
    }
    if (exponent.size() > sizeof(minimum)) {
        return true;
    }
    return std::lexicographical_compare(
               minimum,
               minimum + sizeof(minimum),
               exponent.begin(),
               exponent.end()) == false;
}

bool vector_is_zero(const std::vector<std::uint8_t>& value)
{
    return value.empty() ||
        std::all_of(value.begin(), value.end(), [](std::uint8_t byte) {
            return byte == 0U;
        });
}

bool vector_less(
    const std::vector<std::uint8_t>& left,
    const std::vector<std::uint8_t>& right)
{
    if (left.size() != right.size()) {
        return left.size() < right.size();
    }
    return std::lexicographical_compare(
        left.begin(), left.end(), right.begin(), right.end());
}

bool equal_bytes(
    const std::vector<std::uint8_t>& left,
    const std::vector<std::uint8_t>& right)
{
    return left == right;
}

bool parse_public_key(
    std::string_view blob,
    const AuditPolicy& policy,
    PublicKey& key,
    AuditError& error)
{
    WireReader reader(blob);
    std::string_view key_type;
    if (!reader.read_string(key_type, policy.max_field_bytes, error)) {
        return false;
    }

    key.key_type.assign(key_type);
    key.wire_blob.assign(blob);

    if (key_type == "ssh-ed25519") {
        key.type = PublicKeyType::Ed25519;
        std::string_view public_key;
        if (!reader.read_string(public_key, policy.max_field_bytes, error)) {
            return false;
        }
        if (public_key.size() != 32U) {
            error = make_error(
                ErrorCode::InvalidKeyEncoding,
                reader.offset(),
                "ssh-ed25519 public key must be exactly 32 bytes");
            return false;
        }
        key.public_key.assign(public_key.begin(), public_key.end());
    } else if (key_type == "ssh-rsa") {
        key.type = PublicKeyType::Rsa;
        if (!read_mpint(reader, policy.max_field_bytes, key.rsa_exponent, error) ||
            !read_mpint(reader, policy.max_field_bytes, key.rsa_modulus, error)) {
            return false;
        }
        if (!rsa_exponent_is_acceptable(key.rsa_exponent)) {
            error = make_error(
                ErrorCode::InvalidRsaExponent,
                reader.offset(),
                "RSA exponent must be odd and at least 65537");
            return false;
        }
        if (key.rsa_modulus.empty() ||
            (key.rsa_modulus.back() & 1U) == 0U) {
            error = make_error(
                ErrorCode::InvalidKeyEncoding,
                reader.offset(),
                "RSA modulus must be a positive odd integer");
            return false;
        }

        const auto bytes_after_first =
            static_cast<unsigned int>(key.rsa_modulus.size() - 1U) * 8U;
        key.rsa_modulus_bits =
            bytes_after_first + bit_length(key.rsa_modulus.front());
        if (key.rsa_modulus_bits < 2048U) {
            error = make_error(
                ErrorCode::WeakRsaKey,
                reader.offset(),
                "RSA modulus must be at least 2048 bits");
            return false;
        }
    } else if (
        key_type == "ecdsa-sha2-nistp256" ||
        key_type == "ecdsa-sha2-nistp384") {
        const bool is_p256 = key_type == "ecdsa-sha2-nistp256";
        key.type = is_p256 ? PublicKeyType::EcdsaP256 : PublicKeyType::EcdsaP384;

        std::string_view curve;
        std::string_view point;
        if (!reader.read_string(curve, policy.max_field_bytes, error) ||
            !reader.read_string(point, policy.max_field_bytes, error)) {
            return false;
        }

        const std::string_view expected_curve = is_p256 ? "nistp256" : "nistp384";
        const std::size_t expected_point_size = is_p256 ? 65U : 97U;
        if (curve != expected_curve) {
            error = make_error(
                ErrorCode::InvalidKeyEncoding,
                reader.offset(),
                "ECDSA curve name does not match key type");
            return false;
        }
        if (point.size() != expected_point_size ||
            static_cast<std::uint8_t>(
                static_cast<unsigned char>(point.front())) != 0x04U) {
            error = make_error(
                ErrorCode::InvalidKeyEncoding,
                reader.offset(),
                "ECDSA public key must be an exact-length uncompressed SEC1 point");
            return false;
        }

        key.ec_curve.assign(curve);
        key.public_key.assign(point.begin(), point.end());
    } else {
        error = make_error(
            ErrorCode::UnsupportedKeyType,
            reader.offset(),
            "unsupported SSH public key type");
        return false;
    }

    if (!reader.at_end()) {
        error = make_error(
            ErrorCode::TrailingBytes,
            reader.offset(),
            "trailing bytes in SSH public key blob");
        return false;
    }
    return true;
}

bool parse_bcrypt_options(
    std::string_view options,
    const AuditPolicy& policy,
    BcryptOptions& result,
    AuditError& error)
{
    WireReader reader(options);
    std::string_view salt;
    std::uint32_t rounds = 0;
    if (!reader.read_string(salt, policy.max_field_bytes, error) ||
        !reader.read_u32(rounds, error)) {
        return false;
    }

    if (!reader.at_end()) {
        error = make_error(
            ErrorCode::InvalidKdfOptions,
            reader.offset(),
            "trailing bytes after bcrypt salt and rounds");
        return false;
    }

    const std::size_t minimum_salt = std::max<std::size_t>(
        16U, static_cast<std::size_t>(policy.min_bcrypt_salt_bytes));
    if (salt.size() < minimum_salt) {
        error = make_error(
            ErrorCode::BcryptSaltTooShort,
            0,
            "bcrypt salt must be at least 16 bytes");
        return false;
    }
    if (rounds < policy.min_bcrypt_rounds) {
        error = make_error(
            ErrorCode::BcryptRoundsTooLow,
            reader.offset() - 4U,
            "bcrypt rounds are below the policy minimum");
        return false;
    }
    if (rounds > policy.max_bcrypt_rounds) {
        error = make_error(
            ErrorCode::BcryptRoundsTooHigh,
            reader.offset() - 4U,
            "bcrypt rounds exceed the policy maximum");
        return false;
    }

    result.salt.assign(salt.begin(), salt.end());
    result.rounds = rounds;
    return true;
}

bool audit_metadata(
    const KeyEnvelope& envelope,
    const AuditPolicy& policy,
    BcryptOptions* parsed_bcrypt,
    AuditError& error)
{
    if (envelope.ciphername == "none") {
        if (policy.production_mode || !policy.allow_plaintext_private) {
            error = make_error(
                ErrorCode::UnencryptedPrivateKey,
                15U + 4U,
                "unencrypted OpenSSH private keys are forbidden by policy");
            return false;
        }
        if (envelope.kdfname != "none") {
            error = make_error(
                ErrorCode::UnsupportedKdf,
                15U,
                "ciphername=none requires kdfname=none");
            return false;
        }
        if (!envelope.kdfoptions.empty()) {
            error = make_error(
                ErrorCode::InvalidKdfOptions,
                15U,
                "ciphername=none requires empty kdfoptions");
            return false;
        }
        return true;
    }

    if (!is_cipher_whitelisted(envelope.ciphername)) {
        error = make_error(
            ErrorCode::WeakCipher,
            15U + 4U,
            "cipher suite is not in the production whitelist");
        return false;
    }

    if (envelope.kdfname != "bcrypt") {
        error = make_error(
            ErrorCode::UnsupportedKdf,
            15U,
            "encrypted OpenSSH private keys require kdfname=bcrypt");
        return false;
    }

    BcryptOptions bcrypt;
    const std::string_view options = envelope.kdfoptions.empty()
        ? std::string_view{}
        : std::string_view(
              reinterpret_cast<const char*>(envelope.kdfoptions.data()),
              envelope.kdfoptions.size());
    if (!parse_bcrypt_options(options, policy, bcrypt, error)) {
        return false;
    }
    if (parsed_bcrypt != nullptr) {
        *parsed_bcrypt = std::move(bcrypt);
    }
    return true;
}

bool compare_private_public(
    const PrivateKeyRecord& record,
    const PublicKey& public_key,
    AuditError& error)
{
    if (record.key_type != public_key.key_type || record.type != public_key.type) {
        error = make_error(
            ErrorCode::PrivatePublicMismatch,
            0,
            "private key type does not match outer public key type");
        return false;
    }

    if (record.type == PublicKeyType::Ed25519) {
        if (!equal_bytes(record.ed25519_public_key, public_key.public_key) ||
            record.ed25519_secret_key.size() != 64U) {
            error = make_error(
                ErrorCode::PrivatePublicMismatch,
                0,
                "Ed25519 private public key does not match outer public key");
            return false;
        }
        const auto secret_public_begin =
            record.ed25519_secret_key.begin() + 32;
        if (!std::equal(
                secret_public_begin,
                record.ed25519_secret_key.end(),
                record.ed25519_public_key.begin(),
                record.ed25519_public_key.end())) {
            error = make_error(
                ErrorCode::PrivatePublicMismatch,
                0,
                "Ed25519 secret key suffix does not match its public key");
            return false;
        }
        return true;
    }

    if (record.type == PublicKeyType::Rsa) {
        if (!equal_bytes(record.rsa_modulus, public_key.rsa_modulus) ||
            !equal_bytes(record.rsa_exponent, public_key.rsa_exponent)) {
            error = make_error(
                ErrorCode::PrivatePublicMismatch,
                0,
                "RSA private parameters do not match outer public key");
            return false;
        }
        return true;
    }

    if (record.ec_curve != public_key.ec_curve ||
        !equal_bytes(record.ec_public_key, public_key.public_key)) {
        error = make_error(
            ErrorCode::PrivatePublicMismatch,
            0,
            "ECDSA private parameters do not match outer public key");
        return false;
    }
    return true;
}

bool validate_rsa_private_values(
    const PrivateKeyRecord& record,
    AuditError& error)
{
    if (vector_is_zero(record.rsa_modulus) ||
        vector_is_zero(record.rsa_exponent) ||
        vector_is_zero(record.rsa_private_exponent) ||
        vector_is_zero(record.rsa_iqmp) ||
        vector_is_zero(record.rsa_prime1) ||
        vector_is_zero(record.rsa_prime2)) {
        error = make_error(
            ErrorCode::InvalidPrivateKeyEncoding,
            0,
            "RSA private parameters must be nonzero");
        return false;
    }
    if (!vector_less(record.rsa_private_exponent, record.rsa_modulus) ||
        !vector_less(record.rsa_prime1, record.rsa_modulus) ||
        !vector_less(record.rsa_prime2, record.rsa_modulus)) {
        error = make_error(
            ErrorCode::InvalidPrivateKeyEncoding,
            0,
            "RSA private parameters exceed the modulus");
        return false;
    }
    return true;
}

bool parse_private_record(
    WireReader& reader,
    const PublicKey& expected,
    const AuditPolicy& policy,
    PrivateKeyRecord& record,
    AuditError& error)
{
    const std::size_t type_offset = reader.offset();
    std::string_view key_type;
    if (!reader.read_string(key_type, policy.max_field_bytes, error)) {
        return false;
    }
    record.key_type.assign(key_type);

    if (key_type == "ssh-ed25519") {
        record.type = PublicKeyType::Ed25519;
        std::string_view public_key;
        std::string_view secret_key;
        if (!reader.read_string(public_key, policy.max_field_bytes, error) ||
            !reader.read_string(secret_key, policy.max_field_bytes, error)) {
            return false;
        }
        if (public_key.size() != 32U || secret_key.size() != 64U) {
            error = make_error(
                ErrorCode::InvalidPrivateKeyEncoding,
                reader.offset(),
                "Ed25519 private record has invalid key lengths");
            return false;
        }
        record.ed25519_public_key.assign(public_key.begin(), public_key.end());
        record.ed25519_secret_key.assign(secret_key.begin(), secret_key.end());
    } else if (key_type == "ssh-rsa") {
        record.type = PublicKeyType::Rsa;
        if (!read_mpint(reader, policy.max_field_bytes, record.rsa_modulus, error) ||
            !read_mpint(reader, policy.max_field_bytes, record.rsa_exponent, error) ||
            !read_mpint(
                reader,
                policy.max_field_bytes,
                record.rsa_private_exponent,
                error) ||
            !read_mpint(reader, policy.max_field_bytes, record.rsa_iqmp, error) ||
            !read_mpint(reader, policy.max_field_bytes, record.rsa_prime1, error) ||
            !read_mpint(reader, policy.max_field_bytes, record.rsa_prime2, error)) {
            return false;
        }
        if (!validate_rsa_private_values(record, error)) {
            return false;
        }
    } else if (
        key_type == "ecdsa-sha2-nistp256" ||
        key_type == "ecdsa-sha2-nistp384") {
        const bool is_p256 = key_type == "ecdsa-sha2-nistp256";
        record.type = is_p256 ? PublicKeyType::EcdsaP256 : PublicKeyType::EcdsaP384;

        std::string_view curve;
        std::string_view public_key;
        if (!reader.read_string(curve, policy.max_field_bytes, error) ||
            !reader.read_string(public_key, policy.max_field_bytes, error)) {
            return false;
        }
        if (!read_mpint(
                reader,
                policy.max_field_bytes,
                record.ec_private_scalar,
                error)) {
            return false;
        }

        const std::string_view expected_curve = is_p256 ? "nistp256" : "nistp384";
        const std::size_t expected_point_size = is_p256 ? 65U : 97U;
        if (curve != expected_curve || public_key.size() != expected_point_size ||
            static_cast<std::uint8_t>(
                static_cast<unsigned char>(public_key.front())) != 0x04U) {
            error = make_error(
                ErrorCode::InvalidPrivateKeyEncoding,
                reader.offset(),
                "ECDSA private record has invalid curve or public point");
            return false;
        }
        if (vector_is_zero(record.ec_private_scalar) ||
            record.ec_private_scalar.size() > (is_p256 ? 32U : 48U)) {
            error = make_error(
                ErrorCode::InvalidPrivateKeyEncoding,
                reader.offset(),
                "ECDSA private scalar is invalid");
            return false;
        }

        record.ec_curve.assign(curve);
        record.ec_public_key.assign(public_key.begin(), public_key.end());
    } else {
        error = make_error(
            ErrorCode::UnsupportedKeyType,
            type_offset,
            "unsupported SSH private key type");
        return false;
    }

    std::string_view comment;
    if (!reader.read_string(comment, policy.max_field_bytes, error)) {
        return false;
    }
    record.comment.assign(comment);

    return compare_private_public(record, expected, error);
}

} // namespace

std::string_view error_code_name(ErrorCode code) noexcept
{
    switch (code) {
    case ErrorCode::Ok:
        return "Ok";
    case ErrorCode::InvalidArgument:
        return "InvalidArgument";
    case ErrorCode::ResourceLimit:
        return "ResourceLimit";
    case ErrorCode::PemTooLarge:
        return "PemTooLarge";
    case ErrorCode::PemMissingBegin:
        return "PemMissingBegin";
    case ErrorCode::PemMissingEnd:
        return "PemMissingEnd";
    case ErrorCode::PemEmptyBody:
        return "PemEmptyBody";
    case ErrorCode::PemMalformedBoundary:
        return "PemMalformedBoundary";
    case ErrorCode::PemDuplicateBlock:
        return "PemDuplicateBlock";
    case ErrorCode::PemTrailingData:
        return "PemTrailingData";
    case ErrorCode::Base64InvalidCharacter:
        return "Base64InvalidCharacter";
    case ErrorCode::Base64InvalidLength:
        return "Base64InvalidLength";
    case ErrorCode::Base64InvalidPadding:
        return "Base64InvalidPadding";
    case ErrorCode::Base64NonZeroPaddingBits:
        return "Base64NonZeroPaddingBits";
    case ErrorCode::InvalidMagic:
        return "InvalidMagic";
    case ErrorCode::TruncatedField:
        return "TruncatedField";
    case ErrorCode::LengthOutOfBounds:
        return "LengthOutOfBounds";
    case ErrorCode::TrailingBytes:
        return "TrailingBytes";
    case ErrorCode::ZeroKeys:
        return "ZeroKeys";
    case ErrorCode::TooManyKeys:
        return "TooManyKeys";
    case ErrorCode::UnsupportedKeyType:
        return "UnsupportedKeyType";
    case ErrorCode::InvalidKeyEncoding:
        return "InvalidKeyEncoding";
    case ErrorCode::InvalidMpint:
        return "InvalidMpint";
    case ErrorCode::WeakRsaKey:
        return "WeakRsaKey";
    case ErrorCode::InvalidRsaExponent:
        return "InvalidRsaExponent";
    case ErrorCode::WeakCipher:
        return "WeakCipher";
    case ErrorCode::UnencryptedPrivateKey:
        return "UnencryptedPrivateKey";
    case ErrorCode::UnsupportedKdf:
        return "UnsupportedKdf";
    case ErrorCode::InvalidKdfOptions:
        return "InvalidKdfOptions";
    case ErrorCode::BcryptSaltTooShort:
        return "BcryptSaltTooShort";
    case ErrorCode::BcryptRoundsTooLow:
        return "BcryptRoundsTooLow";
    case ErrorCode::BcryptRoundsTooHigh:
        return "BcryptRoundsTooHigh";
    case ErrorCode::InvalidBlockSize:
        return "InvalidBlockSize";
    case ErrorCode::InvalidPrivateSectionSize:
        return "InvalidPrivateSectionSize";
    case ErrorCode::CheckIntMismatch:
        return "CheckIntMismatch";
    case ErrorCode::PrivateKeyCountMismatch:
        return "PrivateKeyCountMismatch";
    case ErrorCode::PrivatePublicMismatch:
        return "PrivatePublicMismatch";
    case ErrorCode::InvalidPrivateKeyEncoding:
        return "InvalidPrivateKeyEncoding";
    case ErrorCode::InvalidPadding:
        return "InvalidPadding";
    }
    return "Unknown";
}

std::size_t cipher_block_size(std::string_view ciphername) noexcept
{
    if (ciphername == "aes256-ctr" ||
        ciphername == "aes256-gcm@openssh.com") {
        return 16U;
    }
    if (ciphername == "chacha20-poly1305@openssh.com" ||
        ciphername == "none") {
        return 8U;
    }
    return 0U;
}

AuditError strict_base64_decode(
    std::string_view input,
    std::vector<std::uint8_t>& decoded)
{
    return strict_base64_decode(
        input, std::numeric_limits<std::size_t>::max(), decoded);
}

AuditError strict_base64_decode(
    std::string_view input,
    std::size_t max_decoded_bytes,
    std::vector<std::uint8_t>& decoded)
{
    decoded.clear();
    if (input.empty()) {
        return make_error(
            ErrorCode::Base64InvalidLength,
            0,
            "Base64 input is empty");
    }
    if ((input.size() % 4U) != 0U) {
        return make_error(
            ErrorCode::Base64InvalidLength,
            input.size(),
            "Base64 input length must be a multiple of four");
    }

    const std::size_t quartets = input.size() / 4U;
    if (quartets > (std::numeric_limits<std::size_t>::max() / 3U)) {
        return make_error(
            ErrorCode::ResourceLimit,
            0,
            "Base64 decoded size overflows size_t");
    }
    const std::size_t capacity = quartets * 3U;
    if (capacity > max_decoded_bytes) {
        return make_error(
            ErrorCode::ResourceLimit,
            0,
            "Base64 decoded size exceeds policy limit");
    }

    decoded.reserve(capacity);
    for (std::size_t quartet = 0; quartet < quartets; ++quartet) {
        const std::size_t offset = quartet * 4U;
        const bool is_last = quartet + 1U == quartets;

        const char c0 = input[offset];
        const char c1 = input[offset + 1U];
        const char c2 = input[offset + 2U];
        const char c3 = input[offset + 3U];
        if (c0 == '=' || c1 == '=') {
            return make_error(
                ErrorCode::Base64InvalidPadding,
                offset,
                "Base64 padding is not allowed in the first two characters");
        }

        const int v0 = base64_value(c0);
        const int v1 = base64_value(c1);
        if (v0 < 0 || v1 < 0) {
            return make_error(
                ErrorCode::Base64InvalidCharacter,
                offset,
                "invalid Base64 character");
        }

        const auto first_byte = static_cast<std::uint8_t>(
            (static_cast<unsigned int>(v0) << 2U) |
            (static_cast<unsigned int>(v1) >> 4U));

        if (c2 == '=') {
            if (!is_last || c3 != '=') {
                return make_error(
                    ErrorCode::Base64InvalidPadding,
                    offset,
                    "invalid Base64 padding position");
            }
            if ((v1 & 0x0F) != 0) {
                return make_error(
                    ErrorCode::Base64NonZeroPaddingBits,
                    offset,
                    "nonzero reserved bits at end of Base64 input");
            }
            decoded.push_back(first_byte);
            continue;
        }

        const int v2 = base64_value(c2);
        if (v2 < 0) {
            return make_error(
                ErrorCode::Base64InvalidCharacter,
                offset + 2U,
                "invalid Base64 character");
        }
        const auto second_byte = static_cast<std::uint8_t>(
            (static_cast<unsigned int>(v1) << 4U) |
            (static_cast<unsigned int>(v2) >> 2U));

        if (c3 == '=') {
            if (!is_last) {
                return make_error(
                    ErrorCode::Base64InvalidPadding,
                    offset,
                    "Base64 padding before the final quartet");
            }
            if ((v2 & 0x03) != 0) {
                return make_error(
                    ErrorCode::Base64NonZeroPaddingBits,
                    offset,
                    "nonzero reserved bits at end of Base64 input");
            }
            decoded.push_back(first_byte);
            decoded.push_back(second_byte);
            continue;
        }

        const int v3 = base64_value(c3);
        if (v3 < 0) {
            return make_error(
                ErrorCode::Base64InvalidCharacter,
                offset + 3U,
                "invalid Base64 character");
        }
        const auto third_byte = static_cast<std::uint8_t>(
            (static_cast<unsigned int>(v2) << 6U) |
            static_cast<unsigned int>(v3));
        decoded.push_back(first_byte);
        decoded.push_back(second_byte);
        decoded.push_back(third_byte);
    }

    return AuditError{};
}

AuditError decode_openssh_pem(
    std::string_view pem,
    const AuditPolicy& policy,
    std::vector<std::uint8_t>& decoded)
{
    decoded.clear();
    AuditError error;
    if (!validate_policy(policy, error)) {
        return error;
    }
    if (pem.size() > policy.max_pem_bytes) {
        return make_error(
            ErrorCode::PemTooLarge,
            0,
            "PEM input exceeds policy size limit");
    }

    std::size_t position = 0;
    std::string_view line;
    bool had_eol = false;
    if (!read_line(pem, position, line, had_eol) || line != kPemBegin) {
        return make_error(
            ErrorCode::PemMissingBegin,
            0,
            "input must start with the exact OpenSSH private key BEGIN line");
    }

    std::string body;
    body.reserve(pem.size() < 64U ? pem.size() : pem.size() - 64U);
    bool found_end = false;
    while (read_line(pem, position, line, had_eol)) {
        if (line == kPemEnd) {
            found_end = true;
            break;
        }
        if (line == kPemBegin) {
            return make_error(
                ErrorCode::PemDuplicateBlock,
                position,
                "duplicate OpenSSH private key PEM block");
        }
        if (line.empty()) {
            return make_error(
                ErrorCode::PemMalformedBoundary,
                position,
                "blank lines are not allowed in a PEM body");
        }
        if (body.size() > policy.max_pem_bytes - line.size()) {
            return make_error(
                ErrorCode::PemTooLarge,
                position,
                "PEM body exceeds policy size limit");
        }
        body.append(line.data(), line.size());
    }

    if (!found_end) {
        return make_error(
            ErrorCode::PemMissingEnd,
            pem.size(),
            "missing exact OpenSSH private key END line");
    }
    if (body.empty()) {
        return make_error(
            ErrorCode::PemEmptyBody,
            position,
            "OpenSSH private key PEM body is empty");
    }
    if (position < pem.size()) {
        const std::string_view remainder = pem.substr(position);
        if (remainder.size() >= kPemBegin.size() &&
            remainder.compare(0, kPemBegin.size(), kPemBegin) == 0) {
            return make_error(
                ErrorCode::PemDuplicateBlock,
                position,
                "a second OpenSSH private key PEM block follows the first");
        }
        return make_error(
            ErrorCode::PemTrailingData,
            position,
            "data follows the OpenSSH private key END line");
    }

    return strict_base64_decode(body, policy.max_decoded_bytes, decoded);
}

AuditError parse_openssh_key_v1(
    std::string_view decoded,
    const AuditPolicy& policy,
    KeyEnvelope& envelope)
{
    envelope = KeyEnvelope{};
    AuditError error;
    if (!validate_policy(policy, error)) {
        return error;
    }
    if (decoded.size() < kMagic.size() ||
        decoded.compare(0, kMagic.size(), kMagic) != 0) {
        return make_error(
            ErrorCode::InvalidMagic,
            0,
            "decoded key does not begin with openssh-key-v1 NUL");
    }
    if (decoded.size() > policy.max_decoded_bytes) {
        return make_error(
            ErrorCode::ResourceLimit,
            0,
            "decoded key exceeds policy size limit");
    }

    WireReader reader(decoded.substr(kMagic.size()));
    std::string_view ciphername;
    std::string_view kdfname;
    std::string_view kdfoptions;
    std::uint32_t number_of_keys = 0;
    if (!reader.read_string(ciphername, policy.max_field_bytes, error) ||
        !reader.read_string(kdfname, policy.max_field_bytes, error) ||
        !reader.read_string(kdfoptions, policy.max_field_bytes, error) ||
        !reader.read_u32(number_of_keys, error)) {
        return error;
    }

    if (number_of_keys == 0U) {
        return make_error(
            ErrorCode::ZeroKeys,
            reader.offset() - 4U,
            "number_of_keys must be at least 1");
    }
    if (number_of_keys > policy.max_keys) {
        return make_error(
            ErrorCode::TooManyKeys,
            reader.offset() - 4U,
            "number_of_keys exceeds policy maximum");
    }

    envelope.ciphername.assign(ciphername);
    envelope.kdfname.assign(kdfname);
    envelope.kdfoptions.assign(kdfoptions.begin(), kdfoptions.end());
    envelope.number_of_keys = number_of_keys;
    envelope.public_keys.reserve(static_cast<std::size_t>(number_of_keys));

    for (std::uint32_t index = 0; index < number_of_keys; ++index) {
        std::string_view blob;
        if (!reader.read_string(blob, policy.max_field_bytes, error)) {
            return error;
        }
        PublicKey key;
        if (!parse_public_key(blob, policy, key, error)) {
            return error;
        }
        envelope.public_keys.push_back(std::move(key));
    }

    std::string_view private_section;
    if (!reader.read_string(private_section, policy.max_field_bytes, error)) {
        return error;
    }
    envelope.private_section_blob.assign(
        private_section.begin(), private_section.end());

    if (!reader.at_end()) {
        return make_error(
            ErrorCode::TrailingBytes,
            reader.offset(),
            "trailing bytes after private_section_blob");
    }

    if (!audit_metadata(envelope, policy, &envelope.bcrypt_options, error)) {
        return error;
    }
    envelope.bcrypt_options_present = envelope.kdfname == "bcrypt";
    return AuditError{};
}

AuditError audit_private_section(
    std::string_view private_section,
    std::size_t block_size,
    const KeyEnvelope& envelope,
    const AuditPolicy& policy,
    PrivateSection& result)
{
    result = PrivateSection{};
    AuditError error;
    if (!validate_policy(policy, error)) {
        return error;
    }
    if (!audit_metadata(envelope, policy, nullptr, error)) {
        return error;
    }
    if (block_size != 8U && block_size != 16U) {
        return make_error(
            ErrorCode::InvalidBlockSize,
            0,
            "private section block size must be 8 or 16");
    }
    if (private_section.empty() ||
        (private_section.size() % block_size) != 0U) {
        return make_error(
            ErrorCode::InvalidPrivateSectionSize,
            0,
            "private section length must be a positive multiple of block size");
    }
    if (private_section.size() > policy.max_decoded_bytes) {
        return make_error(
            ErrorCode::ResourceLimit,
            0,
            "private section exceeds policy size limit");
    }
    if (envelope.number_of_keys == 0U ||
        envelope.public_keys.size() !=
            static_cast<std::size_t>(envelope.number_of_keys)) {
        return make_error(
            ErrorCode::InvalidArgument,
            0,
            "envelope key count is inconsistent");
    }

    WireReader reader(private_section);
    if (!reader.read_u32(result.checkint1, error) ||
        !reader.read_u32(result.checkint2, error)) {
        return error;
    }
    if (result.checkint1 != result.checkint2) {
        return make_error(
            ErrorCode::CheckIntMismatch,
            4U,
            "checkint1 and checkint2 do not match");
    }

    result.keys.reserve(envelope.public_keys.size());
    for (std::size_t index = 0; index < envelope.public_keys.size(); ++index) {
        PrivateKeyRecord record;
        if (!parse_private_record(
                reader, envelope.public_keys[index], policy, record, error)) {
            if (error.code == ErrorCode::PrivatePublicMismatch) {
                error.message += " at private key index " +
                    std::to_string(index);
            }
            return error;
        }
        result.keys.push_back(std::move(record));
    }

    if (result.keys.size() != envelope.public_keys.size()) {
        return make_error(
            ErrorCode::PrivateKeyCountMismatch,
            reader.offset(),
            "parsed private key count does not match number_of_keys");
    }

    const std::size_t padding_length = reader.remaining();
    if (padding_length == 0U || padding_length >= block_size) {
        return make_error(
            ErrorCode::InvalidPadding,
            reader.offset(),
            "padding length must be in the range [1, block_size)");
    }
    const std::string_view padding = reader.remaining_view();
    for (std::size_t index = 0; index < padding.size(); ++index) {
        const auto expected = static_cast<std::uint8_t>(index + 1U);
        if (static_cast<std::uint8_t>(
                static_cast<unsigned char>(padding[index])) != expected) {
            return make_error(
                ErrorCode::InvalidPadding,
                reader.offset() + index,
                "private section padding is not the deterministic 1..N sequence");
        }
    }

    result.padding_length = padding_length;
    return AuditError{};
}

AuditError audit_pem(
    std::string_view pem,
    const AuditPolicy& policy,
    AuditReport& report)
{
    report = AuditReport{};
    std::vector<std::uint8_t> decoded;
    AuditError error = decode_openssh_pem(pem, policy, decoded);
    if (error) {
        return error;
    }

    const std::string_view decoded_view(
        reinterpret_cast<const char*>(decoded.data()),
        decoded.size());
    return parse_openssh_key_v1(decoded_view, policy, report.envelope);
}

AuditError audit_pem(
    std::string_view pem,
    std::string_view decrypted_private_section,
    std::size_t block_size,
    const AuditPolicy& policy,
    AuditReport& report)
{
    AuditError error = audit_pem(pem, policy, report);
    if (error) {
        return error;
    }

    error = audit_private_section(
        decrypted_private_section,
        block_size,
        report.envelope,
        policy,
        report.private_section);
    if (error) {
        report.private_section = PrivateSection{};
        report.private_section_verified = false;
        return error;
    }

    report.private_section_verified = true;
    return AuditError{};
}

AuditError audit_pem(
    std::string_view pem,
    std::string_view decrypted_private_section,
    const AuditPolicy& policy,
    AuditReport& report)
{
    AuditError error = audit_pem(pem, policy, report);
    if (error) {
        return error;
    }

    const std::size_t block_size = cipher_block_size(report.envelope.ciphername);
    if (block_size == 0U) {
        return make_error(
            ErrorCode::InvalidBlockSize,
            0,
            "cannot derive block size from unknown cipher suite");
    }

    error = audit_private_section(
        decrypted_private_section,
        block_size,
        report.envelope,
        policy,
        report.private_section);
    if (error) {
        report.private_section = PrivateSection{};
        report.private_section_verified = false;
        return error;
    }

    report.private_section_verified = true;
    return AuditError{};
}

} // namespace openssh
} // namespace kms
