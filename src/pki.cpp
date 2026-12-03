#include "internal.hpp"

#include <map>

namespace scep {

namespace {

ScepError pkiError(ErrorCode code, const std::string& message) {
  return ScepError(code, message);
}

Bytes copyView(ByteView view) {
  return Bytes(view.data(), view.data() + view.size());
}

void parseSignerInfo(ByteView signerInfoTlv, SignerInfo& signer) {
  DerReader top(signerInfoTlv);
  DerTlv siSeq;
  if (!top.readOnlyTlv(0x30, siSeq))
    throw pkiError(ErrorCode::MalformedDer, "SignerInfo is not a SEQUENCE");

  DerReader reader(siSeq.content);

  DerTlv versionTlv;
  if (!reader.readExactTag(0x02, versionTlv))
    throw pkiError(ErrorCode::MalformedDer, "SignerInfo missing version");
  signer.version = decodeSmallInteger(versionTlv.content);

  DerTlv sidTlv;
  if (!reader.readTlv(sidTlv))
    throw pkiError(ErrorCode::MalformedDer, "SignerInfo missing sid");
  if (sidTlv.tag == 0x30) {
    signer.sidKind = 0;
    DerReader sidReader(sidTlv.content);
    DerTlv issuerName;
    if (!sidReader.readExactTag(0x30, issuerName))
      throw pkiError(ErrorCode::MalformedDer, "issuerAndSerial missing issuer");
    signer.sidIssuer = parseNameTlv(issuerName.full);
    DerTlv serial;
    if (!sidReader.readExactTag(0x02, serial))
      throw pkiError(ErrorCode::MalformedDer, "issuerAndSerial missing serial");
    if (!canonicalDerInteger(serial.content))
      throw pkiError(ErrorCode::MalformedDer, "non-canonical signer serial");
    signer.sidSerial = copyView(serial.content);
    if (!sidReader.eof())
      throw pkiError(ErrorCode::MalformedDer, "trailing bytes in issuerAndSerial");
  } else if (sidTlv.tag == 0x80) {
    signer.sidKind = 1;
    signer.sidKeyId = copyView(sidTlv.content);
  } else {
    throw pkiError(ErrorCode::AttributeTagMismatch,
                   "SignerIdentifier has unsupported tag");
  }

  DerTlv digestAlg;
  if (!reader.readExactTag(0x30, digestAlg))
    throw pkiError(ErrorCode::MalformedDer, "SignerInfo missing digestAlgorithm");
  signer.digestAlgOid = parseAlgorithmIdentifierOid(digestAlg.full);

  DerTlv field;
  if (reader.readTlv(field) && field.tag == 0xA0) {
    // signedAttrs [0] IMPLICIT.  Reconstruct the SET encoding that is the
    // CMS signature input (RFC 5652 section 5.4).
    signer.hasSignedAttrs = true;
    DerWriter setWriter;
    setWriter.writeSet([&](DerWriter& body) { body.writeRaw(field.content); });
    signer.signedAttrsSetDer = setWriter.take();

    DerReader attrsReader(field.content);
    while (!attrsReader.eof()) {
      DerTlv attributeTlv;
      if (!attrsReader.readTlv(attributeTlv) || attributeTlv.tag != 0x30)
        throw pkiError(ErrorCode::MalformedDer, "signedAttr is not a SEQUENCE");
      ParsedAttribute parsed;
      if (!parseAttributeTlv(attributeTlv, parsed))
        throw pkiError(ErrorCode::MalformedDer, "malformed signed attribute");
      ScepAttribute attribute;
      attribute.oid = parsed.oid;
      if (!parsed.values.empty()) {
        attribute.valueTag = parsed.values[0].tag;
        attribute.valueContent = copyView(parsed.values[0].content);
        attribute.valueTlv = copyView(parsed.values[0].full);
      }
      signer.attributes.push_back(std::move(attribute));
    }
  } else {
    // No signedAttrs: the field we just read is signatureAlgorithm.
    if (field.tag != 0x30)
      throw pkiError(ErrorCode::MalformedDer,
                     "unexpected SignerInfo field after digestAlgorithm");
    signer.signatureAlgOid = parseAlgorithmIdentifierOid(field.full);
  }

  if (signer.signatureAlgOid.empty()) {
    DerTlv sigAlg;
    if (!reader.readExactTag(0x30, sigAlg))
      throw pkiError(ErrorCode::MalformedDer, "SignerInfo missing signatureAlgorithm");
    signer.signatureAlgOid = parseAlgorithmIdentifierOid(sigAlg.full);
  }

  DerTlv signature;
  if (!reader.readExactTag(0x04, signature))
    throw pkiError(ErrorCode::MalformedDer, "SignerInfo missing signature");
  signer.signature = copyView(signature.content);

  if (!reader.eof()) {
    DerTlv unsignedAttrs;
    if (!reader.readTlv(unsignedAttrs) || unsignedAttrs.tag != 0xA1)
      throw pkiError(ErrorCode::MalformedDer, "unexpected trailing SignerInfo field");
    if (!reader.eof())
      throw pkiError(ErrorCode::MalformedDer, "trailing bytes in SignerInfo");
  }
}

void populateScepFields(PkiMessage& message) {
  const ScepAttribute* tx = findAttribute(message.signer, oid::SCEP_TRANSACTION_ID);
  if (tx) {
    message.hasTransactionId = true;
    message.transactionIdValue = tx->valueContent;
  }
  const ScepAttribute* mt = findAttribute(message.signer, oid::SCEP_MESSAGE_TYPE);
  if (mt) {
    message.hasMessageType = true;
    message.messageTypeTextEncoded = mt->valueTag != 0x02;
    message.messageType = decodeNumericScepAttribute(*mt);
  }
  const ScepAttribute* status = findAttribute(message.signer, oid::SCEP_PKI_STATUS);
  if (status) {
    message.hasPkiStatus = true;
    message.pkiStatus = decodeNumericScepAttribute(*status);
  }
  const ScepAttribute* fail = findAttribute(message.signer, oid::SCEP_FAIL_INFO);
  if (fail) {
    message.hasFailInfo = true;
    message.failInfo = decodeNumericScepAttribute(*fail);
  }
  const ScepAttribute* sn = findAttribute(message.signer, oid::SCEP_SENDER_NONCE);
  if (sn) {
    message.hasSenderNonce = true;
    message.senderNonce = sn->valueContent;
  }
  const ScepAttribute* rn =
      findAttribute(message.signer, oid::SCEP_RECIPIENT_NONCE);
  if (rn) {
    message.hasRecipientNonce = true;
    message.recipientNonce = rn->valueContent;
  }
}

}  // namespace

const ScepAttribute* findAttribute(const SignerInfo& signer,
                                   const std::string& oid) {
  for (const ScepAttribute& attribute : signer.attributes) {
    if (attribute.oid == oid) return &attribute;
  }
  return nullptr;
}

int decodeNumericScepAttribute(const ScepAttribute& attribute) {
  if (attribute.valueTag == 0x02) {
    return static_cast<int>(decodeSmallInteger(ByteView(attribute.valueContent)));
  }
  if (attribute.valueTag == 0x0C || attribute.valueTag == 0x13 ||
      attribute.valueTag == 0x16 || attribute.valueTag == 0x1A) {
    std::string text =
        bytesToUtf8ForComparison(attribute.valueTag,
                                 ByteView(attribute.valueContent));
    if (text.empty())
      throw pkiError(ErrorCode::AttributeTagMismatch, "empty numeric SCEP attribute");
    int value = 0;
    for (char c : text) {
      if (c < '0' || c > '9')
        throw pkiError(ErrorCode::AttributeTagMismatch,
                       "numeric SCEP attribute is not decimal text");
      value = value * 10 + (c - '0');
    }
    return value;
  }
  throw pkiError(ErrorCode::AttributeTagMismatch,
                 "numeric SCEP attribute has unexpected tag");
}

void validateScepAttributes(const PkiMessage& message) {
  struct Spec {
    const char* oid;
    int kind;  // 0 = nonce octet, 1 = transaction id text/octet, 2 = numeric
  };
  static const Spec specs[] = {
      {oid::SCEP_TRANSACTION_ID, 1},
      {oid::SCEP_MESSAGE_TYPE, 2},
      {oid::SCEP_PKI_STATUS, 2},
      {oid::SCEP_FAIL_INFO, 2},
      {oid::SCEP_SENDER_NONCE, 0},
      {oid::SCEP_RECIPIENT_NONCE, 0},
  };

  for (const Spec& spec : specs) {
    std::size_t occurrences = 0;
    const ScepAttribute* first = nullptr;
    for (const ScepAttribute& attribute : message.signer.attributes) {
      if (attribute.oid == spec.oid) {
        ++occurrences;
        if (!first) first = &attribute;
      }
    }
    if (occurrences > 1) {
      throw pkiError(ErrorCode::DuplicateAttribute,
                     std::string("duplicate SCEP attribute OID ") + spec.oid);
    }
    if (!first) continue;

    if (spec.kind == 0) {
      if (first->valueTag != 0x04)
        throw pkiError(ErrorCode::AttributeTagMismatch,
                       std::string("nonce attribute ") + spec.oid +
                           " must be OCTET STRING");
    } else if (spec.kind == 1) {
      if (first->valueTag != 0x04 && first->valueTag != 0x0C &&
          first->valueTag != 0x13 && first->valueTag != 0x16) {
        throw pkiError(ErrorCode::AttributeTagMismatch,
                       "transactionID has unsupported value tag");
      }
    } else {
      // Validated by decodeNumericScepAttribute; call it to enforce shape.
      decodeNumericScepAttribute(*first);
    }
  }
}

PkiMessage parsePkiMessage(ByteView der) {
  DerReader top(der);
  DerTlv contentInfo;
  if (!top.readOnlyTlv(0x30, contentInfo))
    throw pkiError(ErrorCode::MalformedDer, "pkiMessage outer is not ContentInfo SEQUENCE");

  PkiMessage message;
  message.der = copyView(der);

  DerReader ci(contentInfo.content);
  DerTlv contentTypeOid;
  if (!ci.readExactTag(0x06, contentTypeOid))
    throw pkiError(ErrorCode::MalformedDer, "ContentInfo missing contentType");
  message.contentTypeOid = decodeOid(contentTypeOid.content);

  DerTlv signedDataExplicit;
  if (!ci.readExactTag(0xA0, signedDataExplicit))
    throw pkiError(ErrorCode::MalformedDer, "ContentInfo missing [0] content");
  if (!ci.eof())
    throw pkiError(ErrorCode::MalformedDer, "trailing bytes in ContentInfo");

  DerReader explicitReader(signedDataExplicit.content);
  DerTlv signedData;
  if (!explicitReader.readOnlyTlv(0x30, signedData))
    throw pkiError(ErrorCode::MalformedDer, "SignedData is not a SEQUENCE");

  DerReader sd(signedData.content);

  DerTlv version;
  if (!sd.readExactTag(0x02, version))
    throw pkiError(ErrorCode::MalformedDer, "SignedData missing version");
  decodeSmallInteger(version.content);

  DerTlv digestAlgorithms;
  if (!sd.readExactTag(0x31, digestAlgorithms))
    throw pkiError(ErrorCode::MalformedDer, "SignedData missing digestAlgorithms");
  {
    DerReader algs(digestAlgorithms.content);
    std::size_t count = 0;
    while (!algs.eof()) {
      DerTlv alg;
      if (!algs.readTlv(alg) || alg.tag != 0x30)
        throw pkiError(ErrorCode::MalformedDer, "bad digestAlgorithm");
      std::string algOid = parseAlgorithmIdentifierOid(alg.full);
      if (count == 0) message.signer.digestAlgOid = algOid;
      ++count;
    }
    if (count == 0)
      throw pkiError(ErrorCode::MalformedDer, "empty digestAlgorithms");
  }

  DerTlv encapContentInfo;
  if (!sd.readExactTag(0x30, encapContentInfo))
    throw pkiError(ErrorCode::MalformedDer, "missing encapContentInfo");
  {
    DerReader eci(encapContentInfo.content);
    DerTlv eType;
    if (!eci.readExactTag(0x06, eType))
      throw pkiError(ErrorCode::MalformedDer, "encapContentInfo missing eContentType");
    message.encapContentOid = decodeOid(eType.content);
    if (!eci.eof()) {
      DerTlv eContentExplicit;
      if (!eci.readExactTag(0xA0, eContentExplicit))
        throw pkiError(ErrorCode::MalformedDer, "encapContent eContent wrong tag");
      DerReader octetWrapper(eContentExplicit.content);
      DerTlv eContentOctet;
      if (!octetWrapper.readExactTag(0x04, eContentOctet))
        throw pkiError(ErrorCode::MalformedDer, "eContent is not OCTET STRING");
      if (!octetWrapper.eof())
        throw pkiError(ErrorCode::MalformedDer, "trailing bytes in eContent");
      message.hasEContent = true;
      message.eContent = copyView(eContentOctet.content);
    }
  }

  bool signerInfoParsed = false;
  while (!sd.eof()) {
    DerTlv field;
    if (!sd.readTlv(field))
      throw pkiError(ErrorCode::MalformedDer, "truncated SignedData field");
    if (field.tag == 0xA0) {
      // certificates [0] IMPLICIT CertificateSet.
      DerReader certs(field.content);
      while (!certs.eof()) {
        DerTlv certTlv;
        if (!certs.readTlv(certTlv) || certTlv.tag != 0x30)
          throw pkiError(ErrorCode::MalformedDer, "bad certificate in bag");
        message.certificates.push_back(parseCertificate(certTlv.full));
      }
    } else if (field.tag == 0xA1) {
      // crls [1] — not needed for authorization; content already consumed.
    } else if (field.tag == 0x31) {
      DerReader signerInfos(field.content);
      std::size_t count = 0;
      while (!signerInfos.eof()) {
        DerTlv signerInfoTlv;
        if (!signerInfos.readTlv(signerInfoTlv) || signerInfoTlv.tag != 0x30)
          throw pkiError(ErrorCode::MalformedDer, "bad SignerInfo");
        if (count == 0) {
          parseSignerInfo(signerInfoTlv.full, message.signer);
          signerInfoParsed = true;
        } else {
          throw pkiError(ErrorCode::UnsupportedMessageType,
                         "multiple SignerInfo values are not supported");
        }
        ++count;
      }
      if (count == 0)
        throw pkiError(ErrorCode::MalformedDer, "empty signerInfos");
    } else {
      throw pkiError(ErrorCode::MalformedDer,
                     "unexpected SignedData field tag 0x" +
                         std::to_string(field.tag));
    }
  }

  if (!signerInfoParsed)
    throw pkiError(ErrorCode::MissingAttribute, "SignedData has no SignerInfo");

  populateScepFields(message);
  return message;
}

}  // namespace scep
