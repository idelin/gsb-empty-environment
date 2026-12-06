// Minimal RA-host embedding example for cmc_verify.
//
//   ra_verify_example <request.der> <response.der> <shared-registration-key>
//
// It parses the CMC Full PKI Request / PKIResponse DER buffers, verifies the
// identityProofV2 and popLinkWitnessV2 controls against the shared RA
// registration key and the inner certificate-request public key, enforces the
// one-time (transactionId, senderNonce) replay table, and checks that the
// response recipientNonce echoes the request senderNonce.

#include "cmc_verify/cmc.hpp"
#include "cmc_verify/replay.hpp"
#include "cmc_verify/verifier.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace cmc_verify;

namespace {

Bytes readBinaryFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  return Bytes((std::istreambuf_iterator<char>(input)),
               std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 4) {
    std::cerr << "usage: " << argv[0]
              << " <request.der> <response.der> <shared-registration-key>\n";
    return 2;
  }
  const std::string requestPath = argv[1];
  const std::string responsePath = argv[2];
  const std::string sharedKey = argv[3];

  const Bytes requestDer = readBinaryFile(requestPath);
  const Bytes responseDer = readBinaryFile(responsePath);
  if (requestDer.empty() || responseDer.empty()) {
    std::cerr << "error: cannot read DER input files\n";
    return 2;
  }

  // The RA host owns this long-lived, thread-safe one-time table (typically
  // shared across worker threads / backed by a cache with TTL).
  ReplayTable replayTable;

  RequestPolicy requestPolicy;
  requestPolicy.sharedSecret = sharedKey;
  requestPolicy.replayTable = &replayTable;

  const VerifyReport requestReport = verifyRequestBytes(
      ByteSpan(requestDer.data(), requestDer.size()), requestPolicy);
  if (!requestReport.ok) {
    std::cerr << "REQUEST REJECTED: " << requestReport.message() << "\n";
    return 1;
  }

  Result<CmcMessage> response =
      parsePkiResponse(ByteSpan(responseDer.data(), responseDer.size()));
  if (!response.ok()) {
    std::cerr << "RESPONSE PARSE FAILED: " << response.error.message() << "\n";
    return 2;
  }
  Result<CmcMessage> request =
      parsePkiData(ByteSpan(requestDer.data(), requestDer.size()));
  if (!request.ok()) {
    std::cerr << "REQUEST PARSE FAILED: " << request.error.message() << "\n";
    return 2;
  }
  const VerifyReport responseReport =
      verifyResponse(*request, *response, ResponsePolicy{});
  if (!responseReport.ok) {
    std::cerr << "RESPONSE REJECTED: " << responseReport.message() << "\n";
    return 1;
  }

  std::cout << "CMC enrollment exchange accepted: identity proof and POP link "
               "valid, replay key consumed, response nonce correlated.\n";
  return 0;
}
