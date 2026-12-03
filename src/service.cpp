#include "scep/service.hpp"

#include <chrono>
#include <ctime>
#include <exception>
#include <random>
#include <utility>

namespace scep {

// ---------------------------------------------------------------------------
// Decision
// ---------------------------------------------------------------------------

Decision Decision::reject(ErrorCode error, std::string reason) {
  Decision decision;
  decision.accepted = false;
  decision.code = error;
  decision.reason = std::move(reason);
  return decision;
}

// ---------------------------------------------------------------------------
// NonceReplayCache
// ---------------------------------------------------------------------------

bool NonceReplayCache::observe(const Bytes& nonce, std::int64_t nowSeconds,
                               std::int64_t ttlSeconds) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto it = seenUntil_.begin(); it != seenUntil_.end();) {
    if (it->second <= nowSeconds) it = seenUntil_.erase(it);
    else ++it;
  }
  auto existing = seenUntil_.find(nonce);
  if (existing != seenUntil_.end() && existing->second > nowSeconds) {
    return false;
  }
  seenUntil_[nonce] = nowSeconds + ttlSeconds;
  return true;
}

std::size_t NonceReplayCache::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return seenUntil_.size();
}

// ---------------------------------------------------------------------------
// ChallengeStore
// ---------------------------------------------------------------------------

void ChallengeStore::add(std::string password) {
  std::lock_guard<std::mutex> lock(mutex_);
  consumed_.emplace(std::move(password), false);
}

ChallengeResult ChallengeStore::consume(const std::string& password) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = consumed_.find(password);
  if (it == consumed_.end()) return ChallengeResult::Unknown;
  if (it->second) return ChallengeResult::Consumed;
  it->second = true;
  return ChallengeResult::Ok;
}

std::size_t ChallengeStore::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return consumed_.size();
}

// ---------------------------------------------------------------------------
// PendingTable
// ---------------------------------------------------------------------------

void PendingTable::put(PendingTransaction transaction) {
  std::lock_guard<std::mutex> lock(mutex_);
  transactions_[transaction.transactionId] = std::move(transaction);
}

std::optional<PendingTransaction> PendingTable::get(
    const std::string& transactionId) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = transactions_.find(transactionId);
  if (it == transactions_.end()) return std::nullopt;
  return it->second;
}

bool PendingTable::updateServerNonce(const std::string& transactionId,
                                     Bytes nonce) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = transactions_.find(transactionId);
  if (it == transactions_.end()) return false;
  it->second.serverNonce = std::move(nonce);
  return true;
}

bool PendingTable::markIssued(const std::string& transactionId,
                              Bytes certificateDer) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = transactions_.find(transactionId);
  if (it == transactions_.end()) return false;
  it->second.state = TxState::Issued;
  it->second.issuedCertificateDer = std::move(certificateDer);
  return true;
}

bool PendingTable::markRejected(const std::string& transactionId) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = transactions_.find(transactionId);
  if (it == transactions_.end()) return false;
  it->second.state = TxState::Rejected;
  return true;
}

bool PendingTable::markConsumed(const std::string& transactionId) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = transactions_.find(transactionId);
  if (it == transactions_.end()) return false;
  it->second.state = TxState::Consumed;
  return true;
}

void PendingTable::expireBefore(std::int64_t nowSeconds) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto it = transactions_.begin(); it != transactions_.end();) {
    if (it->second.expiresAt <= nowSeconds &&
        it->second.state == TxState::Pending) {
      it = transactions_.erase(it);
    } else {
      ++it;
    }
  }
}

// ---------------------------------------------------------------------------
// CertificateRegistry
// ---------------------------------------------------------------------------

void CertificateRegistry::registerBySpkiHex(const std::string& spkiSha256Hex,
                                           Certificate certificate,
                                           bool revoked) {
  std::lock_guard<std::mutex> lock(mutex_);
  RegisteredCertificate record{std::move(certificate), revoked};
  serialIndex_[record.certificate.issuer.canonical() + "|" +
               record.certificate.serialHex] = spkiSha256Hex;
  bySpki_[spkiSha256Hex] = std::move(record);
}

std::optional<RegisteredCertificate> CertificateRegistry::findBySpkiHex(
    const std::string& spkiSha256Hex) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = bySpki_.find(spkiSha256Hex);
  if (it == bySpki_.end()) return std::nullopt;
  return it->second;
}

std::optional<RegisteredCertificate> CertificateRegistry::findByIssuerAndSerial(
    const std::string& issuerCanonical, const Bytes& serial) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto indexIt =
      serialIndex_.find(issuerCanonical + "|" + toHex(ByteView(serial)));
  if (indexIt == serialIndex_.end()) return std::nullopt;
  auto certIt = bySpki_.find(indexIt->second);
  if (certIt == bySpki_.end()) return std::nullopt;
  return certIt->second;
}

bool CertificateRegistry::setRevokedBySpkiHex(const std::string& spkiSha256Hex,
                                             bool revoked) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = bySpki_.find(spkiSha256Hex);
  if (it == bySpki_.end()) return false;
  it->second.revoked = revoked;
  return true;
}

std::size_t CertificateRegistry::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return bySpki_.size();
}

// ---------------------------------------------------------------------------
// ScepRaService
// ---------------------------------------------------------------------------

ScepRaService::ScepRaService(RaConfig config, CryptoCallbacks callbacks)
    : config_(std::move(config)), callbacks_(std::move(callbacks)) {
  clock_ = []() -> std::int64_t { return static_cast<std::int64_t>(std::time(nullptr)); };
  std::random_device randomDevice;
  rngState_ = static_cast<std::uint64_t>(randomDevice()) << 32 ^
              static_cast<std::uint64_t>(randomDevice());
  rngState_ ^= static_cast<std::uint64_t>(
      std::chrono:: steady_clock::now().time_since_epoch().count());
  if (rngState_ == 0) rngState_ = 0x9E3779B97F4A7C15ULL;
}

void ScepRaService::setClock(ClockFn clock) { clock_ = std::move(clock); }

void ScepRaService::setRevocationChecker(
    std::function<bool(const Certificate&)> checker) {
  revocationChecker_ = std::move(checker);
}

void ScepRaService::addChallengePassword(std::string password) {
  challengeStore_.add(std::move(password));
}

void ScepRaService::addTrustAnchorDer(ByteView certificateDer) {
  Certificate certificate = parseCertificate(certificateDer);
  std::lock_guard<std::mutex> lock(trustMutex_);
  trustAnchors_.push_back(std::move(certificate));
}

void ScepRaService::addIntermediateDer(ByteView certificateDer) {
  Certificate certificate = parseCertificate(certificateDer);
  std::lock_guard<std::mutex> lock(trustMutex_);
  intermediates_.push_back(std::move(certificate));
}

void ScepRaService::registerDeviceCertificateDer(ByteView certificateDer,
                                                 bool revoked) {
  Certificate certificate = parseCertificate(certificateDer);
  std::string fingerprint = spkiSha256Hex(ByteView(certificate.spkiDer));
  certRegistry_.registerBySpkiHex(fingerprint, std::move(certificate), revoked);
}

bool ScepRaService::revokeDeviceBySpkiHex(const std::string& spkiSha256Hex) {
  return certRegistry_.setRevokedBySpkiHex(spkiSha256Hex, true);
}

std::int64_t ScepRaService::nowSeconds() const {
  if (clock_) return clock_();
  return static_cast<std::int64_t>(std::time(nullptr));
}

Bytes ScepRaService::randomBytes(std::size_t count) const {
  Bytes output;
  if (callbacks_.rng) {
    try {
      if (callbacks_.rng(count, output) && output.size() == count) {
        return output;
      }
    } catch (const std::exception&) {
      // Fall through to the built-in PRNG.
    }
  }
  output.resize(count);
  std::lock_guard<std::mutex> lock(rngMutex_);
  for (std::size_t i = 0; i < count; ++i) {
    rngState_ = rngState_ * 6364136223846793005ULL + 1442695040888963407ULL;
    output[i] = static_cast<std::uint8_t>(rngState_ >> 33);
  }
  return output;
}

Bytes ScepRaService::generateNonce() const { return randomBytes(16); }

std::string ScepRaService::spkiSha256Hex(ByteView spkiDer) const {
  if (!callbacks_.digest)
    throw ScepError(ErrorCode::CryptoCallbackMissing,
                    "digest callback is not injected");
  Bytes digest;
  if (!callbacks_.digest(oid::SHA256, spkiDer, digest) || digest.size() != 32)
    throw ScepError(ErrorCode::CryptoCallbackMissing,
                    "SHA-256 digest callback returned an invalid result");
  return toHex(ByteView(digest));
}

Decision ScepRaService::failFromError(const ScepError& error) const {
  return Decision::reject(error.code(), error.what());
}

Decision ScepRaService::verifyPkiMessageCrypto(
    const PkiMessage& message, ByteView fallbackSpki,
    const Certificate*& matchedSignerCert, Bytes& resolvedSpki) const {
  matchedSignerCert = nullptr;
  if (!callbacks_.verify)
    return Decision::reject(ErrorCode::CryptoCallbackMissing,
                            "signature verification callback is not injected");
  if (!message.signer.hasSignedAttrs)
    return Decision::reject(ErrorCode::MessageSignatureInvalid,
                            "pkiMessage SignerInfo has no signedAttrs");

  if (config_.enforceCmsDigestAttributes) {
    const ScepAttribute* contentType =
        findAttribute(message.signer, oid::CMS_CONTENT_TYPE);
    const ScepAttribute* messageDigest =
        findAttribute(message.signer, oid::CMS_MESSAGE_DIGEST);
    if (!contentType || !messageDigest)
      return Decision::reject(ErrorCode::MissingAttribute,
                              "CMS content-type/message-digest attributes missing");
    if (contentType->valueTag != 0x06)
      return Decision::reject(ErrorCode::AttributeTagMismatch,
                              "CMS content-type value is not an OID");
    std::string declaredContentType =
        decodeOid(ByteView(contentType->valueContent));
    if (declaredContentType != message.encapContentOid)
      return Decision::reject(ErrorCode::AttributeTagMismatch,
                              "CMS content-type and eContentType differ");
    if (messageDigest->valueTag != 0x04)
      return Decision::reject(ErrorCode::AttributeTagMismatch,
                              "CMS message-digest value is not OCTET STRING");
    if (!callbacks_.digest)
      return Decision::reject(ErrorCode::CryptoCallbackMissing,
                              "digest callback is not injected");
    Bytes computedDigest;
    if (!callbacks_.digest(message.signer.digestAlgOid,
                           ByteView(message.eContent), computedDigest))
      return Decision::reject(ErrorCode::CryptoCallbackMissing,
                              "digest callback rejected the CMS digest algorithm");
    if (computedDigest.size() != messageDigest->valueContent.size() ||
        !constantTimeEqual(ByteView(computedDigest),
                           ByteView(messageDigest->valueContent))) {
      return Decision::reject(ErrorCode::CmsDigestMismatch,
                              "CMS message-digest does not match eContent");
    }
  }

  const Certificate* matched = nullptr;
  if (message.signer.sidKind == 0) {
    for (const Certificate& certificate : message.certificates) {
      if (certificate.issuer.canonical() ==
              message.signer.sidIssuer.canonical() &&
          constantTimeEqual(ByteView(certificate.serial),
                            ByteView(message.signer.sidSerial))) {
        matched = &certificate;
        break;
      }
    }
  } else {
    for (const Certificate& certificate : message.certificates) {
      if (!certificate.subjectKeyId.empty() &&
          constantTimeEqual(ByteView(certificate.subjectKeyId),
                            ByteView(message.signer.sidKeyId))) {
        matched = &certificate;
        break;
      }
    }
  }

  if (matched) {
    matchedSignerCert = matched;
    resolvedSpki = matched->spkiDer;
  } else if (!fallbackSpki.empty()) {
    resolvedSpki.assign(fallbackSpki.data(),
                         fallbackSpki.data() + fallbackSpki.size());
  } else {
    return Decision::reject(ErrorCode::UnknownSigner,
                            "no signer certificate matches SignerInfo sid");
  }

  if (isWeakAlgorithmOid(message.signer.signatureAlgOid) ||
      isWeakAlgorithmOid(message.signer.digestAlgOid)) {
    return Decision::reject(ErrorCode::WeakAlgorithm,
                            "pkiMessage uses an MD5/SHA-1 family algorithm");
  }
  if (config_.rejectUnknownSignatureAlgorithm &&
      !isKnownStrongSignatureOid(message.signer.signatureAlgOid)) {
    return Decision::reject(ErrorCode::WeakAlgorithm,
                            "pkiMessage signature algorithm is not on the strong allowlist");
  }

  bool signatureValid = false;
  try {
    signatureValid = callbacks_.verify(
        message.signer.signatureAlgOid,
        ByteView(message.signer.signedAttrsSetDer),
        ByteView(message.signer.signature), ByteView(resolvedSpki));
  } catch (const std::exception& error) {
    return Decision::reject(
        ErrorCode::MessageSignatureInvalid,
        std::string("signature verification callback failed: ") + error.what());
  }
  if (!signatureValid)
    return Decision::reject(ErrorCode::MessageSignatureInvalid,
                            "pkiMessage SignerInfo signature verification failed");

  Decision success;
  success.accepted = true;
  success.code = ErrorCode::Ok;
  return success;
}

ErrorCode ScepRaService::verifyCertificateChain(const Certificate& leaf,
                                                std::int64_t nowSeconds,
                                                std::string& reason) const {
  if (!callbacks_.verify) {
    reason = "signature verification callback is not injected";
    return ErrorCode::CryptoCallbackMissing;
  }

  std::lock_guard<std::mutex> lock(trustMutex_);
  const Certificate* current = &leaf;
  for (int depth = 0; depth < 8; ++depth) {
    const Certificate* issuer = nullptr;
    bool isAnchor = false;
    for (const Certificate& anchor : trustAnchors_) {
      if (anchor.subject.equals(current->issuer)) {
        issuer = &anchor;
        isAnchor = true;
        break;
      }
    }
    if (!issuer) {
      for (const Certificate& intermediate : intermediates_) {
        if (intermediate.subject.equals(current->issuer)) {
          issuer = &intermediate;
          break;
        }
      }
    }
    if (!issuer) {
      reason = "issuer is not present in the RA trust store";
      return ErrorCode::CertChainInvalid;
    }
    if (isWeakAlgorithmOid(current->signatureAlgOid)) {
      reason = "certificate signed with an MD5/SHA-1 family algorithm";
      return ErrorCode::WeakAlgorithm;
    }
    bool valid = false;
    try {
      valid = callbacks_.verify(current->signatureAlgOid,
                                ByteView(current->tbsDer),
                                ByteView(current->signature),
                                ByteView(issuer->spkiDer));
    } catch (const std::exception&) {
      reason = "chain signature verification callback failed";
      return ErrorCode::CertChainInvalid;
    }
    if (!valid) {
      reason = "certificate chain signature does not verify";
      return ErrorCode::CertChainInvalid;
    }
    if (nowSeconds < issuer->notBefore || nowSeconds > issuer->notAfter) {
      reason = "issuer certificate is outside its validity period";
      return ErrorCode::CertChainInvalid;
    }
    if (isAnchor) return ErrorCode::Ok;
    current = issuer;
  }
  reason = "certificate chain too deep";
  return ErrorCode::CertChainInvalid;
}

Decision ScepRaService::processFirstEnrollment(const PkiMessage& message,
                                              const Csr& csr) {
  if (config_.requireChallengePassword) {
    if (!csr.hasChallengePassword || csr.challengePassword.empty())
      return Decision::reject(ErrorCode::ChallengeMissing,
                              "first enrollment CSR has no challengePassword");
    ChallengeResult result = challengeStore_.consume(csr.challengePassword);
    if (result == ChallengeResult::Consumed)
      return Decision::reject(ErrorCode::ChallengeConsumed,
                              "challengePassword was already consumed");
    if (result == ChallengeResult::Unknown)
      return Decision::reject(ErrorCode::ChallengeMismatch,
                              "challengePassword does not match a provisioned secret");
  }

  const std::int64_t now = nowSeconds();
  std::string transactionId(reinterpret_cast<const char*>(
                                message.transactionIdValue.data()),
                            message.transactionIdValue.size());
  Bytes serverNonce = generateNonce();

  PendingTransaction transaction;
  transaction.transactionId = transactionId;
  transaction.csrDer = csr.der;
  transaction.spkiDer = csr.spkiDer;
  transaction.renewal = false;
  transaction.createdAt = now;
  transaction.expiresAt = now + config_.pendingTtlSeconds;
  transaction.state = TxState::Pending;
  transaction.serverNonce = serverNonce;
  pendingTable_.put(std::move(transaction));

  Decision decision;
  decision.accepted = true;
  decision.code = ErrorCode::Ok;
  decision.flow = Decision::Flow::FirstEnrollment;
  decision.transactionId = transactionId;
  decision.responseRecipientNonce = message.senderNonce;
  decision.responseSenderNonce = serverNonce;
  decision.identityCanonical = csr.subject.canonical();
  decision.sanCanonical = csr.san.canonicalSet();
  return decision;
}

Decision ScepRaService::processRenewal(const PkiMessage& message, const Csr& csr,
                                      const Certificate& presentedSigner,
                                      const RegisteredCertificate& registered) {
  (void)presentedSigner;  // identity/chain use the registry record.
  const std::int64_t now = nowSeconds();
  const Certificate& oldCert = registered.certificate;

  std::string chainReason;
  ErrorCode chainCode =
      verifyCertificateChain(oldCert, now, chainReason);
  if (chainCode != ErrorCode::Ok)
    return Decision::reject(chainCode, chainReason);

  if (now < oldCert.notBefore)
    return Decision::reject(ErrorCode::CertNotYetValid,
                            "old certificate is not yet valid");
  if (now > oldCert.notAfter + config_.renewalGraceSeconds)
    return Decision::reject(ErrorCode::CertExpired,
                            "old certificate has expired");
  const std::int64_t windowStart =
      oldCert.notAfter - config_.renewalWindowSeconds;
  if (now < windowStart)
    return Decision::reject(ErrorCode::RenewalWindowClosed,
                            "old certificate is outside the renewal window");

  bool revoked = registered.revoked;
  if (!revoked && revocationChecker_) {
    try {
      revoked = revocationChecker_(oldCert);
    } catch (const std::exception&) {
      return Decision::reject(ErrorCode::CertRevoked,
                              "revocation checker failed closed");
    }
  }
  if (revoked)
    return Decision::reject(ErrorCode::CertRevoked,
                            "old certificate is revoked");

  if (!oldCert.subject.equals(csr.subject))
    return Decision::reject(
        ErrorCode::IdentityMismatch,
        "renewal CSR Subject DN does not match the old certificate");
  if (!oldCert.san.sameSetAs(csr.san))
    return Decision::reject(
        ErrorCode::IdentityMismatch,
        "renewal CSR SAN set does not match the old certificate");

  const std::string transactionId(reinterpret_cast<const char*>(
                                     message.transactionIdValue.data()),
                                 message.transactionIdValue.size());
  Bytes serverNonce = generateNonce();

  PendingTransaction transaction;
  transaction.transactionId = transactionId;
  transaction.csrDer = csr.der;
  transaction.spkiDer = csr.spkiDer;
  transaction.renewal = true;
  transaction.oldCertSpkiHex = spkiSha256Hex(ByteView(oldCert.spkiDer));
  transaction.createdAt = now;
  transaction.expiresAt = now + config_.pendingTtlSeconds;
  transaction.state = TxState::Pending;
  transaction.serverNonce = serverNonce;
  pendingTable_.put(std::move(transaction));

  Decision decision;
  decision.accepted = true;
  decision.code = ErrorCode::Ok;
  decision.flow = Decision::Flow::Renewal;
  decision.transactionId = transactionId;
  decision.responseRecipientNonce = message.senderNonce;
  decision.responseSenderNonce = serverNonce;
  decision.identityCanonical = oldCert.subject.canonical();
  decision.sanCanonical = oldCert.san.canonicalSet();
  return decision;
}

Decision ScepRaService::handleEnrollment(ByteView der, bool allowRenewalType) {
  PkiMessage message;
  try {
    message = parsePkiMessage(der);
  } catch (const ScepError& error) {
    return failFromError(error);
  }

  try {
    validateScepAttributes(message);
  } catch (const ScepError& error) {
    return failFromError(error);
  }

  if (!message.hasMessageType)
    return Decision::reject(ErrorCode::MissingAttribute,
                            "messageType attribute is missing");
  const bool isPkcsReq =
      message.messageType == static_cast<int>(MessageType::PKCSReq);
  const bool isRenewalReq =
      message.messageType == static_cast<int>(MessageType::RenewalReq);
  if (!isPkcsReq && !(allowRenewalType && isRenewalReq))
    return Decision::reject(ErrorCode::UnsupportedMessageType,
                            "expected PKCSReq(19) or RenewalReq(17)");

  const std::int64_t now = nowSeconds();

  if (!message.hasSenderNonce || message.senderNonce.size() != 16)
    return Decision::reject(ErrorCode::InvalidNonceLength,
                            "enrollment senderNonce must be exactly 16 bytes");
  if (message.hasRecipientNonce)
    return Decision::reject(ErrorCode::RecipientNoncePresent,
                            "enrollment request must not carry recipientNonce");
  if (!nonceCache_.observe(message.senderNonce, now,
                           config_.nonceTtlSeconds))
    return Decision::reject(ErrorCode::NonceReplay,
                           "senderNonce has already been used");

  if (!message.hasEContent)
    return Decision::reject(ErrorCode::MissingPayload,
                           "enrollment message has no eContent CSR");

  Csr csr;
  try {
    csr = parseCsr(ByteView(message.eContent));
  } catch (const ScepError& error) {
    return failFromError(error);
  }

  if (isWeakAlgorithmOid(csr.signatureAlgOid))
    return Decision::reject(ErrorCode::WeakAlgorithm,
                            "CSR signature uses an MD5/SHA-1 family algorithm");
  if (config_.rejectUnknownSignatureAlgorithm &&
      !isKnownStrongSignatureOid(csr.signatureAlgOid))
    return Decision::reject(ErrorCode::WeakAlgorithm,
                            "CSR signature algorithm is not on the strong allowlist");

  if (!callbacks_.verify)
    return Decision::reject(ErrorCode::CryptoCallbackMissing,
                            "signature verification callback is not injected");
  bool popValid = false;
  try {
    popValid = callbacks_.verify(csr.signatureAlgOid, ByteView(csr.criDer),
                                 ByteView(csr.signature),
                                 ByteView(csr.spkiDer));
  } catch (const std::exception& error) {
    return Decision::reject(
        ErrorCode::CsrSignatureInvalid,
        std::string("CSR verification callback failed: ") + error.what());
  }
  if (!popValid)
    return Decision::reject(ErrorCode::CsrSignatureInvalid,
                            "CSR proof-of-possession signature failed");

  if (!callbacks_.digest)
    return Decision::reject(ErrorCode::CryptoCallbackMissing,
                            "digest callback is not injected");
  Bytes spkiDigest;
  if (!callbacks_.digest(oid::SHA256, ByteView(csr.spkiDer), spkiDigest) ||
      spkiDigest.size() != 32)
    return Decision::reject(ErrorCode::CryptoCallbackMissing,
                            "SHA-256 digest callback returned an invalid result");
  const std::string transactionIdText(
      reinterpret_cast<const char*>(message.transactionIdValue.data()),
      message.transactionIdValue.size());
  if (message.transactionIdValue.empty() ||
      !hexEqualsIgnoreCase(transactionIdText, ByteView(spkiDigest)))
    return Decision::reject(
        ErrorCode::TransactionIdMismatch,
        "transactionID must equal the SHA-256 hex digest of the CSR SPKI DER");

  const Certificate* matchedSignerCert = nullptr;
  Bytes resolvedSpki;
  Decision cryptoDecision = verifyPkiMessageCrypto(
      message, ByteView(csr.spkiDer), matchedSignerCert, resolvedSpki);
  if (!cryptoDecision.accepted) return cryptoDecision;

  bool renewal = isRenewalReq;
  std::optional<RegisteredCertificate> registered;
  if (matchedSignerCert) {
    const std::string signerSpkiHex =
        spkiSha256Hex(ByteView(matchedSignerCert->spkiDer));
    registered = certRegistry_.findBySpkiHex(signerSpkiHex);
    if (registered.has_value()) renewal = true;
  }

  if (isRenewalReq && !registered.has_value())
    return Decision::reject(
        ErrorCode::UnknownSigner,
        "RenewalReq must be signed by a registered device certificate");

  if (renewal && registered.has_value() && matchedSignerCert)
    return processRenewal(message, csr, *matchedSignerCert, *registered);

  return processFirstEnrollment(message, csr);
}

Decision ScepRaService::handlePkcsReq(ByteView pkiMessageDer) {
  return handleEnrollment(pkiMessageDer, true);
}

Decision ScepRaService::handleCertPoll(ByteView pkiMessageDer) {
  PkiMessage message;
  try {
    message = parsePkiMessage(pkiMessageDer);
  } catch (const ScepError& error) {
    return failFromError(error);
  }
  try {
    validateScepAttributes(message);
  } catch (const ScepError& error) {
    return failFromError(error);
  }

  if (!message.hasMessageType)
    return Decision::reject(ErrorCode::MissingAttribute,
                            "messageType attribute is missing");
  if (message.messageType != static_cast<int>(MessageType::CertPoll))
    return Decision::reject(ErrorCode::UnsupportedMessageType,
                            "expected CertPoll/GetCertInitial(20)");

  const std::int64_t now = nowSeconds();

  if (!message.hasSenderNonce || message.senderNonce.size() != 16)
    return Decision::reject(ErrorCode::InvalidNonceLength,
                            "CertPoll senderNonce must be exactly 16 bytes");
  if (!nonceCache_.observe(message.senderNonce, now,
                           config_.nonceTtlSeconds))
    return Decision::reject(ErrorCode::NonceReplay,
                           "poll senderNonce has already been used");
  if (!message.hasRecipientNonce || message.recipientNonce.size() != 16)
    return Decision::reject(ErrorCode::NonceEchoMismatch,
                            "CertPoll must echo the RA nonce as recipientNonce");

  const std::string transactionId(
      reinterpret_cast<const char*>(message.transactionIdValue.data()),
      message.transactionIdValue.size());
  pendingTable_.expireBefore(now);
  std::optional<PendingTransaction> transaction = pendingTable_.get(transactionId);
  if (!transaction.has_value())
    return Decision::reject(ErrorCode::UnknownTransaction,
                            "no pending transaction for transactionID");
  if (now > transaction->expiresAt)
    return Decision::reject(ErrorCode::TransactionExpired,
                            "pending transaction has expired");

  const Certificate* matchedSigner = nullptr;
  Bytes resolvedSpki;
  Decision cryptoDecision = verifyPkiMessageCrypto(
      message, ByteView(transaction->spkiDer), matchedSigner, resolvedSpki);
  if (!cryptoDecision.accepted) {
    if (cryptoDecision.code == ErrorCode::MessageSignatureInvalid)
      return Decision::reject(
          ErrorCode::TransactionKeyMismatch,
          "poll signature key does not match the transaction CSR public key");
    return cryptoDecision;
  }

  if (!constantTimeEqual(ByteView(message.recipientNonce),
                         ByteView(transaction->serverNonce)))
    return Decision::reject(ErrorCode::NonceEchoMismatch,
                            "poll recipientNonce does not match the RA-issued nonce");

  if (transaction->state == TxState::Rejected)
    return Decision::reject(ErrorCode::TransactionNotPending,
                            "transaction was rejected by the RA");
  if (transaction->state == TxState::Consumed)
    return Decision::reject(ErrorCode::TransactionNotPending,
                            "transaction certificate was already delivered");

  if (transaction->state == TxState::Issued) {
    Decision decision;
    decision.accepted = true;
    decision.code = ErrorCode::Ok;
    decision.flow = Decision::Flow::CertPollIssued;
    decision.transactionId = transactionId;
    decision.issuedCertificate = transaction->issuedCertificateDer;
    decision.responseRecipientNonce = message.senderNonce;
    decision.responseSenderNonce = generateNonce();
    return decision;
  }

  Bytes nextServerNonce = generateNonce();
  pendingTable_.updateServerNonce(transactionId, nextServerNonce);

  Decision decision;
  decision.accepted = true;
  decision.code = ErrorCode::Ok;
  decision.flow = Decision::Flow::CertPollPending;
  decision.transactionId = transactionId;
  decision.responseRecipientNonce = message.senderNonce;
  decision.responseSenderNonce = nextServerNonce;
  return decision;
}

Decision ScepRaService::handleOtherMessage(ByteView pkiMessageDer) {
  PkiMessage message;
  try {
    message = parsePkiMessage(pkiMessageDer);
  } catch (const ScepError& error) {
    return failFromError(error);
  }
  try {
    validateScepAttributes(message);
  } catch (const ScepError& error) {
    return failFromError(error);
  }
  if (!message.hasMessageType)
    return Decision::reject(ErrorCode::MissingAttribute, "messageType missing");

  const std::int64_t now = nowSeconds();
  if (message.hasSenderNonce) {
    if (message.senderNonce.size() != 16)
      return Decision::reject(ErrorCode::InvalidNonceLength,
                              "senderNonce must be exactly 16 bytes");
    if (!nonceCache_.observe(message.senderNonce, now,
                             config_.nonceTtlSeconds))
      return Decision::reject(ErrorCode::NonceReplay,
                              "senderNonce has already been used");
  }

  Decision decision;
  decision.accepted = true;
  decision.code = ErrorCode::Ok;
  decision.flow = Decision::Flow::GenericMessage;
  if (message.hasTransactionId) {
    decision.transactionId.assign(
        reinterpret_cast<const char*>(message.transactionIdValue.data()),
        message.transactionIdValue.size());
  }
  decision.responseRecipientNonce = message.senderNonce;
  return decision;
}

Decision ScepRaService::validateCertRepNonces(ByteView requestSenderNonce,
                                             const PkiMessage& certRep) {
  if (requestSenderNonce.size() != 16)
    return Decision::reject(ErrorCode::InvalidNonceLength,
                            "request senderNonce must be exactly 16 bytes");
  if (!certRep.hasRecipientNonce || certRep.recipientNonce.size() != 16)
    return Decision::reject(ErrorCode::NonceEchoMismatch,
                            "CertRep recipientNonce is missing or not 16 bytes");
  if (!constantTimeEqual(requestSenderNonce,
                         ByteView(certRep.recipientNonce)))
    return Decision::reject(ErrorCode::NonceEchoMismatch,
                            "CertRep recipientNonce does not echo the request senderNonce");
  if (!certRep.hasSenderNonce || certRep.senderNonce.size() != 16)
    return Decision::reject(ErrorCode::InvalidNonceLength,
                            "CertRep senderNonce must be exactly 16 bytes");
  if (constantTimeEqual(ByteView(certRep.senderNonce), requestSenderNonce))
    return Decision::reject(ErrorCode::NonceEchoMismatch,
                            "CertRep senderNonce must be a fresh nonce");
  Decision decision;
  decision.accepted = true;
  decision.code = ErrorCode::Ok;
  return decision;
}

bool ScepRaService::issuePending(const std::string& transactionId,
                                 Bytes certificateDer) {
  return pendingTable_.markIssued(transactionId, std::move(certificateDer));
}

bool ScepRaService::rejectPending(const std::string& transactionId) {
  return pendingTable_.markRejected(transactionId);
}

}  // namespace scep
