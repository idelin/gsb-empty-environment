#pragma once

#include "matter_case/crypto.hpp"
#include "matter_case/tlv.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace matter_case::cert {

// Task profile for the TLV-encoded RCAC/ICAC/NOC certificate outline. The Matter
// field tags 17/21/22 are fixed by the task; the surrounding TBS tags are the
// canonical outline used by this library's certificate factory.
constexpr uint8_t kTagSerialNumber = 1;
constexpr uint8_t kTagSignatureAlgorithm = 2;
constexpr uint8_t kTagIssuer = 3;
constexpr uint8_t kTagValidity = 4;
constexpr uint8_t kTagSubject = 5;
constexpr uint8_t kTagSubjectPublicKey = 6;
constexpr uint8_t kTagSignature = 7;
constexpr uint8_t kTagBasicConstraints = 8;
constexpr uint8_t kTagKeyUsage = 9;
constexpr uint8_t kTagMatterNodeId = 17;
constexpr uint8_t kTagMatterFabricId = 21;
constexpr uint8_t kTagMatterCaseAuthTag = 22;

constexpr uint8_t kSigAlgoEcdsaSha256 = 1;

// KeyUsage bit mask as represented by this TLV certificate profile.
constexpr uint16_t kKeyUsageDigitalSignature = 1u << 0;
constexpr uint16_t kKeyUsageKeyCertSign = 1u << 5;
constexpr uint16_t kKeyUsageCrlSign = 1u << 6;

constexpr uint32_t kMatterEpochToUnixEpochOffset = 946684800u;  // 2000-01-01 UTC
constexpr uint64_t kUndefinedNodeId = 0;
constexpr uint64_t kReservedNodeIdUpperBound = 0xFFFFFFFFFFFFFFFDULL;

enum class CertificateRole {
    RootAuthority,
    IntermediateAuthority,
    NodeOperational,
};

struct CertificateInfo {
    Bytes raw;
    tlv::Element root;

    uint8_t signature_algorithm = 0;
    uint32_t not_before_matter_epoch = 0;
    uint32_t not_after_matter_epoch = 0;
    Bytes public_key;
    Bytes signature;

    uint64_t fabric_id = 0;
    uint64_t node_id = 0;
    std::vector<uint32_t> case_auth_tags;

    bool basic_constraints_present = false;
    bool is_ca = false;
    uint32_t path_len = 0;

    bool key_usage_present = false;
    uint16_t key_usage = 0;
};

struct ValidationOptions {
    // Seconds since 2000-01-01 UTC. Use matterEpochFromUnix() for wall clock.
    uint32_t now_matter_epoch = 1200000000u;
    uint32_t required_case_cat = 0;
    bool enforce_validity = true;
    bool enforce_key_usage = true;
    bool enforce_cat = true;
};

struct CertificateChain {
    Bytes root_certificate;
    Bytes intermediate_certificate;  // Empty for a direct RCAC -> NOC chain.
    Bytes node_certificate;
};

struct CertificateFields {
    uint8_t signature_algorithm = kSigAlgoEcdsaSha256;
    uint32_t not_before_matter_epoch = 0;
    uint32_t not_after_matter_epoch = 2000000000u;
    uint64_t fabric_id = 1;
    uint64_t node_id = 0;
    std::vector<uint32_t> case_auth_tags;

    bool basic_constraints_present = true;
    bool is_ca = false;
    uint32_t path_len = 0;

    bool key_usage_present = true;
    uint16_t key_usage = kKeyUsageDigitalSignature;

    Bytes public_key;
    Bytes serial_number = bytesFromString("MATTER-CERT-SERIAL");
};

uint32_t matterEpochFromUnix(uint64_t unix_seconds);
bool isValidOperationalNodeId(uint64_t node_id);
bool catSatisfiesMinimum(uint32_t required_minimum, const std::vector<uint32_t>& actual);

Result<CertificateInfo> parseCertificate(ByteView certificate_tlv);

Status validateCertificateForRole(const CertificateInfo& certificate, CertificateRole role,
                                 const ValidationOptions& options);

Status verifyCertificateSignature(const CertificateInfo& certificate,
                                  ByteView issuer_public_key,
                                  const CryptoCallbacks& crypto);

Status verifyCertificateChain(const CertificateChain& chain,
                              const CryptoCallbacks& crypto,
                              const ValidationOptions& options,
                              CertificateInfo* node_out = nullptr);

// Encodes the TBS outline (all fields except signature tag 7). The returned
// bytes are also the exact signed data after signature-field stripping.
Result<Bytes> encodeCertificateTbs(const CertificateFields& fields);

// Encodes and signs a complete certificate. signing_private_key is the
// issuer's P-256 private key for RCAC/ICAC signing, or the NOC key when a
// self-signed test certificate is requested.
Result<Bytes> buildSignedCertificate(const CertificateFields& fields,
                                      const CryptoCallbacks& crypto,
                                      ByteView signing_private_key);

}  // namespace matter_case::cert
