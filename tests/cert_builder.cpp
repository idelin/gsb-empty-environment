#include "cert_builder.hpp"

#include "gsb/pkinit/oid.hpp"
#include "gsb/pkinit/sid.hpp"

#include <ctime>

namespace gsb::pkinit::testutil {

using gsb::pkinit::Oid;
using gsb::pkinit::parseSidString;
using gsb::pkinit::sidStringToBinary;
using gsb::pkinit::der::Bytes;
using gsb::pkinit::der::ByteView;
using gsb::pkinit::der::encodeBitString;
using gsb::pkinit::der::encodeGeneralString;
using gsb::pkinit::der::encodeIa5String;
using gsb::pkinit::der::encodeInteger;
using gsb::pkinit::der::encodeNull;
using gsb::pkinit::der::encodeOctetString;
using gsb::pkinit::der::encodeSequence;
using gsb::pkinit::der::encodeSet;
using gsb::pkinit::der::encodeTlv;
using gsb::pkinit::der::encodeUtf8String;

namespace {

Bytes oidTlv(const Oid& oid) {
    return encodeTlv(0x06U, oid.content());
}

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes result;
    std::size_t total = 0;
    for (const Bytes& part : parts) total += part.size();
    result.reserve(total);
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

Bytes textBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

// Name ::= SEQUENCE OF RDN; each RDN is a SET of one AttributeTypeAndValue.
Bytes buildName(const std::vector<std::pair<std::string, std::string>>& attributes) {
    std::vector<Bytes> rdns;
    rdns.reserve(attributes.size());
    for (const auto& [oidDotted, value] : attributes) {
        Oid oid = Oid::fromDotted(oidDotted);
        Bytes atv = encodeSequence({oidTlv(oid), encodeUtf8String(value)});
        rdns.push_back(encodeSet({atv}));
    }
    return encodeSequence(rdns);
}

Bytes buildDummySubjectPublicKeyInfo() {
    Bytes algorithm = encodeSequence({oidTlv(gsb::pkinit::kOidRsaEncryption), encodeNull()});
    // A fixed dummy RSA public key (modulus + exponent); never used for crypto.
    Bytes modulus(128, 0x42);
    modulus[0] = 0x80;  // Keep the INTEGER positive with minimal DER.
    Bytes rsaPublicKey = encodeSequence({encodeTlv(0x02U, modulus), encodeInteger(65537U)});
    Bytes subjectPublicKey = encodeBitString(rsaPublicKey, 0);
    return encodeSequence({algorithm, subjectPublicKey});
}

Bytes buildSignatureAlgorithm() {
    return encodeSequence({oidTlv(gsb::pkinit::kOidSha256WithRsaEncryption), encodeNull()});
}

}  // namespace

std::string epochToUtcTime(std::int64_t epoch) {
    std::time_t value = static_cast<std::time_t>(epoch);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &value);
#else
    gmtime_r(&value, &utc);
#endif
    char buffer[16];
    if (std::strftime(buffer, sizeof(buffer), "%y%m%d%H%M%SZ", &utc) == 0) {
        throw std::runtime_error("failed to format UTCTime");
    }
    return std::string(buffer);
}

Bytes buildEkuValue(const std::vector<std::string>& oidDotted) {
    std::vector<Bytes> oids;
    oids.reserve(oidDotted.size());
    for (const std::string& dotted : oidDotted) {
        oids.push_back(oidTlv(Oid::fromDotted(dotted)));
    }
    return encodeSequence(oids);
}

Bytes buildMsUpnGeneralName(const std::string& upn) {
    Bytes upnValue = encodeUtf8String(upn);  // UPN ::= UTF8String
    Bytes explicitValue = encodeTlv(0xA0U, upnValue);  // OtherName.value [0] EXPLICIT
    Bytes otherNameFields = concat({oidTlv(gsb::pkinit::kOidMsUpn), explicitValue});
    return encodeTlv(0xA0U, otherNameFields);  // GeneralName.otherName [0] IMPLICIT
}

Bytes buildPkinitGeneralName(const PkinitSpec& spec) {
    Bytes nameType = encodeTlv(0x80U, Bytes{static_cast<std::uint8_t>(spec.name_type)});

    Bytes nameStringContent;
    for (const std::string& component : spec.components) {
        Bytes leaf = encodeGeneralString(component);  // KerberosString ::= GeneralString
        nameStringContent.insert(nameStringContent.end(), leaf.begin(), leaf.end());
    }
    Bytes nameString = encodeTlv(0xA1U, nameStringContent);  // [1] IMPLICIT SEQUENCE OF

    Bytes principalValue;
    if (spec.realm.empty()) {
        // Shape A: bare RFC 4120 PrincipalName SEQUENCE.
        principalValue = encodeSequence({nameType, nameString});
    } else if (spec.explicit_realm_tagging) {
        // Shape C: EXPLICIT [0] realm GeneralString + EXPLICIT [1] PrincipalName.
        Bytes realmExplicit = encodeTlv(0xA0U, encodeGeneralString(spec.realm));
        Bytes principalNameSequence = encodeSequence({nameType, nameString});
        Bytes principalExplicit = encodeTlv(0xA1U, principalNameSequence);
        principalValue = encodeSequence({realmExplicit, principalExplicit});
    } else {
        // Shape B: KRB5PrincipalName with IMPLICIT [0] realm and [1] PrincipalName.
        Bytes realmField = encodeTlv(0x80U, textBytes(spec.realm));
        Bytes principalNameTagged = encodeTlv(0xA1U, concat({nameType, nameString}));
        principalValue = encodeSequence({realmField, principalNameTagged});
    }

    Bytes explicitValue = encodeTlv(0xA0U, principalValue);  // OtherName value wrapper
    Bytes otherNameFields = concat({oidTlv(gsb::pkinit::kOidPkinitSan), explicitValue});
    return encodeTlv(0xA0U, otherNameFields);
}

Bytes buildNtdsSidValue(const std::string& sidSddl, CertSpec::SidForm form) {
    std::optional<Bytes> binarySid = sidStringToBinary(sidSddl);
    if (!binarySid.has_value()) {
        throw std::invalid_argument("invalid SID string for fixture: " + sidSddl);
    }
    const Bytes& binary = *binarySid;
    const Bytes sddlBytes = textBytes(sidSddl);

    switch (form) {
        case CertSpec::SidForm::SequenceOctetBinary:
            // Real Microsoft CA layout: SEQUENCE { OCTET STRING(Windows SID binary) }.
            return encodeSequence({encodeOctetString(binary)});
        case CertSpec::SidForm::RawOctetBinary:
            return encodeOctetString(binary);
        case CertSpec::SidForm::SequenceOctetStringSddl:
            return encodeSequence({encodeOctetString(sddlBytes)});
        case CertSpec::SidForm::OtherNameObjectSidString: {
            Bytes leaf = encodeOctetString(sddlBytes);
            Bytes explicitValue = encodeTlv(0xA0U, leaf);
            Bytes otherNameFields =
                concat({oidTlv(gsb::pkinit::kOidNtdsObjectSid), explicitValue});
            Bytes otherNameTagged = encodeTlv(0xA0U, otherNameFields);
            return encodeSequence({otherNameTagged});
        }
        case CertSpec::SidForm::OtherNameObjectSidBinary: {
            Bytes leaf = encodeOctetString(binary);
            Bytes explicitValue = encodeTlv(0xA0U, leaf);
            Bytes otherNameFields =
                concat({oidTlv(gsb::pkinit::kOidNtdsObjectSid), explicitValue});
            Bytes otherNameTagged = encodeTlv(0xA0U, otherNameFields);
            return encodeSequence({otherNameTagged});
        }
    }
    throw std::invalid_argument("unknown SidForm");
}

Bytes buildSanValue(const CertSpec& spec) {
    std::vector<Bytes> generalNames;
    for (const std::string& dns : spec.dns_names) {
        // dNSName [2] IMPLICIT IA5String: context tag 0x82 with raw bytes.
        generalNames.push_back(encodeTlv(0x82U, Bytes(dns.begin(), dns.end())));
    }
    for (const std::string& upn : spec.ms_upns) {
        generalNames.push_back(buildMsUpnGeneralName(upn));
    }
    for (const PkinitSpec& pkinit : spec.pkinit_sans) {
        generalNames.push_back(buildPkinitGeneralName(pkinit));
    }
    return encodeSequence(generalNames);
}

Bytes buildCertificateDer(const CertSpec& spec) {
    std::vector<Bytes> extensions;

    if (spec.include_eku && !spec.eku_oids.empty()) {
        Bytes ekuValue = buildEkuValue(spec.eku_oids);
        Bytes extension = encodeSequence({
            oidTlv(gsb::pkinit::kOidExtKeyUsage),
            encodeOctetString(ekuValue),
        });
        extensions.push_back(extension);
    }

    const bool hasSanContent = !spec.dns_names.empty() || !spec.ms_upns.empty() ||
                               !spec.pkinit_sans.empty();
    if (spec.include_san && hasSanContent) {
        Bytes sanValue = buildSanValue(spec);
        Bytes extension = encodeSequence({
            oidTlv(gsb::pkinit::kOidSubjectAltName),
            encodeOctetString(sanValue),
        });
        extensions.push_back(extension);
    }

    if (spec.include_strong_sid && !spec.strong_sids.empty()) {
        // One extension per distinct SID is not what Windows does; fixtures
        // normally carry a single SID. Multiple SID tests craft raw bytes.
        Bytes sidValue = buildNtdsSidValue(spec.strong_sids.front(), spec.sid_form);
        Bytes extension = encodeSequence({
            oidTlv(gsb::pkinit::kOidNtdsCaSecurityExt),
            encodeOctetString(sidValue),
        });
        extensions.push_back(extension);
    }

    for (const CertSpec::RawExtension& raw : spec.raw_extensions) {
        std::vector<Bytes> fields;
        fields.push_back(oidTlv(Oid::fromDotted(raw.oid_dotted)));
        if (raw.critical) {
            fields.push_back(encodeTlv(0x01U, Bytes{0xFFU}));
        }
        fields.push_back(encodeOctetString(raw.value_der));
        extensions.push_back(encodeSequence(fields));
    }

    Bytes extensionsField = encodeTlv(0xA3U, encodeSequence(extensions));

    std::vector<std::pair<std::string, std::string>> subjectAttributes;
    subjectAttributes.emplace_back("2.5.4.3", spec.subject_cn);
    for (const std::string& dc : spec.domain_components) {
        subjectAttributes.emplace_back("0.9.2342.19200300.100.1.25", dc);
    }
    Bytes subjectName = buildName(subjectAttributes);

    std::vector<std::pair<std::string, std::string>> issuerAttributes = {
        {"2.5.4.3", spec.issuer_cn},
        {"2.5.4.10", std::string("GSB PKI Test")},
        {"2.5.4.6", std::string("US")},
    };
    Bytes issuerName = buildName(issuerAttributes);

    Bytes validity = encodeSequence({
        gsb::pkinit::der::encodeUtcTime(epochToUtcTime(spec.not_before_epoch)),
        gsb::pkinit::der::encodeUtcTime(epochToUtcTime(spec.not_after_epoch)),
    });

    Bytes version = encodeTlv(0xA0U, encodeInteger(2U));  // v3
    Bytes serial = encodeInteger(0x123456789ABCDEF0ULL);
    Bytes signatureAlgorithm = buildSignatureAlgorithm();
    Bytes spki = buildDummySubjectPublicKeyInfo();

    Bytes tbs = encodeSequence({version, serial, signatureAlgorithm, issuerName,
                                validity, subjectName, spki, extensionsField});

    Bytes dummySignature(64, 0xAA);
    Bytes signatureValue = encodeBitString(dummySignature, 0);
    return encodeSequence({tbs, signatureAlgorithm, signatureValue});
}

}  // namespace gsb::pkinit::testutil
