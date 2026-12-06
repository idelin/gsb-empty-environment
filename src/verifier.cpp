#include "cmc_verify/verifier.hpp"

#include "cmc_verify/hmac.hpp"
#include "cmc_verify/sha256.hpp"

namespace cmc_verify {

std::string VerifyReport::message() const {
  if (ok) return "verification OK";
  std::string out = std::string(errorCodeName(code)) + ": " + errorCodeDescription(code);
  if (!detail.empty()) out += " (" + detail + ")";
  return out;
}

Bytes deriveSharedMacKey(const std::string& sharedSecretUtf8) {
  return Sha256::hash(utf8Bytes(sharedSecretUtf8));
}

Bytes computeIdentityProofV2(const std::string& sharedSecretUtf8,
                            ByteSpan reqSequenceTlv) {
  const Bytes key = deriveSharedMacKey(sharedSecretUtf8);
  return HmacSha256::compute(ByteSpan(key.data(), key.size()), reqSequenceTlv);
}

Bytes computePopLinkWitnessV2(const std::string& sharedSecretUtf8,
                              ByteSpan popLinkRandom,
                              ByteSpan subjectPublicKeyInfoTlv) {
  const Bytes key = deriveSharedMacKey(sharedSecretUtf8);
  Bytes message;
  message.reserve(popLinkRandom.size() + subjectPublicKeyInfoTlv.size());
  message.insert(message.end(), popLinkRandom.begin(), popLinkRandom.end());
  message.insert(message.end(), subjectPublicKeyInfoTlv.begin(),
                 subjectPublicKeyInfoTlv.end());
  return HmacSha256::compute(ByteSpan(key.data(), key.size()),
                             ByteSpan(message.data(), message.size()));
}

bool isPinnedSha256Suite(const AlgorithmIdentifier& hashOrKeyGenAlg,
                         const AlgorithmIdentifier& macAlg,
                         std::string* reason) {
  if (hashOrKeyGenAlg.algorithm != oids::sha256()) {
    if (reason)
      *reason = "hash/keyGen algorithm is " + hashOrKeyGenAlg.algorithm.dotted() +
                " (" + hashOrKeyGenAlg.algorithm.dotted() + "), required " +
                oids::sha256().dotted();
    return false;
  }
  if (macAlg.algorithm != oids::hmacSha256()) {
    if (reason)
      *reason = "MAC algorithm is " + macAlg.algorithm.dotted() +
                ", required " + oids::hmacSha256().dotted();
    return false;
  }
  return true;
}

namespace {

VerifyReport fail(CmcError code, const std::string& detail) {
  VerifyReport report;
  report.ok = false;
  report.code = code;
  report.detail = detail;
  return report;
}

VerifyReport success(VerifyReport report) {
  report.ok = true;
  report.code = CmcError::Ok;
  return report;
}

bool hasExactLength(const Bytes& value, size_t expected) {
  return value.size() == expected;
}

}  // namespace

VerifyReport verifyRequest(const CmcMessage& request, const RequestPolicy& policy) {
  if (policy.sharedSecret.empty()) {
    return fail(CmcError::InvalidArgument, "sharedSecret must not be empty");
  }
  if (request.kind != CmcMessageKind::PkiData) {
    return fail(CmcError::InvalidArgument,
                "verifyRequest requires a parsed PKIData message");
  }

  VerifyReport report;

  // 1) Required control set and basic value constraints.
  if (policy.requireTransactionId && !request.hasTransactionId) {
    return fail(CmcError::MissingControl,
                "missing id-cmc-transactionId (" + oids::transactionId().dotted() + ")");
  }
  if (policy.requireSenderNonce && !request.hasSenderNonce) {
    return fail(CmcError::MissingControl,
                "missing id-cmc-senderNonce (" + oids::senderNonce().dotted() + ")");
  }
  if (policy.requireIdentityProofV2 && !request.hasIdentityProofV2) {
    return fail(CmcError::MissingControl,
                "missing id-cmc-identityProofV2 (" +
                    oids::identityProofV2().dotted() + ")");
  }
  if (policy.requirePopLinkRandom && !request.hasPopLinkRandom) {
    return fail(CmcError::MissingControl,
                "missing id-cmc-popLinkRandom (" + oids::popLinkRandom().dotted() + ")");
  }
  if (policy.requirePopLinkWitnessV2 && !request.hasPopLinkWitnessV2) {
    return fail(CmcError::MissingControl,
                "missing id-cmc-popLinkWitnessV2 (" +
                    oids::popLinkWitnessV2().dotted() + ")");
  }
  report.controlsPresent = true;

  if (request.hasSenderNonce && request.senderNonce.size() < policy.minSenderNonceBytes) {
    return fail(CmcError::BadControlValue,
                "senderNonce length " + std::to_string(request.senderNonce.size()) +
                    " < minimum " + std::to_string(policy.minSenderNonceBytes));
  }
  if (request.hasPopLinkRandom &&
      request.popLinkRandom.size() < policy.minPopLinkRandomBytes) {
    return fail(CmcError::BadControlValue,
                "popLinkRandom length " + std::to_string(request.popLinkRandom.size()) +
                    " < minimum " + std::to_string(policy.minPopLinkRandomBytes));
  }

  // 2) Algorithm agility pinning: reject downgrade to SHA-1/HMAC-SHA1 or any
  //    other algorithm the library does not implement/trust.
  std::string algReason;
  if (request.hasIdentityProofV2) {
    if (!isPinnedSha256Suite(request.identityProof.hashAlg,
                             request.identityProof.macAlg, &algReason)) {
      return fail(CmcError::UnsupportedAlgorithm, "identityProofV2: " + algReason);
    }
    if (!hasExactLength(request.identityProof.proof, kSha256DigestSize)) {
      return fail(CmcError::BadControlValue,
                  "identityProofV2 proof is not a 32-byte HMAC-SHA256 value");
    }
  }
  if (request.hasPopLinkWitnessV2) {
    if (!isPinnedSha256Suite(request.popLinkWitness.keyGenAlg,
                             request.popLinkWitness.macAlg, &algReason)) {
      return fail(CmcError::UnsupportedAlgorithm, "popLinkWitnessV2: " + algReason);
    }
    if (!hasExactLength(request.popLinkWitness.witness, kSha256DigestSize)) {
      return fail(CmcError::BadControlValue,
                  "popLinkWitnessV2 witness is not a 32-byte HMAC-SHA256 value");
    }
  }
  report.algorithmSuiteOk = true;

  // 3) identityProofV2 over the exact on-wire reqSequence TLV.
  if (request.hasIdentityProofV2) {
    if (request.reqSequenceTlv.empty()) {
      return fail(CmcError::BadControlValue, "reqSequence TLV unavailable");
    }
    const Bytes expected =
        computeIdentityProofV2(policy.sharedSecret,
                               ByteSpan(request.reqSequenceTlv.data(),
                                        request.reqSequenceTlv.size()));
    if (!constantTimeEqual(expected, request.identityProof.proof)) {
      return fail(CmcError::IdentityProofMismatch,
                  "HMAC over reqSequence does not match identityProofV2");
    }
    report.identityProofOk = true;
  }

  // 4) POP link: witness = HMAC(K, R || SPKI) for the inner request public key.
  if (request.hasPopLinkWitnessV2) {
    if (request.spkiTlvs.empty()) {
      return fail(CmcError::PublicKeyNotFound,
                  "certification request contains no SubjectPublicKeyInfo");
    }
    bool matched = false;
    for (const Bytes& spki : request.spkiTlvs) {
      const Bytes expected =
          computePopLinkWitnessV2(policy.sharedSecret,
                                   ByteSpan(request.popLinkRandom.data(),
                                            request.popLinkRandom.size()),
                                   ByteSpan(spki.data(), spki.size()));
      if (constantTimeEqual(expected, request.popLinkWitness.witness)) {
        matched = true;
        break;
      }
    }
    if (!matched) {
      return fail(CmcError::PopLinkWitnessMismatch,
                  "witness does not bind popLinkRandom to the request public key");
    }
    report.popLinkOk = true;
  }

  // 5) One-time replay protection keyed by (transactionId, senderNonce).
  if (policy.replayTable != nullptr) {
    ReplayKey key{request.transactionIdContent, request.senderNonce};
    const bool fresh =
        policy.replayTtlMillis > 0
            ? policy.replayTable->checkAndRecord(key, policy.nowMillis,
                                                 policy.replayTtlMillis)
            : policy.replayTable->checkAndRecord(key);
    if (!fresh) {
      return fail(CmcError::ReplayDetected,
                  "transactionId=" + std::to_string(request.transactionId) +
                      " senderNonce=" + hexEncode(request.senderNonce) +
                      " was already consumed");
    }
    report.replayAccepted = true;
  } else {
    report.replayAccepted = true;
  }

  report.correlationOk = true;
  return success(report);
}

VerifyReport verifyResponse(const CmcMessage& request,
                            const CmcMessage& response,
                            const ResponsePolicy& policy) {
  if (response.kind != CmcMessageKind::PkiResponse) {
    return fail(CmcError::InvalidArgument,
                "verifyResponse requires a parsed PKIResponse message");
  }
  VerifyReport report;

  if (policy.requireTransactionId && !response.hasTransactionId) {
    return fail(CmcError::MissingControl,
                "response missing id-cmc-transactionId (" +
                    oids::transactionId().dotted() + ")");
  }
  if (policy.requireRecipientNonce && !response.hasRecipientNonce) {
    return fail(CmcError::MissingControl,
                "response missing id-cmc-recipientNonce (" +
                    oids::recipientNonce().dotted() + ")");
  }
  report.controlsPresent = true;

  if (policy.checkTransactionEcho) {
    if (!request.hasTransactionId) {
      return fail(CmcError::InvalidArgument,
                  "original request has no transactionId to correlate");
    }
    bool txnMatch = false;
    if (response.hasTransactionId && request.hasTransactionId) {
      txnMatch = response.transactionIdContent == request.transactionIdContent;
      if (!txnMatch) {
        txnMatch = response.transactionId == request.transactionId &&
                   response.transactionIdContent.size() <= 8 &&
                   request.transactionIdContent.size() <= 8;
      }
    }
    if (!txnMatch) {
      return fail(CmcError::TransactionIdMismatch,
                  "response transactionId " +
                      hexEncode(response.transactionIdContent) +
                      " != request transactionId " +
                      hexEncode(request.transactionIdContent));
    }
  }

  if (policy.checkRecipientNonceEcho) {
    if (!request.hasSenderNonce) {
      return fail(CmcError::InvalidArgument,
                  "original request has no senderNonce to correlate");
    }
    if (!constantTimeEqual(ByteSpan(response.recipientNonce.data(),
                                   response.recipientNonce.size()),
                           ByteSpan(request.senderNonce.data(),
                                   request.senderNonce.size()))) {
      return fail(CmcError::RecipientNonceMismatch,
                  "response recipientNonce does not echo request senderNonce");
    }
  }

  report.correlationOk = true;
  report.algorithmSuiteOk = true;
  report.identityProofOk = true;
  report.popLinkOk = true;
  report.replayAccepted = true;
  return success(report);
}

VerifyReport verifyRequestBytes(ByteSpan pkiDataDer, const RequestPolicy& policy) {
  Result<CmcMessage> parsed = parsePkiData(pkiDataDer);
  if (!parsed.ok()) {
    return fail(parsed.error.code, "parse failed: " + parsed.error.message());
  }
  return verifyRequest(*parsed, policy);
}

VerifyReport verifyRequestAndResponseBytes(ByteSpan requestDer,
                                          ByteSpan responseDer,
                                          const RequestPolicy& requestPolicy,
                                          const ResponsePolicy& responsePolicy) {
  Result<CmcMessage> request = parsePkiData(requestDer);
  if (!request.ok()) {
    return fail(request.error.code, "request parse failed: " + request.error.message());
  }
  VerifyReport requestReport = verifyRequest(*request, requestPolicy);
  if (!requestReport.ok) return requestReport;

  Result<CmcMessage> response = parsePkiResponse(responseDer);
  if (!response.ok()) {
    return fail(response.error.code, "response parse failed: " + response.error.message());
  }
  return verifyResponse(*request, *response, responsePolicy);
}

}  // namespace cmc_verify
