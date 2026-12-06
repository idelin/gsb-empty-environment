#include "test_framework.hpp"

#include "cmc_verify/cmc_build.hpp"
#include "cmc_verify/cmc.hpp"
#include "cmc_verify/replay.hpp"
#include "cmc_verify/verifier.hpp"

#include <atomic>
#include <thread>
#include <vector>

using namespace cmc_verify;
using namespace cmc_verify::build;

namespace {

constexpr const char* kSecret = "CMC-RA-SHARED-SECRET-0001";

// Fixed P-256 SubjectPublicKeyInfo DER (independent Node-generated constant).
constexpr const char* kFixedSpkiHex =
    "3059301306072a8648ce3d020106082a8648ce3d030107034200040589e0dbd8b273357f"
    "137abd1e42ef321ab5082fc22608fa9c8f12c165d1b5eb6ed2c4d78c0ff3895115077313"
    "eb98cbaa5073d6f330d4dd4ad2ba2a3b33807b";

constexpr const char* kSenderNonceHex =
    "112233445566778899aabbccddeeff00112233445566778899aabbccddeeff01";

// Node-computed cross-oracle constants for K = SHA256(secret) and
// HMAC-SHA256(K, R || SPKI).
constexpr const char* kDerivedKeyHex =
    "9bd8f5f75baa74bd1cd8f1a6cbd8bd50eed98846b9f319d145590ad34a75322a";
constexpr const char* kPopWitnessHex =
    "114b98da9c74c0f012ce505d1eac69721647c38709cd0656449035e1152e15be";

const Oid& ecdsaSha256Oid() {
  static const Oid oid = Oid::fromDotted("1.2.840.10045.4.3.2");
  return oid;
}

struct Bundle {
  Bytes spki;
  Bytes senderNonce;
  Bytes random;
  Bytes reqSeq;
  Bytes identityProof;
  Bytes popWitness;
  std::uint64_t transactionId = 1000000001ULL;
};

Bytes randomR() {
  Bytes r(32);
  for (std::size_t i = 0; i < r.size(); ++i) r[i] = static_cast<Byte>(i + 1);
  return r;
}

Bytes rebuildReqSeq(const Bytes& spki) {
  const Bytes dummySignature(64, 0x55);
  const Bytes csr =
      buildPkcs10CertificationRequest(ByteSpan(spki.data(), spki.size()),
                                        ecdsaSha256Oid(),
                                        ByteSpan(dummySignature.data(),
                                                 dummySignature.size()));
  const Bytes tcr = taggedTcrImplicit(ByteSpan(csr.data(), csr.size()));
  return requestSequence(std::vector<Bytes>{tcr});
}

Bundle makeBundle(const std::string& secret = kSecret) {
  Bundle b;
  b.spki = hexDecode(kFixedSpkiHex);
  b.senderNonce = hexDecode(kSenderNonceHex);
  b.random = randomR();
  b.reqSeq = rebuildReqSeq(b.spki);
  b.identityProof =
      computeIdentityProofV2(secret, ByteSpan(b.reqSeq.data(), b.reqSeq.size()));
  b.popWitness = computePopLinkWitnessV2(
      secret, ByteSpan(b.random.data(), b.random.size()),
      ByteSpan(b.spki.data(), b.spki.size()));
  return b;
}

AlgorithmIdentifier sha256AlgId() {
  return AlgorithmIdentifier{oids::sha256(), Bytes{}, false};
}

AlgorithmIdentifier hmacSha256AlgId() {
  return AlgorithmIdentifier{oids::hmacSha256(), Bytes{}, false};
}

Bytes octetStringTlv(const Bytes& value) {
  Writer w;
  w.writeOctetString(ByteSpan(value.data(), value.size()));
  return w.take();
}

std::vector<Bytes> standardControls(const Bundle& b,
                                   const AlgorithmIdentifier& idHash = sha256AlgId(),
                                   const AlgorithmIdentifier& idMac = hmacSha256AlgId(),
                                   const AlgorithmIdentifier& popKeyGen = sha256AlgId(),
                                   const AlgorithmIdentifier& popMac = hmacSha256AlgId(),
                                   const Bytes* identityProofOverride = nullptr,
                                   const Bytes* popWitnessOverride = nullptr) {
  const Bytes& proof = identityProofOverride ? *identityProofOverride : b.identityProof;
  const Bytes& witness = popWitnessOverride ? *popWitnessOverride : b.popWitness;
  std::vector<Bytes> controls;
  controls.push_back(transactionIdControl(b.transactionId));
  controls.push_back(nonceControl(oids::senderNonce(),
                                 ByteSpan(b.senderNonce.data(), b.senderNonce.size())));
  const Bytes regInfoValue = utf8Bytes("registration-info=cmc-full-request");
  controls.push_back(opaqueControl(
      oids::regInfo(), octetStringTlv(regInfoValue)));
  controls.push_back(identityProofV2Control(idHash, idMac,
                                           ByteSpan(proof.data(), proof.size())));
  controls.push_back(opaqueControl(
      oids::popLinkRandom(),
      octetStringTlv(b.random)));
  controls.push_back(popLinkWitnessV2Control(
      popKeyGen, popMac, ByteSpan(witness.data(), witness.size())));
  return controls;
}

Bytes assembleRequest(const Bundle& b, const std::vector<Bytes>& controls) {
  return pkiData(controls, ByteSpan(b.reqSeq.data(), b.reqSeq.size()));
}

RequestPolicy defaultPolicy(ReplayTable* table) {
  RequestPolicy policy;
  policy.sharedSecret = kSecret;
  policy.replayTable = table;
  return policy;
}

Bytes buildMatchingResponse(const Bundle& /*b*/, const Bytes& echoNonce,
                            std::uint64_t txn) {
  const Bytes raSenderNonce(32, 0x77);
  std::vector<Bytes> controls;
  controls.push_back(transactionIdControl(txn));
  controls.push_back(nonceControl(
      oids::recipientNonce(), ByteSpan(echoNonce.data(), echoNonce.size())));
  controls.push_back(nonceControl(
      oids::senderNonce(),
      ByteSpan(raSenderNonce.data(), raSenderNonce.size())));
  return pkiResponse(controls);
}

}  // namespace

TEST(builtin_vectors_match_independent_node_oracle) {
  CHECK_HEX_EQ(deriveSharedMacKey(kSecret), kDerivedKeyHex);
  const Bundle b = makeBundle();
  CHECK_HEX_EQ(b.popWitness, kPopWitnessHex);
  // Formula sensitivity: changing R or SPKI changes the witness.
  Bytes otherRandom = b.random;
  otherRandom[0] ^= 0x01;
  CHECK(computePopLinkWitnessV2(kSecret, ByteSpan(otherRandom.data(), otherRandom.size()),
                                ByteSpan(b.spki.data(), b.spki.size())) != b.popWitness);
  Bytes otherSpki = b.spki;
  otherSpki[otherSpki.size() - 1] ^= 0x01;
  CHECK(computePopLinkWitnessV2(kSecret, ByteSpan(b.random.data(), b.random.size()),
                                ByteSpan(otherSpki.data(), otherSpki.size())) !=
        b.popWitness);
}

TEST(full_valid_request_and_response_verify) {
  const Bundle b = makeBundle();
  const Bytes requestDer = assembleRequest(b, standardControls(b));

  Result<CmcMessage> request = parsePkiData(ByteSpan(requestDer.data(), requestDer.size()));
  CHECK(request.ok());
  if (!request.ok()) {
    std::cerr << "parse error: " << request.error.message() << "\n";
    return;
  }
  CHECK_EQ(request->controls.size(), 6u);
  CHECK(request->hasTransactionId);
  CHECK_EQ(request->transactionId, b.transactionId);
  CHECK(request->hasSenderNonce);
  CHECK(cmc_verify::constantTimeEqual(request->senderNonce, b.senderNonce));
  CHECK(request->hasPopLinkRandom);
  CHECK(request->hasIdentityProofV2);
  CHECK(request->hasPopLinkWitnessV2);
  CHECK(request->hasRegInfo);
  CHECK_EQ(request->spkiTlvs.size(), 1u);
  CHECK(cmc_verify::constantTimeEqual(request->spkiTlvs[0], b.spki));
  CHECK_EQ(request->reqSequenceTlv.size(), b.reqSeq.size());

  ReplayTable table;
  VerifyReport report = verifyRequest(*request, defaultPolicy(&table));
  CHECK(report.ok);
  if (!report.ok) {
    std::cerr << "verify failed: " << report.message() << "\n";
  }
  CHECK(report.identityProofOk);
  CHECK(report.popLinkOk);
  CHECK(report.replayAccepted);
  CHECK_EQ(table.size(), 1u);

  const Bytes responseDer = buildMatchingResponse(b, b.senderNonce, b.transactionId);
  Result<CmcMessage> response =
      parsePkiResponse(ByteSpan(responseDer.data(), responseDer.size()));
  CHECK(response.ok());
  if (response.ok()) {
    VerifyReport corr = verifyResponse(*request, *response);
    CHECK(corr.ok);
    if (!corr.ok) std::cerr << "response verify: " << corr.message() << "\n";
    CHECK(response->hasRecipientNonce);
    CHECK(cmc_verify::constantTimeEqual(response->recipientNonce, b.senderNonce));
  }
}

TEST(duplicate_control_oid_is_rejected) {
  const Bundle b = makeBundle();
  std::vector<Bytes> controls;
  controls.push_back(transactionIdControl(b.transactionId));
  controls.push_back(transactionIdControl(b.transactionId));  // duplicate
  const Bytes der = assembleRequest(b, controls);
  Result<CmcMessage> parsed = parsePkiData(ByteSpan(der.data(), der.size()));
  CHECK(!parsed.ok());
  CHECK_EQ(parsed.error.code, CmcError::DuplicateControl);
}

TEST(indefinite_and_oob_encodings_are_rejected_at_codec) {
  const Bytes indefinite = {0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00};
  Result<CmcMessage> p1 =
      parsePkiData(ByteSpan(indefinite.data(), indefinite.size()));
  CHECK(!p1.ok());
  CHECK_EQ(p1.error.code, CmcError::IndefiniteLength);

  const Bytes oob = {0x30, 0x82, 0xff, 0xff, 0x02, 0x01, 0x01};
  Result<CmcMessage> p2 = parsePkiData(ByteSpan(oob.data(), oob.size()));
  CHECK(!p2.ok());
  CHECK_EQ(p2.error.code, CmcError::LengthOutOfBounds);

  const Bundle b = makeBundle();
  Bytes valid = assembleRequest(b, standardControls(b));
  Bytes trailing = valid;
  trailing.push_back(0x00);
  Result<CmcMessage> p3 =
      parsePkiData(ByteSpan(trailing.data(), trailing.size()));
  CHECK(!p3.ok());
  CHECK_EQ(p3.error.code, CmcError::TrailingBytes);

  Bytes badLength = valid;
  // Outer PKIData uses long-form length 30 82 xx yy; inflate it.
  CHECK_EQ(badLength[0], 0x30);
  CHECK_EQ(badLength[1], 0x82);
  badLength[2] = 0xFF;
  badLength[3] = 0xFF;
  Result<CmcMessage> p4 =
      parsePkiData(ByteSpan(badLength.data(), badLength.size()));
  CHECK(!p4.ok());
  CHECK_EQ(p4.error.code, CmcError::LengthOutOfBounds);
}

TEST(tampered_identity_proof_and_wrong_key_are_blocked) {
  const Bundle b = makeBundle();
  Bundle badProof = b;
  badProof.identityProof[0] ^= 0xFF;
  const Bytes der = assembleRequest(badProof, standardControls(badProof));
  Result<CmcMessage> parsed = parsePkiData(ByteSpan(der.data(), der.size()));
  CHECK(parsed.ok());
  ReplayTable table;
  VerifyReport report = verifyRequest(*parsed, defaultPolicy(&table));
  CHECK(!report.ok);
  CHECK_EQ(report.code, CmcError::IdentityProofMismatch);

  RequestPolicy wrongKey = defaultPolicy(&table);
  wrongKey.sharedSecret = "a-different-registration-key";
  const Bundle good = makeBundle();
  const Bytes goodDer = assembleRequest(good, standardControls(good));
  Result<CmcMessage> goodParsed =
      parsePkiData(ByteSpan(goodDer.data(), goodDer.size()));
  VerifyReport wrong = verifyRequest(*goodParsed, wrongKey);
  CHECK(!wrong.ok);
  CHECK_EQ(wrong.code, CmcError::IdentityProofMismatch);
  CHECK_EQ(table.size(), 0u);  // crypto failure must not consume replay slot
}

TEST(witness_swap_between_controls_is_blocked) {
  const Bundle b = makeBundle();
  const Bytes swappedWitness = b.identityProof;  // move identity value into pop slot
  const Bytes der = assembleRequest(
      b, standardControls(b, sha256AlgId(), hmacSha256AlgId(), sha256AlgId(),
                           hmacSha256AlgId(), nullptr, &swappedWitness));
  Result<CmcMessage> parsed = parsePkiData(ByteSpan(der.data(), der.size()));
  CHECK(parsed.ok());
  ReplayTable table;
  VerifyReport report = verifyRequest(*parsed, defaultPolicy(&table));
  CHECK(!report.ok);
  CHECK_EQ(report.code, CmcError::PopLinkWitnessMismatch);
}

TEST(inner_public_key_substitution_breaks_pop_link) {
  // Attacker swaps the CSR public key but keeps the old popLinkWitness.
  // The identity proof is regenerated over the new reqSequence to isolate the
  // POP-link binding layer (in a real attack the shared-key identity proof
  // would also fail first).
  Bundle b = makeBundle();
  Bundle swapped = b;
  swapped.spki = b.spki;
  swapped.spki[swapped.spki.size() - 1] ^= 0x01;
  swapped.reqSeq = rebuildReqSeq(swapped.spki);
  swapped.identityProof = computeIdentityProofV2(
      kSecret, ByteSpan(swapped.reqSeq.data(), swapped.reqSeq.size()));
  // swapped.popWitness intentionally stays the witness for the original SPKI.
  const Bytes der = assembleRequest(swapped, standardControls(swapped));
  Result<CmcMessage> parsed = parsePkiData(ByteSpan(der.data(), der.size()));
  CHECK(parsed.ok());
  CHECK_EQ(parsed->spkiTlvs.size(), 1u);
  CHECK(!cmc_verify::constantTimeEqual(parsed->spkiTlvs[0], b.spki));
  ReplayTable table;
  VerifyReport report = verifyRequest(*parsed, defaultPolicy(&table));
  CHECK(!report.ok);
  CHECK_EQ(report.code, CmcError::PopLinkWitnessMismatch);
}

TEST(algorithm_downgrade_to_sha1_is_blocked) {
  const Bundle b = makeBundle();
  AlgorithmIdentifier sha1{oids::sha1(), Bytes{}, false};
  AlgorithmIdentifier hmacSha1{oids::hmacSha1(), Bytes{}, false};

  // identityProofV2 claiming SHA-1/HMAC-SHA1.
  const Bytes proof32(32, 0x01);
  std::vector<Bytes> idControls = standardControls(b, sha1, hmacSha1);
  // Replace the identity control (index 3) with a downgraded one carrying bytes.
  idControls[3] = identityProofV2Control(sha1, hmacSha1,
                                          ByteSpan(proof32.data(), proof32.size()));
  const Bytes idDer = assembleRequest(b, idControls);
  Result<CmcMessage> idParsed = parsePkiData(ByteSpan(idDer.data(), idDer.size()));
  CHECK(idParsed.ok());
  VerifyReport idReport = verifyRequest(*idParsed, defaultPolicy(nullptr));
  CHECK(!idReport.ok);
  CHECK_EQ(idReport.code, CmcError::UnsupportedAlgorithm);

  // popLinkWitnessV2 claiming SHA-1/HMAC-SHA1.
  std::vector<Bytes> popControls = standardControls(b, sha256AlgId(), hmacSha256AlgId(),
                                                    sha1, hmacSha1);
  popControls[5] = popLinkWitnessV2Control(sha1, hmacSha1,
                                            ByteSpan(proof32.data(), proof32.size()));
  const Bytes popDer = assembleRequest(b, popControls);
  Result<CmcMessage> popParsed = parsePkiData(ByteSpan(popDer.data(), popDer.size()));
  CHECK(popParsed.ok());
  VerifyReport popReport = verifyRequest(*popParsed, defaultPolicy(nullptr));
  CHECK(!popReport.ok);
  CHECK_EQ(popReport.code, CmcError::UnsupportedAlgorithm);

  // Unknown algorithm OID is also rejected.
  const Oid unknown = Oid::fromDotted("1.2.3.4.5.6.7.8.9");
  AlgorithmIdentifier unknownAlg{unknown, Bytes{}, false};
  std::vector<Bytes> unknownControls =
      standardControls(b, unknownAlg, hmacSha256AlgId());
  unknownControls[3] = identityProofV2Control(
      unknownAlg, hmacSha256AlgId(), ByteSpan(proof32.data(), proof32.size()));
  const Bytes unknownDer = assembleRequest(b, unknownControls);
  Result<CmcMessage> unknownParsed =
      parsePkiData(ByteSpan(unknownDer.data(), unknownDer.size()));
  CHECK(unknownParsed.ok());
  VerifyReport unknownReport = verifyRequest(*unknownParsed, defaultPolicy(nullptr));
  CHECK(!unknownReport.ok);
  CHECK_EQ(unknownReport.code, CmcError::UnsupportedAlgorithm);
}

TEST(missing_required_controls_are_blocked) {
  const Bundle b = makeBundle();
  // Drop identityProofV2 control (index 3 in standardControls).
  std::vector<Bytes> controls = standardControls(b);
  controls.erase(controls.begin() + 3);
  const Bytes der = assembleRequest(b, controls);
  Result<CmcMessage> parsed = parsePkiData(ByteSpan(der.data(), der.size()));
  CHECK(parsed.ok());
  VerifyReport report = verifyRequest(*parsed, defaultPolicy(nullptr));
  CHECK(!report.ok);
  CHECK_EQ(report.code, CmcError::MissingControl);

  RequestPolicy permissive = defaultPolicy(nullptr);
  permissive.requireIdentityProofV2 = false;
  permissive.requirePopLinkWitnessV2 = false;
  permissive.requirePopLinkRandom = false;
  // With the proof controls gone but nonces/txn present, verification of the
  // remaining checks succeeds (policy explicitly opts out).
  VerifyReport relaxed = verifyRequest(*parsed, permissive);
  CHECK(relaxed.ok);
  if (!relaxed.ok) std::cerr << relaxed.message() << "\n";
}

TEST(replay_table_blocks_duplicate_transaction_nonce_pair) {
  const Bundle b = makeBundle();
  const Bytes der = assembleRequest(b, standardControls(b));
  Result<CmcMessage> parsed = parsePkiData(ByteSpan(der.data(), der.size()));
  CHECK(parsed.ok());
  ReplayTable table;
  VerifyReport first = verifyRequest(*parsed, defaultPolicy(&table));
  CHECK(first.ok);
  VerifyReport second = verifyRequest(*parsed, defaultPolicy(&table));
  CHECK(!second.ok);
  CHECK_EQ(second.code, CmcError::ReplayDetected);
  CHECK_EQ(table.size(), 1u);

  // Same transactionId but a fresh senderNonce is a distinct one-time key.
  Bundle b2 = makeBundle();
  b2.senderNonce = hexDecode(
      "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff02");
  b2.reqSeq = rebuildReqSeq(b2.spki);
  b2.identityProof = computeIdentityProofV2(
      kSecret, ByteSpan(b2.reqSeq.data(), b2.reqSeq.size()));
  b2.popWitness = computePopLinkWitnessV2(
      kSecret, ByteSpan(b2.random.data(), b2.random.size()),
      ByteSpan(b2.spki.data(), b2.spki.size()));
  const Bytes der2 = assembleRequest(b2, standardControls(b2));
  Result<CmcMessage> parsed2 = parsePkiData(ByteSpan(der2.data(), der2.size()));
  CHECK(parsed2.ok());
  VerifyReport third = verifyRequest(*parsed2, defaultPolicy(&table));
  CHECK(third.ok);
  CHECK_EQ(table.size(), 2u);
}

TEST(replay_table_is_thread_safe) {
  ReplayTable table;
  const Bytes txn = hexDecode("3b9aca01");
  const Bytes nonce(32, 0x01);
  ReplayKey key{txn, nonce};
  std::atomic<int> accepted{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 200; ++i) {
        if (table.checkAndRecord(key)) ++accepted;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(accepted.load(), 1);
  CHECK_EQ(table.size(), 1u);
}

TEST(response_nonce_and_transaction_correlation) {
  const Bundle a = makeBundle();
  const Bytes reqDerA = assembleRequest(a, standardControls(a));
  Result<CmcMessage> reqA = parsePkiData(ByteSpan(reqDerA.data(), reqDerA.size()));
  CHECK(reqA.ok());

  // Correct echo.
  const Bytes okResp = buildMatchingResponse(a, a.senderNonce, a.transactionId);
  Result<CmcMessage> respOk = parsePkiResponse(ByteSpan(okResp.data(), okResp.size()));
  CHECK(respOk.ok());
  CHECK(verifyResponse(*reqA, *respOk).ok);

  // Wrong recipientNonce echo.
  Bytes wrongEcho = a.senderNonce;
  wrongEcho[0] ^= 0x01;
  const Bytes badNonceResp = buildMatchingResponse(a, wrongEcho, a.transactionId);
  Result<CmcMessage> respBadNonce =
      parsePkiResponse(ByteSpan(badNonceResp.data(), badNonceResp.size()));
  CHECK(respBadNonce.ok());
  VerifyReport nonceReport = verifyResponse(*reqA, *respBadNonce);
  CHECK(!nonceReport.ok);
  CHECK_EQ(nonceReport.code, CmcError::RecipientNonceMismatch);

  // Wrong transactionId.
  const Bytes badTxnResp = buildMatchingResponse(a, a.senderNonce, a.transactionId + 1);
  Result<CmcMessage> respBadTxn =
      parsePkiResponse(ByteSpan(badTxnResp.data(), badTxnResp.size()));
  CHECK(respBadTxn.ok());
  VerifyReport txnReport = verifyResponse(*reqA, *respBadTxn);
  CHECK(!txnReport.ok);
  CHECK_EQ(txnReport.code, CmcError::TransactionIdMismatch);

  // Cross-transaction confusion: response for a distinct transaction B
  // checked against request A.
  Bundle b = makeBundle();
  b.transactionId = 2000000099ULL;
  b.senderNonce = hexDecode(
      "222233445566778899aabbccddeeff00112233445566778899aabbccddeeff02");
  b.identityProof = computeIdentityProofV2(
      kSecret, ByteSpan(b.reqSeq.data(), b.reqSeq.size()));
  b.popWitness = computePopLinkWitnessV2(
      kSecret, ByteSpan(b.random.data(), b.random.size()),
      ByteSpan(b.spki.data(), b.spki.size()));
  const Bytes reqDerB = assembleRequest(b, standardControls(b));
  Result<CmcMessage> reqB = parsePkiData(ByteSpan(reqDerB.data(), reqDerB.size()));
  CHECK(reqB.ok());
  const Bytes respForB = buildMatchingResponse(b, b.senderNonce, b.transactionId);
  Result<CmcMessage> respB = parsePkiResponse(ByteSpan(respForB.data(), respForB.size()));
  CHECK(respB.ok());
  VerifyReport cross = verifyResponse(*reqA, *respB);
  CHECK(!cross.ok);
  CHECK(cross.code == CmcError::TransactionIdMismatch ||
        cross.code == CmcError::RecipientNonceMismatch);

  // Response without recipientNonce.
  std::vector<Bytes> onlyTxn{transactionIdControl(a.transactionId)};
  const Bytes missingNonceResp = pkiResponse(onlyTxn);
  Result<CmcMessage> respMissing =
      parsePkiResponse(ByteSpan(missingNonceResp.data(), missingNonceResp.size()));
  CHECK(respMissing.ok());
  VerifyReport missingReport = verifyResponse(*reqA, *respMissing);
  CHECK(!missingReport.ok);
  CHECK_EQ(missingReport.code, CmcError::MissingControl);
}

TEST(cms_signed_data_envelope_unwraps_to_pkidata) {
  const Bundle b = makeBundle();
  const Bytes requestDer = assembleRequest(b, standardControls(b));
  const Bytes cms = cmsSignedDataEnvelope(
      ByteSpan(requestDer.data(), requestDer.size()), oids::idCctPkIData());
  Result<Bytes> content = extractCmcContent(ByteSpan(cms.data(), cms.size()));
  CHECK(content.ok());
  if (content.ok()) {
    CHECK(cmc_verify::constantTimeEqual(*content, requestDer));
    Result<CmcMessage> parsed = parsePkiData(ByteSpan(content->data(), content->size()));
    CHECK(parsed.ok());
    ReplayTable table;
    CHECK(verifyRequest(*parsed, defaultPolicy(&table)).ok);
  }

  const Bytes bare = cmsContentInfoBare(
      ByteSpan(requestDer.data(), requestDer.size()), oids::idCctPkIData());
  Result<Bytes> bareContent = extractCmcContent(ByteSpan(bare.data(), bare.size()));
  CHECK(bareContent.ok());
  if (bareContent.ok()) CHECK(cmc_verify::constantTimeEqual(*bareContent, requestDer));

  // Garbage CMS input is reported, not crashed.
  const Bytes garbage = {0x30, 0x03, 0x02, 0x01, 0x01};
  CHECK(!extractCmcContent(ByteSpan(garbage.data(), garbage.size())).ok());
}

TEST(pkcs10_spki_extractor_matches_embedded_key) {
  const Bundle b = makeBundle();
  const Bytes dummySignature(70, 0x11);
  const Bytes csr =
      buildPkcs10CertificationRequest(ByteSpan(b.spki.data(), b.spki.size()),
                                      ecdsaSha256Oid(),
                                      ByteSpan(dummySignature.data(), dummySignature.size()));
  Result<Bytes> spki = extractPkcs10Spki(ByteSpan(csr.data(), csr.size()));
  CHECK(spki.ok());
  if (spki.ok()) CHECK(cmc_verify::constantTimeEqual(*spki, b.spki));
}
