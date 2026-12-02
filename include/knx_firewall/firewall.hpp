// High-level offline inspection facade: runs the whole verification chain
// for one captured KNXnet/IP Secure Wrapper buffer:
//
//   structural decode (6-byte KNXnet/IP header + 0x0950 wrapper fields)
//     -> ISO 22510 Nonce/AAD assembly
//     -> injected AES-128-CCM verify/decrypt callback
//     -> per-(SessionID, SerialNumber) replay window
//     -> inner cEMI TLV/field decode
//     -> injected group-key + ACL authorization

#pragma once

#include "knx_firewall/cemi.hpp"
#include "knx_firewall/policy.hpp"
#include "knx_firewall/secure_wrapper.hpp"

namespace knxfw {

struct InspectionReport {
    ErrorCode error = ErrorCode::Ok;
    std::string errorDetail;

    // Populated when the wrapper stage succeeded.
    ParsedSecureWrapper wrapper;
    ByteVector plaintext;  // decrypted cEMI bytes

    // Populated when cEMI decoding succeeded.
    CemiFrame cemi;

    // Populated when a SecurityPolicy was attached and the cEMI decoded.
    bool policyEvaluated = false;
    PolicyDecision decision;

    bool ok() const { return error == ErrorCode::Ok; }
};

class KnxFirewall {
public:
    // No ACL policy: inspect() validates wrapper, crypto, replay and cEMI
    // structure only.
    KnxFirewall(CcmVerifyDecryptCallback ccmCallback,
                std::size_t replayToleranceWindow = kDefaultReplayToleranceWindow);

    // Full policy-enforcing firewall.
    KnxFirewall(CcmVerifyDecryptCallback ccmCallback,
                SecurityPolicy policy,
                std::size_t replayToleranceWindow = kDefaultReplayToleranceWindow);

    void attachPolicy(SecurityPolicy policy);
    SecurityPolicy& policy();
    const SecurityPolicy& policy() const;
    bool hasPolicy() const;

    ReplayGuard& replayGuard();
    const ReplayGuard& replayGuard() const;

    // Wrapper stage only: parse + CCM + replay. On success outPlaintext is
    // the decrypted inner cEMI frame.
    ErrorCode unwrap(ByteView frame, ParsedSecureWrapper& outWrapper,
                     ByteVector& outPlaintext);

    // Full pipeline including cEMI decode and (optionally) ACL authorization.
    InspectionReport inspect(ByteView frame);

private:
    CcmVerifyDecryptCallback ccmCallback_;
    ReplayGuard replayGuard_;
    SecurityPolicy policy_;
    bool policyAttached_ = false;
};

}  // namespace knxfw
