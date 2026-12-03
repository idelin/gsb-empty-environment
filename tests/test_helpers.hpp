#pragma once

#include "fixtures.hpp"

namespace scep_test {

inline const std::int64_t kFixedNow = civilToSeconds(2026, 12, 4, 12, 0, 0);

// Builds a CertPoll / GetCertInitial (messageType 20) signed by `key`.
inline Bytes buildPollDer(const TestKey& key,
                         const std::string& transactionId,
                         const Bytes& senderNonce,
                         const Bytes& recipientNonce) {
  PkiMessageSpec spec;
  spec.messageType = static_cast<int>(MessageType::CertPoll);
  spec.transactionId = Bytes(transactionId.begin(), transactionId.end());
  spec.senderNonce = senderNonce;
  spec.includeRecipientNonce = true;
  spec.recipientNonce = recipientNonce;
  spec.eContent = {};
  spec.signerKey = &key;
  spec.sidKind = 1;  // subjectKeyIdentifier sid; resolved via tx SPKI
  return buildPkiMessageDer(spec);
}

}  // namespace scep_test
