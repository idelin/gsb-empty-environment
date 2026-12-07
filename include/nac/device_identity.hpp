#pragma once

#include "nac/der.hpp"

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace nac::identity {

using Bytes = std::vector<std::uint8_t>;
using ByteSpan = der::ByteSpan;

inline constexpr const char* OID_ID_ON_HARDWARE_MODULE_NAME =
    "1.3.6.1.5.5.7.8.4";
inline constexpr const char* OID_SUBJECT_ALT_NAME = "2.5.29.17";
inline constexpr const char* OID_KEY_USAGE = "2.5.29.15";
inline constexpr const char* OID_BASIC_CONSTRAINTS = "2.5.29.19";

inline constexpr std::uint16_t KEY_USAGE_DIGITAL_SIGNATURE = 1U << 0;
inline constexpr std::uint16_t KEY_USAGE_NON_REPUDIATION = 1U << 1;
inline constexpr std::uint16_t KEY_USAGE_KEY_ENCIPHERMENT = 1U << 2;
inline constexpr std::uint16_t KEY_USAGE_DATA_ENCIPHERMENT = 1U << 3;
inline constexpr std::uint16_t KEY_USAGE_KEY_AGREEMENT = 1U << 4;
inline constexpr std::uint16_t KEY_USAGE_KEY_CERT_SIGN = 1U << 5;
inline constexpr std::uint16_t KEY_USAGE_CRL_SIGN = 1U << 6;
inline constexpr std::uint16_t KEY_USAGE_ENCIPHER_ONLY = 1U << 7;
inline constexpr std::uint16_t KEY_USAGE_DECIPHER_ONLY = 1U << 8;

enum class CredentialKind {
    Unknown,
    IDevID,
    LDevID,
};

enum class AccessPhase {
    InitialBootstrap,
    EnrolledNetworkAccess,
};

class CertificateParseError : public std::runtime_error {
public:
    explicit CertificateParseError(const std::string& message)
        : std::runtime_error(message) {}
};

struct DateTime {
    int year = 1970;
    int month = 1;
    int day = 1;
    int hour = 0;
    int minute = 0;
    int second = 0;
    std::string raw;
    bool generalized = true;
    bool permanent = false;
    std::int64_t epoch_seconds = 0;

    static DateTime parse_asn1_time(const der::Tlv& time_tlv);
    static DateTime parse_compact_utc(const std::string& compact);
    static DateTime from_utc_now();

    int compare(const DateTime& other) const;
    bool operator<(const DateTime& other) const { return compare(other) < 0; }
    bool operator<=(const DateTime& other) const { return compare(other) <= 0; }
    bool operator>(const DateTime& other) const { return compare(other) > 0; }
    bool operator>=(const DateTime& other) const { return compare(other) >= 0; }

    std::string compact_utc() const;
};

struct Validity {
    DateTime not_before;
    DateTime not_after;
};

struct AlgorithmInfo {
    std::string oid;
    Bytes parameters;
    bool has_parameters = false;
};

struct PublicKeyInfo {
    AlgorithmInfo algorithm;
    Bytes public_key;
    Bytes spki_der;
};

struct HardwareIdentity {
    std::string hw_type_oid;
    Bytes hw_serial_num;
    std::string serial_hex;

    bool operator==(const HardwareIdentity& other) const;
};

struct KeyUsageInfo {
    bool present = false;
    bool critical = false;
    std::uint16_t bits = 0;

    bool has(std::uint16_t bit) const { return (bits & bit) != 0; }
};

struct CertificateInfo {
    Bytes raw_der;
    Bytes tbs_der;
    AlgorithmInfo tbs_signature_algorithm;
    AlgorithmInfo outer_signature_algorithm;
    bool signature_algorithm_match = false;
    bool signature_bit_string_canonical = false;
    Bytes signature;

    Bytes issuer_name_tlv;
    Bytes subject_name_tlv;
    Validity validity;
    PublicKeyInfo subject_public_key;

    bool has_hardware = false;
    HardwareIdentity hardware;
    KeyUsageInfo key_usage;
};

struct TrustAnchor {
    Bytes certificate_der;
    std::string label;
};

struct RegisteredHardware {
    std::string hw_type_oid;
    Bytes hw_serial_num;
};

struct SignatureInput {
    AlgorithmInfo signature_algorithm;
    ByteSpan signed_tbs;
    ByteSpan signature;
    ByteSpan issuer_certificate_der;
    ByteSpan issuer_name_tlv;
    ByteSpan issuer_public_key_info_der;
    ByteSpan issuer_public_key;
    std::string anchor_label;
};

using SignatureCallback = std::function<bool(const SignatureInput& input)>;

struct KeyUsagePolicy {
    bool require_extension = true;
    bool require_critical = false;
    std::uint16_t required_bits = KEY_USAGE_DIGITAL_SIGNATURE;
    std::uint16_t forbidden_bits =
        KEY_USAGE_KEY_CERT_SIGN | KEY_USAGE_CRL_SIGN;
};

struct Policy {
    bool verify_signature = true;
    bool check_validity_window = true;
    bool require_hardware = true;
    DateTime now = DateTime::from_utc_now();
    KeyUsagePolicy idevid_key_usage;
    KeyUsagePolicy ldevid_key_usage;
};

struct VerificationOutcome {
    bool accepted = false;
    CredentialKind kind = CredentialKind::Unknown;
    std::string code;
    std::string message;
    CertificateInfo certificate;
};

CertificateInfo parse_certificate(const Bytes& certificate_der);

VerificationOutcome verify_idevid(
    const Bytes& certificate_der,
    const std::vector<TrustAnchor>& factory_anchors,
    const SignatureCallback& signature_verifier,
    const Policy& policy = Policy{});

VerificationOutcome verify_ldevid(
    const Bytes& certificate_der,
    const std::vector<TrustAnchor>& local_anchors,
    const std::vector<RegisteredHardware>& registered_hardware,
    const SignatureCallback& signature_verifier,
    const Policy& policy = Policy{});

struct AccessVerificationRequest {
    Bytes certificate_der;
    AccessPhase phase = AccessPhase::EnrolledNetworkAccess;
    std::vector<TrustAnchor> factory_anchors;
    std::vector<TrustAnchor> local_anchors;
    std::vector<RegisteredHardware> registered_hardware;
    SignatureCallback signature_verifier;
    Policy policy;
};

VerificationOutcome verify_access_credential(
    const AccessVerificationRequest& request);

class DeviceIdentityVerifier {
public:
    explicit DeviceIdentityVerifier(Policy policy = Policy{});

    void set_policy(Policy policy);
    const Policy& policy() const;
    void set_signature_callback(SignatureCallback callback);
    void add_factory_anchor(TrustAnchor anchor);
    void add_local_anchor(TrustAnchor anchor);
    void register_hardware(RegisteredHardware hardware);
    void clear_factory_anchors();
    void clear_local_anchors();
    void clear_registered_hardware();

    VerificationOutcome verify_idevid(const Bytes& certificate_der) const;
    VerificationOutcome verify_ldevid(const Bytes& certificate_der) const;
    VerificationOutcome verify(const Bytes& certificate_der,
                              AccessPhase phase) const;

private:
    Policy policy_;
    SignatureCallback signature_callback_;
    std::vector<TrustAnchor> factory_anchors_;
    std::vector<TrustAnchor> local_anchors_;
    std::vector<RegisteredHardware> registered_hardware_;
};

} // namespace nac::identity
