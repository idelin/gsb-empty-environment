// PKINIT strong-mapping verification policy (KB5014754 Full Enforcement
// posture, defensive against ADCS ESC9 / ESC10 / weak-UPN confusion).
//
// The gateway supplies the directory account binding metadata (the immutable
// objectSid read from AD, the mutable UPN/sAMAccountName and whenCreated).
// This module decides allow/deny with a stable machine-readable reason code.
#pragma once

#include "gsb/pkinit/certificate.hpp"

#include <cstdint>
#include <string>

namespace gsb::pkinit {

// Directory account metadata as resolved by the authentication gateway from
// the authoritative directory (LDAP) at login time.
struct DirectoryAccount {
    std::string account_label;     // Optional log label (e.g. "CORP\\administrator").
    std::string object_sid;        // REQUIRED canonical SDDL: S-1-5-21-...-500.
    std::string upn;               // Optional current userPrincipalName (mutable).
    std::string sam_account_name;  // Optional sAMAccountName (mutable).

    bool has_created_time = false;
    std::int64_t created_epoch = 0;  // AD whenCreated as Unix epoch seconds.
};

enum class EkuMode {
    // Default, matches the strict wording of the requirement: the certificate
    // must carry BOTH Client Authentication (1.3.6.1.5.5.7.3.2) and the
    // PKINIT client-auth key purpose (1.3.6.1.5.2.3 / 1.3.6.1.5.2.3.4).
    RequireBoth,
    // Interoperable mode for deployments whose smart-card templates only
    // emit ClientAuth + SmartCardLogon: any recognized login key purpose.
    RequireAnyLoginPurpose,
};

struct PolicyOptions {
    EkuMode eku_mode = EkuMode::RequireBoth;

    // KB5014754 Full Enforcement: refuse certificates without the
    // szOID_NTDS_CA_SECURITY_EXT strong SID extension (blocks ESC9 /
    // CT_FLAG_NO_SECURITY_EXTENSION and ESC16 CA-level disabling).
    bool require_strong_sid_extension = true;

    // Exact canonical equality between the extension SID and the directory
    // account's immutable objectSid (blocks ESC10 UPN-match/SID-mismatch).
    bool require_exact_sid_match = true;

    // Reject conflicting multi-valued msUPN / id-pkinit-san identities and
    // cross-check msUPN against the PKINIT principal.
    bool check_subject_consistency = true;

    // When DirectoryAccount.upn is set and the certificate carries exactly
    // one msUPN, require them to match (case-insensitive). The SID remains
    // the authoritative anchor.
    bool check_account_upn_binding = true;

    // Reject certificates whose notBefore precedes account whenCreated
    // (blocks reuse of certificates inherited by recreated/renamed accounts).
    bool check_issue_time_after_creation = true;

    // Validate the validity window against this clock (0 disables the
    // window check; the gateway normally passes std::time(nullptr)).
    bool check_validity_window = false;
    std::int64_t now_epoch = 0;
    std::int64_t time_tolerance_seconds = 300;  // Clock skew allowance.
};

enum class VerifyCode {
    Ok = 0,
    CertificateParseError,

    // EKU gate.
    EkuExtensionMissing,
    MissingClientAuthEku,
    MissingPkinitClientAuthEku,
    NoLoginEku,

    // Strong SID mapping gate (ESC9 / ESC10).
    StrongSidExtensionMissing,
    StrongSidExtensionMalformed,
    MultipleStrongSidsConflict,
    AccountSidInvalid,
    SidMismatch,

    // Subject consistency gate.
    MultipleUpnConflict,
    MultiplePkinitPrincipalConflict,
    UpnPkinitMismatch,
    UpnAccountMismatch,
    EmptyUpn,

    // Time gate.
    CertIssuedBeforeAccountCreated,
    CertNotYetValid,
    CertExpired,
};

struct VerifyResult {
    bool allowed = false;
    VerifyCode code = VerifyCode::CertificateParseError;
    std::string code_name;   // Stable string, e.g. "SidMismatch".
    std::string detail;       // Human-readable diagnostic (safe to log).

    explicit operator bool() const { return allowed; }
};

// Verifies an already-parsed certificate against the account metadata.
VerifyResult verifyPkinitCertificate(const CertificateInfo& cert,
                                     const DirectoryAccount& account,
                                     const PolicyOptions& options = {});

// Parses raw DER and verifies in one call. Parse failures map to
// VerifyCode::CertificateParseError instead of throwing.
VerifyResult verifyDerCertificate(der::ByteView derBytes,
                                  const DirectoryAccount& account,
                                  const PolicyOptions& options = {});

const char* verifyCodeName(VerifyCode code);

}  // namespace gsb::pkinit
