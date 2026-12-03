#include "test_framework.hpp"

#include "test_cases.hpp"
#include "test_helpers.hpp"

namespace scep_test {

using namespace scep;

void test_sha256_and_der_primitives() {
  SCEP_CHECK_EQ(
      sha256Hex(ByteView("abc")),
      std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  SCEP_CHECK_EQ(
      sha256Hex(ByteView("")),
      std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

  Bytes encodedOid = encodeOid(oid::SCEP_TRANSACTION_ID);
  SCEP_CHECK_EQ(decodeOid(ByteView(encodedOid)),
                std::string(oid::SCEP_TRANSACTION_ID));
  SCEP_CHECK_EQ(decodeOid(encodeOid(oid::SUBJECT_ALT_NAME)),
                std::string(oid::SUBJECT_ALT_NAME));

  // Non-minimal long length (0x82 0x00 0x05) must be rejected.
  Bytes nonCanonicalLength = {0x30, 0x82, 0x00, 0x05, 0x02, 0x01,
                              0x01, 0x00, 0x00};
  DerReader badLengthReader{ByteView(nonCanonicalLength)};
  DerTlv badTlv;
  SCEP_CHECK(!badLengthReader.readTlv(badTlv));

  // Trailing bytes after the top-level TLV must be rejected.
  DerWriter writer;
  writer.writeSequence([](DerWriter& seq) { seq.writeInteger(1); });
  Bytes withTrailing = writer.take();
  withTrailing.push_back(0x00);
  DerReader trailingReader{ByteView(withTrailing)};
  DerTlv trailingTlv;
  SCEP_CHECK(!trailingReader.readOnlyTlv(0x30, trailingTlv));

  SCEP_CHECK_EQ(toHex(fromHex("00ff")), std::string("00ff"));
  SCEP_CHECK(fromHex("zz").empty());
  SCEP_CHECK(fromHex("abc").empty());  // odd length
  SCEP_CHECK(hexEqualsIgnoreCase("AbCd", ByteView(fromHex("abcd"))));
  SCEP_CHECK(!hexEqualsIgnoreCase("AbC0", ByteView(fromHex("abcd"))));

  SCEP_CHECK(isWeakAlgorithmOid(oid::SHA1_WITH_RSA));
  SCEP_CHECK(isWeakAlgorithmOid(oid::MD5_WITH_RSA));
  SCEP_CHECK(isWeakAlgorithmOid(oid::MD5));
  SCEP_CHECK(isWeakAlgorithmOid(oid::ECDSA_WITH_SHA1));
  SCEP_CHECK(!isWeakAlgorithmOid(oid::SHA256_WITH_RSA));
  SCEP_CHECK(isKnownStrongSignatureOid(oid::ECDSA_WITH_SHA256));
}

void test_pki_message_parsing_and_strictness() {
  TestCrypto crypto;
  TestKey signer = crypto.makeKey(1);
  NonceSeq nonces;

  auto buildTyped = [&](int type, bool rfcTextEncoding,
                        bool duplicateTx = false,
                        Bytes typeValueOverride = {}) {
    PkiMessageSpec spec;
    spec.messageType = type;
    spec.transactionId = Bytes(64, 'a');
    spec.transactionIdTextEncoded = rfcTextEncoding;
    spec.numericTextEncoded = rfcTextEncoding;
    spec.duplicateTransactionId = duplicateTx;
    spec.messageTypeValueOverride = std::move(typeValueOverride);
    spec.senderNonce = nonces.next();
    spec.includeRecipientNonce =
        (type == static_cast<int>(MessageType::CertRep) ||
         type == static_cast<int>(MessageType::CertPoll));
    spec.recipientNonce = nonces.next();
    if (type == static_cast<int>(MessageType::CertRep)) {
      spec.includePkiStatus = true;
      spec.pkiStatus = static_cast<int>(PkiStatus::Pending);
      spec.includeFailInfo = true;
      spec.failInfo = static_cast<int>(FailInfo::BadRequest);
    }
    spec.eContent = {0x01, 0x02, 0x03, 0x04};
    spec.signerKey = &signer;
    return buildPkiMessageDer(spec);
  };

  const int types[] = {
      static_cast<int>(MessageType::PKCSReq),
      static_cast<int>(MessageType::CertRep),
      static_cast<int>(MessageType::CertPoll),
      static_cast<int>(MessageType::GetCert),
      static_cast<int>(MessageType::GetCRL)};
  for (int type : types) {
    Bytes der = buildTyped(type, false);
    PkiMessage message = parsePkiMessage(ByteView(der));
    SCEP_CHECK(message.hasMessageType);
    SCEP_CHECK_EQ(message.messageType, type);
    SCEP_CHECK(message.hasTransactionId);
    SCEP_CHECK_EQ(message.transactionIdValue.size(), 64u);
    SCEP_CHECK(message.hasSenderNonce);
    SCEP_CHECK_EQ(message.senderNonce.size(), 16u);
    validateScepAttributes(message);  // must not throw
  }

  PkiMessage certRep = parsePkiMessage(ByteView(
      buildTyped(static_cast<int>(MessageType::CertRep), false)));
  SCEP_CHECK(certRep.hasPkiStatus);
  SCEP_CHECK_EQ(certRep.pkiStatus, static_cast<int>(PkiStatus::Pending));
  SCEP_CHECK(certRep.hasFailInfo);
  SCEP_CHECK_EQ(certRep.failInfo, static_cast<int>(FailInfo::BadRequest));
  SCEP_CHECK(certRep.hasRecipientNonce);
  SCEP_CHECK_EQ(certRep.recipientNonce.size(), 16u);

  // RFC 8894 text encoding (PrintableString decimal / text transactionID).
  Bytes rfcDer =
      buildTyped(static_cast<int>(MessageType::PKCSReq), true);
  PkiMessage rfcMessage = parsePkiMessage(ByteView(rfcDer));
  SCEP_CHECK_EQ(rfcMessage.messageType,
                static_cast<int>(MessageType::PKCSReq));
  SCEP_CHECK(rfcMessage.messageTypeTextEncoded);
  SCEP_CHECK_EQ(rfcMessage.transactionIdValue.size(), 64u);
  validateScepAttributes(rfcMessage);

  // Duplicate transactionID attribute -> DuplicateAttribute.
  Bytes duplicateDer = buildTyped(
      static_cast<int>(MessageType::PKCSReq), false, true);
  PkiMessage duplicateMessage = parsePkiMessage(ByteView(duplicateDer));
  bool duplicateRejected = false;
  try {
    validateScepAttributes(duplicateMessage);
  } catch (const ScepError& error) {
    duplicateRejected = error.code() == ErrorCode::DuplicateAttribute;
  }
  SCEP_CHECK(duplicateRejected);

  // Tag mismatch: messageType carried as BOOLEAN.
  DerWriter booleanTlv;
  booleanTlv.writeBoolean(true);
  Bytes badTagDer =
      buildTyped(static_cast<int>(MessageType::PKCSReq), false, false,
                 booleanTlv.take());
  bool tagRejected = false;
  try {
    parsePkiMessage(ByteView(badTagDer));
  } catch (const ScepError& error) {
    tagRejected = error.code() == ErrorCode::AttributeTagMismatch;
  }
  SCEP_CHECK(tagRejected);

  // Truncated package -> MalformedDer.
  Bytes validDer =
      buildTyped(static_cast<int>(MessageType::PKCSReq), false);
  Bytes truncated(validDer.begin(),
                  validDer.begin() + static_cast<long>(validDer.size() / 2));
  bool truncatedRejected = false;
  try {
    parsePkiMessage(ByteView(truncated));
  } catch (const ScepError& error) {
    truncatedRejected = error.code() == ErrorCode::MalformedDer;
  }
  SCEP_CHECK(truncatedRejected);

  // Garbage CSR -> CsrParseError.
  bool csrRejected = false;
  try {
    parseCsr(ByteView(Bytes{0x30, 0x05, 0x02, 0x01, 0x00, 0x04, 0x00}));
  } catch (const ScepError& error) {
    csrRejected = error.code() == ErrorCode::CsrParseError;
  }
  SCEP_CHECK(csrRejected);

  // Duplicate challengePassword attribute inside a CSR -> DuplicateAttribute.
  TestKey duplicateCsrKey = crypto.makeKey(2);
  Bytes duplicateCsr = buildCsrDer(
      duplicateCsrKey, nameWithCn("dup-attr"), {}, "pw",
      oid::SHA256_WITH_RSA, true, 0x0C, true);
  bool csrDuplicateRejected = false;
  try {
    parseCsr(ByteView(duplicateCsr));
  } catch (const ScepError& error) {
    csrDuplicateRejected = error.code() == ErrorCode::DuplicateAttribute;
  }
  SCEP_CHECK(csrDuplicateRejected);
}

}  // namespace scep_test
