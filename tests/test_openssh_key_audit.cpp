#include "kms/openssh_key_audit.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using kms::openssh::AuditError;
using kms::openssh::AuditPolicy;
using kms::openssh::AuditReport;
using kms::openssh::ErrorCode;
using kms::openssh::KeyEnvelope;
using kms::openssh::PrivateSection;

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

#define CHECK_ERROR(expression, expected_code)                                      \
    do {                                                                            \
        const AuditError audit_error_value = (expression);                          \
        check(                                                                      \
            audit_error_value.code == (expected_code),                              \
            #expression " returns " #expected_code,                                 \
            __LINE__);                                                              \
        if (audit_error_value.code != (expected_code)) {                            \
            std::cerr << "  actual: "                                               \
                      << kms::openssh::error_code_name(audit_error_value.code)       \
                      << " at " << audit_error_value.offset << ": "                  \
                      << audit_error_value.message << '\n';                         \
        }                                                                           \
    } while (false)

void put_u32(Bytes& output, std::uint32_t value)
{
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void put_bytes(Bytes& output, const Bytes& value)
{
    output.insert(output.end(), value.begin(), value.end());
}

void put_bytes_field(Bytes& output, const Bytes& value)
{
    if (value.size() > 0xFFFFFFFFU) {
        std::abort();
    }
    put_u32(output, static_cast<std::uint32_t>(value.size()));
    put_bytes(output, value);
}

void put_string(Bytes& output, std::string_view value)
{
    Bytes bytes;
    bytes.reserve(value.size());
    for (const char character : value) {
        bytes.push_back(static_cast<std::uint8_t>(
            static_cast<unsigned char>(character)));
    }
    put_bytes_field(output, bytes);
}

void put_mpint(Bytes& output, const Bytes& value)
{
    Bytes encoded;
    if (!value.empty() && (value.front() & 0x80U) != 0U) {
        encoded.push_back(0U);
    }
    put_bytes(encoded, value);
    put_bytes_field(output, encoded);
}

Bytes magic()
{
    return Bytes{
        static_cast<std::uint8_t>('o'),
        static_cast<std::uint8_t>('p'),
        static_cast<std::uint8_t>('e'),
        static_cast<std::uint8_t>('n'),
        static_cast<std::uint8_t>('s'),
        static_cast<std::uint8_t>('s'),
        static_cast<std::uint8_t>('h'),
        static_cast<std::uint8_t>('-'),
        static_cast<std::uint8_t>('k'),
        static_cast<std::uint8_t>('e'),
        static_cast<std::uint8_t>('y'),
        static_cast<std::uint8_t>('-'),
        static_cast<std::uint8_t>('v'),
        static_cast<std::uint8_t>('1'),
        0U};
}

Bytes make_ed25519_public_key(const Bytes& public_key)
{
    Bytes blob;
    put_string(blob, "ssh-ed25519");
    put_bytes_field(blob, public_key);
    return blob;
}

Bytes make_rsa_public_key(const Bytes& modulus, const Bytes& exponent)
{
    Bytes blob;
    put_string(blob, "ssh-rsa");
    put_mpint(blob, exponent);
    put_mpint(blob, modulus);
    return blob;
}

Bytes make_ecdsa_public_key(
    std::string_view key_type,
    std::string_view curve,
    const Bytes& point)
{
    Bytes blob;
    put_string(blob, key_type);
    put_string(blob, curve);
    put_bytes_field(blob, point);
    return blob;
}

Bytes make_bcrypt_options(const Bytes& salt, std::uint32_t rounds)
{
    Bytes options;
    put_bytes_field(options, salt);
    put_u32(options, rounds);
    return options;
}

Bytes make_envelope(
    std::string_view ciphername,
    std::string_view kdfname,
    const Bytes& kdfoptions,
    const std::vector<Bytes>& public_keys,
    const Bytes& private_section)
{
    Bytes decoded = magic();
    put_string(decoded, ciphername);
    put_string(decoded, kdfname);
    put_bytes_field(decoded, kdfoptions);
    if (public_keys.size() > 0xFFFFFFFFU) {
        std::abort();
    }
    put_u32(decoded, static_cast<std::uint32_t>(public_keys.size()));
    for (const Bytes& public_key : public_keys) {
        put_bytes_field(decoded, public_key);
    }
    put_bytes_field(decoded, private_section);
    return decoded;
}

std::string base64_encode(const Bytes& data)
{
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((data.size() + 2U) / 3U) * 4U);

    for (std::size_t index = 0; index < data.size(); index += 3U) {
        const std::size_t remaining = data.size() - index;
        const std::uint32_t first = data[index];
        const std::uint32_t second = remaining > 1U ? data[index + 1U] : 0U;
        const std::uint32_t third = remaining > 2U ? data[index + 2U] : 0U;
        const std::uint32_t combined =
            (first << 16U) | (second << 8U) | third;

        encoded.push_back(alphabet[static_cast<std::size_t>(
            (combined >> 18U) & 0x3FU)]);
        encoded.push_back(alphabet[static_cast<std::size_t>(
            (combined >> 12U) & 0x3FU)]);
        if (remaining > 1U) {
            encoded.push_back(alphabet[static_cast<std::size_t>(
                (combined >> 6U) & 0x3FU)]);
        } else {
            encoded.push_back('=');
        }
        if (remaining > 2U) {
            encoded.push_back(alphabet[static_cast<std::size_t>(
                combined & 0x3FU)]);
        } else {
            encoded.push_back('=');
        }
    }
    return encoded;
}

std::string make_pem(const Bytes& decoded)
{
    const std::string encoded = base64_encode(decoded);
    std::string pem = "-----BEGIN OPENSSH PRIVATE KEY-----\n";
    for (std::size_t offset = 0; offset < encoded.size(); offset += 70U) {
        const std::size_t length = std::min<std::size_t>(
            70U, encoded.size() - offset);
        pem.append(encoded, offset, length);
        pem.push_back('\n');
    }
    pem += "-----END OPENSSH PRIVATE KEY-----\n";
    return pem;
}

Bytes ed25519_private_record(
    const Bytes& public_key,
    const Bytes& secret_key,
    std::string_view comment)
{
    Bytes record;
    put_string(record, "ssh-ed25519");
    put_bytes_field(record, public_key);
    put_bytes_field(record, secret_key);
    put_string(record, comment);
    return record;
}

Bytes rsa_private_record(
    const Bytes& modulus,
    const Bytes& exponent,
    std::string_view comment)
{
    Bytes record;
    put_string(record, "ssh-rsa");
    put_mpint(record, modulus);
    put_mpint(record, exponent);
    put_mpint(record, Bytes{1U});
    put_mpint(record, Bytes{1U});
    put_mpint(record, Bytes{2U});
    put_mpint(record, Bytes{3U});
    put_string(record, comment);
    return record;
}

Bytes ecdsa_private_record(
    std::string_view key_type,
    std::string_view curve,
    const Bytes& point,
    const Bytes& scalar,
    std::string_view comment)
{
    Bytes record;
    put_string(record, key_type);
    put_string(record, curve);
    put_bytes_field(record, point);
    put_mpint(record, scalar);
    put_string(record, comment);
    return record;
}

Bytes make_private_section(
    const std::vector<Bytes>& records,
    std::size_t block_size,
    std::uint32_t checkint1 = 0x11223344U,
    std::uint32_t checkint2 = 0x11223344U)
{
    Bytes section;
    put_u32(section, checkint1);
    put_u32(section, checkint2);
    for (const Bytes& record : records) {
        put_bytes(section, record);
    }

    const std::size_t padding =
        block_size - (section.size() % block_size);
    CHECK(padding < block_size);
    for (std::size_t index = 0; index < padding; ++index) {
        section.push_back(static_cast<std::uint8_t>(index + 1U));
    }
    return section;
}

AuditPolicy plaintext_policy()
{
    AuditPolicy policy;
    policy.production_mode = false;
    policy.allow_plaintext_private = true;
    return policy;
}

Bytes make_ed25519_material(
    Bytes& outer_public,
    Bytes& private_record)
{
    outer_public.assign(32U, 0xA5U);
    Bytes secret_key(32U, 0x5AU);
    secret_key.insert(
        secret_key.end(), outer_public.begin(), outer_public.end());
    private_record = ed25519_private_record(outer_public, secret_key, "ed-test");
    return make_ed25519_public_key(outer_public);
}

Bytes make_rsa_modulus()
{
    Bytes modulus(256U, 0x6DU);
    modulus.front() = 0x80U;
    modulus.back() = 0x01U;
    return modulus;
}

void test_strict_base64()
{
    Bytes decoded;
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AQIDBA==", decoded),
        ErrorCode::Ok);
    CHECK(decoded == (Bytes{1U, 2U, 3U, 4U}));

    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AQIDB", decoded),
        ErrorCode::Base64InvalidLength);
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AQID!A==", decoded),
        ErrorCode::Base64InvalidCharacter);
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AA=A", decoded),
        ErrorCode::Base64InvalidPadding);
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AA==AAAA", decoded),
        ErrorCode::Base64InvalidPadding);
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AB==", decoded),
        ErrorCode::Base64NonZeroPaddingBits);
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AAB=", decoded),
        ErrorCode::Base64NonZeroPaddingBits);
    CHECK_ERROR(
        kms::openssh::strict_base64_decode("AAA=", decoded),
        ErrorCode::Ok);
    CHECK(decoded == (Bytes{0U, 0U}));
}

void test_pem_boundaries()
{
    Bytes public_key;
    Bytes private_record;
    const Bytes public_blob = make_ed25519_material(public_key, private_record);
    const Bytes private_section =
        make_private_section({private_record}, 8U);
    const Bytes envelope = make_envelope(
        "none", "none", Bytes{}, {public_blob}, private_section);
    const std::string pem = make_pem(envelope);

    Bytes decoded;
    CHECK_ERROR(
        kms::openssh::decode_openssh_pem(pem, AuditPolicy{}, decoded),
        ErrorCode::Ok);
    CHECK(decoded == envelope);

    CHECK_ERROR(
        kms::openssh::decode_openssh_pem(
            "smuggled\n" + pem, AuditPolicy{}, decoded),
        ErrorCode::PemMissingBegin);
    CHECK_ERROR(
        kms::openssh::decode_openssh_pem(
            pem + "smuggled", AuditPolicy{}, decoded),
        ErrorCode::PemTrailingData);
    CHECK_ERROR(
        kms::openssh::decode_openssh_pem(
            pem + pem, AuditPolicy{}, decoded),
        ErrorCode::PemDuplicateBlock);
    CHECK_ERROR(
        kms::openssh::decode_openssh_pem(
            "-----BEGIN OPENSSH PRIVATE KEY-----\nAA==\n",
            AuditPolicy{},
            decoded),
        ErrorCode::PemMissingEnd);
    CHECK_ERROR(
        kms::openssh::decode_openssh_pem(
            "-----BEGIN OPENSSH PRIVATE KEY-----\n"
            "-----END OPENSSH PRIVATE KEY-----\n",
            AuditPolicy{},
            decoded),
        ErrorCode::PemEmptyBody);
}

void test_length_overflow_and_trailing_bytes()
{
    Bytes overflow = magic();
    put_u32(overflow, 0xFFFFFFFFU);
    KeyEnvelope envelope;
    CHECK_ERROR(
        kms::openssh::parse_openssh_key_v1(
            std::string_view(
                reinterpret_cast<const char*>(overflow.data()),
                overflow.size()),
            AuditPolicy{},
            envelope),
        ErrorCode::LengthOutOfBounds);

    Bytes public_key;
    Bytes private_record;
    const Bytes public_blob = make_ed25519_material(public_key, private_record);
    const Bytes private_section =
        make_private_section({private_record}, 8U);
    Bytes decoded = make_envelope(
        "none", "none", Bytes{}, {public_blob}, private_section);
    decoded.push_back(0x42U);
    decoded.push_back(0x43U);
    CHECK_ERROR(
        kms::openssh::parse_openssh_key_v1(
            std::string_view(
                reinterpret_cast<const char*>(decoded.data()),
                decoded.size()),
            plaintext_policy(),
            envelope),
        ErrorCode::TrailingBytes);
}

void test_valid_encrypted_ed25519()
{
    Bytes outer_public;
    Bytes private_record;
    const Bytes public_blob = make_ed25519_material(outer_public, private_record);
    const Bytes private_section =
        make_private_section({private_record}, 16U);
    const Bytes bcrypt = make_bcrypt_options(Bytes(16U, 0x31U), 16U);
    const Bytes decoded = make_envelope(
        "aes256-ctr", "bcrypt", bcrypt, {public_blob}, private_section);
    const std::string pem = make_pem(decoded);

    AuditReport report;
    CHECK_ERROR(
        kms::openssh::audit_pem(
            pem,
            std::string_view(
                reinterpret_cast<const char*>(private_section.data()),
                private_section.size()),
            AuditPolicy{},
            report),
        ErrorCode::Ok);
    CHECK(report.private_section_verified);
    CHECK(report.envelope.number_of_keys == 1U);
    CHECK(report.envelope.ciphername == "aes256-ctr");
    CHECK(report.envelope.bcrypt_options_present);
    CHECK(report.envelope.bcrypt_options.salt.size() == 16U);
    CHECK(report.envelope.bcrypt_options.rounds == 16U);
    CHECK(report.private_section.keys.size() == 1U);
    CHECK(report.private_section.padding_length == 6U);

    AuditReport metadata_report;
    CHECK_ERROR(
        kms::openssh::audit_pem(pem, AuditPolicy{}, metadata_report),
        ErrorCode::Ok);
    CHECK(!metadata_report.private_section_verified);
}

void test_valid_encrypted_rsa()
{
    const Bytes modulus = make_rsa_modulus();
    const Bytes exponent{0x01U, 0x00U, 0x01U};
    const Bytes public_blob = make_rsa_public_key(modulus, exponent);
    const Bytes private_record = rsa_private_record(modulus, exponent, "rsa-test");
    const Bytes private_section =
        make_private_section({private_record}, 16U);
    const Bytes bcrypt = make_bcrypt_options(Bytes(16U, 0x32U), 24U);
    const Bytes decoded = make_envelope(
        "aes256-gcm@openssh.com",
        "bcrypt",
        bcrypt,
        {public_blob},
        private_section);
    const std::string pem = make_pem(decoded);

    AuditReport report;
    CHECK_ERROR(
        kms::openssh::audit_pem(
            pem,
            std::string_view(
                reinterpret_cast<const char*>(private_section.data()),
                private_section.size()),
            16U,
            AuditPolicy{},
            report),
        ErrorCode::Ok);
    CHECK(report.private_section_verified);
    CHECK(report.envelope.public_keys.size() == 1U);
    CHECK(report.envelope.public_keys.front().rsa_modulus_bits == 2048U);
}

void test_valid_ecdsa()
{
    Bytes point(65U, 0x22U);
    point.front() = 0x04U;
    Bytes scalar(32U, 0x11U);
    const Bytes public_blob =
        make_ecdsa_public_key("ecdsa-sha2-nistp256", "nistp256", point);
    const Bytes private_record = ecdsa_private_record(
        "ecdsa-sha2-nistp256", "nistp256", point, scalar, "ec-test");
    const Bytes private_section =
        make_private_section({private_record}, 8U);
    const Bytes bcrypt = make_bcrypt_options(Bytes(16U, 0x33U), 16U);
    const Bytes decoded = make_envelope(
        "chacha20-poly1305@openssh.com",
        "bcrypt",
        bcrypt,
        {public_blob},
        private_section);
    const std::string pem = make_pem(decoded);

    AuditReport report;
    CHECK_ERROR(
        kms::openssh::audit_pem(
            pem,
            std::string_view(
                reinterpret_cast<const char*>(private_section.data()),
                private_section.size()),
            8U,
            AuditPolicy{},
            report),
        ErrorCode::Ok);
    CHECK(report.private_section_verified);
}

void test_cipher_and_kdf_downgrades()
{
    Bytes outer_public;
    Bytes private_record;
    const Bytes public_blob = make_ed25519_material(outer_public, private_record);
    const Bytes private_section =
        make_private_section({private_record}, 16U);

    AuditReport report;
    const Bytes plaintext = make_envelope(
        "none", "none", Bytes{}, {public_blob}, private_section);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(plaintext), AuditPolicy{}, report),
        ErrorCode::UnencryptedPrivateKey);

    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(plaintext), plaintext_policy(), report),
        ErrorCode::Ok);
    CHECK(!report.private_section_verified);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(plaintext),
            std::string_view(
                reinterpret_cast<const char*>(private_section.data()),
                private_section.size()),
            8U,
            plaintext_policy(),
            report),
        ErrorCode::Ok);
    CHECK(report.private_section_verified);

    const Bytes weak_cipher = make_envelope(
        "aes128-cbc",
        "bcrypt",
        make_bcrypt_options(Bytes(16U, 0x44U), 16U),
        {public_blob},
        private_section);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(weak_cipher), AuditPolicy{}, report),
        ErrorCode::WeakCipher);

    const Bytes low_rounds = make_envelope(
        "aes256-ctr",
        "bcrypt",
        make_bcrypt_options(Bytes(16U, 0x45U), 4U),
        {public_blob},
        private_section);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(low_rounds), AuditPolicy{}, report),
        ErrorCode::BcryptRoundsTooLow);

    const Bytes short_salt = make_envelope(
        "aes256-ctr",
        "bcrypt",
        make_bcrypt_options(Bytes(8U, 0x46U), 16U),
        {public_blob},
        private_section);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(short_salt), AuditPolicy{}, report),
        ErrorCode::BcryptSaltTooShort);

    const Bytes high_rounds = make_envelope(
        "aes256-ctr",
        "bcrypt",
        make_bcrypt_options(Bytes(16U, 0x48U), 1000001U),
        {public_blob},
        private_section);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(high_rounds), AuditPolicy{}, report),
        ErrorCode::BcryptRoundsTooHigh);

    Bytes trailing_kdf = make_bcrypt_options(Bytes(16U, 0x47U), 16U);
    trailing_kdf.push_back(0x99U);
    const Bytes bad_kdf_options = make_envelope(
        "aes256-ctr",
        "bcrypt",
        trailing_kdf,
        {public_blob},
        private_section);
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(bad_kdf_options), AuditPolicy{}, report),
        ErrorCode::InvalidKdfOptions);
}

void test_outer_public_key_policy()
{
    const Bytes exponent{0x01U, 0x00U, 0x01U};
    Bytes weak_modulus(128U, 0x55U);
    weak_modulus.front() = 0x80U;
    weak_modulus.back() = 0x01U;
    const Bytes bcrypt = make_bcrypt_options(Bytes(16U, 0x51U), 16U);

    AuditReport report;
    const Bytes weak_rsa = make_envelope(
        "aes256-ctr",
        "bcrypt",
        bcrypt,
        {make_rsa_public_key(weak_modulus, exponent)},
        Bytes(16U, 0U));
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(weak_rsa), AuditPolicy{}, report),
        ErrorCode::WeakRsaKey);

    const Bytes strong_modulus = make_rsa_modulus();
    const Bytes even_exponent{0x01U, 0x00U, 0x00U};
    const Bytes bad_exponent = make_envelope(
        "aes256-ctr",
        "bcrypt",
        bcrypt,
        {make_rsa_public_key(strong_modulus, even_exponent)},
        Bytes(16U, 0U));
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(bad_exponent), AuditPolicy{}, report),
        ErrorCode::InvalidRsaExponent);

    Bytes compressed_point(65U, 0x22U);
    compressed_point.front() = 0x02U;
    const Bytes bad_ecdsa = make_envelope(
        "aes256-ctr",
        "bcrypt",
        bcrypt,
        {make_ecdsa_public_key(
            "ecdsa-sha2-nistp256", "nistp256", compressed_point)},
        Bytes(16U, 0U));
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(bad_ecdsa), AuditPolicy{}, report),
        ErrorCode::InvalidKeyEncoding);
}

void test_private_section_attacks()
{
    Bytes outer_public;
    Bytes private_record;
    const Bytes public_blob = make_ed25519_material(outer_public, private_record);
    const Bytes private_section =
        make_private_section({private_record}, 16U);
    const Bytes bcrypt = make_bcrypt_options(Bytes(16U, 0x61U), 16U);
    const Bytes decoded = make_envelope(
        "aes256-ctr", "bcrypt", bcrypt, {public_blob}, private_section);
    const std::string pem = make_pem(decoded);

    KeyEnvelope envelope;
    CHECK_ERROR(
        kms::openssh::parse_openssh_key_v1(
            std::string_view(
                reinterpret_cast<const char*>(decoded.data()),
                decoded.size()),
            AuditPolicy{},
            envelope),
        ErrorCode::Ok);

    Bytes bad_checkint = private_section;
    bad_checkint[0] = static_cast<std::uint8_t>(bad_checkint[0] ^ 0xFFU);
    PrivateSection parsed;
    CHECK_ERROR(
        kms::openssh::audit_private_section(
            std::string_view(
                reinterpret_cast<const char*>(bad_checkint.data()),
                bad_checkint.size()),
            16U,
            envelope,
            AuditPolicy{},
            parsed),
        ErrorCode::CheckIntMismatch);

    Bytes bad_padding = private_section;
    CHECK(!bad_padding.empty());
    bad_padding.back() = 0x7FU;
    CHECK_ERROR(
        kms::openssh::audit_private_section(
            std::string_view(
                reinterpret_cast<const char*>(bad_padding.data()),
                bad_padding.size()),
            16U,
            envelope,
            AuditPolicy{},
            parsed),
        ErrorCode::InvalidPadding);

    Bytes wrong_suffix_secret(32U, 0x5AU);
    wrong_suffix_secret.insert(
        wrong_suffix_secret.end(), 32U, 0xEEU);
    const Bytes swapped_record = ed25519_private_record(
        outer_public, wrong_suffix_secret, "swapped");
    const Bytes swapped_section =
        make_private_section({swapped_record}, 16U);
    const Bytes swapped_decoded = make_envelope(
        "aes256-ctr", "bcrypt", bcrypt, {public_blob}, swapped_section);

    AuditReport report;
    CHECK_ERROR(
        kms::openssh::audit_pem(
            make_pem(swapped_decoded),
            std::string_view(
                reinterpret_cast<const char*>(swapped_section.data()),
                swapped_section.size()),
            AuditPolicy{},
            report),
        ErrorCode::PrivatePublicMismatch);
    CHECK(!report.private_section_verified);

    Bytes bad_length = private_section;
    bad_length.resize(private_section.size() - 1U);
    CHECK_ERROR(
        kms::openssh::audit_private_section(
            std::string_view(
                reinterpret_cast<const char*>(bad_length.data()),
                bad_length.size()),
            16U,
            envelope,
            AuditPolicy{},
            parsed),
        ErrorCode::InvalidPrivateSectionSize);
}

void test_key_count_limits()
{
    Bytes decoded = magic();
    put_string(decoded, "none");
    put_string(decoded, "none");
    put_bytes_field(decoded, Bytes{});
    put_u32(decoded, 0U);
    KeyEnvelope envelope;
    CHECK_ERROR(
        kms::openssh::parse_openssh_key_v1(
            std::string_view(
                reinterpret_cast<const char*>(decoded.data()),
                decoded.size()),
            plaintext_policy(),
            envelope),
        ErrorCode::ZeroKeys);

    decoded = magic();
    put_string(decoded, "none");
    put_string(decoded, "none");
    put_bytes_field(decoded, Bytes{});
    put_u32(decoded, 65U);
    CHECK_ERROR(
        kms::openssh::parse_openssh_key_v1(
            std::string_view(
                reinterpret_cast<const char*>(decoded.data()),
                decoded.size()),
            plaintext_policy(),
            envelope),
        ErrorCode::TooManyKeys);
}

} // namespace

int main()
{
    test_strict_base64();
    test_pem_boundaries();
    test_length_overflow_and_trailing_bytes();
    test_valid_encrypted_ed25519();
    test_valid_encrypted_rsa();
    test_valid_ecdsa();
    test_cipher_and_kdf_downgrades();
    test_outer_public_key_policy();
    test_private_section_attacks();
    test_key_count_limits();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all openssh key audit tests passed\n";
    return 0;
}
