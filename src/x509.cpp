#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <set>

namespace scep {

namespace {

ScepError parseError(const std::string& message) {
  return ScepError(ErrorCode::MalformedDer, message);
}

std::string lowerAscii(std::string value) {
  for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

std::string formatIpAddress(std::uint8_t kind, ByteView raw) {
  if (kind == 7 && raw.size() == 4) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u", raw[0], raw[1],
                   raw[2], raw[3]);
    return std::string(buffer);
  }
  if (kind == 7 && raw.size() == 16) {
    std::string result;
    for (std::size_t i = 0; i < raw.size(); i += 2) {
      if (i) result.push_back(':');
      char buffer[8];
      std::snprintf(buffer, sizeof(buffer), "%02x%02x", raw[i], raw[i + 1]);
      result += buffer;
    }
    return result;
  }
  return toHex(raw);
}

}  // namespace

DistinguishedName parseNameTlv(ByteView nameTlv) {
  DerReader top(nameTlv);
  DerTlv nameSeq;
  if (!top.readOnlyTlv(0x30, nameSeq))
    throw parseError("Name is not a canonical SEQUENCE");

  DistinguishedName name;
  DerReader rdns(nameSeq.content);
  while (!rdns.eof()) {
    DerTlv rdnSet;
    if (!rdns.readTlv(rdnSet) || rdnSet.tag != 0x31)
      throw parseError("RDN is not a SET");
    std::vector<NameAttribute> rdnAttributes;
    DerReader atvs(rdnSet.content);
    while (!atvs.eof()) {
      DerTlv atvSeq;
      if (!atvs.readTlv(atvSeq) || atvSeq.tag != 0x30)
        throw parseError("AttributeTypeAndValue is not a SEQUENCE");
      DerReader atv(atvSeq.content);
      DerTlv oidTlv;
      if (!atv.readExactTag(0x06, oidTlv))
        throw parseError("Name attribute missing OID");
      NameAttribute attribute;
      attribute.oid = decodeOid(oidTlv.content);
      DerTlv valueTlv;
      if (!atv.readTlv(valueTlv)) throw parseError("Name attribute missing value");
      if (!atv.eof()) throw parseError("trailing bytes in AttributeTypeAndValue");
      attribute.valueTag = valueTlv.tag;
      attribute.valueUtf8 =
          bytesToUtf8ForComparison(valueTlv.tag, valueTlv.content);
      rdnAttributes.push_back(std::move(attribute));
    }
    if (rdnAttributes.empty()) throw parseError("empty RDN");
    name.rdns.push_back(std::move(rdnAttributes));
  }
  if (name.rdns.empty()) throw parseError("empty Name");
  return name;
}

std::string DistinguishedName::canonical() const {
  std::vector<std::string> rdnStrings;
  rdnStrings.reserve(rdns.size());
  for (const auto& rdn : rdns) {
    std::vector<std::string> encoded;
    encoded.reserve(rdn.size());
    for (const NameAttribute& attribute : rdn) {
      encoded.push_back(attribute.oid + "=" + attribute.valueUtf8);
    }
    std::sort(encoded.begin(), encoded.end());
    std::string rdnString;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
      if (i) rdnString.push_back('+');
      rdnString += encoded[i];
    }
    rdnStrings.push_back(rdnString);
  }
  std::string result;
  for (std::size_t i = 0; i < rdnStrings.size(); ++i) {
    if (i) result.push_back('/');
    result += rdnStrings[i];
  }
  return result;
}

bool DistinguishedName::equals(const DistinguishedName& other) const {
  return canonical() == other.canonical();
}

std::string DistinguishedName::firstValue(const std::string& attributeOid) const {
  for (const auto& rdn : rdns) {
    for (const NameAttribute& attribute : rdn) {
      if (attribute.oid == attributeOid) return attribute.valueUtf8;
    }
  }
  return {};
}

std::string DistinguishedName::toSlashNotation() const {
  static const std::map<std::string, std::string> kShortNames = {
      {oid::COMMON_NAME, "CN"},
      {oid::COUNTRY, "C"},
      {oid::ORGANIZATION, "O"},
      {oid::ORGANIZATIONAL_UNIT, "OU"},
      {oid::LOCALITY, "L"},
      {oid::STATE_OR_PROVINCE, "ST"},
      {oid::STREET, "STREET"},
      {oid::DOMAIN_COMPONENT, "DC"},
      {oid::EMAIL_ADDRESS, "E"}};
  std::string result;
  for (const auto& rdn : rdns) {
    for (const NameAttribute& attribute : rdn) {
      if (!result.empty()) result.push_back('/');
      auto it = kShortNames.find(attribute.oid);
      result += (it == kShortNames.end() ? attribute.oid : it->second);
      result.push_back('=');
      result += attribute.valueUtf8;
    }
  }
  return result;
}

std::set<std::string> SubjectAltName::canonicalSet() const {
  std::set<std::string> result;
  for (const SanEntry& entry : entries) result.insert(entry.canonical);
  return result;
}

bool SubjectAltName::sameSetAs(const SubjectAltName& other) const {
  return canonicalSet() == other.canonicalSet();
}

std::vector<std::string> SubjectAltName::dnsNames() const {
  std::vector<std::string> result;
  for (const SanEntry& entry : entries) {
    if (entry.kind == 2) result.push_back(entry.canonical.substr(4));
  }
  return result;
}

SubjectAltName parseSanGeneralNames(ByteView generalNamesTlv) {
  DerReader top(generalNamesTlv);
  DerTlv seq;
  if (!top.readOnlyTlv(0x30, seq))
    throw parseError("SubjectAltName GeneralNames is not a SEQUENCE");

  SubjectAltName san;
  san.present = true;
  DerReader names(seq.content);
  while (!names.eof()) {
    DerTlv generalName;
    if (!names.readTlv(generalName)) throw parseError("truncated GeneralName");
    SanEntry entry;
    entry.kind = static_cast<std::uint8_t>(generalName.tag & 0x1F);
    entry.raw = Bytes(generalName.content.data(),
                      generalName.content.data() + generalName.content.size());
    switch (entry.kind) {
      case 1:  // rfc822Name
        entry.canonical =
            "email:" + std::string(reinterpret_cast<const char*>(
                                        generalName.content.data()),
                                    generalName.content.size());
        break;
      case 2:  // dNSName (case-insensitive)
        entry.canonical = "dns:" + lowerAscii(std::string(
                                     reinterpret_cast<const char*>(
                                         generalName.content.data()),
                                     generalName.content.size()));
        break;
      case 6:  // uniformResourceIdentifier
        entry.canonical =
            "uri:" + std::string(reinterpret_cast<const char*>(
                                     generalName.content.data()),
                                 generalName.content.size());
        break;
      case 7:  // iPAddress
        entry.canonical = "ip:" + formatIpAddress(entry.kind, generalName.content);
        break;
      case 8:  // registeredID
        entry.canonical = "oid:" + decodeOid(generalName.content);
        break;
      case 4: {  // directoryName
        ByteView inner = generalName.content;
        DerReader probe(inner);
        DerTlv innerName;
        if (probe.readTlv(innerName) && innerName.tag == 0x30) {
          DistinguishedName dn = parseNameTlv(innerName.full);
          entry.canonical = "dn:" + dn.canonical();
        } else {
          entry.canonical = "dn:" + toHex(generalName.content);
        }
        break;
      }
      default:
        entry.canonical = "kind" + std::to_string(entry.kind) + ":" +
                          toHex(generalName.content);
        break;
    }
    san.entries.push_back(std::move(entry));
  }
  return san;
}

std::string parseAlgorithmIdentifierOid(ByteView algIdTlv) {
  DerReader reader(algIdTlv);
  DerTlv seq;
  if (!reader.readOnlyTlv(0x30, seq))
    throw parseError("AlgorithmIdentifier is not a SEQUENCE");
  DerReader body(seq.content);
  DerTlv oidTlv;
  if (!body.readExactTag(0x06, oidTlv))
    throw parseError("AlgorithmIdentifier missing algorithm OID");
  return decodeOid(oidTlv.content);
}

bool extractExtensionValue(ByteView extensionsTlv,
                          const std::string& extensionOid,
                          Bytes& extnValueContent) {
  DerReader top(extensionsTlv);
  DerTlv extensionsSeq;
  if (!top.readOnlyTlv(0x30, extensionsSeq))
    throw parseError("Extensions is not a SEQUENCE");

  DerReader extensions(extensionsSeq.content);
  while (!extensions.eof()) {
    DerTlv extension;
    if (!extensions.readTlv(extension) || extension.tag != 0x30)
      throw parseError("Extension is not a SEQUENCE");
    DerReader ext(extension.content);
    DerTlv oidTlv;
    if (!ext.readExactTag(0x06, oidTlv)) throw parseError("Extension missing OID");
    std::string oid = decodeOid(oidTlv.content);

    DerTlv next;
    if (!ext.readTlv(next)) throw parseError("Extension missing extnValue");
    if (next.tag == 0x01) {  // critical BOOLEAN optional
      if (!ext.readTlv(next)) throw parseError("Extension missing extnValue");
    }
    if (next.tag != 0x04) throw parseError("extnValue is not OCTET STRING");
    if (oid == extensionOid) {
      extnValueContent.assign(next.content.data(),
                              next.content.data() + next.content.size());
      return true;
    }
  }
  return false;
}

SubjectAltName parseSanFromExtensions(ByteView extensionsTlv) {
  Bytes sanValue;
  if (!extractExtensionValue(extensionsTlv, oid::SUBJECT_ALT_NAME, sanValue))
    return SubjectAltName{};
  return parseSanGeneralNames(ByteView(sanValue));
}

bool parseAttributeTlv(const DerTlv& attributeTlv, ParsedAttribute& out) {
  if (attributeTlv.tag != 0x30) return false;
  DerReader seq(attributeTlv.content);
  DerTlv oidTlv;
  if (!seq.readExactTag(0x06, oidTlv)) return false;
  out.oid = decodeOid(oidTlv.content);
  DerTlv valuesSet;
  if (!seq.readExactTag(0x31, valuesSet)) return false;
  if (!seq.eof()) return false;
  DerReader values(valuesSet.content);
  while (!values.eof()) {
    DerTlv value;
    if (!values.readTlv(value)) return false;
    out.values.push_back(value);
  }
  return !out.values.empty();
}

Certificate parseCertificate(ByteView der) {
  DerReader top(der);
  DerTlv certTlv;
  if (!top.readOnlyTlv(0x30, certTlv))
    throw ScepError(ErrorCode::MalformedDer, "Certificate is not a DER SEQUENCE");

  Certificate cert;
  cert.der.assign(certTlv.full.data(),
                  certTlv.full.data() + certTlv.full.size());

  DerReader certBody(certTlv.content);
  DerTlv tbsTlv;
  if (!certBody.readExactTag(0x30, tbsTlv))
    throw parseError("missing tbsCertificate");
  cert.tbsDer.assign(tbsTlv.full.data(),
                     tbsTlv.full.data() + tbsTlv.full.size());

  DerReader tbs(tbsTlv.content);

  // version [0] EXPLICIT INTEGER (optional, defaults to v1).
  DerTlv field;
  if (tbs.readTlv(field) && field.tag == 0xA0) {
    DerReader versionReader(field.content);
    DerTlv versionInt;
    if (!versionReader.readExactTag(0x02, versionInt))
      throw parseError("certificate version is not INTEGER");
    decodeSmallInteger(versionInt.content);  // canonical check
  } else {
    // No [0] version: the first TBS field is the serialNumber INTEGER.
    if (field.tag == 0x02) {
      if (!canonicalDerInteger(field.content))
        throw ScepError(ErrorCode::MalformedDer, "non-canonical serial INTEGER");
      cert.serial.assign(field.content.data(),
                         field.content.data() + field.content.size());
      cert.serialHex = toHex(field.content);
    } else {
      throw parseError("unexpected first TBS field tag");
    }
  }

  // If version was present, serial is next.
  if (cert.serial.empty() && cert.serialHex.empty()) {
    DerTlv serialTlv;
    if (!tbs.readExactTag(0x02, serialTlv)) throw parseError("missing serial");
    if (!canonicalDerInteger(serialTlv.content))
      throw ScepError(ErrorCode::MalformedDer, "non-canonical serial INTEGER");
    cert.serial.assign(serialTlv.content.data(),
                       serialTlv.content.data() + serialTlv.content.size());
    cert.serialHex = toHex(serialTlv.content);
  }

  DerTlv sigAlgTlv;
  if (!tbs.readExactTag(0x30, sigAlgTlv)) throw parseError("missing signatureAlgorithm");
  cert.signatureAlgOid = parseAlgorithmIdentifierOid(sigAlgTlv.full);

  DerTlv issuerTlv;
  if (!tbs.readExactTag(0x30, issuerTlv)) throw parseError("missing issuer Name");
  cert.issuer = parseNameTlv(issuerTlv.full);

  DerTlv validityTlv;
  if (!tbs.readExactTag(0x30, validityTlv)) throw parseError("missing validity");
  {
    DerReader times(validityTlv.content);
    DerTlv notBefore;
    DerTlv notAfter;
    if (!times.readTlv(notBefore)) throw parseError("missing notBefore");
    if (!times.readTlv(notAfter)) throw parseError("missing notAfter");
    if (!times.eof()) throw parseError("trailing bytes in validity");
    cert.notBefore = decodeX509Time(notBefore.tag, notBefore.content);
    cert.notAfter = decodeX509Time(notAfter.tag, notAfter.content);
  }

  DerTlv subjectTlv;
  if (!tbs.readExactTag(0x30, subjectTlv)) throw parseError("missing subject Name");
  cert.subject = parseNameTlv(subjectTlv.full);

  DerTlv spkiTlv;
  if (!tbs.readExactTag(0x30, spkiTlv)) throw parseError("missing subjectPublicKeyInfo");
  cert.spkiDer.assign(spkiTlv.full.data(),
                      spkiTlv.full.data() + spkiTlv.full.size());

  // Optional issuerUniqueID [1], subjectUniqueID [2], extensions [3].
  while (!tbs.eof()) {
    DerTlv optional;
    if (!tbs.readTlv(optional)) throw parseError("truncated TBS field");
    if (optional.tag == 0x81 || optional.tag == 0x82) continue;
    if (optional.tag == 0xA3) {
      DerReader extWrapper(optional.content);
      DerTlv extensionsSeq;
      if (!extWrapper.readExactTag(0x30, extensionsSeq))
        throw parseError("[3] extensions is not EXPLICIT Extensions");
      if (!extWrapper.eof()) throw parseError("trailing bytes in [3]");
      cert.san = parseSanFromExtensions(extensionsSeq.full);
      Bytes ski;
      if (extractExtensionValue(extensionsSeq.full,
                                oid::SUBJECT_KEY_IDENTIFIER, ski)) {
        // SKI extnValue is OCTET STRING wrapping the keyIdentifier OCTET
        // STRING; `ski` here is the outer OCTET STRING content = inner TLV.
        DerReader skiReader{ByteView(ski)};
        DerTlv skiTlv;
        if (skiReader.readOnlyTlv(0x04, skiTlv)) {
          cert.subjectKeyId.assign(skiTlv.content.data(),
                                   skiTlv.content.data() + skiTlv.content.size());
        }
      }
      continue;
    }
    throw parseError("unexpected TBSCertificate field tag 0x" +
                     std::to_string(optional.tag));
  }

  // Outer Certificate signatureAlgorithm + signatureValue.
  DerTlv outerSigAlg;
  if (!certBody.readExactTag(0x30, outerSigAlg))
    throw parseError("missing outer signatureAlgorithm");
  std::string outerAlg = parseAlgorithmIdentifierOid(outerSigAlg.full);
  if (outerAlg != cert.signatureAlgOid)
    throw ScepError(ErrorCode::MalformedDer,
                    "TBS and Certificate signatureAlgorithm mismatch");

  DerTlv signatureBitString;
  if (!certBody.readExactTag(0x03, signatureBitString))
    throw parseError("missing signatureValue BIT STRING");
  if (signatureBitString.content.empty()) throw parseError("empty signature");
  if (signatureBitString.content[0] != 0x00)
    throw parseError("signature BIT STRING has non-zero unused bits");
  cert.signature.assign(signatureBitString.content.data() + 1,
                        signatureBitString.content.data() +
                            signatureBitString.content.size());
  if (!certBody.eof()) throw parseError("trailing bytes in Certificate");
  return cert;
}

bool isWeakAlgorithmOid(const std::string& oid) {
  static const std::set<std::string> kWeak = {
      oid::MD5,
      oid::SHA1,
      oid::MD2_WITH_RSA,
      oid::MD5_WITH_RSA,
      oid::SHA1_WITH_RSA,
      oid::DSA_WITH_SHA1,
      oid::ECDSA_WITH_SHA1,
      "1.2.840.113549.1.1.3",  // md4WithRSAEncryption
      "1.2.840.113549.1.1.2",  // md2WithRSA (duplicate guard)
      "1.3.14.3.2.29",         // sha1WithRSA (alternate arc)
      "1.2.840.10040.4.3"      // DSA with SHA-1
  };
  return kWeak.count(oid) != 0;
}

bool isKnownStrongSignatureOid(const std::string& oid) {
  static const std::set<std::string> kStrong = {
      oid::SHA224_WITH_RSA,
      oid::SHA256_WITH_RSA,
      oid::SHA384_WITH_RSA,
      oid::SHA512_WITH_RSA,
      oid::ECDSA_WITH_SHA224,
      oid::ECDSA_WITH_SHA256,
      oid::ECDSA_WITH_SHA384,
      oid::ECDSA_WITH_SHA512,
      "1.2.840.113549.1.1.10",  // RSASSA-PSS
      "1.3.101.112",            // Ed25519
      "1.3.101.113"             // Ed448
  };
  return kStrong.count(oid) != 0;
}

}  // namespace scep
