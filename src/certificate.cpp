#include "gsb/pkinit/certificate.hpp"

#include "gsb/pkinit/oid.hpp"
#include "gsb/pkinit/sid.hpp"

#include <ctime>
#include <sstream>
#include <utility>

namespace gsb::pkinit {

std::string toLowerAscii(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
    }
    return value;
}

bool equalsIgnoreCase(const std::string& a, const std::string& b) {
    return toLowerAscii(a) == toLowerAscii(b);
}

namespace {

std::string bytesToText(der::ByteView content) {
    return std::string(reinterpret_cast<const char*>(content.data()), content.size());
}

std::string dnAttributeShortName(const std::string& dotted) {
    if (dotted == kOidCommonName.dotted()) return "CN";
    if (dotted == kOidCountry.dotted()) return "C";
    if (dotted == kOidOrganization.dotted()) return "O";
    if (dotted == kOidOrganizationalUnit.dotted()) return "OU";
    if (dotted == kOidDomainComponent.dotted()) return "DC";
    return dotted;
}

std::string decodeName(der::ByteView nameContent) {
    der::Reader rdnReader(nameContent);
    std::vector<std::string> parts;
    while (!rdnReader.eof()) {
        der::Tlv rdn = rdnReader.expectTlv(0x31U);  // RelativeDistinguishedName SET
        der::Reader atvReader(rdn.content);
        while (!atvReader.eof()) {
            der::Tlv atv = atvReader.expectTlv(0x30U);  // AttributeTypeAndValue SEQUENCE
            der::Reader field(atv.content);
            der::Tlv oidTlv = field.expectTlv(0x06U);
            Oid attributeOid = Oid::fromContent(oidTlv.content);
            der::Tlv valueTlv = field.readTlv();
            field.requireExhausted("AttributeTypeAndValue");
            std::string value;
            if (der::isStringTag(valueTlv.tag.raw)) {
                value = der::decodeTextString(valueTlv.content, valueTlv.tag.raw);
            } else if (valueTlv.tag.matches(0x14U)) {  // T61String
                value = bytesToText(valueTlv.content);
            } else {
                value = "<non-string DN value>";
            }
            parts.push_back(dnAttributeShortName(attributeOid.dotted()) + "=" + value);
        }
        atvReader.requireExhausted("RDN");
    }
    std::ostringstream out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i != 0) out << ',';
        out << parts[i];
    }
    return out.str();
}

void parseAlgorithmIdentifier(der::Reader& reader) {
    der::Tlv algorithm = reader.expectTlv(0x30U);
    der::Reader algReader(algorithm.content);
    der::Tlv oidTlv = algReader.expectTlv(0x06U);
    (void)Oid::fromContent(oidTlv.content);
    while (!algReader.eof()) {
        algReader.readTlv();  // parameters (often NULL)
    }
}

void parseValidity(der::ByteView validityContent, CertificateInfo& info) {
    der::Reader reader(validityContent);
    der::Tlv notBefore = reader.readTlv();
    if (notBefore.tag.raw != 0x17U && notBefore.tag.raw != 0x18U) {
        throw der::DerError("Validity.notBefore must be UTCTime or GeneralizedTime");
    }
    info.has_not_before = true;
    info.not_before_epoch = der::parseX509Time(notBefore.content, notBefore.tag.raw);
    der::Tlv notAfter = reader.readTlv();
    if (notAfter.tag.raw != 0x17U && notAfter.tag.raw != 0x18U) {
        throw der::DerError("Validity.notAfter must be UTCTime or GeneralizedTime");
    }
    info.has_not_after = true;
    info.not_after_epoch = der::parseX509Time(notAfter.content, notAfter.tag.raw);
    reader.requireExhausted("Validity");
}

void parseSubjectPublicKeyInfo(der::ByteView spkiContent) {
    der::Reader reader(spkiContent);
    parseAlgorithmIdentifier(reader);
    reader.expectTlv(0x03U);  // subjectPublicKey BIT STRING
    reader.requireExhausted("SubjectPublicKeyInfo");
}

void parseEkuExtension(der::ByteView valueContent, CertificateInfo& info) {
    info.has_eku_extension = true;
    der::Reader reader(valueContent);
    der::Tlv sequence = reader.expectTlv(0x30U);  // ExtKeyUsage SEQUENCE OF OID
    reader.requireExhausted("ExtKeyUsage");
    der::Reader oidReader(sequence.content);
    while (!oidReader.eof()) {
        der::Tlv oidTlv = oidReader.expectTlv(0x06U);
        Oid oid = Oid::fromContent(oidTlv.content);
        info.eku_oids.push_back(oid.dotted());
        if (oid == kOidClientAuth) info.has_client_auth_eku = true;
        if (oid == kOidPkinitClientAuthShort || oid == kOidPkinitClientAuthMs) {
            info.has_pkinit_client_auth_eku = true;
        }
        if (oid == kOidSmartCardLogon) info.has_smartcard_logon_eku = true;
        if (oid == kOidCodeSigning) info.has_code_signing_eku = true;
        if (oid == kOidEmailProtection) info.has_email_protection_eku = true;
    }
    oidReader.requireExhausted("ExtKeyUsage OIDs");
}

bool tryDecodeSmallInteger(der::ByteView content, std::int64_t& value) {
    if (content.empty() || content.size() > 4) {
        return false;
    }
    try {
        value = der::Reader::decodeInteger(content);
        return true;
    } catch (const der::DerError&) {
        return false;
    }
}

void collectKerberosStrings(der::ByteView nameStringContent,
                            std::vector<std::string>& components) {
    der::Reader reader(nameStringContent);
    while (!reader.eof()) {
        der::Tlv leaf = reader.readTlv();
        if (der::isStringTag(leaf.tag.raw)) {
            components.push_back(der::decodeTextString(leaf.content, leaf.tag.raw));
        } else {
            throw der::DerError("name-string expected KerberosString leaves");
        }
    }
}

PkinitPrincipal parsePrincipalNameBody(der::ByteView bodyContent) {
    // RFC 4120 PrincipalName ::= SEQUENCE {
    //   name-type   [0] IMPLICIT INTEGER,
    //   name-string [1] IMPLICIT SEQUENCE OF KerberosString }
    PkinitPrincipal principal;
    der::Reader reader(bodyContent);
    der::Tlv nameType = reader.expectTlv(0x80U);
    principal.name_type = static_cast<int>(der::Reader::decodeInteger(nameType.content));
    der::Tlv nameString = reader.expectTlv(0xA1U);
    collectKerberosStrings(nameString.content, principal.components);
    reader.requireExhausted("PrincipalName");
    return principal;
}

// Parses the content of a PrincipalName-typed [1] field, which may be either
// IMPLICIT-tagged (content = name-type [0] + name-string [1]) or EXPLICITly
// wrapped (content = the full PrincipalName SEQUENCE TLV).
PkinitPrincipal parsePrincipalTaggedField(der::ByteView taggedContent) {
    der::Reader peek(taggedContent);
    der::Tlv first = peek.readTlv();
    if (first.tag.matches(0x30U)) {
        return parsePrincipalNameBody(first.content);
    }
    if (first.tag.matches(0x80U)) {
        return parsePrincipalNameBody(taggedContent);
    }
    throw der::DerError("unexpected pkinit principal [1] field content");
}

PkinitPrincipal parsePkinitPrincipalValue(der::ByteView valueDer) {
    // The OtherName value for id-pkinit-san is a DER KRB5PrincipalName or a
    // bare RFC 4120 PrincipalName. Multiple tagging conventions observed in
    // the wild are accepted:
    //   A) SEQUENCE { [0] IMPLICIT INTEGER name-type, [1] IMPLICIT ... strings }
    //   B) SEQUENCE { [0] IMPLICIT GeneralString realm, [1] IMPLICIT PrincipalName }
    //   C) explicit-tagged variants wrapping the same fields.
    der::Reader outer(valueDer);
    der::Tlv root = outer.readTlv();
    outer.requireExhausted("id-pkinit-san value");

    PkinitPrincipal principal;
    if (root.tag.matches(0x30U)) {
        der::Reader body(root.content);
        der::Tlv first = body.readTlv();
        std::int64_t integerValue = 0;
        if (first.tag.matches(0x80U) && tryDecodeSmallInteger(first.content, integerValue)) {
            // Shape A: bare PrincipalName.
            principal.name_type = static_cast<int>(integerValue);
            der::Tlv nameString = body.expectTlv(0xA1U);
            collectKerberosStrings(nameString.content, principal.components);
            body.requireExhausted("PrincipalName");
        } else if (first.tag.matches(0x80U)) {
            // Shape B: leading [0] is the realm GeneralString.
            const std::string realmText = bytesToText(first.content);
            der::Tlv principalField = body.readTlv();
            if (principalField.tag.matches(0xA1U)) {
                principal = parsePrincipalTaggedField(principalField.content);
            } else if (principalField.tag.matches(0x30U)) {
                principal = parsePrincipalNameBody(principalField.content);
            } else {
                throw der::DerError("unexpected pkinit principal field tag");
            }
            principal.realm = realmText;
            body.requireExhausted("KRB5PrincipalName");
        } else if (first.tag.matches(0xA0U)) {
            // Explicit [0] wrapping the realm string.
            der::Reader realmReader(first.content);
            der::Tlv realmLeaf = realmReader.readTlv();
            realmReader.requireExhausted("realm");
            const std::string realmText =
                der::decodeTextString(realmLeaf.content, realmLeaf.tag.raw);
            der::Tlv principalField = body.readTlv();
            if (principalField.tag.matches(0xA1U)) {
                principal = parsePrincipalTaggedField(principalField.content);
            } else if (principalField.tag.matches(0x30U)) {
                principal = parsePrincipalNameBody(principalField.content);
            } else {
                throw der::DerError("unexpected explicit pkinit principal tag");
            }
            principal.realm = realmText;
            body.requireExhausted("explicit KRB5PrincipalName");
        } else {
            throw der::DerError("unsupported id-pkinit-san value shape");
        }
    } else {
        throw der::DerError("id-pkinit-san value must be a SEQUENCE");
    }

    std::ostringstream key;
    for (std::size_t i = 0; i < principal.components.size(); ++i) {
        if (i != 0) key << '/';
        key << toLowerAscii(principal.components[i]);
    }
    if (!principal.realm.empty()) {
        key << '@' << toLowerAscii(principal.realm);
    }
    principal.canonical = key.str();
    return principal;
}

void addEmbeddedSid(std::vector<EmbeddedSid>& sids, const std::string& canonical,
                    const std::string& encoding) {
    for (const EmbeddedSid& existing : sids) {
        if (existing.canonical == canonical) return;
    }
    sids.push_back(EmbeddedSid{canonical, encoding});
}

// Recursively walks a DER tree and extracts every SID it can identify:
// raw Windows SID binary in OCTET STRING leaves, or SDDL strings in any
// string leaf / octet string. The known Microsoft layouts
// (SEQUENCE { OCTET STRING(SID) } and the OtherName/szOID_NTDS_OBJECTSID
// wrapper) are both covered.
void scanSidTree(der::Reader& reader, std::vector<EmbeddedSid>& sids) {
    while (!reader.eof()) {
        der::Tlv tlv = reader.readTlv();
        if (tlv.tag.constructed) {
            der::Reader child(tlv.content);
            scanSidTree(child, sids);
            continue;
        }
        if (tlv.tag.raw == 0x04U) {  // OCTET STRING
            if (auto sid = parseSidBinary(tlv.content)) {
                addEmbeddedSid(sids, sid->canonical, "SEQUENCE/OCTET-STRING(binary SID)");
            } else if (auto sid = parseSidString(bytesToText(tlv.content))) {
                addEmbeddedSid(sids, sid->canonical, "OCTET-STRING(SDDL SID)");
            }
        } else if (der::isStringTag(tlv.tag.raw)) {
            const std::string text = der::decodeTextString(tlv.content, tlv.tag.raw);
            if (auto sid = parseSidString(text)) {
                addEmbeddedSid(sids, sid->canonical, "string(SDDL SID)");
            }
        }
    }
}

void parseNtdsSecurityExtension(der::ByteView valueContent, CertificateInfo& info) {
    info.has_strong_sid_extension = true;
    try {
        // Tolerate an extension value that is already a bare SID encoding.
        if (auto binarySid = parseSidBinary(valueContent)) {
            addEmbeddedSid(info.strong_sids, binarySid->canonical, "raw binary SID");
        }
        if (auto stringSid = parseSidString(bytesToText(valueContent))) {
            addEmbeddedSid(info.strong_sids, stringSid->canonical, "raw SDDL string");
        }
        der::Reader treeReader(valueContent);
        scanSidTree(treeReader, info.strong_sids);
    } catch (const der::DerError&) {
        // Malformed inner DER: leave the SID list empty so the policy fails
        // closed with StrongSidExtensionMalformed.
    }
}

void parseOtherName(der::ByteView otherNameContent, CertificateInfo& info) {
    der::Reader reader(otherNameContent);
    der::Tlv typeTlv = reader.expectTlv(0x06U);
    Oid typeId = Oid::fromContent(typeTlv.content);
    der::Tlv valueWrapper = reader.readTlv();  // value [0] EXPLICIT
    if (!valueWrapper.tag.matches(0xA0U)) {
        throw der::DerError("OtherName.value must be tagged [0] EXPLICIT");
    }
    reader.requireExhausted("OtherName");

    if (typeId == kOidMsUpn) {
        der::Reader valueReader(valueWrapper.content);
        der::Tlv upnValue = valueReader.readTlv();
        valueReader.requireExhausted("msUPN value");
        std::string upn;
        if (der::isStringTag(upnValue.tag.raw)) {
            upn = der::decodeTextString(upnValue.content, upnValue.tag.raw);
        } else {
            upn = bytesToText(upnValue.content);
        }
        if (!upn.empty()) {
            info.ms_upns.push_back(upn);
        }
    } else if (typeId == kOidPkinitSan) {
        info.pkinit_principals.push_back(parsePkinitPrincipalValue(valueWrapper.content));
    }
    // Other otherName types (e.g. GUID, NTDS object SID request forms) are
    // not identity anchors for this policy.
}

void parseSanExtension(der::ByteView valueContent, CertificateInfo& info) {
    info.has_san_extension = true;
    der::Reader reader(valueContent);
    der::Tlv sanSequence = reader.expectTlv(0x30U);  // SubjectAltName SEQUENCE OF GeneralName
    reader.requireExhausted("SubjectAltName");
    der::Reader nameReader(sanSequence.content);
    while (!nameReader.eof()) {
        der::Tlv generalName = nameReader.readTlv();
        if (generalName.tag.matches(0xA0U)) {
            parseOtherName(generalName.content, info);
        } else if (generalName.tag.matches(0x82U)) {
            info.san_dns_names.push_back(bytesToText(generalName.content));
        } else if (generalName.tag.matches(0x81U)) {
            info.san_email_names.push_back(bytesToText(generalName.content));
        }
        // Other GeneralName choices are ignored for binding decisions.
    }
    nameReader.requireExhausted("SubjectAltName GeneralNames");
}

void parseExtensions(der::ByteView extensionsContent, CertificateInfo& info) {
    der::Reader reader(extensionsContent);
    while (!reader.eof()) {
        der::Tlv extension = reader.expectTlv(0x30U);  // Extension SEQUENCE
        der::Reader extReader(extension.content);
        der::Tlv oidTlv = extReader.expectTlv(0x06U);
        Oid extensionOid = Oid::fromContent(oidTlv.content);

        der::Tlv extnValue;
        if (!extReader.eof()) {
            der::Tlv next = extReader.readTlv();
            if (next.tag.matches(0x01U)) {
                // critical BOOLEAN DEFAULT FALSE; value not needed for policy.
                extnValue = extReader.expectTlv(0x04U);
            } else {
                extnValue = next;
                if (!extnValue.tag.matches(0x04U)) {
                    throw der::DerError("Extension.extnValue must be OCTET STRING");
                }
            }
        } else {
            throw der::DerError("Extension missing extnValue");
        }
        extReader.requireExhausted("Extension");

        if (extensionOid == kOidExtKeyUsage) {
            parseEkuExtension(extnValue.content, info);
        } else if (extensionOid == kOidSubjectAltName) {
            parseSanExtension(extnValue.content, info);
        } else if (extensionOid == kOidNtdsCaSecurityExt) {
            parseNtdsSecurityExtension(extnValue.content, info);
        }
    }
    reader.requireExhausted("Extensions");
}

void parseTbsCertificate(der::ByteView tbsContent, CertificateInfo& info) {
    der::Reader reader(tbsContent);

    der::Tlv first = reader.readTlv();
    if (first.tag.matches(0xA0U)) {
        // version [0] EXPLICIT INTEGER (default v1; extensions imply v3).
        der::Reader versionReader(first.content);
        der::Tlv versionInteger = versionReader.expectTlv(0x02U);
        (void)der::Reader::decodeInteger(versionInteger.content);
        versionReader.requireExhausted("version");
        first = reader.readTlv();  // serialNumber
    }
    if (!first.tag.matches(0x02U)) {
        throw der::DerError("TBSCertificate.serialNumber must be INTEGER");
    }

    parseAlgorithmIdentifier(reader);  // signature

    der::Tlv issuerName = reader.expectTlv(0x30U);
    info.issuer_dn = decodeName(issuerName.content);

    der::Tlv validity = reader.expectTlv(0x30U);
    parseValidity(validity.content, info);

    der::Tlv subjectName = reader.expectTlv(0x30U);
    info.subject_dn = decodeName(subjectName.content);

    der::Tlv subjectPublicKeyInfo = reader.expectTlv(0x30U);
    parseSubjectPublicKeyInfo(subjectPublicKeyInfo.content);

    while (!reader.eof()) {
        der::Tlv field = reader.readTlv();
        if (field.tag.matches(0x81U) || field.tag.matches(0x82U)) {
            // issuerUniqueID / subjectUniqueID ([1]/[2] IMPLICIT BIT STRING).
            continue;
        }
        if (field.tag.matches(0xA3U)) {
            // extensions [3] EXPLICIT Extensions.
            der::Reader wrapper(field.content);
            der::Tlv extensionsSequence = wrapper.expectTlv(0x30U);
            wrapper.requireExhausted("extensions [3] wrapper");
            parseExtensions(extensionsSequence.content, info);
            continue;
        }
        throw der::DerError("unexpected TBSCertificate field: " + field.tag.describe());
    }
    reader.requireExhausted("TBSCertificate");
}

std::string formatEpochUtc(std::int64_t epoch) {
    std::time_t value = static_cast<std::time_t>(epoch);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &value);
#else
    gmtime_r(&value, &utc);
#endif
    char buffer[32];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S UTC", &utc) == 0) {
        return std::to_string(epoch);
    }
    return std::string(buffer);
}

}  // namespace

CertificateInfo parseCertificate(der::ByteView derBytes) {
    if (derBytes.empty()) {
        throw der::DerError("certificate DER is empty");
    }
    der::Reader outer(derBytes);
    der::Tlv certificateSequence = outer.expectTlv(0x30U);
    outer.requireExhausted("Certificate");

    CertificateInfo info;
    der::Reader certificateFields(certificateSequence.content);

    der::Tlv tbs = certificateFields.expectTlv(0x30U);
    parseTbsCertificate(tbs.content, info);

    parseAlgorithmIdentifier(certificateFields);  // signatureAlgorithm
    certificateFields.expectTlv(0x03U);          // signatureValue BIT STRING
    certificateFields.requireExhausted("Certificate");
    return info;
}

CertificateInfo parseCertificate(const der::Bytes& derBytes) {
    return parseCertificate(der::ByteView(derBytes));
}

std::string formatCertificateSummary(const CertificateInfo& cert) {
    std::ostringstream out;
    out << "Subject: " << cert.subject_dn << '\n';
    out << "Issuer : " << cert.issuer_dn << '\n';
    if (cert.has_not_before) {
        out << "NotBefore: " << formatEpochUtc(cert.not_before_epoch) << '\n';
    }
    if (cert.has_not_after) {
        out << "NotAfter : " << formatEpochUtc(cert.not_after_epoch) << '\n';
    }
    out << "EKU extension: " << (cert.has_eku_extension ? "present" : "absent") << '\n';
    for (const std::string& oid : cert.eku_oids) {
        out << "  EKU " << oid << " (" << oidDisplayName(oid) << ")\n";
    }
    out << "  clientAuth(1.3.6.1.5.5.7.3.2)=" << (cert.has_client_auth_eku ? "yes" : "no")
        << " pkinitClientAuth=" << (cert.has_pkinit_client_auth_eku ? "yes" : "no")
        << " smartCardLogon=" << (cert.has_smartcard_logon_eku ? "yes" : "no") << '\n';
    out << "SAN extension: " << (cert.has_san_extension ? "present" : "absent") << '\n';
    for (const std::string& dns : cert.san_dns_names) {
        out << "  dNSName: " << dns << '\n';
    }
    for (const std::string& email : cert.san_email_names) {
        out << "  rfc822Name: " << email << '\n';
    }
    for (const std::string& upn : cert.ms_upns) {
        out << "  msUPN: " << upn << '\n';
    }
    for (const PkinitPrincipal& principal : cert.pkinit_principals) {
        out << "  id-pkinit-san: name-type=" << principal.name_type << " principal="
            << principal.canonical << '\n';
    }
    out << "NTDS_CA_SECURITY_EXT: "
        << (cert.has_strong_sid_extension ? "present" : "absent") << '\n';
    for (const EmbeddedSid& sid : cert.strong_sids) {
        out << "  objectSid: " << sid.canonical << " [" << sid.encoding << "]\n";
    }
    return out.str();
}

}  // namespace gsb::pkinit
