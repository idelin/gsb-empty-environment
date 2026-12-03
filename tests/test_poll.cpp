#include "test_framework.hpp"

#include "test_cases.hpp"
#include "test_helpers.hpp"

namespace scep_test {

using namespace scep;

// Scenario 3: PENDING transaction polling with key + nonce binding.
void test_pending_poll_flow() {
  FirstEnrollmentFixture fixture(31, "router-poll-01");
  ScepRaService service(RaConfig{}, fixture.crypto.callbacks());
  std::int64_t now = kFixedNow;
  service.setClock([&now]() { return now; });
  service.addChallengePassword(fixture.password);

  Decision enrollment = service.handlePkcsReq(ByteView(fixture.requestDer));
  SCEP_CHECK(enrollment.accepted);
  const std::string txId = enrollment.transactionId;
  const Bytes serverNonceN2 = enrollment.responseSenderNonce;

  // First CertPoll: recipientNonce echoes the RA PENDING CertRep nonce N2.
  Bytes pollSenderN3 = fixture.nonces.next();
  Bytes pollOne =
      buildPollDer(fixture.key, txId, pollSenderN3, serverNonceN2);
  Decision pollOneDecision = service.handleCertPoll(ByteView(pollOne));
  SCEP_CHECK(pollOneDecision.accepted);
  SCEP_CHECK_EQ(pollOneDecision.flow, Decision::Flow::CertPollPending);
  SCEP_CHECK(constantTimeEqual(
      ByteView(pollOneDecision.responseRecipientNonce),
      ByteView(pollSenderN3)));
  const Bytes serverNonceN4 = pollOneDecision.responseSenderNonce;
  SCEP_CHECK(!constantTimeEqual(ByteView(serverNonceN4),
                               ByteView(serverNonceN2)));

  // Second poll echoes the rotated server nonce N4.
  Bytes pollSenderN5 = fixture.nonces.next();
  Bytes pollTwo =
      buildPollDer(fixture.key, txId, pollSenderN5, serverNonceN4);
  Decision pollTwoDecision = service.handleCertPoll(ByteView(pollTwo));
  SCEP_CHECK(pollTwoDecision.accepted);
  SCEP_CHECK_EQ(pollTwoDecision.flow, Decision::Flow::CertPollPending);
  const Bytes serverNonceN6 = pollTwoDecision.responseSenderNonce;

  // Forged recipientNonce (spoofing the polling nonce chain).
  Bytes forgedRecipient(16, 0x77);
  Bytes forgedPoll =
      buildPollDer(fixture.key, txId, fixture.nonces.next(), forgedRecipient);
  Decision forgedDecision = service.handleCertPoll(ByteView(forgedPoll));
  SCEP_CHECK(!forgedDecision.accepted);
  SCEP_CHECK_EQ(forgedDecision.code, ErrorCode::NonceEchoMismatch);

  // Unknown transactionID.
  std::string unknownTx(64, '0');
  Bytes unknownPoll =
      buildPollDer(fixture.key, unknownTx, fixture.nonces.next(),
                   serverNonceN6);
  Decision unknownDecision = service.handleCertPoll(ByteView(unknownPoll));
  SCEP_CHECK(!unknownDecision.accepted);
  SCEP_CHECK_EQ(unknownDecision.code, ErrorCode::UnknownTransaction);

  // Poll signed by a different key than the transaction CSR key.
  TestKey otherKey = fixture.crypto.makeKey(77);
  Bytes keyMismatchPoll =
      buildPollDer(otherKey, txId, fixture.nonces.next(), serverNonceN6);
  Decision keyMismatchDecision =
      service.handleCertPoll(ByteView(keyMismatchPoll));
  SCEP_CHECK(!keyMismatchDecision.accepted);
  SCEP_CHECK_EQ(keyMismatchDecision.code,
                ErrorCode::TransactionKeyMismatch);

  // Replaying the exact first poll wire bytes hits the senderNonce cache.
  Decision replayPollDecision = service.handleCertPoll(ByteView(pollOne));
  SCEP_CHECK(!replayPollDecision.accepted);
  SCEP_CHECK_EQ(replayPollDecision.code, ErrorCode::NonceReplay);

  // RA approves and issues; the next matching poll retrieves the certificate.
  Bytes issuedCertificate = {0x30, 0x03, 0x02, 0x01, 0x01};
  SCEP_CHECK(service.issuePending(txId, issuedCertificate));
  Bytes issuedPoll =
      buildPollDer(fixture.key, txId, fixture.nonces.next(),
                   serverNonceN6);
  Decision issuedDecision = service.handleCertPoll(ByteView(issuedPoll));
  SCEP_CHECK(issuedDecision.accepted);
  SCEP_CHECK_EQ(issuedDecision.flow, Decision::Flow::CertPollIssued);
  SCEP_CHECK_EQ(issuedDecision.issuedCertificate, issuedCertificate);

  // A rejected transaction is no longer pollable (PENDING-only gate).
  FirstEnrollmentFixture rejectedFixture(32, "router-rejected-01");
  ScepRaService rejectedService(RaConfig{},
                                rejectedFixture.crypto.callbacks());
  rejectedService.setClock([&now]() { return now; });
  rejectedService.addChallengePassword(rejectedFixture.password);
  Decision rejectedEnrollment =
      rejectedService.handlePkcsReq(ByteView(rejectedFixture.requestDer));
  SCEP_CHECK(rejectedEnrollment.accepted);
  SCEP_CHECK(
      rejectedService.rejectPending(rejectedEnrollment.transactionId));
  Bytes rejectedPoll = buildPollDer(
      rejectedFixture.key, rejectedEnrollment.transactionId,
      rejectedFixture.nonces.next(),
      rejectedEnrollment.responseSenderNonce);
  Decision rejectedPollDecision =
      rejectedService.handleCertPoll(ByteView(rejectedPoll));
  SCEP_CHECK(!rejectedPollDecision.accepted);
  SCEP_CHECK_EQ(rejectedPollDecision.code,
                ErrorCode::TransactionNotPending);
}

}  // namespace scep_test
