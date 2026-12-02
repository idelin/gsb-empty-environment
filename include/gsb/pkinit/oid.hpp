// Object Identifier handling for the X.509 / Microsoft ADCS OIDs used by
// the PKINIT strong-mapping checks.
#pragma once

#include "gsb/pkinit/der.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gsb::pkinit {

class Oid {
public:
    Oid() = default;

    static Oid fromDotted(const std::string& dotted);
    static Oid fromContent(der::ByteView content);  // DER OID content bytes.

    const std::vector<std::uint32_t>& arcs() const { return arcs_; }
    const std::string& dotted() const { return dotted_; }
    const der::Bytes& content() const { return content_; }

    bool operator==(const Oid& other) const { return arcs_ == other.arcs_; }
    bool operator!=(const Oid& other) const { return !(*this == other); }

    // True when this OID has all arcs of prefix followed by more arcs.
    bool hasPrefix(const Oid& prefix) const;

private:
    std::vector<std::uint32_t> arcs_;
    std::string dotted_;
    der::Bytes content_;
};

// X.509 / PKIX extension and key-purpose OIDs (RFC 5280, RFC 4556).
inline const Oid kOidExtKeyUsage = Oid::fromDotted("2.5.29.37");
inline const Oid kOidSubjectAltName = Oid::fromDotted("2.5.29.17");

// Microsoft User Principal Name inside SAN otherName (szOID_NT_PRINCIPAL_NAME).
inline const Oid kOidMsUpn = Oid::fromDotted("1.3.6.1.4.1.311.20.2.3");

// PKINIT SAN otherName (the deployed kerberosv5(2) arc used by Windows/AD).
inline const Oid kOidPkinitSan = Oid::fromDotted("1.3.6.1.5.2.2");

// KB5014754 strong certificate mapping extension and its request-side SID OID.
inline const Oid kOidNtdsCaSecurityExt = Oid::fromDotted("1.3.6.1.4.1.311.25.2");
inline const Oid kOidNtdsObjectSid = Oid::fromDotted("1.3.6.1.4.1.311.25.2.1");

// Key purposes.
inline const Oid kOidClientAuth = Oid::fromDotted("1.3.6.1.5.5.7.3.2");
// The task/RFC-draft short form of id-pkinit-kp-clientAuth on the kerberosv5 arc.
inline const Oid kOidPkinitClientAuthShort = Oid::fromDotted("1.3.6.1.5.2.3");
// Actual Microsoft value per [MS-PKCA] 3.1.5.1: id-pkinit-KPClientAuth.
inline const Oid kOidPkinitClientAuthMs = Oid::fromDotted("1.3.6.1.5.2.3.4");
inline const Oid kOidPkinitKdcAuthMs = Oid::fromDotted("1.3.6.1.5.2.3.5");
inline const Oid kOidSmartCardLogon = Oid::fromDotted("1.3.6.1.4.1.311.20.2.2");
inline const Oid kOidCodeSigning = Oid::fromDotted("1.3.6.1.5.5.7.3.3");
inline const Oid kOidEmailProtection = Oid::fromDotted("1.3.6.1.5.5.7.3.4");

// Algorithm / name OIDs used by the fixture builder and diagnostics.
inline const Oid kOidSha256WithRsaEncryption = Oid::fromDotted("1.2.840.113549.1.1.11");
inline const Oid kOidRsaEncryption = Oid::fromDotted("1.2.840.113549.1.1.1");
inline const Oid kOidCommonName = Oid::fromDotted("2.5.4.3");
inline const Oid kOidCountry = Oid::fromDotted("2.5.4.6");
inline const Oid kOidOrganization = Oid::fromDotted("2.5.4.10");
inline const Oid kOidOrganizationalUnit = Oid::fromDotted("2.5.4.11");
inline const Oid kOidDomainComponent = Oid::fromDotted("0.9.2342.19200300.100.1.25");

// Returns a short human-readable name for well-known OIDs (diagnostics only).
std::string oidDisplayName(const std::string& dotted);

}  // namespace gsb::pkinit
