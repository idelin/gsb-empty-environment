#include "nac/device_identity.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nac::identity;
namespace der = nac::der;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& name,
           const std::string& detail = "") {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "[FAIL] " << name;
        if (!detail.empty()) {
            std::cerr << ": " << detail;
        }
        std::cerr << '\n';
    }
}

template <typename Function>
void expect_throw(const std::string& name, Function function) {
    bool thrown = false;
    try {
        function();
    } catch (const std::exception&) {
        thrown = true;
    }
    check(thrown, name, "expected a strict DER/X.509 exception");
}

void check_accepted(const VerificationOutcome& outcome,
                   const std::string& name) {
    check(outcome.accepted, name + " should be accepted",
          outcome.code + " / " + outcome.message);
}

void check_rejected_code(const VerificationOutcome& outcome,
                         const std::string& expected_code,
                         const std::string& name) {
    check(!outcome.accepted, name + " should be rejected",
          "outcome was accepted");
    check(outcome.code == expected_code,
          name + " reason code " + expected_code,
          "actual=" + outcome.code + " message=" + outcome.message);
}

void append_bytes(Bytes& output, const Bytes& part) {
    output.insert(output.end(), part.begin(), part.end());
}

Bytes concat_bytes(Bytes left, const Bytes& right) {
    append_bytes(left, right);
    return left;
}

class DerWriter {
public:
    static void append_length(std::vector<std::uint8_t>& output,
                              std::size_t length) {
        if (length < 0x80U) {
            output.push_back(static_cast<std::uint8_t>(length));
            return;
        }

        std::vector<std::uint8_t> bytes;
        std::size_t value = length;
        while (value != 0) {
            bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
            value >>= 8;
        }
        std::reverse(bytes.begin(), bytes.end());
        output.push_back(static_cast<std::uint8_t>(0x80U | bytes.size()));
        output.insert(output.end(), bytes.begin(), bytes.end());
    }

    static Bytes tlv(std::uint8_t tag, const Bytes& content) {
        Bytes result;
        result.reserve(content.size() + 8);
        result.push_back(tag);
        append_length(result, content.size());
        result.insert(result.end(), content.begin(), content.end());
        return result;
    }

    static Bytes integer_tlv(std::uint64_t value) {
        Bytes content;
        if (value == 0) {
            content.push_back(0x00U);
        } else {
            while (value != 0) {
                content.push_back(static_cast<std::uint8_t>(value & 0xFFU));
                value >>= 8;
            }
            std::reverse(content.begin(), content.end());
        }
        if ((content[0] & 0x80U) != 0) {
            content.insert(content.begin(), 0x00U);
        }
        return tlv(0x02U, content);
    }

    static Bytes boolean_tlv(bool value) {
        std::uint8_t encoded = value ? 0xFFU : 0x00U;
        return tlv(0x01U, Bytes{encoded});
    }

    static Bytes oid_tlv(const std::string& dotted_oid) {
        std::string encoded = der::encode_oid(dotted_oid);
        return tlv(0x06U, Bytes(encoded.begin(), encoded.end()));
    }

    static Bytes octet_string_tlv(const Bytes& value) {
        return tlv(0x04U, value);
    }

    static Bytes bit_string_tlv(const Bytes& data,
                                std::uint8_t unused_bits = 0) {
        Bytes content;
        content.reserve(data.size() + 1);
        content.push_back(unused_bits);
        content.insert(content.end(), data.begin(), data.end());
        return tlv(0x03U, content);
    }

    static Bytes time_tlv(const std::string& value, bool generalized) {
        return tlv(generalized ? 0x18U : 0x17U,
                   Bytes(value.begin(), value.end()));
    }

    static Bytes name_tlv(const std::string& common_name) {
        Bytes cn_value(common_name.begin(), common_name.end());
        Bytes attribute = tlv(
            0x30U, concat_bytes(oid_tlv("2.5.4.3"),
                                tlv(0x0CU, cn_value)));
        Bytes rdn = tlv(0x31U, attribute);
        return tlv(0x30U, rdn);
    }

    static Bytes algorithm_identifier_tlv(const std::string& oid) {
        Bytes content = oid_tlv(oid);
        content.push_back(0x05U);
        content.push_back(0x00U);
        return tlv(0x30U, content);
    }

    static Bytes hardware_module_san_value(const std::string& hw_type_oid,
                                          const Bytes& serial) {
        Bytes hardware_module =
            tlv(0x30U, concat_bytes(oid_tlv(hw_type_oid),
                                     octet_string_tlv(serial)));
        Bytes explicit_value = tlv(0xA0U, hardware_module);
        Bytes other_name =
            tlv(0xA0U, concat_bytes(
                           oid_tlv(OID_ID_ON_HARDWARE_MODULE_NAME),
                           explicit_value));
        return tlv(0x30U, other_name);
    }

    static Bytes key_usage_value(std::uint16_t bits) {
        if (bits == 0) {
            return bit_string_tlv({}, 0);
        }
        int highest_bit = 0;
        for (int bit = 0; bit < 16; ++bit) {
            if ((bits & static_cast<std::uint16_t>(1U << bit)) != 0) {
                highest_bit = bit;
            }
        }
        Bytes data(static_cast<std::size_t>(highest_bit / 8 + 1), 0);
        for (int bit = 0; bit <= highest_bit; ++bit) {
            if ((bits & static_cast<std::uint16_t>(1U << bit)) != 0) {
                data[static_cast<std::size_t>(bit / 8)] |=
                    static_cast<std::uint8_t>(0x80U >> (bit % 8));
            }
        }
        std::uint8_t unused =
            static_cast<std::uint8_t>(7 - (highest_bit % 8));
        return bit_string_tlv(data, unused);
    }

    static Bytes extension_tlv(const std::string& oid, bool critical,
                               const Bytes& extension_value) {
        Bytes content = oid_tlv(oid);
        if (critical) {
            Bytes critical_encoding = boolean_tlv(true);
            content.insert(content.end(), critical_encoding.begin(),
                           critical_encoding.end());
        }
        Bytes value_encoding = octet_string_tlv(extension_value);
        content.insert(content.end(), value_encoding.begin(),
                       value_encoding.end());
        return tlv(0x30U, content);
    }
};

struct CertSpec {
    std::string issuer_cn = "NAC Local Root";
    std::string subject_cn = "edge-device-001";
    std::string not_before = "20260101000000Z";
    std::string not_after = "20270101000000Z";
    bool not_after_generalized = true;
    bool include_key_usage = true;
    bool key_usage_critical = true;
    std::uint16_t key_usage_bits = KEY_USAGE_DIGITAL_SIGNATURE;
    bool include_hardware = true;
    std::string hw_type_oid = "1.3.6.1.4.1.12345.1.1";
    Bytes hw_serial = {0xDE, 0xAD, 0xBE, 0xEF, '-', '0', '0', '1'};
    bool include_basic_constraints = true;
    bool basic_constraints_ca = false;
    std::string signature_oid = "1.2.840.113549.1.1.11";
    std::uint64_t serial_number = 0x123456789ABCDEF0ULL;
    bool use_signature_override = false;
    Bytes signature_override;
};

Bytes build_tbs_certificate(const CertSpec& spec) {
    Bytes content;
    auto append = [&content](const Bytes& part) {
        content.insert(content.end(), part.begin(), part.end());
    };

    append(DerWriter::tlv(0xA0U, DerWriter::integer_tlv(2)));
    append(DerWriter::integer_tlv(spec.serial_number));
    append(DerWriter::algorithm_identifier_tlv(spec.signature_oid));
    append(DerWriter::name_tlv(spec.issuer_cn));

    Bytes validity;
    append_bytes(validity, DerWriter::time_tlv(spec.not_before, true));
    append_bytes(validity, DerWriter::time_tlv(
                               spec.not_after, spec.not_after_generalized));
    append(DerWriter::tlv(0x30U, validity));

    append(DerWriter::name_tlv(spec.subject_cn));

    Bytes subject_public_key_info;
    append_bytes(subject_public_key_info,
                 DerWriter::algorithm_identifier_tlv("1.2.840.113549.1.1.1"));
    append_bytes(subject_public_key_info,
                 DerWriter::bit_string_tlv(Bytes(32, 0x23U), 0));
    append(DerWriter::tlv(0x30U, subject_public_key_info));

    Bytes extensions;
    if (spec.include_hardware) {
        Bytes san_value = DerWriter::hardware_module_san_value(
            spec.hw_type_oid, spec.hw_serial);
        append_bytes(extensions, DerWriter::extension_tlv(
            OID_SUBJECT_ALT_NAME, false, san_value));
    }
    if (spec.include_key_usage) {
        Bytes key_usage_value = DerWriter::key_usage_value(spec.key_usage_bits);
        append_bytes(extensions, DerWriter::extension_tlv(
            OID_KEY_USAGE, spec.key_usage_critical, key_usage_value));
    }
    if (spec.include_basic_constraints) {
        Bytes basic_constraints_value =
            DerWriter::tlv(0x30U, DerWriter::boolean_tlv(
                                      spec.basic_constraints_ca));
        append_bytes(extensions, DerWriter::extension_tlv(
            OID_BASIC_CONSTRAINTS, true, basic_constraints_value));
    }
    append(DerWriter::tlv(0xA3U, DerWriter::tlv(0x30U, extensions)));

    return DerWriter::tlv(0x30U, content);
}

std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t size) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

Bytes dummy_signature(const Bytes& tbs_certificate) {
    std::uint64_t hash = fnv1a64(tbs_certificate.data(), tbs_certificate.size());
    Bytes signature(8);
    for (int i = 0; i < 8; ++i) {
        signature[static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((hash >> (56 - i * 8)) & 0xFFU);
    }
    return signature;
}

bool dummy_signature_verify(const SignatureInput& input) {
    if (input.signature.size() != 8 || input.signed_tbs.size() == 0) {
        return false;
    }
    std::uint64_t expected =
        fnv1a64(input.signed_tbs.data(), input.signed_tbs.size());
    std::uint64_t actual = 0;
    for (int i = 0; i < 8; ++i) {
        actual = (actual << 8) | input.signature[i];
    }
    return expected == actual;
}

SignatureCallback dummy_callback() {
    return [](const SignatureInput& input) {
        return dummy_signature_verify(input);
    };
}

SignatureCallback accept_all_callback() {
    return [](const SignatureInput&) { return true; };
}

Bytes build_certificate(const CertSpec& spec) {
    Bytes tbs = build_tbs_certificate(spec);
    Bytes signature = spec.use_signature_override
                           ? spec.signature_override
                           : dummy_signature(tbs);
    Bytes certificate_content;
    certificate_content.insert(certificate_content.end(), tbs.begin(),
                               tbs.end());
    Bytes algorithm =
        DerWriter::algorithm_identifier_tlv(spec.signature_oid);
    certificate_content.insert(certificate_content.end(), algorithm.begin(),
                               algorithm.end());
    Bytes signature_bit_string =
        DerWriter::bit_string_tlv(signature, 0);
    certificate_content.insert(certificate_content.end(),
                               signature_bit_string.begin(),
                               signature_bit_string.end());
    return DerWriter::tlv(0x30U, certificate_content);
}

Policy fixed_policy() {
    Policy policy;
    policy.now = DateTime::parse_compact_utc("20261208120000Z");
    return policy;
}

CertSpec idevid_spec() {
    CertSpec spec;
    spec.issuer_cn = "Factory Device CA";
    spec.subject_cn = "factory-sensor-0001";
    spec.not_before = "20240101000000Z";
    spec.not_after = "99991231235959Z";
    spec.key_usage_bits = KEY_USAGE_DIGITAL_SIGNATURE;
    return spec;
}

CertSpec ldevid_spec() {
    CertSpec spec;
    spec.issuer_cn = "NAC Local Root";
    spec.subject_cn = "edge-gateway-42";
    spec.not_before = "20260101000000Z";
    spec.not_after = "20270101000000Z";
    spec.key_usage_bits = KEY_USAGE_DIGITAL_SIGNATURE;
    return spec;
}

CertSpec root_spec(const std::string& common_name,
                   std::uint16_t key_usage_bits) {
    CertSpec spec;
    spec.issuer_cn = common_name;
    spec.subject_cn = common_name;
    spec.not_before = "20200101000000Z";
    spec.not_after = "20350101000000Z";
    spec.key_usage_bits = key_usage_bits;
    spec.include_hardware = false;
    spec.basic_constraints_ca = true;
    spec.serial_number = 0xCAFEBABEULL;
    return spec;
}

RegisteredHardware expected_registered_hardware() {
    return RegisteredHardware{
        "1.3.6.1.4.1.12345.1.1",
        Bytes{0xDE, 0xAD, 0xBE, 0xEF, '-', '0', '0', '1'}};
}

bool replace_once(Bytes& data, const Bytes& from, const Bytes& to) {
    if (from.size() != to.size()) {
        return false;
    }
    auto position = std::search(data.begin(), data.end(), from.begin(),
                                from.end());
    if (position == data.end()) {
        return false;
    }
    std::copy(to.begin(), to.end(), position);
    return true;
}

void test_strict_der_parser() {
    Bytes canonical = DerWriter::tlv(0x30U, Bytes{0x01, 0x02, 0x03});
    der::Reader reader{der::ByteSpan{canonical}};
    der::Tlv tlv = reader.next();
    check(tlv.total_size == canonical.size(), "canonical TLV consumes all bytes");
    reader.expect_end();

    std::vector<Bytes> malformed_inputs = {
        Bytes{0x30, 0x81, 0x05, 0x01, 0x02, 0x03, 0x04, 0x05},
        Bytes{0x30, 0x82, 0x00, 0x05, 0x01, 0x02, 0x03, 0x04, 0x05},
        Bytes{0x30, 0x80, 0x01, 0x02},
        Bytes{0x30, 0x82, 0xFF, 0xFF},
        Bytes{0x30, 0x05, 0x01, 0x02},
        Bytes{0x30, 0x02, 0x01, 0x02, 0x00},
    };
    for (std::size_t i = 0; i < malformed_inputs.size(); ++i) {
        expect_throw("malformed DER certificate input " + std::to_string(i),
                     [&] { parse_certificate(malformed_inputs[i]); });
    }

    Bytes non_minimal_oid{0x06, 0x03, 0x2A, 0x80, 0x01};
    expect_throw("non-minimal OID arc encoding", [&] {
        der::decode_oid_arcs(der::ByteSpan(non_minimal_oid));
    });

    Bytes hardware_oid_tlv =
        DerWriter::oid_tlv(OID_ID_ON_HARDWARE_MODULE_NAME);
    der::Reader oid_reader{der::ByteSpan{hardware_oid_tlv}};
    der::Tlv oid_tlv = oid_reader.next();
    check(der::oid_equals(oid_tlv.value, OID_ID_ON_HARDWARE_MODULE_NAME),
          "hardwareModuleName OID round-trips");

    CertSpec reversed_validity = ldevid_spec();
    reversed_validity.not_before = "20280101000000Z";
    reversed_validity.not_after = "20270101000000Z";
    expect_throw("reversed validity interval rejected", [&] {
        parse_certificate(build_certificate(reversed_validity));
    });
}

void test_certificate_extraction() {
    CertSpec idev_specification = idevid_spec();
    Bytes idev_der = build_certificate(idev_specification);
    CertificateInfo idev = parse_certificate(idev_der);

    check(idev.has_hardware, "IDevID hardware SAN extracted");
    check(idev.hardware.hw_type_oid == idev_specification.hw_type_oid,
          "IDevID hwType OID extracted");
    check(idev.hardware.hw_serial_num == idev_specification.hw_serial,
          "IDevID hwSerialNum octets extracted");
    check(idev.hardware.serial_hex == "deadbeef2d303031",
          "IDevID serial hex uses exact octets", idev.hardware.serial_hex);
    check(idev.validity.not_after.raw == "99991231235959Z",
          "IDevID permanent notAfter raw value");
    check(idev.validity.not_after.permanent,
          "IDevID notAfter classified permanent");
    check(idev.validity.not_before.compact_utc() == "20240101000000Z",
          "IDevID notBefore parsed");
    check(idev.key_usage.present && idev.key_usage.critical,
          "IDevID critical KeyUsage extracted");
    check(idev.key_usage.bits == KEY_USAGE_DIGITAL_SIGNATURE,
          "IDevID digitalSignature bit extracted");
    check(idev.tbs_signature_algorithm.oid ==
              idev_specification.signature_oid,
          "TBS signature algorithm extracted");
    check(idev.signature_algorithm_match,
          "TBS and outer signature algorithms match");
    check(idev.signature.size() == 8, "certificate signature bytes extracted");
    check(!idev.issuer_name_tlv.empty() && !idev.subject_name_tlv.empty(),
          "issuer and subject Name TLVs retained");

    CertSpec ldev_specification = ldevid_spec();
    Bytes ldev_der = build_certificate(ldev_specification);
    CertificateInfo ldev = parse_certificate(ldev_der);
    check(ldev.has_hardware, "LDevID hardware SAN extracted");
    check(!ldev.validity.not_after.permanent,
          "LDevID finite notAfter not classified permanent");
    check(ldev.validity.not_after.compact_utc() == "20270101000000Z",
          "LDevID notAfter parsed");
    check(ldev.key_usage.bits == KEY_USAGE_DIGITAL_SIGNATURE,
          "LDevID KeyUsage extracted");
}

void test_idevid_accepted_for_bootstrap() {
    Policy policy = fixed_policy();
    Bytes factory_root = build_certificate(
        root_spec("Factory Device CA",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    Bytes idev_der = build_certificate(idevid_spec());

    int callback_calls = 0;
    SignatureCallback counting_callback =
        [&callback_calls](const SignatureInput& input) {
            ++callback_calls;
            return dummy_signature_verify(input);
        };

    DeviceIdentityVerifier verifier(policy);
    verifier.set_signature_callback(counting_callback);
    verifier.add_factory_anchor(TrustAnchor{factory_root, "factory-root"});

    VerificationOutcome outcome =
        verifier.verify(idev_der, AccessPhase::InitialBootstrap);
    check_accepted(outcome, "valid IDevID bootstrap");
    check(outcome.kind == CredentialKind::IDevID,
          "valid credential classified IDevID");
    check(callback_calls == 1, "host signature callback invoked once",
          "calls=" + std::to_string(callback_calls));

    VerificationOutcome free_function_outcome = verify_idevid(
        idev_der, {TrustAnchor{factory_root, "factory-root"}},
        dummy_callback(), policy);
    check_accepted(free_function_outcome, "free verify_idevid API");
}

void test_phase_separation_blocks_idevid_masquerade() {
    Policy policy = fixed_policy();
    Bytes factory_root = build_certificate(
        root_spec("Factory Device CA",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    Bytes local_root = build_certificate(
        root_spec("NAC Local Root",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    Bytes idev_der = build_certificate(idevid_spec());
    Bytes ldev_der = build_certificate(ldevid_spec());
    RegisteredHardware hardware = expected_registered_hardware();

    DeviceIdentityVerifier verifier(policy);
    verifier.set_signature_callback(dummy_callback());
    verifier.add_factory_anchor(TrustAnchor{factory_root, "factory-root"});
    verifier.add_local_anchor(TrustAnchor{local_root, "local-root"});
    verifier.register_hardware(hardware);

    check_rejected_code(
        verifier.verify(idev_der, AccessPhase::EnrolledNetworkAccess),
        "idevid_masquerade_as_ldevid", "IDevID presented as network LDevID");
    check_rejected_code(
        verifier.verify(ldev_der, AccessPhase::InitialBootstrap),
        "idevid_permanent_not_after_required",
        "finite LDevID presented as factory IDevID");
    check_accepted(
        verifier.verify(idev_der, AccessPhase::InitialBootstrap),
        "IDevID in initial bootstrap phase");
    check_accepted(
        verifier.verify(ldev_der, AccessPhase::EnrolledNetworkAccess),
        "LDevID in enrolled network phase");

    VerificationOutcome direct_masquerade = verify_ldevid(
        idev_der, {TrustAnchor{factory_root, "factory-root"}},
        {hardware}, dummy_callback(), policy);
    check_rejected_code(direct_masquerade,
                         "idevid_masquerade_as_ldevid",
                         "direct LDevID API rejects permanent IDevID");

    AccessVerificationRequest request;
    request.certificate_der = ldev_der;
    request.phase = AccessPhase::EnrolledNetworkAccess;
    request.local_anchors.push_back(TrustAnchor{local_root, "local-root"});
    request.registered_hardware.push_back(hardware);
    request.signature_verifier = dummy_callback();
    request.policy = policy;
    check_accepted(verify_access_credential(request),
                   "access verification request dispatch");
}

void test_ldev_hardware_binding_and_serial_tampering() {
    Policy policy = fixed_policy();
    Bytes local_root = build_certificate(
        root_spec("NAC Local Root",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    Bytes ldev_der = build_certificate(ldevid_spec());
    RegisteredHardware hardware = expected_registered_hardware();

    DeviceIdentityVerifier valid_verifier(policy);
    valid_verifier.set_signature_callback(dummy_callback());
    valid_verifier.add_local_anchor(TrustAnchor{local_root, "local-root"});
    valid_verifier.register_hardware(hardware);
    check_accepted(valid_verifier.verify_ldevid(ldev_der),
                    "LDevID with exact hardware binding");

    Bytes tampered_serial = ldev_der;
    Bytes original_serial = {0xDE, 0xAD, 0xBE, 0xEF, '-', '0', '0', '1'};
    Bytes changed_serial = {0xDE, 0xAD, 0xBE, 0xEF, '-', '0', '0', '2'};
    check(replace_once(tampered_serial, original_serial, changed_serial),
          "test serial mutation located in DER");

    DeviceIdentityVerifier binding_verifier(policy);
    binding_verifier.set_signature_callback(accept_all_callback());
    binding_verifier.add_local_anchor(TrustAnchor{local_root, "local-root"});
    binding_verifier.register_hardware(hardware);
    check_rejected_code(
        binding_verifier.verify_ldevid(tampered_serial),
        "hardware_serial_mismatch",
        "byte-tampered hwSerialNum against registry");

    DeviceIdentityVerifier signature_verifier(policy);
    signature_verifier.set_signature_callback(dummy_callback());
    signature_verifier.add_local_anchor(TrustAnchor{local_root, "local-root"});
    signature_verifier.register_hardware(hardware);
    check_rejected_code(
        signature_verifier.verify_ldevid(tampered_serial),
        "signature_verification_failed",
        "tampered TBS breaks injected signature verification");

    CertSpec wrong_serial_spec = ldevid_spec();
    wrong_serial_spec.hw_serial = Bytes{0x01, 0x02, 0x03, 0x04};
    Bytes wrong_serial_certificate = build_certificate(wrong_serial_spec);
    check_rejected_code(
        binding_verifier.verify_ldevid(wrong_serial_certificate),
        "hardware_serial_mismatch", "certificate with different registered serial");

    CertSpec wrong_type_spec = ldevid_spec();
    wrong_type_spec.hw_type_oid = "1.3.6.1.4.1.99999.9.9";
    Bytes wrong_type_certificate = build_certificate(wrong_type_spec);
    check_rejected_code(
        binding_verifier.verify_ldevid(wrong_type_certificate),
        "hardware_type_not_registered", "unregistered hwType OID");

    DeviceIdentityVerifier empty_registry_verifier(policy);
    empty_registry_verifier.set_signature_callback(accept_all_callback());
    empty_registry_verifier.add_local_anchor(
        TrustAnchor{local_root, "local-root"});
    check_rejected_code(
        empty_registry_verifier.verify_ldevid(ldev_der),
        "hardware_registry_empty", "empty hardware registry");
}

void test_key_usage_authorization() {
    Policy policy = fixed_policy();
    Bytes factory_root = build_certificate(
        root_spec("Factory Device CA",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    Bytes local_root = build_certificate(
        root_spec("NAC Local Root",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    RegisteredHardware hardware = expected_registered_hardware();
    SignatureCallback callback = dummy_callback();

    CertSpec idevid_escalation = idevid_spec();
    idevid_escalation.key_usage_bits =
        KEY_USAGE_DIGITAL_SIGNATURE | KEY_USAGE_KEY_CERT_SIGN;
    Bytes idevid_escalation_der = build_certificate(idevid_escalation);
    check_rejected_code(
        verify_idevid(idevid_escalation_der,
                      {TrustAnchor{factory_root, "factory-root"}}, callback,
                      policy),
        "key_usage_forbidden_purpose", "IDevID asserting keyCertSign");

    CertSpec idevid_without_signature_purpose = idevid_spec();
    idevid_without_signature_purpose.key_usage_bits =
        KEY_USAGE_KEY_CERT_SIGN;
    Bytes idevid_without_digital_der =
        build_certificate(idevid_without_signature_purpose);
    check_rejected_code(
        verify_idevid(idevid_without_digital_der,
                      {TrustAnchor{factory_root, "factory-root"}}, callback,
                      policy),
        "key_usage_missing_required_purpose",
        "IDevID without digitalSignature");

    CertSpec ldev_escalation = ldevid_spec();
    ldev_escalation.key_usage_bits =
        KEY_USAGE_DIGITAL_SIGNATURE | KEY_USAGE_CRL_SIGN;
    Bytes ldev_escalation_der = build_certificate(ldev_escalation);
    check_rejected_code(
        verify_ldevid(ldev_escalation_der,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      callback, policy),
        "key_usage_forbidden_purpose", "LDevID asserting cRLSign");

    CertSpec ldev_without_key_usage = ldevid_spec();
    ldev_without_key_usage.include_key_usage = false;
    Bytes ldev_without_key_usage_der =
        build_certificate(ldev_without_key_usage);
    check_rejected_code(
        verify_ldevid(ldev_without_key_usage_der,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      callback, policy),
        "key_usage_missing", "LDevID without KeyUsage extension");

    CertSpec noncritical_valid = ldevid_spec();
    noncritical_valid.key_usage_critical = false;
    Bytes noncritical_valid_der = build_certificate(noncritical_valid);
    check_accepted(
        verify_ldevid(noncritical_valid_der,
                       {TrustAnchor{local_root, "local-root"}}, {hardware},
                       callback, policy),
        "non-critical KeyUsage still enforced when policy allows");

    Policy critical_key_usage_policy = policy;
    critical_key_usage_policy.ldevid_key_usage.require_critical = true;
    check_rejected_code(
        verify_ldevid(noncritical_valid_der,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      callback, critical_key_usage_policy),
        "key_usage_not_critical", "strict policy requiring critical KeyUsage");

    CertSpec noncritical_escalation = ldevid_spec();
    noncritical_escalation.key_usage_critical = false;
    noncritical_escalation.key_usage_bits =
        KEY_USAGE_DIGITAL_SIGNATURE | KEY_USAGE_KEY_CERT_SIGN;
    Bytes noncritical_escalation_der =
        build_certificate(noncritical_escalation);
    check_rejected_code(
        verify_ldevid(noncritical_escalation_der,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      callback, policy),
        "key_usage_forbidden_purpose",
        "non-critical KeyUsage escalation is still rejected");
}

void test_validity_trust_and_callback_failures() {
    Policy policy = fixed_policy();
    Bytes local_root = build_certificate(
        root_spec("NAC Local Root",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    Bytes other_root = build_certificate(
        root_spec("Other Local Root",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    RegisteredHardware hardware = expected_registered_hardware();
    SignatureCallback callback = dummy_callback();

    CertSpec expired_spec = ldevid_spec();
    expired_spec.not_before = "20240101000000Z";
    expired_spec.not_after = "20250101000000Z";
    Bytes expired_der = build_certificate(expired_spec);
    check_rejected_code(
        verify_ldevid(expired_der, {TrustAnchor{local_root, "local-root"}},
                      {hardware}, callback, policy),
        "ldevid_expired", "expired LDevID");

    CertSpec future_spec = ldevid_spec();
    future_spec.not_before = "20270101000000Z";
    future_spec.not_after = "20280101000000Z";
    Bytes future_der = build_certificate(future_spec);
    check_rejected_code(
        verify_ldevid(future_der, {TrustAnchor{local_root, "local-root"}},
                      {hardware}, callback, policy),
        "ldevid_not_yet_valid", "future LDevID");

    CertSpec permanent_local_spec = ldevid_spec();
    permanent_local_spec.not_after = "99991231235959Z";
    Bytes permanent_local_der = build_certificate(permanent_local_spec);
    check_rejected_code(
        verify_ldevid(permanent_local_der,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      callback, policy),
        "idevid_masquerade_as_ldevid", "permanent certificate in LDevID API");

    Bytes ldev_der = build_certificate(ldevid_spec());
    check_rejected_code(
        verify_ldevid(ldev_der, {TrustAnchor{other_root, "other-root"}},
                      {hardware}, callback, policy),
        "issuer_not_anchored", "issuer name absent from local trust store");

    CertSpec bad_signature_spec = ldevid_spec();
    bad_signature_spec.use_signature_override = true;
    bad_signature_spec.signature_override = Bytes(8, 0x00U);
    Bytes bad_signature_der = build_certificate(bad_signature_spec);
    check_rejected_code(
        verify_ldevid(bad_signature_der,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      callback, policy),
        "signature_verification_failed", "invalid injected signature result");

    DeviceIdentityVerifier missing_callback_verifier(policy);
    missing_callback_verifier.add_local_anchor(
        TrustAnchor{local_root, "local-root"});
    missing_callback_verifier.register_hardware(hardware);
    check_rejected_code(
        missing_callback_verifier.verify_ldevid(ldev_der),
        "signature_callback_missing", "verifier without host callback");

    TrustAnchor malformed_anchor{Bytes{0x30, 0x00}, "malformed-root"};
    check_rejected_code(
        verify_ldevid(ldev_der, {malformed_anchor}, {hardware}, callback,
                      policy),
        "trust_anchor_malformed", "malformed local trust anchor");

    SignatureCallback throwing_callback =
        [](const SignatureInput&) -> bool {
            throw std::runtime_error("crypto backend unavailable");
        };
    check_rejected_code(
        verify_ldevid(ldev_der, {TrustAnchor{local_root, "local-root"}},
                      {hardware}, throwing_callback, policy),
        "signature_callback_failed", "callback exception is contained");
}

void test_verifier_rejects_malformed_certificates() {
    Policy policy = fixed_policy();
    Bytes local_root = build_certificate(
        root_spec("NAC Local Root",
                  KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN));
    RegisteredHardware hardware = expected_registered_hardware();
    Bytes ldev_der = build_certificate(ldevid_spec());

    Bytes truncated(ldev_der.begin(),
                    ldev_der.begin() + static_cast<std::ptrdiff_t>(
                                           ldev_der.size() / 2));
    check_rejected_code(
        verify_ldevid(truncated, {TrustAnchor{local_root, "local-root"}},
                      {hardware}, dummy_callback(), policy),
        "malformed_der", "truncated certificate rejected");

    Bytes non_minimal_length_smuggle = {
        0x30, 0x81, 0x05, 0x01, 0x02, 0x03, 0x04, 0x05};
    check_rejected_code(
        verify_ldevid(non_minimal_length_smuggle,
                      {TrustAnchor{local_root, "local-root"}}, {hardware},
                      dummy_callback(), policy),
        "malformed_der", "non-shortest DER length rejected through verifier");

    Bytes indefinite_length = {0x30, 0x80, 0x01, 0x02};
    check_rejected_code(
        verify_idevid(indefinite_length,
                      {TrustAnchor{local_root, "local-root"}},
                      dummy_callback(), policy),
        "malformed_der", "indefinite DER length rejected");

    int successful_prefixes = 0;
    for (std::size_t prefix_size = 0; prefix_size <= ldev_der.size();
         ++prefix_size) {
        Bytes prefix(
            ldev_der.begin(),
            ldev_der.begin() + static_cast<std::ptrdiff_t>(prefix_size));
        try {
            CertificateInfo parsed = parse_certificate(prefix);
            ++successful_prefixes;
            check(prefix_size == ldev_der.size(),
                  "only the complete certificate prefix parses",
                  "prefix_size=" + std::to_string(prefix_size));
            (void)parsed;
        } catch (const std::exception&) {
            check(prefix_size < ldev_der.size(),
                  "truncated certificate prefix is rejected",
                  "prefix_size=" + std::to_string(prefix_size));
        }
    }
    check(successful_prefixes == 1,
          "exactly one certificate prefix (the complete DER) parses");
}

} // namespace

int main() {
    struct TestEntry {
        const char* name;
        void (*function)();
    };

    const TestEntry tests[] = {
        {"strict_der_parser", test_strict_der_parser},
        {"certificate_extraction", test_certificate_extraction},
        {"idevid_bootstrap_acceptance", test_idevid_accepted_for_bootstrap},
        {"phase_separation_and_masquerade",
         test_phase_separation_blocks_idevid_masquerade},
        {"ldev_hardware_binding_and_tampering",
         test_ldev_hardware_binding_and_serial_tampering},
        {"key_usage_authorization", test_key_usage_authorization},
        {"validity_trust_and_callback_failures",
         test_validity_trust_and_callback_failures},
        {"malformed_certificate_rejection",
         test_verifier_rejects_malformed_certificates},
    };

    for (const TestEntry& test : tests) {
        try {
            test.function();
        } catch (const std::exception& error) {
            ++g_failures;
            std::cerr << "[FAIL] " << test.name
                      << " threw uncaught exception: " << error.what()
                      << '\n';
        }
    }

    std::cout << g_checks << " assertions, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
