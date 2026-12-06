#pragma once

#include "cmc_verify/cmc.hpp"
#include "cmc_verify/replay.hpp"

#include <cstddef>
#include <string>

namespace cmc_verify {

// Configuration for verifying a Full PKI Request at the RA host.
struct RequestPolicy {
  // Shared registration key / shared secret, encoded as UTF-8 for the
  // SHA-256 key-derivation step mandated by RFC 5272 identityProofV2.
  std::string sharedSecret;

  bool requireTransactionId = true;
  bool requireSenderNonce = true;
  bool requireIdentityProofV2 = true;
  bool requirePopLinkRandom = true;
  bool requirePopLinkWitnessV2 = true;

  // Reject nonce/random values shorter than this many octets. RFC 5272
  // recommends popLinkRandom >= 512 bits (64 octets); the default here keeps
  // interoperability with compact test vectors while still rejecting empty
  // and trivially short values.
  std::size_t minSenderNonceBytes = 16;
  std::size_t minPopLinkRandomBytes = 16;

  // When non-null, consumed (transactionId, senderNonce) keys are tracked and
  // replays are rejected. The table is owned by the RA host and may be shared
  // across worker threads.
  ReplayTable* replayTable = nullptr;

  // TTL for replay entries when the table is used with a clock (milliseconds).
  std::int64_t replayTtlMillis = 0;
  std::int64_t nowMillis = 0;
};

// Configuration for correlating a PKIResponse with the original request.
struct ResponsePolicy {
  bool requireTransactionId = true;
  bool requireRecipientNonce = true;
  bool checkTransactionEcho = true;
  bool checkRecipientNonceEcho = true;
};

struct VerifyReport {
  bool ok = false;
  CmcError code = CmcError::Ok;
  std::string detail;

  // Per-check diagnostics (all true on success).
  bool controlsPresent = false;
  bool algorithmSuiteOk = false;
  bool identityProofOk = false;
  bool popLinkOk = false;
  bool replayAccepted = false;
  bool correlationOk = false;

  std::string message() const;
};

// Derives the HMAC key: K = SHA-256(sharedSecret as UTF-8), matching the
// RFC 5272 identityProofV2 key-generation step with id-sha256.
Bytes deriveSharedMacKey(const std::string& sharedSecretUtf8);

// RFC 5272 identityProofV2 witness:
//   proof = HMAC-SHA256(K, reqSequenceTlv)
// where reqSequenceTlv is the exact DER TLV of PKIData.reqSequence as it
// appears on the wire (tag + length + content).
Bytes computeIdentityProofV2(const std::string& sharedSecretUtf8,
                             ByteSpan reqSequenceTlv);

// Task profile POP-link witness:
//   witness = HMAC-SHA256(K, popLinkRandom || subjectPublicKeyInfoTlv)
// Binding the random control to the certification-request public key makes
// independent substitution of the outer identity material or the inner CSR
// public key detectable.
Bytes computePopLinkWitnessV2(const std::string& sharedSecretUtf8,
                              ByteSpan popLinkRandom,
                              ByteSpan subjectPublicKeyInfoTlv);

// Pins the V2 AlgorithmIdentifier suite to id-sha256 + id-hmacWithSHA256,
// blocking algorithm downgrade (SHA-1/HMAC-SHA1 or unknown OIDs).
bool isPinnedSha256Suite(const AlgorithmIdentifier& hashOrKeyGenAlg,
                         const AlgorithmIdentifier& macAlg,
                         std::string* reason = nullptr);

// Full request verification: structure assumptions, required controls,
// algorithm pinning, identity proof, POP link, and one-time replay.
VerifyReport verifyRequest(const CmcMessage& request, const RequestPolicy& policy);

// Response correlation: transactionId echo and recipientNonce == request
// senderNonce. This blocks cross-transaction response confusion.
VerifyReport verifyResponse(const CmcMessage& request,
                            const CmcMessage& response,
                            const ResponsePolicy& policy = ResponsePolicy{});

// Convenience: parse + verify a request DER buffer in one call.
VerifyReport verifyRequestBytes(ByteSpan pkiDataDer, const RequestPolicy& policy);

// Convenience: parse request/response DER buffers and verify both the request
// proofs and the response correlation.
VerifyReport verifyRequestAndResponseBytes(ByteSpan requestDer,
                                          ByteSpan responseDer,
                                          const RequestPolicy& requestPolicy,
                                          const ResponsePolicy& responsePolicy =
                                              ResponsePolicy{});

}  // namespace cmc_verify
