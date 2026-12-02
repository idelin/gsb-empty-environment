// Strict X.509 certificate extension extraction for PKINIT strong mapping.
//
// Only the structures relevant to the KB5014754 / ESC9 / ESC10 checks are
// decoded: validity, ExtendedKeyUsage, SubjectAlternativeName (msUPN and
// id-pkinit-san otherNames) and the Microsoft NTDS_CA_SECURITY_EXT SID
// extension. The DER framing of the whole Certificate is validated strictly.
// Signature / chain verification is intentionally left to the embedding
// authentication gateway (this library is the identity-binding policy core).
#pragma once

#include "gsb/pkinit/der.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gsb::pkinit {

// Decoded id-pkinit-san (1.3.6.1.5.2.2) Kerberos principal.
struct PkinitPrincipal {
    int name_type = 1;                         // RFC 4120 name-type (1 = NT_PRINCIPAL).
    std::vector<std::string> components;       // name-string components (KerberosString).
    std::string realm;                         // Present for the KRB5PrincipalName wrapping.
    std::string canonical;                    // Lower-case comparison key.
};

// A SID recovered from szOID_NTDS_CA_SECURITY_EXT.
struct EmbeddedSid {
    std::string canonical;   // Canonical SDDL, e.g. S-1-5-21-...-500.
    std::string encoding;     // Diagnostic description of the wire shape.
};

struct CertificateInfo {
    // Distinguished names (best-effort RFC4514-ish rendering for diagnostics).
    std::string subject_dn;
    std::string issuer_dn;

    // Validity window (Unix epoch seconds, UTC).
    bool has_not_before = false;
    std::int64_t not_before_epoch = 0;
    bool has_not_after = false;
    std::int64_t not_after_epoch = 0;

    // ExtendedKeyUsage (2.5.29.37).
    bool has_eku_extension = false;
    std::vector<std::string> eku_oids;  // Dotted OIDs in encoded order.
    bool has_client_auth_eku = false;        // 1.3.6.1.5.5.7.3.2
    bool has_pkinit_client_auth_eku = false; // 1.3.6.1.5.2.3 or 1.3.6.1.5.2.3.4
    bool has_smartcard_logon_eku = false;     // 1.3.6.1.4.1.311.20.2.2
    bool has_code_signing_eku = false;      // 1.3.6.1.5.5.7.3.3
    bool has_email_protection_eku = false;   // 1.3.6.1.5.5.7.3.4

    // SubjectAlternativeName (2.5.29.17).
    bool has_san_extension = false;
    std::vector<std::string> san_dns_names;  // Collected but never used for strong mapping.
    std::vector<std::string> san_email_names;
    std::vector<std::string> ms_upns;        // Decoded msUPN otherName values.
    std::vector<PkinitPrincipal> pkinit_principals;

    // Microsoft strong mapping extension (1.3.6.1.4.1.311.25.2).
    bool has_strong_sid_extension = false;
    std::vector<EmbeddedSid> strong_sids;
};

// Parses a raw DER X.509 Certificate. Throws der::DerError (or std::exception)
// on any structural violation. All returned strings are owned copies.
CertificateInfo parseCertificate(der::ByteView der_bytes);

// Convenience overload for owned byte buffers.
CertificateInfo parseCertificate(const der::Bytes& der_bytes);

// Human-readable multi-line summary used by the inspection CLI and logs.
std::string formatCertificateSummary(const CertificateInfo& cert);

// Case-insensitive comparison helper for name identities.
bool equalsIgnoreCase(const std::string& a, const std::string& b);

// Lower-cases an ASCII string (identity comparison only; UPNs/Kerberos names
// are case-insensitive in AD/Kerberos).
std::string toLowerAscii(std::string value);

}  // namespace gsb::pkinit
