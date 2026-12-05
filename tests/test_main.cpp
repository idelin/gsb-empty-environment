#include "ti/secure/certificate.hpp"
#include "ti/secure/der.hpp"
#include "ti/secure/firmware.hpp"
#include "ti/secure/fwl.hpp"
#include "ti/secure/sha512.hpp"
#include "ti/secure/verification.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using ti::secure::ByteView;
using ti::secure::Certificate;
using ti::secure::EFuseState;
using ti::secure::Error;
using ti::secure::ErrorCode;
using ti::secure::ImageType;
using ti::secure::Sha512Digest;
using ti::secure::VerifyPolicy;
using ti::secure::VerificationResult;

int g_failures = 0;

#define CHECK(condition)                                                         \
    do {                                                                         \
        if (!(condition)) {                                                      \
            std::cerr << __FILE__ << ':' << __LINE__                             \
                      << ": check failed: " #condition << '\n';                  \
            ++g_failures;                                                        \
        }                                                                        \
    } while (false)

template <typename T, typename U>
void check_equal(const T& actual, const U& expected, int line) {
    if (!(actual == expected)) {
        std::cerr << __FILE__ << ':' << line << ": equality failed (actual="
                  << static_cast<std::uint64_t>(actual) << ", expected="
                  << static_cast<std::uint64_t>(expected) << ")\n";
        ++g_failures;
    }
}

#define CHECK_EQ(actual, expected) check_equal((actual), (expected), __LINE__)

Bytes bytes_from_string(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes result;
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

Bytes der_length(std::size_t length) {
    if (length < 0x80u) {
        return Bytes{static_cast<std::uint8_t>(length)};
    }
    std::array<std::uint8_t, sizeof(std::size_t)> encoded{};
    std::size_t count = 0;
    while (length != 0) {
        encoded[encoded.size() - 1 - count] =
            static_cast<std::uint8_t>(length & 0xFFu);
        length >>= 8u;
        ++count;
    }
    Bytes result{static_cast<std::uint8_t>(0x80u | count)};
    result.insert(result.end(),
                  encoded.begin() + static_cast<std::ptrdiff_t>(encoded.size() - count),
                  encoded.end());
    return result;
}

Bytes tlv(std::uint8_t tag, const Bytes& content) {
    return concat({Bytes{tag}, der_length(content.size()), content});
}

Bytes seq(std::initializer_list<Bytes> children) {
    return tlv(0x30u, concat(children));
}

Bytes set_of(std::initializer_list<Bytes> children) {
    return tlv(0x31u, concat(children));
}

Bytes integer(std::uint64_t value) {
    std::array<std::uint8_t, 8> raw{};
    std::size_t count = 0;
    do {
        raw[raw.size() - 1 - count] = static_cast<std::uint8_t>(value & 0xFFu);
        value >>= 8u;
        ++count;
    } while (value != 0);

    std::size_t begin = raw.size() - count;
    Bytes content(raw.begin() + static_cast<std::ptrdiff_t>(begin), raw.end());
    if ((content.front() & 0x80u) != 0) {
        content.insert(content.begin(), 0x00u);
    }
    return tlv(0x02u, content);
}

Bytes raw_integer(const Bytes& content) {
    return tlv(0x02u, content);
}

Bytes boolean_value(bool value) {
    return tlv(0x01u, Bytes{static_cast<std::uint8_t>(value ? 0xFFu : 0x00u)});
}

Bytes null_value() {
    return tlv(0x05u, {});
}

Bytes octet(const Bytes& content) {
    return tlv(0x04u, content);
}

Bytes bit_string(const Bytes& content, std::uint8_t unused_bits = 0) {
    Bytes value{unused_bits};
    value.insert(value.end(), content.begin(), content.end());
    return tlv(0x03u, value);
}

Bytes utf8(const std::string& text) {
    return tlv(0x0Cu, bytes_from_string(text));
}

Bytes utc_time(const std::string& text) {
    return tlv(0x17u, bytes_from_string(text));
}

Bytes encode_subidentifier(std::uint64_t value) {
    std::array<std::uint8_t, 10> groups{};
    std::size_t count = 0;
    do {
        groups[groups.size() - 1 - count] =
            static_cast<std::uint8_t>(value & 0x7Fu);
        value >>= 7u;
        ++count;
    } while (value != 0);

    Bytes result;
    for (std::size_t i = groups.size() - count; i < groups.size(); ++i) {
        std::uint8_t byte = groups[i];
        if (i + 1 != groups.size()) {
            byte = static_cast<std::uint8_t>(byte | 0x80u);
        }
        result.push_back(byte);
    }
    return result;
}

Bytes der_oid(const std::string& dotted) {
    std::vector<std::uint64_t> arcs;
    std::size_t start = 0;
    for (;;) {
        const std::size_t dot = dotted.find('.', start);
        const std::string part =
            dotted.substr(start, dot == std::string::npos ? std::string::npos
                                                          : dot - start);
        arcs.push_back(static_cast<std::uint64_t>(std::stoull(part)));
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }

    Bytes content;
    const Bytes first = encode_subidentifier(arcs[0] * 40u + arcs[1]);
    content.insert(content.end(), first.begin(), first.end());
    for (std::size_t i = 2; i < arcs.size(); ++i) {
        const Bytes arc = encode_subidentifier(arcs[i]);
        content.insert(content.end(), arc.begin(), arc.end());
    }
    return tlv(0x06u, content);
}

Bytes to_bytes(const Sha512Digest& digest) {
    return Bytes(digest.begin(), digest.end());
}

struct CertOptions {
    Bytes public_key;
    ImageType image_type = ImageType::Sbl;
    std::uint32_t software_revision = 1;
    std::uint64_t image_length = 0;
    Sha512Digest image_digest{};
    bool include_boot = true;
    bool include_integrity = true;
    bool include_swrev = true;
    bool include_debug = false;
    Bytes debug_uid;
    std::uint32_t debug_level = 0;
    bool duplicate_swrev = false;
    bool critical_extensions = true;
    bool alternate_boot_order = false;
    bool ti_integrity_format = false;
    std::vector<Bytes> extra_extensions;
};

struct BuiltCertificate {
    Bytes der;
    Bytes spki;
    Sha512Digest key_hash{};
};

Bytes make_extension(const std::string& oid, const Bytes& inner, bool critical) {
    if (critical) {
        return seq({der_oid(oid), boolean_value(true), octet(inner)});
    }
    return seq({der_oid(oid), octet(inner)});
}

BuiltCertificate make_certificate(const CertOptions& options) {
    Bytes boot_value;
    if (options.alternate_boot_order) {
        boot_value = seq({
            integer(1),
            integer(static_cast<std::uint64_t>(options.image_type)),
            integer(0x80000000ULL),
        });
    } else {
        boot_value = seq({
            integer(1),
            integer(0x80000000ULL),
            integer(static_cast<std::uint64_t>(options.image_type)),
        });
    }
    Bytes integrity_value;
    if (options.ti_integrity_format) {
        integrity_value = seq({
            der_oid("2.16.840.1.101.3.4.2.3"),
            octet(to_bytes(options.image_digest)),
            integer(options.image_length),
        });
    } else {
        integrity_value = seq({
            integer(options.image_length),
            octet(to_bytes(options.image_digest)),
        });
    }
    Bytes swrev_value = integer(options.software_revision);
    Bytes debug_value = seq({
        octet(options.debug_uid),
        integer(options.debug_level),
    });

    std::vector<Bytes> extensions;
    if (options.include_boot) {
        extensions.push_back(make_extension(
            std::string(ti::secure::kOidBootInfo),
            boot_value,
            options.critical_extensions));
    }
    if (options.include_integrity) {
        extensions.push_back(make_extension(
            std::string(ti::secure::kOidImageIntegrity),
            integrity_value,
            options.critical_extensions));
    }
    if (options.include_swrev) {
        extensions.push_back(make_extension(
            std::string(ti::secure::kOidSoftwareRevision),
            swrev_value,
            options.critical_extensions));
        if (options.duplicate_swrev) {
            extensions.push_back(make_extension(
                std::string(ti::secure::kOidSoftwareRevision),
                swrev_value,
                options.critical_extensions));
        }
    }
    if (options.include_debug) {
        extensions.push_back(make_extension(
            std::string(ti::secure::kOidDebug),
            debug_value,
            options.critical_extensions));
    }
    for (const Bytes& extra : options.extra_extensions) {
        extensions.push_back(extra);
    }

    Bytes extension_sequence_content;
    for (const Bytes& extension : extensions) {
        extension_sequence_content.insert(extension_sequence_content.end(),
                                         extension.begin(),
                                         extension.end());
    }
    const Bytes extensions_sequence = tlv(0x30u, extension_sequence_content);
    const Bytes extensions_wrapper = tlv(0xA3u, extensions_sequence);

    const Bytes rsa_oid = der_oid("1.2.840.113549.1.1.1");
    const Bytes sha256_rsa_oid = der_oid("1.2.840.113549.1.1.11");
    const Bytes rsa_algorithm = seq({rsa_oid, null_value()});
    const Bytes signature_algorithm = seq({sha256_rsa_oid, null_value()});
    const Bytes spki = seq({rsa_algorithm,
                            bit_string(options.public_key)});
    const Bytes name = seq({
        set_of({
            seq({der_oid("2.5.4.3"), utf8("TI-K3")}),
        }),
    });
    const Bytes validity = seq({
        utc_time("250101000000Z"),
        utc_time("350101000000Z"),
    });

    const Bytes tbs = seq({
        tlv(0xA0u, integer(2)),
        integer(1),
        signature_algorithm,
        name,
        validity,
        name,
        spki,
        extensions_wrapper,
    });

    Bytes signature_bytes(32, 0x5Au);
    const Bytes certificate =
        seq({tbs, signature_algorithm, bit_string(signature_bytes)});

    BuiltCertificate built;
    built.der = certificate;
    built.spki = spki;
    built.key_hash = ti::secure::sha512(ByteView(spki));
    return built;
}

VerifyPolicy make_policy(
    const Sha512Digest& smpk,
    const Sha512Digest& bmpk,
    std::uint32_t keycnt,
    ImageType type,
    const Bytes& uid,
    bool signature_accept = true) {
    VerifyPolicy policy;
    policy.efuse.smpk = smpk;
    policy.efuse.bmpk = bmpk;
    policy.efuse.keycnt = keycnt;
    policy.efuse.swrev = {4, 5, 6};
    policy.efuse.uid = uid;
    policy.expected_image_type = type;
    policy.signature_verifier = [signature_accept](
                                    const ti::secure::SignatureVerificationInput& input) {
        return signature_accept && !input.tbs_certificate.empty() &&
               !input.signature.empty() &&
               input.signature_algorithm_oid == "1.2.840.113549.1.1.11";
    };
    return policy;
}

Bytes make_firmware(const Bytes& certificate, const Bytes& payload) {
    Bytes header(32, 0);
    const char magic[4] = {'T', 'I', 'H', 'S'};
    std::memcpy(header.data(), magic, 4);
    const std::uint32_t fields[7] = {
        1u,
        32u,
        32u,
        static_cast<std::uint32_t>(certificate.size()),
        static_cast<std::uint32_t>(32u + certificate.size()),
        static_cast<std::uint32_t>(payload.size()),
        0u,
    };
    for (std::size_t i = 0; i < 7; ++i) {
        const std::size_t offset = 4 + i * 4;
        header[offset] = static_cast<std::uint8_t>(fields[i] & 0xFFu);
        header[offset + 1] = static_cast<std::uint8_t>((fields[i] >> 8u) & 0xFFu);
        header[offset + 2] = static_cast<std::uint8_t>((fields[i] >> 16u) & 0xFFu);
        header[offset + 3] = static_cast<std::uint8_t>((fields[i] >> 24u) & 0xFFu);
    }
    Bytes image = header;
    image.insert(image.end(), certificate.begin(), certificate.end());
    image.insert(image.end(), payload.begin(), payload.end());
    return image;
}

Bytes make_payload_1() {
    return bytes_from_string("K3-HS-SE firmware payload");
}

BuiltCertificate make_cert_for(
    const Bytes& public_key,
    const Bytes& payload,
    ImageType type,
    std::uint32_t swrev,
    bool include_debug = false,
    const Bytes& debug_uid = {},
    std::uint32_t debug_level = 0) {
    CertOptions options;
    options.public_key = public_key;
    options.image_type = type;
    options.software_revision = swrev;
    options.image_length = payload.size();
    options.image_digest = ti::secure::sha512(ByteView(payload));
    options.include_debug = include_debug;
    options.debug_uid = debug_uid;
    options.debug_level = debug_level;
    return make_certificate(options);
}

void expect_parse_error(
    const Bytes& input,
    ErrorCode expected,
    const char* label) {
    auto result = ti::secure::der::parse(ByteView(input));
    if (result) {
        std::cerr << "DER test '" << label << "' unexpectedly parsed\n";
        ++g_failures;
        return;
    }
    if (result.error().code != expected) {
        std::cerr << "DER test '" << label << "' got error code "
                  << static_cast<int>(result.error().code) << ", expected "
                  << static_cast<int>(expected) << '\n';
        ++g_failures;
    }
}

void test_sha512() {
    const auto empty = ti::secure::sha512(ByteView());
    const std::string empty_hex =
        "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
        "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e";
    std::string empty_actual;
    for (std::uint8_t byte : empty) {
        static const char* hex = "0123456789abcdef";
        empty_actual.push_back(hex[byte >> 4u]);
        empty_actual.push_back(hex[byte & 0x0Fu]);
    }
    CHECK(empty_actual == empty_hex);

    const Bytes abc = bytes_from_string("abc");
    const auto abc_digest = ti::secure::sha512(ByteView(abc));
    const std::string abc_hex =
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f";
    std::string abc_actual;
    for (std::uint8_t byte : abc_digest) {
        static const char* hex = "0123456789abcdef";
        abc_actual.push_back(hex[byte >> 4u]);
        abc_actual.push_back(hex[byte & 0x0Fu]);
    }
    CHECK(abc_actual == abc_hex);

    const std::string long_text =
        "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
        "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    const Bytes long_bytes = bytes_from_string(long_text);
    const auto long_digest = ti::secure::sha512(ByteView(long_bytes));
    const std::string long_hex =
        "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
        "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909";
    std::string long_actual;
    for (std::uint8_t byte : long_digest) {
        static const char* hex = "0123456789abcdef";
        long_actual.push_back(hex[byte >> 4u]);
        long_actual.push_back(hex[byte & 0x0Fu]);
    }
    CHECK(long_actual == long_hex);

    ti::secure::Sha512 incremental;
    incremental.update(ByteView(abc).subview(0, 1));
    incremental.update(ByteView(abc).subview(1, 2));
    CHECK(incremental.finalize() == abc_digest);
}

void test_strict_der() {
    expect_parse_error(Bytes{0x30, 0x81, 0x01, 0x05, 0x00},
                       ErrorCode::DerNonMinimalLength,
                       "long-form length below 128");
    expect_parse_error(Bytes{0x30, 0x80, 0x00, 0x00},
                       ErrorCode::DerIndefiniteLength,
                       "indefinite length");
    expect_parse_error(Bytes{0x30, 0x00, 0x00},
                       ErrorCode::DerTrailingData,
                       "top-level trailing byte");
    expect_parse_error(Bytes{0x02, 0x01, 0x80},
                       ErrorCode::DerIntegerNegative,
                       "negative INTEGER sign bit");
    expect_parse_error(Bytes{0x02, 0x02, 0x00, 0x01},
                       ErrorCode::DerIntegerNonMinimal,
                       "non-minimal INTEGER sign extension");
    expect_parse_error(Bytes{0x03, 0x02, 0x05, 0x01},
                       ErrorCode::DerInvalidBitString,
                       "BIT STRING non-zero padding");
    expect_parse_error(Bytes{0x06, 0x02, 0x80, 0x2A},
                       ErrorCode::DerInvalidOid,
                       "non-minimal OID subidentifier");
    expect_parse_error(Bytes{0x01, 0x01, 0x01},
                       ErrorCode::DerInvalidBoolean,
                       "non-canonical BOOLEAN true");
    expect_parse_error(Bytes{0x05, 0x01, 0x00},
                       ErrorCode::DerInvalidStructure,
                       "non-empty NULL");

    Bytes nested = seq({});
    for (std::size_t i = 1; i < 16; ++i) {
        nested = seq({nested});
    }
    CHECK(ti::secure::der::parse(ByteView(nested)).ok());
    nested = seq({nested});
    expect_parse_error(nested, ErrorCode::DerDepthExceeded, "17 nested sequences");

    Bytes nested_tlv = tlv(0x30u, Bytes{0x30u, 0x80u, 0x00u, 0x00u});
    (void)nested_tlv;
}

void test_certificate_parse() {
    const Bytes payload = make_payload_1();
    const Bytes key = bytes_from_string("root-key-A");
    const BuiltCertificate built =
        make_cert_for(key, payload, ImageType::Sbl, 5);

    auto parsed = ti::secure::parse_certificate(ByteView(built.der));
    CHECK(parsed.ok());
    if (!parsed.ok()) {
        return;
    }
    const Certificate& certificate = parsed.value();
    CHECK_EQ(certificate.version, 3u);
    CHECK(certificate.has_boot_info());
    CHECK(certificate.has_image_integrity());
    CHECK(certificate.has_software_revision());
    CHECK(!certificate.has_debug_extension());
    CHECK_EQ(certificate.boot_info.core_id, 1u);
    CHECK_EQ(certificate.boot_info.load_address, 0x80000000ULL);
    CHECK(certificate.boot_info.image_type == ImageType::Sbl);
    CHECK_EQ(certificate.software_revision, 5u);
    CHECK_EQ(certificate.image_integrity.image_length, payload.size());
    CHECK(certificate.public_key_hash == built.key_hash);
    CHECK(certificate.tbs_certificate().size() > 0);
    CHECK(certificate.subject_public_key_info().size() == built.spki.size());
    CHECK(certificate.signature().size() == 32);
    CHECK(certificate.signature_algorithm_oid == "1.2.840.113549.1.1.11");

    CertOptions duplicate_options;
    duplicate_options.public_key = key;
    duplicate_options.image_type = ImageType::Sbl;
    duplicate_options.software_revision = 5;
    duplicate_options.image_length = payload.size();
    duplicate_options.image_digest = ti::secure::sha512(ByteView(payload));
    duplicate_options.duplicate_swrev = true;
    const BuiltCertificate duplicate = make_certificate(duplicate_options);
    auto duplicate_parse = ti::secure::parse_certificate(ByteView(duplicate.der));
    CHECK(!duplicate_parse.ok());
    if (!duplicate_parse.ok()) {
        CHECK(duplicate_parse.error().code ==
              ErrorCode::CertificateExtensionDuplicate);
    }

    CertOptions ti_options;
    ti_options.public_key = key;
    ti_options.image_type = ImageType::Sysfw;
    ti_options.software_revision = 7;
    ti_options.image_length = payload.size();
    ti_options.image_digest = ti::secure::sha512(ByteView(payload));
    ti_options.alternate_boot_order = true;
    ti_options.ti_integrity_format = true;
    const BuiltCertificate ti_built = make_certificate(ti_options);
    auto ti_parsed = ti::secure::parse_certificate(ByteView(ti_built.der));
    CHECK(ti_parsed.ok());
    if (ti_parsed.ok()) {
        CHECK(ti_parsed.value().boot_info.image_type == ImageType::Sysfw);
        CHECK_EQ(ti_parsed.value().boot_info.load_address, 0x80000000ULL);
        CHECK_EQ(ti_parsed.value().image_integrity.image_length, payload.size());
    }
}

void test_root_key_selection() {
    const Bytes payload = make_payload_1();
    const Bytes key_a = bytes_from_string("root-key-A");
    const Bytes key_b = bytes_from_string("root-key-B");
    const Bytes uid = {1, 2, 3, 4, 5, 6, 7, 8};

    const BuiltCertificate cert_a =
        make_cert_for(key_a, payload, ImageType::Sbl, 5);
    const BuiltCertificate cert_b =
        make_cert_for(key_b, payload, ImageType::Sbl, 5);

    const VerifyPolicy smpk_policy =
        make_policy(cert_a.key_hash, cert_b.key_hash, 1, ImageType::Sbl, uid);
    VerificationResult result = ti::secure::verify_boot_image(
        ByteView(make_firmware(cert_a.der, payload)), smpk_policy);
    CHECK(result.ok);

    VerifyPolicy revoked_policy = smpk_policy;
    revoked_policy.efuse.keycnt = 2;
    result = ti::secure::verify_boot_image(
        ByteView(make_firmware(cert_a.der, payload)), revoked_policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::RootKeyRevoked);

    result = ti::secure::verify_boot_image(
        ByteView(make_firmware(cert_b.der, payload)), revoked_policy);
    CHECK(result.ok);

    result = ti::secure::verify_boot_image(
        ByteView(make_firmware(cert_b.der, payload)), smpk_policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::RootKeyHashMismatch);

    VerifyPolicy bad_keycnt = smpk_policy;
    bad_keycnt.efuse.keycnt = 3;
    result = ti::secure::verify_boot_image(
        ByteView(make_firmware(cert_a.der, payload)), bad_keycnt);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::KeyCountInvalid);

    VerifyPolicy reject_signature = smpk_policy;
    reject_signature.signature_verifier = [](const auto&) { return false; };
    result = ti::secure::verify_boot_image(
        ByteView(make_firmware(cert_a.der, payload)), reject_signature);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::SignatureRejected);
}

void test_swrev_rollback() {
    const Bytes payload = make_payload_1();
    const Bytes key = bytes_from_string("root-key-A");
    const BuiltCertificate built =
        make_cert_for(key, payload, ImageType::Sbl, 5);
    const Bytes uid = {1, 2, 3, 4, 5, 6, 7, 8};
    const VerifyPolicy policy =
        make_policy(built.key_hash, built.key_hash, 1, ImageType::Sbl, uid);

    auto low_options = CertOptions{};
    low_options.public_key = key;
    low_options.image_type = ImageType::Sbl;
    low_options.software_revision = 3;
    low_options.image_length = payload.size();
    low_options.image_digest = ti::secure::sha512(ByteView(payload));
    const BuiltCertificate low = make_certificate(low_options);
    VerificationResult result = ti::secure::verify_certificate_and_payload(
        ByteView(low.der), ByteView(payload), policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::SoftwareRevisionRollback);

    result = ti::secure::verify_certificate_and_payload(
        ByteView(built.der), ByteView(payload), policy);
    CHECK(result.ok);

    auto equal_options = low_options;
    equal_options.software_revision = 4;
    const BuiltCertificate equal = make_certificate(equal_options);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(equal.der), ByteView(payload), policy);
    CHECK(result.ok);
}

void test_image_integrity_and_type() {
    const Bytes payload = make_payload_1();
    const Bytes key = bytes_from_string("root-key-A");
    const Bytes uid = {1, 2, 3, 4, 5, 6, 7, 8};
    BuiltCertificate built = make_cert_for(key, payload, ImageType::Sbl, 5);
    const VerifyPolicy policy =
        make_policy(built.key_hash, built.key_hash, 1, ImageType::Sbl, uid);

    auto length_options = CertOptions{};
    length_options.public_key = key;
    length_options.image_type = ImageType::Sbl;
    length_options.software_revision = 5;
    length_options.image_length = payload.size() + 1;
    length_options.image_digest = ti::secure::sha512(ByteView(payload));
    const BuiltCertificate bad_length = make_certificate(length_options);
    VerificationResult result = ti::secure::verify_certificate_and_payload(
        ByteView(bad_length.der), ByteView(payload), policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::ImageLengthMismatch);

    auto digest_options = length_options;
    digest_options.image_length = payload.size();
    digest_options.image_digest = built.key_hash;
    const BuiltCertificate bad_digest = make_certificate(digest_options);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(bad_digest.der), ByteView(payload), policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::ImageDigestMismatch);

    VerifyPolicy wrong_type = policy;
    wrong_type.expected_image_type = ImageType::Sysfw;
    result = ti::secure::verify_certificate_and_payload(
        ByteView(built.der), ByteView(payload), wrong_type);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::ImageTypeMismatch);

    auto missing_options = length_options;
    missing_options.include_swrev = false;
    const BuiltCertificate missing = make_certificate(missing_options);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(missing.der), ByteView(payload), policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::CertificateExtensionMissing);
}

void test_debug_binding() {
    const Bytes payload = make_payload_1();
    const Bytes key = bytes_from_string("root-key-A");
    Bytes device_uid(32);
    for (std::size_t i = 0; i < device_uid.size(); ++i) {
        device_uid[i] = static_cast<std::uint8_t>(i + 0x10);
    }
    Bytes other_uid = device_uid;
    other_uid.back() ^= 0x01u;
    const BuiltCertificate cert_a =
        make_cert_for(key, payload, ImageType::Sbl, 5);
    const VerifyPolicy policy =
        make_policy(cert_a.key_hash, cert_a.key_hash, 1, ImageType::Sbl, device_uid);

    const BuiltCertificate debug_ok = make_cert_for(
        key, payload, ImageType::Sbl, 5, true, device_uid, 0x3);
    VerificationResult result = ti::secure::verify_certificate_and_payload(
        ByteView(debug_ok.der), ByteView(payload), policy);
    CHECK(result.ok);
    CHECK(result.debug_authorized);
    CHECK_EQ(result.debug_level, 3u);

    const BuiltCertificate debug_other = make_cert_for(
        key, payload, ImageType::Sbl, 5, true, other_uid, 0x3);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(debug_other.der), ByteView(payload), policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::DebugUidMismatch);

    const BuiltCertificate debug_bad_mask = make_cert_for(
        key, payload, ImageType::Sbl, 5, true, device_uid, 0x10);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(debug_bad_mask.der), ByteView(payload), policy);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::DebugMaskInvalid);

    const BuiltCertificate debug_zero = make_cert_for(
        key, payload, ImageType::Sbl, 5, true, device_uid, 0);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(debug_zero.der), ByteView(payload), policy);
    CHECK(result.ok);
    CHECK(!result.debug_authorized);

    VerifyPolicy restricted_debug = policy;
    restricted_debug.allowed_debug_mask = static_cast<std::uint32_t>(
        ti::secure::DebugPermission::Jtag);
    const BuiltCertificate debug_not_policy = make_cert_for(
        key, payload, ImageType::Sbl, 5, true, device_uid, 0x2);
    result = ti::secure::verify_certificate_and_payload(
        ByteView(debug_not_policy.der), ByteView(payload), restricted_debug);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::DebugMaskInvalid);
}

void test_firmware_extraction() {
    const Bytes payload = make_payload_1();
    const Bytes key = bytes_from_string("root-key-A");
    const BuiltCertificate built =
        make_cert_for(key, payload, ImageType::Sbl, 5);

    auto extracted = ti::secure::extract_firmware(
        ByteView(make_firmware(built.der, payload)));
    CHECK(extracted.ok());
    if (extracted.ok()) {
        CHECK_EQ(extracted.value().certificate.size(), built.der.size());
        CHECK_EQ(extracted.value().payload.size(), payload.size());
    }

    Bytes bare = built.der;
    bare.insert(bare.end(), payload.begin(), payload.end());
    extracted = ti::secure::extract_firmware(ByteView(bare));
    CHECK(extracted.ok());
    if (extracted.ok()) {
        CHECK_EQ(extracted.value().certificate.size(), built.der.size());
        CHECK_EQ(extracted.value().payload.size(), payload.size());
    }

    Bytes bad_header = make_firmware(built.der, payload);
    bad_header[16] = 0xFFu;
    bad_header[17] = 0xFFu;
    bad_header[18] = 0xFFu;
    bad_header[19] = 0x0Fu;
    extracted = ti::secure::extract_firmware(ByteView(bad_header));
    CHECK(!extracted.ok());
    CHECK(extracted.error().code == ErrorCode::FirmwareRangeInvalid);
}

ti::secure::fwl::PermissionSlot slot(
    std::uint8_t priv_id,
    std::uint16_t permissions) {
    return ti::secure::fwl::PermissionSlot{priv_id, permissions};
}

ti::secure::fwl::AccessRequest access_request(
    std::uint64_t address,
    std::uint8_t priv_id,
    bool secure,
    bool supervisor,
    ti::secure::fwl::AccessType type) {
    ti::secure::fwl::AccessRequest request;
    request.address = address;
    request.priv_id = priv_id;
    request.secure = secure;
    request.supervisor = supervisor;
    request.access = type;
    return request;
}

void test_fwl_overlap_and_slots() {
    using namespace ti::secure::fwl;
    constexpr std::uint16_t all_permissions = 0xFFFFu;
    constexpr std::uint8_t owner_a = 0x22;
    constexpr std::uint8_t owner_b = 0x33;
    constexpr std::uint8_t requester = 0x10;

    Firewall firewall;
    RegionConfig background;
    background.start_address = 0;
    background.end_address = kAddressSpaceSize;
    background.owner_priv_id = 0;
    background.slots = {slot(kWildcardPrivId, 0), slot(0, 0), slot(0, 0)};
    Error error;
    CHECK(firewall.configure_background(background, 0, error));

    RegionConfig foreground_a;
    foreground_a.start_address = 0x1000;
    foreground_a.end_address = 0x2000;
    foreground_a.owner_priv_id = owner_a;
    foreground_a.slots = {slot(requester, all_permissions), slot(0, 0), slot(0, 0)};
    auto added = firewall.add_foreground(foreground_a, owner_a);
    CHECK(added.ok());

    auto decision = firewall.check_access(access_request(
        0x1100, requester, false, false, AccessType::Read));
    CHECK(decision.ok());
    CHECK(decision.value().decision == Decision::Allow);
    CHECK_EQ(decision.value().matched_regions, 1u);

    RegionConfig foreground_b = foreground_a;
    foreground_b.owner_priv_id = owner_b;
    foreground_b.slots = {slot(requester, 0), slot(0, 0), slot(0, 0)};
    added = firewall.add_foreground(foreground_b, owner_b);
    CHECK(added.ok());

    decision = firewall.check_access(access_request(
        0x1100, requester, false, false, AccessType::Read));
    CHECK(decision.ok());
    CHECK(decision.value().decision == Decision::Deny);
    CHECK_EQ(decision.value().matched_regions, 2u);
    CHECK_EQ(decision.value().effective_permissions, 0u);

    Firewall permissions_firewall;
    RegionConfig permissions_region;
    permissions_region.start_address = 0x3000;
    permissions_region.end_address = 0x4000;
    permissions_region.owner_priv_id = 0x40;
    const std::uint16_t ns_user_read = permission_bit(
        false, false, AccessType::Read);
    permissions_region.slots = {
        slot(kWildcardPrivId, ns_user_read), slot(0, 0), slot(0, 0)};
    added = permissions_firewall.add_foreground(permissions_region, 0x40);
    CHECK(added.ok());

    decision = permissions_firewall.check_access(access_request(
        0x3100, 0x50, false, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Allow);
    decision = permissions_firewall.check_access(access_request(
        0x3100, 0x50, false, false, AccessType::Write));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);
    decision = permissions_firewall.check_access(access_request(
        0x3100, 0x50, true, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);
    decision = permissions_firewall.check_access(access_request(
        0x3100, 0x50, false, true, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);

    Firewall exact_firewall;
    RegionConfig exact_region;
    exact_region.start_address = 0x5000;
    exact_region.end_address = 0x6000;
    exact_region.owner_priv_id = 0x60;
    exact_region.slots = {slot(requester, all_permissions),
                          slot(kWildcardPrivId, 0), slot(0, 0)};
    added = exact_firewall.add_foreground(exact_region, 0x60);
    CHECK(added.ok());
    decision = exact_firewall.check_access(access_request(
        0x5100, requester, false, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Allow);

    RegionConfig deny_exact = exact_region;
    deny_exact.owner_priv_id = 0x61;
    deny_exact.slots = {slot(requester, 0),
                        slot(kWildcardPrivId, all_permissions), slot(0, 0)};
    added = exact_firewall.add_foreground(deny_exact, 0x61);
    CHECK(added.ok());
    decision = exact_firewall.check_access(access_request(
        0x5100, requester, false, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);

    Firewall secure_debug_firewall;
    RegionConfig secure_debug_region;
    secure_debug_region.start_address = 0x7000;
    secure_debug_region.end_address = 0x8000;
    secure_debug_region.owner_priv_id = 0x80;
    secure_debug_region.slots = {
        slot(kWildcardPrivId, permission_bit(true, true, AccessType::Debug)),
        slot(0, 0),
        slot(0, 0),
    };
    added = secure_debug_firewall.add_foreground(secure_debug_region, 0x80);
    CHECK(added.ok());
    decision = secure_debug_firewall.check_access(access_request(
        0x7100, 0x81, true, true, AccessType::Debug));
    CHECK(decision.ok() && decision.value().decision == Decision::Allow);
    decision = secure_debug_firewall.check_access(access_request(
        0x7100, 0x81, true, false, AccessType::Debug));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);
    decision = secure_debug_firewall.check_access(access_request(
        0x7100, 0x81, true, true, AccessType::Cache));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);
    CHECK_EQ(permission_bit(false, false, AccessType::Read), 0x0001u);
    CHECK_EQ(permission_bit(false, true, AccessType::Write), 0x0020u);
    CHECK_EQ(permission_bit(true, false, AccessType::Cache), 0x0400u);
    CHECK_EQ(permission_bit(true, true, AccessType::Debug), 0x8000u);
}

void test_fwl_background_and_owner() {
    using namespace ti::secure::fwl;
    Firewall firewall;
    RegionConfig background;
    background.start_address = 0;
    background.end_address = kAddressSpaceSize;
    background.owner_priv_id = 0;
    background.slots = {slot(kWildcardPrivId, 0xFFFFu), slot(0, 0), slot(0, 0)};
    Error error;
    CHECK(firewall.configure_background(background, 0, error));

    auto decision = firewall.check_access(access_request(
        0x9000, 0x70, false, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Allow);

    RegionConfig deny_fg;
    deny_fg.start_address = 0x9000;
    deny_fg.end_address = 0xA000;
    deny_fg.owner_priv_id = 0x70;
    deny_fg.slots = {slot(0x70, 0), slot(0, 0), slot(0, 0)};
    auto added = firewall.add_foreground(deny_fg, 0x70);
    CHECK(added.ok());
    CHECK_EQ(added.value(), 1u);
    decision = firewall.check_access(access_request(
        0x9100, 0x70, false, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Deny);

    RegionUpdate update;
    update.start_address = 0x9000;
    update.end_address = 0xA000;
    update.slots = {slot(0x70, 0xFFFFu), slot(0, 0), slot(0, 0)};
    CHECK(!firewall.modify_region(1, update, 0x71, error));
    CHECK(error.code == ErrorCode::FwlNotOwner);
    CHECK(firewall.modify_region(1, update, 0x70, error));
    decision = firewall.check_access(access_request(
        0x9100, 0x70, false, false, AccessType::Read));
    CHECK(decision.ok() && decision.value().decision == Decision::Allow);

    CHECK(!firewall.lock_region(1, 0x71, error));
    CHECK(error.code == ErrorCode::FwlNotOwner);
    CHECK(firewall.lock_region(1, 0x70, error));
    CHECK(firewall.region(1) != nullptr);
    CHECK(firewall.region(1)->locked);
    CHECK(!firewall.modify_region(1, update, 0x70, error));
    CHECK(error.code == ErrorCode::FwlRegionLocked);

    RegionConfig misaligned = deny_fg;
    misaligned.start_address = 0xB001;
    misaligned.end_address = 0xC000;
    misaligned.owner_priv_id = 0x71;
    added = firewall.add_foreground(misaligned, 0x71);
    CHECK(!added.ok());
    CHECK(added.error().code == ErrorCode::FwlMisalignedAddress);

    RegionConfig out_of_range = deny_fg;
    out_of_range.start_address = 0x1000;
    out_of_range.end_address = kAddressSpaceSize + kPageSize;
    out_of_range.owner_priv_id = 0x72;
    added = firewall.add_foreground(out_of_range, 0x72);
    CHECK(!added.ok());
    CHECK(added.error().code == ErrorCode::FwlAddressOutOfRange);

    RegionConfig zero_length = deny_fg;
    zero_length.start_address = 0xD000;
    zero_length.end_address = 0xD000;
    zero_length.owner_priv_id = 0x73;
    added = firewall.add_foreground(zero_length, 0x73);
    CHECK(!added.ok());
    CHECK(added.error().code == ErrorCode::FwlInvalidRegion);

    RegionConfig wildcard_owner = deny_fg;
    wildcard_owner.start_address = 0xE000;
    wildcard_owner.end_address = 0xF000;
    wildcard_owner.owner_priv_id = kWildcardPrivId;
    added = firewall.add_foreground(wildcard_owner, kWildcardPrivId);
    CHECK(!added.ok());
    CHECK(added.error().code == ErrorCode::FwlInvalidRegion);
}

void test_fwl_region_limit() {
    using namespace ti::secure::fwl;
    Firewall firewall;
    for (std::size_t i = 1; i <= kMaxForegroundRegions; ++i) {
        RegionConfig config;
        config.start_address = static_cast<std::uint64_t>(i * 0x1000u);
        config.end_address = config.start_address + 0x1000u;
        config.owner_priv_id = 0x20;
        config.slots = {slot(kWildcardPrivId, 0xFFFFu), slot(0, 0), slot(0, 0)};
        auto added = firewall.add_foreground(config, 0x20);
        CHECK(added.ok());
    }
    CHECK_EQ(firewall.region_count(), kMaxRegions);

    RegionConfig overflow;
    overflow.start_address = 0x20000;
    overflow.end_address = 0x21000;
    overflow.owner_priv_id = 0x20;
    overflow.slots = {slot(kWildcardPrivId, 0xFFFFu), slot(0, 0), slot(0, 0)};
    auto added = firewall.add_foreground(overflow, 0x20);
    CHECK(!added.ok());
    CHECK(added.error().code == ErrorCode::FwlRegionLimit);
}

}  // namespace

int main() {
    test_sha512();
    test_strict_der();
    test_certificate_parse();
    test_root_key_selection();
    test_swrev_rollback();
    test_image_integrity_and_type();
    test_debug_binding();
    test_firmware_extraction();
    test_fwl_overlap_and_slots();
    test_fwl_background_and_owner();
    test_fwl_region_limit();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
