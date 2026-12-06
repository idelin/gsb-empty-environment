#include "test_framework.hpp"

#include "cmc_verify/cmc.hpp"
#include "cmc_verify/replay.hpp"
#include "cmc_verify/verifier.hpp"

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures/fixture_vectors.hpp"

using namespace cmc_verify;

namespace {

Bytes readFixture(const std::string& name) {
  const std::string path = std::string(CMC_FIXTURE_DIR) + "/" + name;
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return Bytes((std::istreambuf_iterator<char>(in)),
               std::istreambuf_iterator<char>());
}

RequestPolicy fixturePolicy(ReplayTable* table) {
  RequestPolicy policy;
  policy.sharedSecret = cmc_fixture::kSecret;
  policy.replayTable = table;
  return policy;
}

}  // namespace

TEST(node_oracle_valid_fixtures_verify_end_to_end) {
  const Bytes requestDer = readFixture("request_valid.der");
  CHECK(!requestDer.empty());
  Result<CmcMessage> request = parsePkiData(ByteSpan(requestDer.data(), requestDer.size()));
  CHECK(request.ok());
  if (!request.ok()) {
    std::cerr << request.error.message() << "\n";
    return;
  }

  // The MAC values were computed by an independent Node/crypto implementation
  // and embedded by scripts/gen_fixtures.mjs.
  CHECK_HEX_EQ(request->identityProof.proof, cmc_fixture::kIdentityProofHex);
  CHECK_HEX_EQ(request->popLinkWitness.witness, cmc_fixture::kPopWitnessHex);
  CHECK_HEX_EQ(request->popLinkRandom, cmc_fixture::kPopRandomHex);
  CHECK_HEX_EQ(request->senderNonce, cmc_fixture::kSenderNonceHex);
  CHECK_EQ(request->spkiTlvs.size(), 1u);
  CHECK_HEX_EQ(request->spkiTlvs[0], cmc_fixture::kSpkiHex);

  ReplayTable table;
  VerifyReport report = verifyRequest(*request, fixturePolicy(&table));
  CHECK(report.ok);
  if (!report.ok) std::cerr << "fixture request: " << report.message() << "\n";

  const Bytes responseDer = readFixture("response_valid.der");
  CHECK(!responseDer.empty());
  Result<CmcMessage> response =
      parsePkiResponse(ByteSpan(responseDer.data(), responseDer.size()));
  CHECK(response.ok());
  if (response.ok()) {
    CHECK_HEX_EQ(response->recipientNonce, cmc_fixture::kSenderNonceHex);
    VerifyReport corr = verifyResponse(*request, *response);
    CHECK(corr.ok);
    if (!corr.ok) std::cerr << "fixture response: " << corr.message() << "\n";
  }
}

TEST(node_oracle_tampered_fixtures_are_blocked) {
  const Bytes badProof = readFixture("request_tamper_proof.der");
  CHECK(!badProof.empty());
  VerifyReport proofReport =
      verifyRequestBytes(ByteSpan(badProof.data(), badProof.size()),
                          fixturePolicy(nullptr));
  CHECK(!proofReport.ok);
  CHECK_EQ(proofReport.code, CmcError::IdentityProofMismatch);

  const Bytes badWitness = readFixture("request_tamper_witness.der");
  CHECK(!badWitness.empty());
  VerifyReport witnessReport =
      verifyRequestBytes(ByteSpan(badWitness.data(), badWitness.size()),
                          fixturePolicy(nullptr));
  CHECK(!witnessReport.ok);
  CHECK_EQ(witnessReport.code, CmcError::PopLinkWitnessMismatch);

  const Bytes dup = readFixture("request_dup_control.der");
  CHECK(!dup.empty());
  Result<CmcMessage> dupParsed = parsePkiData(ByteSpan(dup.data(), dup.size()));
  CHECK(!dupParsed.ok());
  CHECK_EQ(dupParsed.error.code, CmcError::DuplicateControl);

  const Bytes indefinite = readFixture("malformed_indefinite.der");
  CHECK(!indefinite.empty());
  Result<CmcMessage> indParsed =
      parsePkiData(ByteSpan(indefinite.data(), indefinite.size()));
  CHECK(!indParsed.ok());
  CHECK_EQ(indParsed.error.code, CmcError::IndefiniteLength);

  const Bytes oob = readFixture("malformed_oob.der");
  CHECK(!oob.empty());
  Result<CmcMessage> oobParsed = parsePkiData(ByteSpan(oob.data(), oob.size()));
  CHECK(!oobParsed.ok());
  CHECK_EQ(oobParsed.error.code, CmcError::LengthOutOfBounds);
}

TEST(node_oracle_cms_envelope_fixture_unwraps_and_verifies) {
  const Bytes cms = readFixture("cms_signed_request.der");
  CHECK(!cms.empty());
  Result<Bytes> content = extractCmcContent(ByteSpan(cms.data(), cms.size()));
  CHECK(content.ok());
  if (!content.ok()) {
    std::cerr << content.error.message() << "\n";
    return;
  }
  Result<CmcMessage> request = parsePkiData(ByteSpan(content->data(), content->size()));
  CHECK(request.ok());
  if (request.ok()) {
    ReplayTable table;
    CHECK(verifyRequest(*request, fixturePolicy(&table)).ok);
  }
}
