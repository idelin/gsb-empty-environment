// Builds structurally valid DER X.509 certificates (with dummy signatures)
// for unit tests and sample generation. No external crypto is required: the
// library under test only parses extensions and validity, never signatures.
#pragma once

#include "gsb/pkinit/der.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gsb::pkinit::testutil {

struct PkinitSpec {
    int name_type = 1;
    std::vector<std::string> components;  // Kerberos name-string components.
    std::string realm;                    // Empty => bare RFC 4120 PrincipalName.
    bool explicit_realm_tagging = false;  // Exercise EXPLICIT-tagged KRB5 shape.
};

struct CertSpec {
    std::string subject_cn = "administrator";
    std::vector<std::string> domain_components = {"corp", "example"};
    std::string issuer_cn = "GSB Test Enterprise CA";

    std::int64_t not_before_epoch = 1704067200;  // 2024-01-01T00:00:00Z
    std::int64_t not_after_epoch = 1893456000;   // 2030-01-01T00:00:00Z

    bool include_eku = true;
    std::vector<std::string> eku_oids;

    bool include_san = true;
    std::vector<std::string> dns_names;
    std::vector<std::string> ms_upns;
    std::vector<PkinitSpec> pkinit_sans;

    bool include_strong_sid = true;
    std::vector<std::string> strong_sids;  // Canonical SDDL strings.

    enum class SidForm {
        SequenceOctetBinary,        // Real Microsoft CA layout: 30 { 04 <SID binary> }
        RawOctetBinary,             // Extension value is 04 <SID binary>
        SequenceOctetStringSddl,     // 30 { 04 "S-1-..." }
        OtherNameObjectSidString,    // OtherName with OID .25.2.1 and SDDL string
        OtherNameObjectSidBinary,    // OtherName with OID .25.2.1 and binary SID
    };
    SidForm sid_form = SidForm::SequenceOctetBinary;

    // Extra raw extensions appended verbatim. value_der is the DER extension
    // value (the content of the Extension.extnValue OCTET STRING).
    struct RawExtension {
        std::string oid_dotted;
        der::Bytes value_der;
        bool critical = false;
    };
    std::vector<RawExtension> raw_extensions;
};

// Full Certificate DER.
der::Bytes buildCertificateDer(const CertSpec& spec);

// Individual extension *values* (the DER carried inside extnValue OCTET
// STRING), exposed for low-level parser tests.
der::Bytes buildEkuValue(const std::vector<std::string>& oidDotted);
der::Bytes buildSanValue(const CertSpec& spec);
der::Bytes buildNtdsSidValue(const std::string& sidSddl, CertSpec::SidForm form);

// GeneralName A0 TLV builders.
der::Bytes buildMsUpnGeneralName(const std::string& upn);
der::Bytes buildPkinitGeneralName(const PkinitSpec& spec);

// Encodes an epoch second as an X.509 UTCTime string (YYMMDDHHMMSSZ).
std::string epochToUtcTime(std::int64_t epoch);

}  // namespace gsb::pkinit::testutil
