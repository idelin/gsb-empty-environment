#include "nac/device_identity.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <set>
#include <sstream>
#include <utility>

namespace nac::identity {

namespace der = nac::der;

namespace {

std::string hex_encode(const Bytes& bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i * 2] = digits[bytes[i] >> 4];
        result[i * 2 + 1] = digits[bytes[i] & 0x0FU];
    }
    return result;
}

bool all_digits(const std::string& text) {
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](char c) {
               return c >= '0' && c <= '9';
           });
}

int two_digits(const std::string& text, std::size_t offset) {
    return (text[offset] - '0') * 10 + (text[offset + 1] - '0');
}

int four_digits(const std::string& text, std::size_t offset) {
    return two_digits(text, offset) * 100 + two_digits(text, offset + 2);
}

bool is_leap_year(int year) {
    return year % 400 == 0 || (year % 4 == 0 && year % 100 != 0);
}

int days_in_month(int year, int month) {
    static constexpr int days[] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month == 2 && is_leap_year(year)) {
        return 29;
    }
    return days[month - 1];
}

void validate_calendar(int year, int month, int day, int hour,
                       int minute, int second) {
    if (year < 1 || year > 9999 || month < 1 || month > 12 ||
        day < 1 || day > days_in_month(year, month) ||
        hour > 23 || minute > 59 || second > 59) {
        throw CertificateParseError("invalid X.509 validity date/time");
    }
}

std::int64_t days_from_civil(int year, int month, int day) {
    int adjusted_year = year - (month <= 2 ? 1 : 0);
    int era = adjusted_year >= 0 ? adjusted_year / 400
                                 : (adjusted_year - 399) / 400;
    int year_of_era = adjusted_year - era * 400;
    int month_adjusted = month + (month > 2 ? -3 : 9);
    int day_of_year = (153 * month_adjusted + 2) / 5 + day - 1;
    int day_of_era = year_of_era * 365 + year_of_era / 4 -
                     year_of_era / 100 + day_of_year;
    return static_cast<std::int64_t>(era) * 146097 + day_of_era - 719468;
}

std::int64_t civil_to_epoch_seconds(int year, int month, int day, int hour,
                                  int minute, int second) {
    return days_from_civil(year, month, day) * 86400 +
           hour * 3600 + minute * 60 + second;
}

DateTime make_date_time(int year, int month, int day, int hour, int minute,
                        int second, std::string raw, bool generalized) {
    validate_calendar(year, month, day, hour, minute, second);
    DateTime value;
    value.year = year;
    value.month = month;
    value.day = day;
    value.hour = hour;
    value.minute = minute;
    value.second = second;
    value.raw = std::move(raw);
    value.generalized = generalized;
    value.epoch_seconds =
        civil_to_epoch_seconds(year, month, day, hour, minute, second);
    value.permanent =
        generalized && value.raw == "99991231235959Z";
    return value;
}

DateTime parse_time_text(const der::ByteSpan& content, bool generalized) {
    std::string raw(reinterpret_cast<const char*>(content.data()),
                    content.size());
    if (generalized) {
        if (raw.size() != 15 || raw.back() != 'Z' ||
            !all_digits(raw.substr(0, 14))) {
            throw CertificateParseError(
                "GeneralizedTime must use YYYYMMDDHHMMSSZ");
        }
        int year = four_digits(raw, 0);
        int month = two_digits(raw, 4);
        int day = two_digits(raw, 6);
        int hour = two_digits(raw, 8);
        int minute = two_digits(raw, 10);
        int second = two_digits(raw, 12);
        return make_date_time(year, month, day, hour, minute, second, raw,
                              true);
    }

    if (raw.size() != 13 || raw.back() != 'Z' ||
        !all_digits(raw.substr(0, 12))) {
        throw CertificateParseError("UTCTime must use YYMMDDHHMMSSZ");
    }
    int two_digit_year = two_digits(raw, 0);
    int year = two_digit_year >= 50 ? 1900 + two_digit_year
                                    : 2000 + two_digit_year;
    int month = two_digits(raw, 2);
    int day = two_digits(raw, 4);
    int hour = two_digits(raw, 6);
    int minute = two_digits(raw, 8);
    int second = two_digits(raw, 10);
    return make_date_time(year, month, day, hour, minute, second, raw, false);
}

struct BitStringData {
    std::uint8_t unused_bits = 0;
    Bytes data;
};

BitStringData parse_bit_string(const der::Tlv& tlv) {
    if (!tlv.tag.is_universal(3)) {
        throw CertificateParseError("expected DER BIT STRING");
    }
    if (tlv.value.empty()) {
        throw CertificateParseError("empty DER BIT STRING");
    }

    BitStringData result;
    result.unused_bits = tlv.value[0];
    if (result.unused_bits > 7) {
        throw CertificateParseError("invalid BIT STRING unused-bit count");
    }
    result.data = tlv.value.subspan(1).to_vector();
    if (result.data.empty()) {
        if (result.unused_bits != 0) {
            throw CertificateParseError("BIT STRING has unused bits without data");
        }
        return result;
    }

    if (result.unused_bits != 0) {
        std::uint8_t trailing_mask =
            static_cast<std::uint8_t>((1U << result.unused_bits) - 1U);
        if ((result.data.back() & trailing_mask) != 0) {
            throw CertificateParseError("non-canonical DER BIT STRING unused bits");
        }
    }

    return result;
}

std::uint16_t parse_key_usage_bits(const BitStringData& bit_string) {
    std::uint32_t bits = 0;
    for (std::size_t byte_index = 0; byte_index < bit_string.data.size();
         ++byte_index) {
        for (unsigned bit_index = 0; bit_index < 8; ++bit_index) {
            if ((bit_string.data[byte_index] &
                 static_cast<std::uint8_t>(0x80U >> bit_index)) == 0) {
                continue;
            }
            std::size_t index = byte_index * 8 + bit_index;
            if (index > 8) {
                throw CertificateParseError("KeyUsage contains unsupported bits");
            }
            bits |= static_cast<std::uint32_t>(1U << index);
        }
    }
    return static_cast<std::uint16_t>(bits);
}

void check_canonical_integer(const der::Tlv& integer_tlv) {
    if (!integer_tlv.tag.is_universal(2)) {
        throw CertificateParseError("expected DER INTEGER");
    }
    const der::ByteSpan& value = integer_tlv.value;
    if (value.empty()) {
        throw CertificateParseError("empty DER INTEGER");
    }
    if (value.size() == 1) {
        return;
    }
    if (value[0] == 0x00U && (value[1] & 0x80U) == 0) {
        throw CertificateParseError("non-minimal DER INTEGER encoding");
    }
    if (value[0] == 0xFFU && (value[1] & 0x80U) != 0) {
        throw CertificateParseError("non-minimal DER INTEGER encoding");
    }
}

AlgorithmInfo parse_algorithm_identifier(const der::Tlv& algorithm_tlv) {
    if (!algorithm_tlv.tag.is_universal(16)) {
        throw CertificateParseError("expected AlgorithmIdentifier SEQUENCE");
    }

    der::Reader reader(algorithm_tlv.value);
    der::Tlv oid_tlv = reader.next();
    if (!oid_tlv.tag.is_universal(6)) {
        throw CertificateParseError("AlgorithmIdentifier missing OID");
    }

    AlgorithmInfo result;
    result.oid = der::oid_to_dotted(der::decode_oid_arcs(oid_tlv.value));
    if (!reader.eof()) {
        der::Tlv parameters = reader.next();
        result.parameters = parameters.value.to_vector();
        result.has_parameters = true;
        reader.expect_end();
    }
    return result;
}

bool algorithm_identifiers_equal(const AlgorithmInfo& left,
                                const AlgorithmInfo& right) {
    return left.oid == right.oid &&
           left.has_parameters == right.has_parameters &&
           left.parameters == right.parameters;
}

void validate_name(const der::Tlv& name_tlv) {
    if (!name_tlv.tag.is_universal(16)) {
        throw CertificateParseError("expected X.509 Name SEQUENCE");
    }
    der::Reader name_reader(name_tlv.value);
    while (!name_reader.eof()) {
        der::Tlv rdn = name_reader.next();
        if (!rdn.tag.is_universal(17)) {
            throw CertificateParseError("expected RDN SET");
        }
        der::Reader rdn_reader(rdn.value);
        while (!rdn_reader.eof()) {
            der::Tlv attribute = rdn_reader.next();
            if (!attribute.tag.is_universal(16)) {
                throw CertificateParseError("expected AttributeTypeAndValue SEQUENCE");
            }
            der::Reader attribute_reader(attribute.value);
            der::Tlv attribute_oid = attribute_reader.next();
            if (!attribute_oid.tag.is_universal(6)) {
                throw CertificateParseError("Name attribute missing OID");
            }
            attribute_reader.next();
            attribute_reader.expect_end();
        }
        rdn_reader.expect_end();
    }
    name_reader.expect_end();
}

HardwareIdentity parse_hardware_module_name(
    const der::ByteSpan& explicit_other_value) {
    der::Reader outer(explicit_other_value);
    der::Tlv hardware_sequence = outer.next();
    if (!hardware_sequence.tag.is_universal(16)) {
        throw CertificateParseError(
            "id-on-hardwareModuleName value must be HardwareModuleName");
    }
    outer.expect_end();

    der::Reader hardware_reader(hardware_sequence.value);
    der::Tlv hw_type_tlv = hardware_reader.next();
    if (!hw_type_tlv.tag.is_universal(6)) {
        throw CertificateParseError("HardwareModuleName missing hwType OID");
    }
    der::Tlv serial_tlv = hardware_reader.next();
    if (!serial_tlv.tag.is_universal(4)) {
        throw CertificateParseError(
            "HardwareModuleName missing hwSerialNum OCTET STRING");
    }
    hardware_reader.expect_end();

    HardwareIdentity hardware;
    hardware.hw_type_oid =
        der::oid_to_dotted(der::decode_oid_arcs(hw_type_tlv.value));
    hardware.hw_serial_num = serial_tlv.value.to_vector();
    if (hardware.hw_serial_num.empty()) {
        throw CertificateParseError("hwSerialNum must not be empty");
    }
    hardware.serial_hex = hex_encode(hardware.hw_serial_num);
    return hardware;
}

void parse_subject_alt_name(const der::ByteSpan& extension_value,
                            CertificateInfo& certificate) {
    der::Reader outer(extension_value);
    der::Tlv general_names = outer.next();
    if (!general_names.tag.is_universal(16)) {
        throw CertificateParseError("SubjectAltName must be GeneralNames SEQUENCE");
    }
    outer.expect_end();

    der::Reader names_reader(general_names.value);
    while (!names_reader.eof()) {
        der::Tlv general_name = names_reader.next();
        if (!general_name.tag.is_context(0) || !general_name.tag.constructed) {
            continue;
        }

        der::Reader other_name_reader(general_name.value);
        der::Tlv type_id_tlv = other_name_reader.next();
        if (!type_id_tlv.tag.is_universal(6)) {
            throw CertificateParseError("otherName missing type-id OID");
        }
        std::string type_id =
            der::oid_to_dotted(der::decode_oid_arcs(type_id_tlv.value));

        der::Tlv value_wrapper = other_name_reader.next();
        if (!value_wrapper.tag.is_context(0) ||
            !value_wrapper.tag.constructed) {
            throw CertificateParseError("otherName value must be explicitly tagged");
        }
        other_name_reader.expect_end();

        if (type_id == OID_ID_ON_HARDWARE_MODULE_NAME) {
            if (certificate.has_hardware) {
                throw CertificateParseError(
                    "duplicate id-on-hardwareModuleName in SubjectAltName");
            }
            certificate.hardware =
                parse_hardware_module_name(value_wrapper.value);
            certificate.has_hardware = true;
        }
    }
}

void parse_key_usage_extension(const der::ByteSpan& extension_value,
                               bool critical, KeyUsageInfo& key_usage) {
    der::Reader reader(extension_value);
    der::Tlv bit_string = reader.next();
    reader.expect_end();
    BitStringData bits = parse_bit_string(bit_string);
    key_usage.present = true;
    key_usage.critical = critical;
    key_usage.bits = parse_key_usage_bits(bits);
}

CertificateInfo parse_certificate_impl(const Bytes& certificate_der) {
    CertificateInfo certificate;
    certificate.raw_der = certificate_der;

    ByteSpan root_span(certificate_der);
    der::Reader root_reader(root_span);
    der::Tlv certificate_tlv = root_reader.next();
    if (!certificate_tlv.tag.is_universal(16)) {
        throw CertificateParseError("X.509 certificate must be a DER SEQUENCE");
    }
    root_reader.expect_end();

    der::Reader certificate_reader(certificate_tlv.value);
    der::Tlv tbs_tlv = certificate_reader.next();
    if (!tbs_tlv.tag.is_universal(16)) {
        throw CertificateParseError("missing tbsCertificate SEQUENCE");
    }
    certificate.tbs_der = tbs_tlv.encoded.to_vector();

    der::Reader tbs_reader(tbs_tlv.value);
    der::Tlv version_tlv = tbs_reader.next();
    if (!version_tlv.tag.is_context(0) || !version_tlv.tag.constructed) {
        throw CertificateParseError("X.509v3 certificate version is required");
    }
    der::Reader version_reader(version_tlv.value);
    der::Tlv version_integer = version_reader.next();
    check_canonical_integer(version_integer);
    if (version_integer.value.size() != 1 ||
        version_integer.value[0] != 2) {
        throw CertificateParseError("only X.509v3 certificates are supported");
    }
    version_reader.expect_end();

    der::Tlv serial_tlv = tbs_reader.next();
    check_canonical_integer(serial_tlv);

    der::Tlv tbs_algorithm_tlv = tbs_reader.next();
    certificate.tbs_signature_algorithm =
        parse_algorithm_identifier(tbs_algorithm_tlv);

    der::Tlv issuer_tlv = tbs_reader.next();
    validate_name(issuer_tlv);
    certificate.issuer_name_tlv = issuer_tlv.encoded.to_vector();

    der::Tlv validity_tlv = tbs_reader.next();
    if (!validity_tlv.tag.is_universal(16)) {
        throw CertificateParseError("missing Validity SEQUENCE");
    }
    der::Reader validity_reader(validity_tlv.value);
    der::Tlv not_before_tlv = validity_reader.next();
    der::Tlv not_after_tlv = validity_reader.next();
    validity_reader.expect_end();
    certificate.validity.not_before =
        DateTime::parse_asn1_time(not_before_tlv);
    certificate.validity.not_after =
        DateTime::parse_asn1_time(not_after_tlv);
    if (certificate.validity.not_before.compare(
            certificate.validity.not_after) > 0) {
        throw CertificateParseError("X.509 validity interval is reversed");
    }

    der::Tlv subject_tlv = tbs_reader.next();
    validate_name(subject_tlv);
    certificate.subject_name_tlv = subject_tlv.encoded.to_vector();

    der::Tlv subject_public_key_info_tlv = tbs_reader.next();
    if (!subject_public_key_info_tlv.tag.is_universal(16)) {
        throw CertificateParseError("missing SubjectPublicKeyInfo SEQUENCE");
    }
    der::Reader spki_reader(subject_public_key_info_tlv.value);
    der::Tlv spki_algorithm_tlv = spki_reader.next();
    certificate.subject_public_key.algorithm =
        parse_algorithm_identifier(spki_algorithm_tlv);
    der::Tlv subject_public_key_bit_tlv = spki_reader.next();
    spki_reader.expect_end();
    BitStringData subject_key_bits = parse_bit_string(subject_public_key_bit_tlv);
    if (subject_key_bits.unused_bits != 0) {
        throw CertificateParseError("subjectPublicKey BIT STRING must have zero unused bits");
    }
    certificate.subject_public_key.public_key =
        std::move(subject_key_bits.data);
    certificate.subject_public_key.spki_der =
        subject_public_key_info_tlv.encoded.to_vector();

    der::Tlv extensions_tlv = tbs_reader.next();
    if (!extensions_tlv.tag.is_context(3) ||
        !extensions_tlv.tag.constructed) {
        throw CertificateParseError("X.509 extensions [3] are required");
    }
    der::Reader extensions_explicit_reader(extensions_tlv.value);
    der::Tlv extensions_sequence = extensions_explicit_reader.next();
    if (!extensions_sequence.tag.is_universal(16)) {
        throw CertificateParseError("Extensions must be a SEQUENCE");
    }
    extensions_explicit_reader.expect_end();

    der::Reader extensions_reader(extensions_sequence.value);
    std::set<std::string> seen_extension_oids;
    while (!extensions_reader.eof()) {
        der::Tlv extension_tlv = extensions_reader.next();
        if (!extension_tlv.tag.is_universal(16)) {
            throw CertificateParseError("Extension must be a SEQUENCE");
        }

        der::Reader extension_reader(extension_tlv.value);
        der::Tlv extension_oid_tlv = extension_reader.next();
        if (!extension_oid_tlv.tag.is_universal(6)) {
            throw CertificateParseError("Extension missing OID");
        }
        std::string extension_oid =
            der::oid_to_dotted(der::decode_oid_arcs(extension_oid_tlv.value));
        if (!seen_extension_oids.insert(extension_oid).second) {
            throw CertificateParseError("duplicate X.509 extension OID");
        }

        bool critical = false;
        if (!extension_reader.eof() &&
            extension_reader.remaining_bytes()[0] == 0x01U) {
            der::Tlv critical_tlv = extension_reader.next();
            if (critical_tlv.value.size() != 1 ||
                (critical_tlv.value[0] != 0x00U &&
                 critical_tlv.value[0] != 0xFFU)) {
                throw CertificateParseError("invalid Extension critical BOOLEAN");
            }
            critical = critical_tlv.value[0] == 0xFFU;
        }

        der::Tlv extension_value_tlv = extension_reader.next();
        if (!extension_value_tlv.tag.is_universal(4)) {
            throw CertificateParseError("Extension extnValue must be OCTET STRING");
        }
        extension_reader.expect_end();

        if (extension_oid == OID_SUBJECT_ALT_NAME) {
            parse_subject_alt_name(extension_value_tlv.value, certificate);
        } else if (extension_oid == OID_KEY_USAGE) {
            parse_key_usage_extension(extension_value_tlv.value, critical,
                                      certificate.key_usage);
        }
    }
    extensions_reader.expect_end();
    tbs_reader.expect_end();

    der::Tlv outer_algorithm_tlv = certificate_reader.next();
    certificate.outer_signature_algorithm =
        parse_algorithm_identifier(outer_algorithm_tlv);

    der::Tlv signature_value_tlv = certificate_reader.next();
    certificate_reader.expect_end();

    BitStringData signature_bits = parse_bit_string(signature_value_tlv);
    if (signature_bits.unused_bits != 0 || signature_bits.data.empty()) {
        throw CertificateParseError("certificate signature BIT STRING is invalid");
    }
    certificate.signature = std::move(signature_bits.data);
    certificate.signature_bit_string_canonical = true;
    certificate.signature_algorithm_match =
        algorithm_identifiers_equal(certificate.tbs_signature_algorithm,
                                    certificate.outer_signature_algorithm);
    if (!certificate.signature_algorithm_match) {
        throw CertificateParseError(
            "tbsCertificate and Certificate signature algorithms differ");
    }

    return certificate;
}

void fail_outcome(VerificationOutcome& outcome, std::string code,
                  std::string message) {
    outcome.accepted = false;
    outcome.code = std::move(code);
    outcome.message = std::move(message);
}

bool parse_certificate_into(const Bytes& certificate_der,
                            CredentialKind kind,
                            VerificationOutcome& outcome) {
    outcome.kind = kind;
    try {
        outcome.certificate = parse_certificate(certificate_der);
        return true;
    } catch (const std::exception& error) {
        outcome.accepted = false;
        outcome.code = "malformed_der";
        outcome.message =
            std::string("strict DER/X.509 parsing rejected certificate: ") +
            error.what();
        return false;
    }
}

bool check_key_usage(const KeyUsageInfo& key_usage,
                     const KeyUsagePolicy& policy,
                     VerificationOutcome& outcome) {
    if (policy.require_extension && !key_usage.present) {
        fail_outcome(outcome, "key_usage_missing",
                     "device certificate must contain KeyUsage extension");
        return false;
    }
    if (!key_usage.present) {
        return true;
    }
    if (policy.require_critical && !key_usage.critical) {
        fail_outcome(outcome, "key_usage_not_critical",
                     "KeyUsage extension must be marked critical");
        return false;
    }
    if ((key_usage.bits & policy.required_bits) != policy.required_bits) {
        fail_outcome(outcome, "key_usage_missing_required_purpose",
                     "KeyUsage does not permit the required device signature purpose");
        return false;
    }
    if ((key_usage.bits & policy.forbidden_bits) != 0) {
        fail_outcome(outcome, "key_usage_forbidden_purpose",
                     "device certificate asserts a forbidden CA/CRL signing purpose");
        return false;
    }
    return true;
}

bool verify_signature_with_anchors(
    const CertificateInfo& leaf,
    const std::vector<TrustAnchor>& anchors,
    const SignatureCallback& verifier,
    VerificationOutcome& outcome) {
    if (!verifier) {
        fail_outcome(outcome, "signature_callback_missing",
                     "host must inject a signature verification callback");
        return false;
    }

    if (anchors.empty()) {
        SignatureInput input;
        input.signature_algorithm = leaf.tbs_signature_algorithm;
        input.signed_tbs = ByteSpan(leaf.tbs_der);
        input.signature = ByteSpan(leaf.signature);
        try {
            if (verifier(input)) {
                return true;
            }
        } catch (const std::exception& error) {
            fail_outcome(outcome, "signature_callback_failed", error.what());
            return false;
        }
        fail_outcome(outcome, "signature_verification_failed",
                     "injected signature callback rejected certificate");
        return false;
    }

    std::vector<CertificateInfo> anchor_certificates;
    std::vector<std::size_t> candidates;
    anchor_certificates.reserve(anchors.size());
    for (std::size_t i = 0; i < anchors.size(); ++i) {
        try {
            anchor_certificates.push_back(parse_certificate(
                anchors[i].certificate_der));
        } catch (const std::exception& error) {
            fail_outcome(
                outcome, "trust_anchor_malformed",
                "trust anchor '" + anchors[i].label + "' is not valid DER/X.509: " +
                    error.what());
            return false;
        }
        if (anchor_certificates.back().subject_name_tlv ==
            leaf.issuer_name_tlv) {
            candidates.push_back(i);
        }
    }

    if (candidates.empty()) {
        fail_outcome(outcome, "issuer_not_anchored",
                     "no supplied trust anchor has the issuer distinguished name");
        return false;
    }

    for (std::size_t anchor_index : candidates) {
        const TrustAnchor& anchor = anchors[anchor_index];
        const CertificateInfo& anchor_certificate =
            anchor_certificates[anchor_index];

        SignatureInput input;
        input.signature_algorithm = leaf.tbs_signature_algorithm;
        input.signed_tbs = ByteSpan(leaf.tbs_der);
        input.signature = ByteSpan(leaf.signature);
        input.issuer_certificate_der =
            ByteSpan(anchor.certificate_der);
        input.issuer_name_tlv =
            ByteSpan(anchor_certificate.subject_name_tlv);
        input.issuer_public_key_info_der =
            ByteSpan(anchor_certificate.subject_public_key.spki_der);
        input.issuer_public_key =
            ByteSpan(anchor_certificate.subject_public_key.public_key);
        input.anchor_label = anchor.label;

        bool valid = false;
        try {
            valid = verifier(input);
        } catch (const std::exception& error) {
            fail_outcome(outcome, "signature_callback_failed", error.what());
            return false;
        }
        if (valid) {
            return true;
        }
    }

    fail_outcome(outcome, "signature_verification_failed",
                 "no matching trust anchor accepted the certificate signature");
    return false;
}

bool check_idevid_validity(const CertificateInfo& certificate,
                          const Policy& policy,
                          VerificationOutcome& outcome) {
    if (!certificate.validity.not_after.permanent) {
        fail_outcome(
            outcome, "idevid_permanent_not_after_required",
            "IDevID notAfter must be exactly 99991231235959Z");
        return false;
    }
    if (policy.check_validity_window) {
        if (policy.now < certificate.validity.not_before) {
            fail_outcome(outcome, "credential_not_yet_valid",
                         "IDevID is before notBefore");
            return false;
        }
        if (policy.now > certificate.validity.not_after) {
            fail_outcome(outcome, "credential_expired",
                         "IDevID validity interval has ended");
            return false;
        }
    }
    return true;
}

bool check_ldevid_validity(const CertificateInfo& certificate,
                          const Policy& policy,
                          VerificationOutcome& outcome) {
    if (certificate.validity.not_after.permanent) {
        fail_outcome(
            outcome, "idevid_masquerade_as_ldevid",
            "permanent factory IDevID cannot be accepted as a finite LDevID");
        return false;
    }
    if (policy.check_validity_window) {
        if (policy.now < certificate.validity.not_before) {
            fail_outcome(outcome, "ldevid_not_yet_valid",
                         "LDevID is before notBefore");
            return false;
        }
        if (policy.now > certificate.validity.not_after) {
            fail_outcome(outcome, "ldevid_expired",
                         "LDevID has exceeded its finite notAfter");
            return false;
        }
    }
    return true;
}

bool check_hardware_binding(
    const CertificateInfo& certificate,
    const std::vector<RegisteredHardware>& registered_hardware,
    const Policy& policy,
    VerificationOutcome& outcome) {
    if (policy.require_hardware && !certificate.has_hardware) {
        fail_outcome(outcome, "hardware_module_name_missing",
                     "certificate lacks id-on-hardwareModuleName");
        return false;
    }
    if (!policy.require_hardware) {
        return true;
    }
    if (registered_hardware.empty()) {
        fail_outcome(outcome, "hardware_registry_empty",
                     "no registered hardware bindings are configured");
        return false;
    }

    bool same_hw_type_registered = false;
    for (const RegisteredHardware& registered : registered_hardware) {
        if (registered.hw_type_oid != certificate.hardware.hw_type_oid) {
            continue;
        }
        same_hw_type_registered = true;
        if (registered.hw_serial_num == certificate.hardware.hw_serial_num) {
            return true;
        }
    }

    if (same_hw_type_registered) {
        fail_outcome(outcome, "hardware_serial_mismatch",
                     "hwSerialNum does not match the registered hardware serial");
    } else {
        fail_outcome(outcome, "hardware_type_not_registered",
                     "hwType OID is not present in the registered hardware catalog");
    }
    return false;
}

} // namespace

DateTime DateTime::parse_asn1_time(const der::Tlv& time_tlv) {
    if (time_tlv.tag.is_universal(23)) {
        return parse_time_text(time_tlv.value, false);
    }
    if (time_tlv.tag.is_universal(24)) {
        return parse_time_text(time_tlv.value, true);
    }
    throw CertificateParseError("X.509 validity time must be UTCTime or GeneralizedTime");
}

DateTime DateTime::parse_compact_utc(const std::string& compact) {
    der::ByteSpan span(reinterpret_cast<const std::uint8_t*>(compact.data()),
                       compact.size());
    if (compact.size() == 15) {
        return parse_time_text(span, true);
    }
    if (compact.size() == 13) {
        return parse_time_text(span, false);
    }
    throw CertificateParseError("compact UTC time must be YYYYMMDDHHMMSSZ or YYMMDDHHMMSSZ");
}

DateTime DateTime::from_utc_now() {
    std::time_t now = std::time(nullptr);
    std::tm utc_time{};
    std::tm* converted = std::gmtime(&now);
    if (converted != nullptr) {
        utc_time = *converted;
    }
    return make_date_time(utc_time.tm_year + 1900, utc_time.tm_mon + 1,
                          utc_time.tm_mday, utc_time.tm_hour,
                          utc_time.tm_min, utc_time.tm_sec, std::string(),
                          true);
}

int DateTime::compare(const DateTime& other) const {
    if (epoch_seconds < other.epoch_seconds) {
        return -1;
    }
    if (epoch_seconds > other.epoch_seconds) {
        return 1;
    }
    return 0;
}

std::string DateTime::compact_utc() const {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04d%02d%02d%02d%02d%02dZ",
                  year, month, day, hour, minute, second);
    return std::string(buffer);
}

bool HardwareIdentity::operator==(const HardwareIdentity& other) const {
    return hw_type_oid == other.hw_type_oid &&
           hw_serial_num == other.hw_serial_num;
}

CertificateInfo parse_certificate(const Bytes& certificate_der) {
    try {
        return parse_certificate_impl(certificate_der);
    } catch (const der::DerError& error) {
        throw CertificateParseError(error.what());
    }
}

VerificationOutcome verify_idevid(
    const Bytes& certificate_der,
    const std::vector<TrustAnchor>& factory_anchors,
    const SignatureCallback& signature_verifier,
    const Policy& policy) {
    VerificationOutcome outcome;
    if (!parse_certificate_into(certificate_der, CredentialKind::IDevID,
                                outcome)) {
        return outcome;
    }

    const CertificateInfo& certificate = outcome.certificate;
    if (!check_idevid_validity(certificate, policy, outcome)) {
        return outcome;
    }
    if (policy.require_hardware && !certificate.has_hardware) {
        fail_outcome(outcome, "hardware_module_name_missing",
                     "IDevID must contain id-on-hardwareModuleName");
        return outcome;
    }
    if (policy.verify_signature &&
        !verify_signature_with_anchors(certificate, factory_anchors,
                                        signature_verifier, outcome)) {
        return outcome;
    }
    if (!check_key_usage(certificate.key_usage, policy.idevid_key_usage,
                         outcome)) {
        return outcome;
    }

    outcome.accepted = true;
    outcome.code = "ok";
    outcome.message =
        "IDevID passed factory identity, permanent validity, bootstrap usage, and signature checks";
    return outcome;
}

VerificationOutcome verify_ldevid(
    const Bytes& certificate_der,
    const std::vector<TrustAnchor>& local_anchors,
    const std::vector<RegisteredHardware>& registered_hardware,
    const SignatureCallback& signature_verifier,
    const Policy& policy) {
    VerificationOutcome outcome;
    if (!parse_certificate_into(certificate_der, CredentialKind::LDevID,
                                outcome)) {
        return outcome;
    }

    const CertificateInfo& certificate = outcome.certificate;
    if (!check_ldevid_validity(certificate, policy, outcome)) {
        return outcome;
    }
    if (local_anchors.empty()) {
        fail_outcome(outcome, "local_trust_anchor_required",
                     "LDevID verification requires at least one local trust root");
        return outcome;
    }
    if (policy.verify_signature &&
        !verify_signature_with_anchors(certificate, local_anchors,
                                        signature_verifier, outcome)) {
        return outcome;
    }
    if (!check_key_usage(certificate.key_usage, policy.ldevid_key_usage,
                         outcome)) {
        return outcome;
    }
    if (!check_hardware_binding(certificate, registered_hardware, policy,
                                outcome)) {
        return outcome;
    }

    outcome.accepted = true;
    outcome.code = "ok";
    outcome.message =
        "LDevID passed finite validity, local root, key usage, and registered hardware binding";
    return outcome;
}

VerificationOutcome verify_access_credential(
    const AccessVerificationRequest& request) {
    if (request.phase == AccessPhase::InitialBootstrap) {
        return verify_idevid(request.certificate_der,
                             request.factory_anchors,
                             request.signature_verifier, request.policy);
    }
    return verify_ldevid(request.certificate_der, request.local_anchors,
                          request.registered_hardware,
                          request.signature_verifier, request.policy);
}

DeviceIdentityVerifier::DeviceIdentityVerifier(Policy policy)
    : policy_(std::move(policy)) {}

void DeviceIdentityVerifier::set_policy(Policy policy) {
    policy_ = std::move(policy);
}

const Policy& DeviceIdentityVerifier::policy() const {
    return policy_;
}

void DeviceIdentityVerifier::set_signature_callback(
    SignatureCallback callback) {
    signature_callback_ = std::move(callback);
}

void DeviceIdentityVerifier::add_factory_anchor(TrustAnchor anchor) {
    factory_anchors_.push_back(std::move(anchor));
}

void DeviceIdentityVerifier::add_local_anchor(TrustAnchor anchor) {
    local_anchors_.push_back(std::move(anchor));
}

void DeviceIdentityVerifier::register_hardware(RegisteredHardware hardware) {
    registered_hardware_.push_back(std::move(hardware));
}

void DeviceIdentityVerifier::clear_factory_anchors() {
    factory_anchors_.clear();
}

void DeviceIdentityVerifier::clear_local_anchors() {
    local_anchors_.clear();
}

void DeviceIdentityVerifier::clear_registered_hardware() {
    registered_hardware_.clear();
}

VerificationOutcome DeviceIdentityVerifier::verify_idevid(
    const Bytes& certificate_der) const {
    return nac::identity::verify_idevid(
        certificate_der, factory_anchors_, signature_callback_, policy_);
}

VerificationOutcome DeviceIdentityVerifier::verify_ldevid(
    const Bytes& certificate_der) const {
    return nac::identity::verify_ldevid(
        certificate_der, local_anchors_, registered_hardware_,
        signature_callback_, policy_);
}

VerificationOutcome DeviceIdentityVerifier::verify(
    const Bytes& certificate_der, AccessPhase phase) const {
    if (phase == AccessPhase::InitialBootstrap) {
        return verify_idevid(certificate_der);
    }
    return verify_ldevid(certificate_der);
}

} // namespace nac::identity
