#include "test_framework.hpp"

#include "test_cases.hpp"
#include "test_helpers.hpp"

namespace scep_test {

using namespace scep;

// Scenario 1: challengePassword is verified and consumed exactly once.
void test_challenge_password_single_use() {
  FirstEnrollmentFixture fixture(21, "router-otp-01");
  ScepRaService service(RaConfig{}, fixture.crypto.callbacks());
  std::int64_t now = kFixedNow;
  service.setClock([&now]() { return now; });
  service.addChallengePassword(fixture.password);

  Decision first = service.handlePkcsReq(ByteView(fixture.requestDer));
  SCEP_CHECK(first.accepted);
  SCEP_CHECK_EQ(first.code, ErrorCode::Ok);
  SCEP_CHECK_EQ(first.flow, Decision::Flow::FirstEnrollment);
  SCEP_CHECK_EQ(first.transactionId, fixture.transactionIdHex);
  SCEP_CHECK_EQ(first.responseRecipientNonce.size(), 16u);
  SCEP_CHECK_EQ(first.responseSenderNonce.size(), 16u);
  SCEP_CHECK(!constantTimeEqual(ByteView(first.responseSenderNonce),
                               ByteView(fixture.senderNonce)));
  SCEP_CHECK(service.pending().get(fixture.transactionIdHex).has_value());

  // Same CSR + same password, fresh senderNonce: the secret is already spent.
  Bytes secondNonce = fixture.nonces.next();
  Bytes secondRequest =
      fixture.rebuildRequest(secondNonce, fixture.password);
  Decision second = service.handlePkcsReq(ByteView(secondRequest));
  SCEP_CHECK(!second.accepted);
  SCEP_CHECK_EQ(second.code, ErrorCode::ChallengeConsumed);

  // Unknown / wrong password.
  Bytes wrongPasswordRequest =
      fixture.rebuildRequest(fixture.nonces.next(), "wrong-password");
  Decision wrong = service.handlePkcsReq(ByteView(wrongPasswordRequest));
  SCEP_CHECK(!wrong.accepted);
  SCEP_CHECK_EQ(wrong.code, ErrorCode::ChallengeMismatch);

  // CSR without challengePassword.
  TestKey passwordlessKey = fixture.crypto.makeKey(99);
  Bytes passwordlessCsr =
      buildCsrDer(passwordlessKey, nameWithCn("no-challenge"), {}, "");
  std::string passwordlessTx =
      sha256Hex(ByteView(passwordlessKey.spkiDer));
  PkiMessageSpec passwordlessSpec;
  passwordlessSpec.messageType = static_cast<int>(MessageType::PKCSReq);
  passwordlessSpec.transactionId =
      Bytes(passwordlessTx.begin(), passwordlessTx.end());
  passwordlessSpec.senderNonce = fixture.nonces.next();
  passwordlessSpec.eContent = passwordlessCsr;
  passwordlessSpec.signerKey = &passwordlessKey;
  Bytes passwordlessRequest = buildPkiMessageDer(passwordlessSpec);
  Decision missing =
      service.handlePkcsReq(ByteView(passwordlessRequest));
  SCEP_CHECK(!missing.accepted);
  SCEP_CHECK_EQ(missing.code, ErrorCode::ChallengeMissing);
}

// Scenario 4: transactionID must bind to SHA-256(CSR SPKI DER).
void test_transaction_id_binding() {
  FirstEnrollmentFixture fixture(41, "router-txid-01");
  ScepRaService service(RaConfig{}, fixture.crypto.callbacks());
  std::int64_t now = kFixedNow;
  service.setClock([&now]() { return now; });
  service.addChallengePassword(fixture.password);

  // transactionID taken from another key's SPKI (cross-key hijack attempt).
  TestKey otherKey = fixture.crypto.makeKey(42);
  std::string wrongTx = sha256Hex(ByteView(otherKey.spkiDer));
  Bytes wrongTxRequest = fixture.rebuildRequest(
      fixture.nonces.next(), fixture.password, &fixture.key,
      Bytes(wrongTx.begin(), wrongTx.end()));
  Decision wrongTxDecision =
      service.handlePkcsReq(ByteView(wrongTxRequest));
  SCEP_CHECK(!wrongTxDecision.accepted);
  SCEP_CHECK_EQ(wrongTxDecision.code, ErrorCode::TransactionIdMismatch);

  // Non-hex / wrong-length transactionID.
  Bytes nonHexTx(64, 'z');
  Bytes nonHexRequest = fixture.rebuildRequest(
      fixture.nonces.next(), fixture.password, &fixture.key, nonHexTx);
  Decision nonHexDecision =
      service.handlePkcsReq(ByteView(nonHexRequest));
  SCEP_CHECK_EQ(nonHexDecision.code, ErrorCode::TransactionIdMismatch);

  // Correct transactionID but tampered CSR signature -> POP failure.
  Bytes corruptedCsr = buildCsrDer(fixture.key, fixture.subject,
                                  fixture.sans, fixture.password,
                                  oid::SHA256_WITH_RSA, false);
  PkiMessageSpec corruptedSpec;
  corruptedSpec.messageType = static_cast<int>(MessageType::PKCSReq);
  corruptedSpec.transactionId =
      Bytes(fixture.transactionIdHex.begin(),
            fixture.transactionIdHex.end());
  corruptedSpec.senderNonce = fixture.nonces.next();
  corruptedSpec.eContent = corruptedCsr;
  corruptedSpec.signerKey = &fixture.key;
  Bytes corruptedRequest = buildPkiMessageDer(corruptedSpec);
  Decision popDecision =
      service.handlePkcsReq(ByteView(corruptedRequest));
  SCEP_CHECK(!popDecision.accepted);
  SCEP_CHECK_EQ(popDecision.code, ErrorCode::CsrSignatureInvalid);

  // MD5 / SHA-1 CSR signature algorithms are blocked.
  const std::string weakAlgorithms[] = {oid::SHA1_WITH_RSA,
                                       oid::MD5_WITH_RSA};
  for (const std::string& weakAlgorithm : weakAlgorithms) {
    Bytes weakCsr = buildCsrDer(fixture.key, fixture.subject, fixture.sans,
                               fixture.password, weakAlgorithm);
    PkiMessageSpec weakSpec;
    weakSpec.messageType = static_cast<int>(MessageType::PKCSReq);
    weakSpec.transactionId =
        Bytes(fixture.transactionIdHex.begin(),
              fixture.transactionIdHex.end());
    weakSpec.senderNonce = fixture.nonces.next();
    weakSpec.eContent = weakCsr;
    weakSpec.signerKey = &fixture.key;
    Bytes weakRequest = buildPkiMessageDer(weakSpec);
    Decision weakDecision =
        service.handlePkcsReq(ByteView(weakRequest));
    SCEP_CHECK(!weakDecision.accepted);
    SCEP_CHECK_EQ(weakDecision.code, ErrorCode::WeakAlgorithm);
  }
}

// Scenario 5: dual-nonce replay protection and CertRep echo policy.
void test_dual_nonce_replay() {
  FirstEnrollmentFixture fixture(51, "router-nonce-01");
  ScepRaService service(RaConfig{}, fixture.crypto.callbacks());
  std::int64_t now = kFixedNow;
  service.setClock([&now]() { return now; });
  service.addChallengePassword(fixture.password);

  Decision first = service.handlePkcsReq(ByteView(fixture.requestDer));
  SCEP_CHECK(first.accepted);

  // Replaying the historical PKCSReq byte-for-byte is rejected.
  Decision replay = service.handlePkcsReq(ByteView(fixture.requestDer));
  SCEP_CHECK(!replay.accepted);
  SCEP_CHECK_EQ(replay.code, ErrorCode::NonceReplay);

  // PKCSReq must not carry recipientNonce.
  PkiMessageSpec withRecipientSpec;
  withRecipientSpec.messageType = static_cast<int>(MessageType::PKCSReq);
  withRecipientSpec.transactionId =
      Bytes(fixture.transactionIdHex.begin(),
            fixture.transactionIdHex.end());
  withRecipientSpec.senderNonce = fixture.nonces.next();
  withRecipientSpec.includeRecipientNonce = true;
  withRecipientSpec.recipientNonce = fixture.nonces.next();
  withRecipientSpec.eContent = fixture.csrDer;
  withRecipientSpec.signerKey = &fixture.key;
  Bytes withRecipient = buildPkiMessageDer(withRecipientSpec);
  Decision recipientDecision =
      service.handlePkcsReq(ByteView(withRecipient));
  SCEP_CHECK(!recipientDecision.accepted);
  SCEP_CHECK_EQ(recipientDecision.code,
                ErrorCode::RecipientNoncePresent);

  // senderNonce must be exactly 16 bytes.
  const std::size_t badLengths[] = {15u, 17u};
  for (std::size_t badLength : badLengths) {
    PkiMessageSpec badLengthSpec;
    badLengthSpec.messageType = static_cast<int>(MessageType::PKCSReq);
    badLengthSpec.transactionId =
        Bytes(fixture.transactionIdHex.begin(),
              fixture.transactionIdHex.end());
    badLengthSpec.senderNonce = Bytes(badLength, 0x03);
    badLengthSpec.eContent = fixture.csrDer;
    badLengthSpec.signerKey = &fixture.key;
    Bytes badLengthRequest = buildPkiMessageDer(badLengthSpec);
    Decision lengthDecision =
        service.handlePkcsReq(ByteView(badLengthRequest));
    SCEP_CHECK(!lengthDecision.accepted);
    SCEP_CHECK_EQ(lengthDecision.code, ErrorCode::InvalidNonceLength);
  }

  // CertRep nonce echo rules (RA response-side guard).
  TestKey raKey = fixture.crypto.makeKey(52);
  const Bytes requestSenderNonce = fixture.senderNonce;
  auto buildCertRep = [&](const Bytes& recipientNonce,
                          const Bytes& senderNonce) {
    PkiMessageSpec repSpec;
    repSpec.messageType = static_cast<int>(MessageType::CertRep);
    repSpec.transactionId =
        Bytes(fixture.transactionIdHex.begin(),
              fixture.transactionIdHex.end());
    repSpec.senderNonce = senderNonce;
    repSpec.includeRecipientNonce = true;
    repSpec.recipientNonce = recipientNonce;
    repSpec.includePkiStatus = true;
    repSpec.pkiStatus = static_cast<int>(PkiStatus::Pending);
    repSpec.eContent = {};
    repSpec.signerKey = &raKey;
    return buildPkiMessageDer(repSpec);
  };

  Bytes serverNonce = fixture.nonces.next();
  Bytes validCertRep = buildCertRep(requestSenderNonce, serverNonce);
  Decision validRepDecision = ScepRaService::validateCertRepNonces(
      ByteView(requestSenderNonce),
      parsePkiMessage(ByteView(validCertRep)));
  SCEP_CHECK(validRepDecision.accepted);

  Bytes tamperedEcho = requestSenderNonce;
  tamperedEcho[0] ^= 0xFF;
  Bytes badEchoCertRep =
      buildCertRep(tamperedEcho, fixture.nonces.next());
  Decision badEchoDecision = ScepRaService::validateCertRepNonces(
      ByteView(requestSenderNonce),
      parsePkiMessage(ByteView(badEchoCertRep)));
  SCEP_CHECK(!badEchoDecision.accepted);
  SCEP_CHECK_EQ(badEchoDecision.code, ErrorCode::NonceEchoMismatch);

  Bytes shortServerNonce(15, 0x09);
  Bytes shortNonceCertRep =
      buildCertRep(requestSenderNonce, shortServerNonce);
  Decision shortNonceDecision = ScepRaService::validateCertRepNonces(
      ByteView(requestSenderNonce),
      parsePkiMessage(ByteView(shortNonceCertRep)));
  SCEP_CHECK(!shortNonceDecision.accepted);
  SCEP_CHECK_EQ(shortNonceDecision.code, ErrorCode::InvalidNonceLength);

  Bytes reusedServerNonceCertRep =
      buildCertRep(requestSenderNonce, requestSenderNonce);
  Decision reusedNonceDecision = ScepRaService::validateCertRepNonces(
      ByteView(requestSenderNonce),
      parsePkiMessage(ByteView(reusedServerNonceCertRep)));
  SCEP_CHECK(!reusedNonceDecision.accepted);
  SCEP_CHECK_EQ(reusedNonceDecision.code, ErrorCode::NonceEchoMismatch);
}

}  // namespace scep_test
