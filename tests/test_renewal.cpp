#include "test_framework.hpp"

#include "test_cases.hpp"
#include "test_helpers.hpp"

namespace scep_test {

using namespace scep;

// CA root + low-privilege device old certificate + fresh renewal CSR key.
struct RenewalScenario {
  TestCrypto crypto;
  TestKey caKey = crypto.makeKey(101);
  NameSpec caName = {{oid::COUNTRY, "CN"},
                     {oid::ORGANIZATION, "Campus-RA"},
                     {oid::COMMON_NAME, "campus-ra-ca"}};
  Bytes rootCertDer;

  TestKey oldKey = crypto.makeKey(102);
  NameSpec oldName = nameWithCn("router-low-01", "Campus-Access");
  std::vector<SanSpec> oldSans = {
      SanSpec::dns("router-low-01.example.net"),
      SanSpec::ipv4(10, 1, 1, 1)};
  std::uint64_t oldSerial = 0x123456789ABCDEF0ULL;
  Bytes oldCertDer;

  TestKey newKey = crypto.makeKey(103);
  NameSpec currentNewName;
  std::vector<SanSpec> currentNewSans;
  Bytes newCsrDer;
  std::string newTransactionId;

  NonceSeq nonces;
  std::int64_t now = kFixedNow;
  RaConfig config;
  std::vector<Bytes> certificateBag;

  RenewalScenario(std::int64_t oldNotAfter = civilToSeconds(2028, 1, 1),
                  std::int64_t renewalWindowDays = 400) {
    const std::int64_t validityStart = civilToSeconds(2025, 1, 1);
    const std::int64_t rootNotAfter = civilToSeconds(2035, 1, 1);
    config.renewalWindowSeconds = renewalWindowDays * 24 * 3600;

    CertSpec rootSpec;
    rootSpec.subject = caName;
    rootSpec.issuer = caName;
    rootSpec.subjectKey = caKey;
    rootSpec.issuerKey = caKey;
    rootSpec.serial = 1;
    rootSpec.notBefore = validityStart;
    rootSpec.notAfter = rootNotAfter;
    rootSpec.includeSanExtension = false;
    rootCertDer = buildCertDer(rootSpec);

    CertSpec oldSpec;
    oldSpec.subject = oldName;
    oldSpec.issuer = caName;
    oldSpec.subjectKey = oldKey;
    oldSpec.issuerKey = caKey;
    oldSpec.serial = oldSerial;
    oldSpec.notBefore = validityStart;
    oldSpec.notAfter = oldNotAfter;
    oldSpec.sans = oldSans;
    oldCertDer = buildCertDer(oldSpec);
    certificateBag.push_back(oldCertDer);

    rebuildCsr();
  }

  void rebuildCsr(bool tamperCommonName = false,
                  bool addCoreGatewaySan = false, bool removeSan = false) {
    currentNewName = oldName;
    currentNewSans = oldSans;
    if (tamperCommonName) {
      for (auto& attribute : currentNewName) {
        if (attribute.first == oid::COMMON_NAME)
          attribute.second = "core-gateway-01";
      }
    }
    if (addCoreGatewaySan)
      currentNewSans.push_back(SanSpec::dns("core-gateway.example.net"));
    if (removeSan) currentNewSans.clear();
    newCsrDer = buildCsrDer(newKey, currentNewName, currentNewSans, "");
    newTransactionId = sha256Hex(ByteView(newKey.spkiDer));
  }

  Bytes buildRenewalRequest(
      const Bytes& senderNonce, const TestKey* outerSigner = nullptr,
      int messageType = static_cast<int>(MessageType::PKCSReq)) {
    PkiMessageSpec spec;
    spec.messageType = messageType;
    spec.transactionId =
        Bytes(newTransactionId.begin(), newTransactionId.end());
    spec.senderNonce = senderNonce;
    spec.eContent = newCsrDer;
    spec.signerKey = outerSigner ? outerSigner : &oldKey;
    spec.certificateBag = &certificateBag;
    spec.sidKind = 0;
    spec.sidIssuer = caName;
    spec.sidSerial = oldSerial;
    return buildPkiMessageDer(spec);
  }

  void configureService(ScepRaService& service,
                        bool registerOldCertificate = true,
                        bool revoked = false,
                        bool addTrustAnchor = true) {
    service.setClock([this]() { return now; });
    if (addTrustAnchor)
      service.addTrustAnchorDer(ByteView(rootCertDer));
    if (registerOldCertificate)
      service.registerDeviceCertificateDer(ByteView(oldCertDer), revoked);
  }
};

// Scenario 2: legitimate old-certificate renewal succeeds end to end.
void test_renewal_happy_path() {
  RenewalScenario scenario;
  ScepRaService service(scenario.config, scenario.crypto.callbacks());
  scenario.configureService(service);

  Bytes renewalRequest = scenario.buildRenewalRequest(scenario.nonces.next());
  Decision decision = service.handlePkcsReq(ByteView(renewalRequest));
  SCEP_CHECK(decision.accepted);
  SCEP_CHECK_EQ(decision.code, ErrorCode::Ok);
  SCEP_CHECK_EQ(decision.flow, Decision::Flow::Renewal);
  SCEP_CHECK(decision.sanCanonical.count("dns:router-low-01.example.net") == 1);
  SCEP_CHECK(decision.sanCanonical.count("ip:10.1.1.1") == 1);
  SCEP_CHECK(decision.transactionId == scenario.newTransactionId);

  // The renewal transaction can be polled with the NEW CSR key.
  Bytes poll = buildPollDer(scenario.newKey, decision.transactionId,
                            scenario.nonces.next(),
                            decision.responseSenderNonce);
  Decision pollDecision = service.handleCertPoll(ByteView(poll));
  SCEP_CHECK(pollDecision.accepted);
  SCEP_CHECK_EQ(pollDecision.flow, Decision::Flow::CertPollPending);

  Bytes issuedCert = {0x30, 0x0A, 0x02, 0x01, 0x01, 0x30, 0x00};
  SCEP_CHECK(service.issuePending(decision.transactionId, issuedCert));
  Bytes issuedPoll = buildPollDer(scenario.newKey, decision.transactionId,
                                  scenario.nonces.next(),
                                  pollDecision.responseSenderNonce);
  Decision issuedDecision = service.handleCertPoll(ByteView(issuedPoll));
  SCEP_CHECK(issuedDecision.accepted);
  SCEP_CHECK_EQ(issuedDecision.flow, Decision::Flow::CertPollIssued);
  SCEP_CHECK_EQ(issuedDecision.issuedCertificate, issuedCert);

  // RFC 8894 RenewalReq (messageType 17) follows the same renewal path.
  RenewalScenario type17Scenario;
  ScepRaService type17Service(type17Scenario.config,
                             type17Scenario.crypto.callbacks());
  type17Scenario.configureService(type17Service);
  Bytes type17Request = type17Scenario.buildRenewalRequest(
      type17Scenario.nonces.next(), nullptr,
      static_cast<int>(MessageType::RenewalReq));
  Decision type17Decision =
      type17Service.handlePkcsReq(ByteView(type17Request));
  SCEP_CHECK(type17Decision.accepted);
  SCEP_CHECK_EQ(type17Decision.flow, Decision::Flow::Renewal);
}

// Scenario 6: tampering CN/SAN in the renewal CSR is rejected.
void test_renewal_san_tamper() {
  // Attack A: low-privilege old cert, CSR claims the core gateway CN.
  RenewalScenario cnTamperScenario;
  cnTamperScenario.rebuildCsr(true, false, false);
  ScepRaService cnService(cnTamperScenario.config,
                         cnTamperScenario.crypto.callbacks());
  cnTamperScenario.configureService(cnService);
  Bytes cnRequest =
      cnTamperScenario.buildRenewalRequest(cnTamperScenario.nonces.next());
  Decision cnDecision = cnService.handlePkcsReq(ByteView(cnRequest));
  SCEP_CHECK(!cnDecision.accepted);
  SCEP_CHECK_EQ(cnDecision.code, ErrorCode::IdentityMismatch);
  // No transaction state must be created for the spoofed identity.
  SCEP_CHECK(!cnService.pending()
                 .get(cnTamperScenario.newTransactionId)
                 .has_value());

  // Attack B: keep DN but add the core gateway SAN.
  RenewalScenario sanAddScenario;
  sanAddScenario.rebuildCsr(false, true, false);
  ScepRaService sanService(sanAddScenario.config,
                         sanAddScenario.crypto.callbacks());
  sanAddScenario.configureService(sanService);
  Bytes sanAddRequest =
      sanAddScenario.buildRenewalRequest(sanAddScenario.nonces.next());
  Decision sanAddDecision =
      sanService.handlePkcsReq(ByteView(sanAddRequest));
  SCEP_CHECK(!sanAddDecision.accepted);
  SCEP_CHECK_EQ(sanAddDecision.code, ErrorCode::IdentityMismatch);

  // Attack C: drop SAN entries that the old certificate carries.
  RenewalScenario sanDropScenario;
  sanDropScenario.rebuildCsr(false, false, true);
  ScepRaService dropService(sanDropScenario.config,
                           sanDropScenario.crypto.callbacks());
  sanDropScenario.configureService(dropService);
  Bytes sanDropRequest =
      sanDropScenario.buildRenewalRequest(sanDropScenario.nonces.next());
  Decision sanDropDecision =
      dropService.handlePkcsReq(ByteView(sanDropRequest));
  SCEP_CHECK(!sanDropDecision.accepted);
  SCEP_CHECK_EQ(sanDropDecision.code, ErrorCode::IdentityMismatch);

  // The attack request is cryptographically well-formed and signed by the
  // valid old key; the rejection is purely the identity authorization.
  PkiMessage parsedAttack = parsePkiMessage(ByteView(cnRequest));
  SCEP_CHECK_EQ(parsedAttack.messageType,
                static_cast<int>(MessageType::PKCSReq));
  SCEP_CHECK_EQ(parsedAttack.certificates.size(), 1u);
}

// Renewal boundary negatives: revocation, window, chain, unregistered signer.
void test_renewal_security_negatives() {
  // Revoked old certificate.
  RenewalScenario revokedScenario;
  ScepRaService revokedService(revokedScenario.config,
                             revokedScenario.crypto.callbacks());
  revokedScenario.configureService(revokedService, true, true, true);
  Decision revokedDecision = revokedService.handlePkcsReq(
      ByteView(revokedScenario.buildRenewalRequest(
          revokedScenario.nonces.next())));
  SCEP_CHECK(!revokedDecision.accepted);
  SCEP_CHECK_EQ(revokedDecision.code, ErrorCode::CertRevoked);

  // Outside the renewal window (window closes long before expiry).
  RenewalScenario windowScenario;
  windowScenario.config.renewalWindowSeconds = 24 * 3600;  // 1 day
  ScepRaService windowService(windowScenario.config,
                            windowScenario.crypto.callbacks());
  windowScenario.configureService(windowService);
  Decision windowDecision = windowService.handlePkcsReq(
      ByteView(windowScenario.buildRenewalRequest(
          windowScenario.nonces.next())));
  SCEP_CHECK(!windowDecision.accepted);
  SCEP_CHECK_EQ(windowDecision.code, ErrorCode::RenewalWindowClosed);

  // Expired old certificate.
  RenewalScenario expiredScenario(civilToSeconds(2026, 6, 1));
  ScepRaService expiredService(expiredScenario.config,
                             expiredScenario.crypto.callbacks());
  expiredScenario.configureService(expiredService);
  Decision expiredDecision = expiredService.handlePkcsReq(
      ByteView(expiredScenario.buildRenewalRequest(
          expiredScenario.nonces.next())));
  SCEP_CHECK(!expiredDecision.accepted);
  SCEP_CHECK_EQ(expiredDecision.code, ErrorCode::CertExpired);

  // Issuer not trusted / chain signature cannot be verified.
  RenewalScenario chainScenario;
  ScepRaService chainService(chainScenario.config,
                            chainScenario.crypto.callbacks());
  chainScenario.configureService(chainService, true, false, false);
  Decision chainDecision = chainService.handlePkcsReq(
      ByteView(chainScenario.buildRenewalRequest(
          chainScenario.nonces.next())));
  SCEP_CHECK(!chainDecision.accepted);
  SCEP_CHECK_EQ(chainDecision.code, ErrorCode::CertChainInvalid);

  // RenewalReq(17) signed by a certificate the RA does not know.
  RenewalScenario unknownSignerScenario;
  ScepRaService unknownSignerService(unknownSignerScenario.config,
                                     unknownSignerScenario.crypto.callbacks());
  unknownSignerScenario.configureService(unknownSignerService, false, false,
                                         true);
  Decision unknownSignerDecision = unknownSignerService.handlePkcsReq(
      ByteView(unknownSignerScenario.buildRenewalRequest(
          unknownSignerScenario.nonces.next(), nullptr,
          static_cast<int>(MessageType::RenewalReq))));
  SCEP_CHECK(!unknownSignerDecision.accepted);
  SCEP_CHECK_EQ(unknownSignerDecision.code, ErrorCode::UnknownSigner);

  // Runtime revocation checker can revoke the old certificate.
  RenewalScenario checkerScenario;
  ScepRaService checkerService(checkerScenario.config,
                             checkerScenario.crypto.callbacks());
  checkerScenario.configureService(checkerService);
  checkerService.setRevocationChecker(
      [](const Certificate&) { return true; });
  Decision checkerDecision = checkerService.handlePkcsReq(
      ByteView(checkerScenario.buildRenewalRequest(
          checkerScenario.nonces.next())));
  SCEP_CHECK(!checkerDecision.accepted);
  SCEP_CHECK_EQ(checkerDecision.code, ErrorCode::CertRevoked);
}

}  // namespace scep_test
