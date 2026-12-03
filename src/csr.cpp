#include "internal.hpp"

#include <set>

namespace scep {

namespace {

ScepError csrError(const std::string& message) {
  return ScepError(ErrorCode::CsrParseError, message);
}

}  // namespace

Csr parseCsr(ByteView der) {
  DerReader top(der);
  DerTlv csrTlv;
  if (!top.readOnlyTlv(0x30, csrTlv))
    throw csrError("CertificationRequest is not a DER SEQUENCE");

  Csr csr;
  csr.der.assign(csrTlv.full.data(),
                 csrTlv.full.data() + csrTlv.full.size());

  DerReader body(csrTlv.content);
  DerTlv criTlv;
  if (!body.readExactTag(0x30, criTlv))
    throw csrError("missing CertificationRequestInfo");
  csr.criDer.assign(criTlv.full.data(),
                     criTlv.full.data() + criTlv.full.size());

  DerReader cri(criTlv.content);

  DerTlv versionTlv;
  if (!cri.readExactTag(0x02, versionTlv)) throw csrError("missing CSR version");
  if (!canonicalDerInteger(versionTlv.content))
    throw csrError("non-canonical CSR version INTEGER");
  csr.version = decodeSmallInteger(versionTlv.content);
  if (csr.version != 0) throw csrError("unsupported CSR version");

  DerTlv subjectTlv;
  if (!cri.readExactTag(0x30, subjectTlv)) throw csrError("missing CSR subject");
  csr.subject = parseNameTlv(subjectTlv.full);

  DerTlv spkiTlv;
  if (!cri.readExactTag(0x30, spkiTlv))
    throw csrError("missing CSR subjectPublicKeyInfo");
  csr.spkiDer.assign(spkiTlv.full.data(),
                     spkiTlv.full.data() + spkiTlv.full.size());

  DerTlv attributesTlv;
  if (!cri.readExactTag(0xA0, attributesTlv))
    throw csrError("missing CSR attributes [0]");
  if (!cri.eof()) throw csrError("trailing bytes in CertificationRequestInfo");

  DerReader attributes(attributesTlv.content);
  std::set<std::string> seenAttributeOids;
  while (!attributes.eof()) {
    DerTlv attributeTlv;
    if (!attributes.readTlv(attributeTlv) || attributeTlv.tag != 0x30)
      throw csrError("CSR attribute is not a SEQUENCE");
    ParsedAttribute attribute;
    if (!parseAttributeTlv(attributeTlv, attribute))
      throw csrError("malformed CSR attribute");
    if (!seenAttributeOids.insert(attribute.oid).second)
      throw ScepError(ErrorCode::DuplicateAttribute,
                      "duplicate PKCS#10 attribute OID " + attribute.oid);

    if (attribute.oid == oid::CHALLENGE_PASSWORD) {
      if (attribute.values.size() != 1)
        throw ScepError(ErrorCode::AttributeTagMismatch,
                        "challengePassword must have exactly one value");
      const DerTlv& value = attribute.values[0];
      if (value.tag != 0x0C && value.tag != 0x13 && value.tag != 0x16 &&
          value.tag != 0x14) {
        throw ScepError(ErrorCode::AttributeTagMismatch,
                        "challengePassword has unsupported string tag");
      }
      csr.hasChallengePassword = true;
      csr.challengePassword =
          bytesToUtf8ForComparison(value.tag, value.content);
    } else if (attribute.oid == oid::EXTENSION_REQUEST) {
      if (attribute.values.size() != 1)
        throw csrError("extensionRequest must have exactly one value");
      const DerTlv& extensionsValue = attribute.values[0];
      if (extensionsValue.tag != 0x30)
        throw ScepError(ErrorCode::AttributeTagMismatch,
                        "extensionRequest value is not Extensions SEQUENCE");
      csr.san = parseSanFromExtensions(extensionsValue.full);
    }
  }

  DerTlv signatureAlgTlv;
  if (!body.readExactTag(0x30, signatureAlgTlv))
    throw csrError("missing CSR signatureAlgorithm");
  csr.signatureAlgOid = parseAlgorithmIdentifierOid(signatureAlgTlv.full);

  DerTlv signatureBitString;
  if (!body.readExactTag(0x03, signatureBitString))
    throw csrError("missing CSR signature BIT STRING");
  if (signatureBitString.content.empty()) throw csrError("empty CSR signature");
  if (signatureBitString.content[0] != 0x00)
    throw csrError("CSR signature BIT STRING has non-zero unused bits");
  csr.signature.assign(signatureBitString.content.data() + 1,
                      signatureBitString.content.data() +
                          signatureBitString.content.size());
  if (!body.eof()) throw csrError("trailing bytes in CertificationRequest");
  return csr;
}

}  // namespace scep
