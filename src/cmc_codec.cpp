#include "cmc_verify/cmc.hpp"

#include "cmc_verify/der.hpp"

#include <sstream>

namespace cmc_verify {

using der::DerError;
using der::Reader;
using der::Tlv;

namespace {

Error toError(const DerError& e) { return Error{e.code(), e.detail()}; }

AlgorithmIdentifier parseAlgorithmIdentifier(const Tlv& algTlv) {
  if (!algTlv.tag.is(der::kTagSequence)) {
    throw DerError(CmcError::MalformedAttribute,
                   "AlgorithmIdentifier must be a SEQUENCE");
  }
  Reader r(algTlv.content);
  const Tlv oidTlv = r.readTlv();
  if (!oidTlv.tag.is(der::kTagOid)) {
    throw DerError(CmcError::BadOid, "AlgorithmIdentifier first field is not OID");
  }
  Result<Oid> oid = Oid::parseContent(oidTlv.content);
  if (!oid.ok()) throw DerError(oid.error.code, oid.error.detail);

  AlgorithmIdentifier alg;
  alg.algorithm = *oid;
  if (!r.eof()) {
    const Tlv params = r.readTlv();
    alg.hasParameters = true;
    alg.parametersTlv.assign(params.raw.begin(), params.raw.end());
  }
  r.requireEof("AlgorithmIdentifier has extra fields");
  return alg;
}

IdentityProofV2 parseIdentityProofV2(const Tlv& valueTlv) {
  if (!valueTlv.tag.is(der::kTagSequence)) {
    throw DerError(CmcError::BadControlValue,
                   "identityProofV2 value must be a SEQUENCE");
  }
  Reader r(valueTlv.content);
  const Tlv hashAlgTlv = r.readTlv();
  const Tlv macAlgTlv = r.readTlv();
  const Tlv witnessTlv = r.readTlv();
  r.requireEof("identityProofV2 has extra fields");
  if (!witnessTlv.tag.is(der::kTagOctetString)) {
    throw DerError(CmcError::BadControlValue,
                   "identityProofV2 witness must be OCTET STRING");
  }
  IdentityProofV2 proof;
  proof.hashAlg = parseAlgorithmIdentifier(hashAlgTlv);
  proof.macAlg = parseAlgorithmIdentifier(macAlgTlv);
  proof.proof.assign(witnessTlv.content.begin(), witnessTlv.content.end());
  return proof;
}

PopLinkWitnessV2 parsePopLinkWitnessV2(const Tlv& valueTlv) {
  if (!valueTlv.tag.is(der::kTagSequence)) {
    throw DerError(CmcError::BadControlValue,
                   "popLinkWitnessV2 value must be a SEQUENCE");
  }
  Reader r(valueTlv.content);
  const Tlv keyGenTlv = r.readTlv();
  const Tlv macTlv = r.readTlv();
  const Tlv witnessTlv = r.readTlv();
  r.requireEof("popLinkWitnessV2 has extra fields");
  if (!witnessTlv.tag.is(der::kTagOctetString)) {
    throw DerError(CmcError::BadControlValue,
                   "popLinkWitnessV2 witness must be OCTET STRING");
  }
  PopLinkWitnessV2 witness;
  witness.keyGenAlg = parseAlgorithmIdentifier(keyGenTlv);
  witness.macAlg = parseAlgorithmIdentifier(macTlv);
  witness.witness.assign(witnessTlv.content.begin(), witnessTlv.content.end());
  return witness;
}

std::uint64_t decodeCanonicalInteger(const Tlv& intTlv) {
  if (!intTlv.tag.is(der::kTagInteger)) {
    throw DerError(CmcError::BadControlValue, "transactionId value must be INTEGER");
  }
  der::validateCanonicalInteger(intTlv.content);
  std::uint64_t value = 0;
  if (intTlv.content.size() > 8) {
    return 0;  // Too large for uint64; replay key still uses canonical bytes.
  }
  for (Byte b : intTlv.content) value = (value << 8) | b;
  return value;
}

void decodeKnownControl(const ControlAttribute& attr, CmcMessage& msg) {
  const Oid& oid = attr.type;
  const ByteSpan value = attr.valueContent;

  if (oid == oids::transactionId()) {
    Reader vr(attr.valueTlv);
    const Tlv intTlv = vr.readTlv();
    vr.requireEof();
    msg.hasTransactionId = true;
    msg.transactionId = decodeCanonicalInteger(intTlv);
    msg.transactionIdContent.assign(intTlv.content.begin(), intTlv.content.end());
  } else if (oid == oids::senderNonce()) {
    if (!attr.valueTlv.empty() && attr.valueTlv[0] != der::kTagOctetString) {
      throw DerError(CmcError::BadControlValue, "senderNonce must be OCTET STRING");
    }
    msg.hasSenderNonce = true;
    msg.senderNonce = Bytes(value.begin(), value.end());
  } else if (oid == oids::recipientNonce()) {
    if (!attr.valueTlv.empty() && attr.valueTlv[0] != der::kTagOctetString) {
      throw DerError(CmcError::BadControlValue, "recipientNonce must be OCTET STRING");
    }
    msg.hasRecipientNonce = true;
    msg.recipientNonce = Bytes(value.begin(), value.end());
  } else if (oid == oids::popLinkRandom()) {
    if (!attr.valueTlv.empty() && attr.valueTlv[0] != der::kTagOctetString) {
      throw DerError(CmcError::BadControlValue, "popLinkRandom must be OCTET STRING");
    }
    msg.hasPopLinkRandom = true;
    msg.popLinkRandom = Bytes(value.begin(), value.end());
  } else if (oid == oids::regInfo()) {
    msg.hasRegInfo = true;
    msg.regInfoValue = Bytes(value.begin(), value.end());
  } else if (oid == oids::identityProofV2()) {
    Reader vr(attr.valueTlv);
    const Tlv valueTlv = vr.readTlv();
    vr.requireEof();
    msg.hasIdentityProofV2 = true;
    msg.identityProof = parseIdentityProofV2(valueTlv);
  } else if (oid == oids::popLinkWitnessV2()) {
    Reader vr(attr.valueTlv);
    const Tlv valueTlv = vr.readTlv();
    vr.requireEof();
    msg.hasPopLinkWitnessV2 = true;
    msg.popLinkWitness = parsePopLinkWitnessV2(valueTlv);
  }
}

void parseControls(const Tlv& controlSequence, CmcMessage& msg) {
  if (!controlSequence.tag.is(der::kTagSequence)) {
    throw DerError(CmcError::MalformedAttribute, "controlSequence must be SEQUENCE");
  }
  Reader cr(controlSequence.content);
  while (!cr.eof()) {
    const Tlv attribute = cr.readTlv();
    if (!attribute.tag.is(der::kTagSequence)) {
      throw DerError(CmcError::MalformedAttribute,
                     "each control must be a CMS Attribute SEQUENCE");
    }
    Reader ar(attribute.content);
    const Tlv oidTlv = ar.readTlv();
    if (!oidTlv.tag.is(der::kTagOid)) {
      throw DerError(CmcError::MalformedAttribute, "control attrType must be OID");
    }
    Result<Oid> type = Oid::parseContent(oidTlv.content);
    if (!type.ok()) throw DerError(type.error.code, type.error.detail);

    const Tlv valuesSet = ar.readTlv();
    if (!valuesSet.tag.is(der::kTagSet)) {
      throw DerError(CmcError::MalformedAttribute,
                     "control attrValues must be a SET");
    }
    ar.requireEof("Attribute has fields beyond type and values");

    Reader vr(valuesSet.content);
    if (vr.eof()) {
      throw DerError(CmcError::MalformedAttribute, "control attrValues SET is empty");
    }
    const Tlv valueTlv = vr.readTlv();
    if (!vr.eof()) {
      throw DerError(CmcError::MalformedAttribute,
                     "CMC controls must carry exactly one attribute value");
    }
    vr.requireEof();

    if (msg.controlIndex.find(*type) != msg.controlIndex.end()) {
      std::ostringstream out;
      out << "duplicate control OID " << type->dotted();
      throw DerError(CmcError::DuplicateControl, out.str());
    }

    ControlAttribute control;
    control.type = *type;
    control.valueTlv.assign(valueTlv.raw.begin(), valueTlv.raw.end());
    control.valueContent.assign(valueTlv.content.begin(), valueTlv.content.end());

    msg.controlIndex.emplace(control.type, msg.controls.size());
    msg.controls.push_back(std::move(control));
    decodeKnownControl(msg.controls.back(), msg);
  }
  cr.requireEof();
}

// Returns true if `infoTlv` looks like a PKCS#10 CertificationRequestInfo:
// SEQUENCE { version INTEGER, subject Name (SEQUENCE), subjectPKInfo SEQUENCE }
bool looksLikeCertificationRequestInfo(const Tlv& infoTlv) {
  if (!infoTlv.tag.is(der::kTagSequence) || infoTlv.contentLength < 4) return false;
  try {
    Reader r(infoTlv.content);
    const Tlv version = r.readTlv();
    if (!version.tag.is(der::kTagInteger)) return false;
    const Tlv subject = r.readTlv();
    if (!subject.tag.is(der::kTagSequence)) return false;  // Name ::= SEQUENCE
    const Tlv spki = r.readTlv();
    if (!spki.tag.is(der::kTagSequence)) return false;
    Reader sr(spki.content);
    const Tlv alg = sr.readTlv();
    const Tlv key = sr.readTlv();
    return alg.tag.is(der::kTagSequence) && key.tag.is(der::kTagBitString);
  } catch (const DerError&) {
    return false;
  }
}

Result<Bytes> spkiFromCertificationRequestInfo(const Tlv& infoTlv) {
  if (!looksLikeCertificationRequestInfo(infoTlv)) {
    return {Bytes{}, Error{CmcError::PublicKeyNotFound,
                           "CertificationRequestInfo structure not recognized"}};
  }
  Reader r(infoTlv.content);
  r.readTlv();  // version
  r.readTlv();  // subject Name
  const Tlv spki = r.readTlv();
  return {Bytes(spki.raw.begin(), spki.raw.end()), Error{}};
}

void collectSpkiFromRequestElement(const Tlv& element, std::vector<Bytes>& out) {
  // Direct PKCS#10 CertificationRequest SEQUENCE (lenient encoding).
  if (element.tag.is(der::kTagSequence)) {
    Reader cr(element.content);
    try {
      const Tlv info = cr.readTlv();
      if (looksLikeCertificationRequestInfo(info)) {
        Result<Bytes> spki = spkiFromCertificationRequestInfo(info);
        if (spki.ok()) out.push_back(*spki);
        return;
      }
    } catch (const DerError&) {
      // Fall through to recursive search.
    }
  }

  // [0] tcr: RFC 5272 uses IMPLICIT tagging, so the A0 content is the
  // CertificationRequest content (first field is CertificationRequestInfo).
  // Some encoders use explicit tagging wrapping the full CSR SEQUENCE.
  if (element.tag.is(der::kTagContext0Constructed)) {
    Reader r(element.content);
    if (!r.eof()) {
      const Tlv first = r.readTlv();
      if (looksLikeCertificationRequestInfo(first)) {
        Result<Bytes> spki = spkiFromCertificationRequestInfo(first);
        if (spki.ok()) out.push_back(*spki);
        return;
      }
      if (first.tag.is(der::kTagSequence)) {
        Reader cr(first.content);
        try {
          const Tlv info = cr.readTlv();
          if (looksLikeCertificationRequestInfo(info)) {
            Result<Bytes> spki = spkiFromCertificationRequestInfo(info);
            if (spki.ok()) out.push_back(*spki);
            return;
          }
        } catch (const DerError&) {
          // ignore
        }
      }
    }
  }

  // CRMF [1] CertReqMsg or other request forms: best-effort recursive search
  // for an SPKI-shaped SEQUENCE { AlgorithmIdentifier, BIT STRING }.
  try {
    Reader r(element.content);
    while (!r.eof()) {
      const Tlv child = r.readTlv();
      if (child.tag.is(der::kTagSequence) && child.contentLength >= 4) {
        Reader sr(child.content);
        const Tlv alg = sr.readTlv();
        if (alg.tag.is(der::kTagSequence) && !sr.eof()) {
          const Tlv key = sr.readTlv();
          if (key.tag.is(der::kTagBitString) && sr.eof()) {
            Reader ar(alg.content);
            const Tlv oidTlv = ar.readTlv();
            if (oidTlv.tag.is(der::kTagOid)) {
              out.emplace_back(child.raw.begin(), child.raw.end());
            }
          }
        }
      }
      // Recurse one level into constructed children.
      if (child.tag.constructed) {
        collectSpkiFromRequestElement(child, out);
      }
    }
  } catch (const DerError&) {
    // Best-effort extraction; verifier reports PublicKeyNotFound if empty.
  }
}

void extractSpkis(const Tlv& reqSequence, CmcMessage& msg) {
  Reader r(reqSequence.content);
  while (!r.eof()) {
    const Tlv element = r.readTlv();
    collectSpkiFromRequestElement(element, msg.spkiTlvs);
  }
  r.requireEof();
}

}  // namespace

const ControlAttribute* CmcMessage::findControl(const Oid& oid) const {
  auto it = controlIndex.find(oid);
  if (it == controlIndex.end()) return nullptr;
  return &controls[it->second];
}

Result<CmcMessage> parseCmcMessage(ByteSpan der, CmcMessageKind kind) {
  CmcMessage msg;
  msg.kind = kind;
  msg.der.assign(der.begin(), der.end());
  try {
    Reader root(der);
    const Tlv outer = root.readTlv();
    if (!outer.tag.is(der::kTagSequence)) {
      throw DerError(CmcError::BadTag, "PKIData/PKIResponse root must be SEQUENCE");
    }
    root.requireEof("top-level CMC message has trailing bytes");

    Reader body(outer.content);
    const Tlv controlSequence = body.readTlv();
    parseControls(controlSequence, msg);

    if (kind == CmcMessageKind::PkiData) {
      const Tlv reqSequence = body.readTlv();
      if (!reqSequence.tag.is(der::kTagSequence)) {
        throw DerError(CmcError::MalformedAttribute,
                       "PKIData.reqSequence must be SEQUENCE");
      }
      msg.reqSequenceTlv.assign(reqSequence.raw.begin(), reqSequence.raw.end());
      extractSpkis(reqSequence, msg);
      // certSequence (field 3) is skipped after a bounds-checked TLV read.
      if (!body.eof()) {
        const Tlv certSequence = body.readTlv();
        if (!certSequence.tag.is(der::kTagSequence)) {
          throw DerError(CmcError::MalformedAttribute,
                         "PKIData.certSequence must be SEQUENCE");
        }
      }
      body.requireEof("PKIData has extra top-level fields");
    } else {
      // PKIResponse: cmsSequence and otherMsgSequence (RFC 5272/6402) or the
      // legacy responseSequence/certSequence layout; all are TLV sequences
      // that only need bounds-checked skipping for control verification.
      while (!body.eof()) {
        const Tlv field = body.readTlv();
        if (!field.tag.is(der::kTagSequence)) {
          throw DerError(CmcError::MalformedAttribute,
                         "PKIResponse top-level fields must be SEQUENCE");
        }
      }
    }
    return {std::move(msg), Error{}};
  } catch (const DerError& e) {
    return {CmcMessage{}, toError(e)};
  }
}

Result<CmcMessage> parsePkiData(ByteSpan der) {
  return parseCmcMessage(der, CmcMessageKind::PkiData);
}

Result<CmcMessage> parsePkiResponse(ByteSpan der) {
  return parseCmcMessage(der, CmcMessageKind::PkiResponse);
}

Result<Bytes> extractPkcs10Spki(ByteSpan certificationRequestDer) {
  try {
    Reader root(certificationRequestDer);
    const Tlv csr = root.readTlv();
    root.requireEof("CertificationRequest has trailing bytes");
    if (!csr.tag.is(der::kTagSequence)) {
      throw DerError(CmcError::BadTag, "CertificationRequest must be SEQUENCE");
    }
    Reader cr(csr.content);
    const Tlv info = cr.readTlv();
    return spkiFromCertificationRequestInfo(info);
  } catch (const DerError& e) {
    return {Bytes{}, toError(e)};
  }
}

Result<Bytes> extractCmcContent(ByteSpan cmsDer) {
  try {
    Reader root(cmsDer);
    const Tlv contentInfo = root.readTlv();
    root.requireEof("CMS ContentInfo has trailing bytes");
    if (!contentInfo.tag.is(der::kTagSequence)) {
      throw DerError(CmcError::BadTag, "CMS ContentInfo must be SEQUENCE");
    }
    Reader ci(contentInfo.content);
    const Tlv contentTypeTlv = ci.readTlv();
    if (!contentTypeTlv.tag.is(der::kTagOid)) {
      throw DerError(CmcError::BadOid, "ContentInfo.contentType must be OID");
    }
    Result<Oid> contentType = Oid::parseContent(contentTypeTlv.content);
    if (!contentType.ok()) throw DerError(contentType.error.code, contentType.error.detail);

    if (ci.eof()) {
      throw DerError(CmcError::MalformedAttribute, "CMS ContentInfo has no content");
    }
    const Tlv contentField = ci.readTlv();  // [0] EXPLICIT
    ci.requireEof();

    auto unwrapEncapsulated = [](const Tlv& encapInfoSeq) -> Result<Bytes> {
      Reader ei(encapInfoSeq.content);
      const Tlv eContentType = ei.readTlv();
      if (!eContentType.tag.is(der::kTagOid)) {
        throw DerError(CmcError::BadOid, "EncapsulatedContentInfo eContentType must be OID");
      }
      if (ei.eof()) {
        throw DerError(CmcError::MalformedAttribute, "encapContentInfo has no eContent");
      }
      const Tlv eContent = ei.readTlv();  // [0] EXPLICIT
      ei.requireEof();
      Reader ec(eContent.content);
      const Tlv inner = ec.readTlv();
      ec.requireEof();
      if (inner.tag.is(der::kTagOctetString)) {
        return {Bytes(inner.content.begin(), inner.content.end()), Error{}};
      }
      if (inner.tag.is(der::kTagSequence)) {
        return {Bytes(inner.raw.begin(), inner.raw.end()), Error{}};
      }
      throw DerError(CmcError::BadTag, "unexpected eContent encoding");
    };

    if (*contentType == oids::idSignedData()) {
      if (!contentField.tag.is(der::kTagContext0Constructed)) {
        throw DerError(CmcError::BadTag, "SignedData content must be [0] EXPLICIT");
      }
      Reader sd(contentField.content);
      const Tlv signedDataSeq = sd.readTlv();
      sd.requireEof();
      if (!signedDataSeq.tag.is(der::kTagSequence)) {
        throw DerError(CmcError::BadTag, "SignedData must be SEQUENCE");
      }
      Reader sdr(signedDataSeq.content);
      sdr.readTlv();  // version
      sdr.readTlv();  // digestAlgorithms SET
      const Tlv encapContentInfo = sdr.readTlv();
      return unwrapEncapsulated(encapContentInfo);
    }

    // Bare CMC content type ContentInfo: [0] contains the PKIData/PKIResponse
    // SEQUENCE directly (or an OCTET STRING in relaxed encodings).
    Reader cf(contentField.content);
    const Tlv inner = cf.readTlv();
    cf.requireEof();
    if (inner.tag.is(der::kTagSequence)) {
      return {Bytes(inner.raw.begin(), inner.raw.end()), Error{}};
    }
    if (inner.tag.is(der::kTagOctetString)) {
      return {Bytes(inner.content.begin(), inner.content.end()), Error{}};
    }
    throw DerError(CmcError::BadTag, "unrecognized CMS content wrapping");
  } catch (const DerError& e) {
    return {Bytes{}, toError(e)};
  }
}

std::string describeMessage(const CmcMessage& msg) {
  std::ostringstream out;
  out << (msg.kind == CmcMessageKind::PkiData ? "PKIData" : "PKIResponse")
      << " DER=" << msg.der.size() << " bytes, controls=" << msg.controls.size()
      << ", spki=" << msg.spkiTlvs.size();
  for (const ControlAttribute& c : msg.controls) {
    out << "\n  - " << c.type.dotted() << " valueTlv=" << c.valueTlv.size()
        << "B value=" << hexEncode(c.valueContent);
  }
  if (msg.hasTransactionId) out << "\ntransactionId=" << msg.transactionId;
  if (msg.hasSenderNonce) out << "\nsenderNonce=" << hexEncode(msg.senderNonce);
  if (msg.hasRecipientNonce) out << "\nrecipientNonce=" << hexEncode(msg.recipientNonce);
  if (msg.hasPopLinkRandom) out << "\npopLinkRandom=" << hexEncode(msg.popLinkRandom);
  if (msg.hasIdentityProofV2)
    out << "\nidentityProofV2 hash=" << msg.identityProof.hashAlg.algorithm.dotted()
        << " mac=" << msg.identityProof.macAlg.algorithm.dotted()
        << " proof=" << hexEncode(msg.identityProof.proof);
  if (msg.hasPopLinkWitnessV2)
    out << "\npopLinkWitnessV2 keyGen=" << msg.popLinkWitness.keyGenAlg.algorithm.dotted()
        << " mac=" << msg.popLinkWitness.macAlg.algorithm.dotted()
        << " witness=" << hexEncode(msg.popLinkWitness.witness);
  return out.str();
}

}  // namespace cmc_verify
