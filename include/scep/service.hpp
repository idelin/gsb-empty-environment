#pragma once

#include "scep/models.hpp"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace scep {

struct RaConfig {
  // A senderNonce is accepted once and remembered for this many seconds.
  std::int64_t nonceTtlSeconds = 600;
  // Pending polling transactions expire after this many seconds.
  std::int64_t pendingTtlSeconds = 3600;
  // Renewal is allowed inside the final window before old-cert expiry.
  std::int64_t renewalWindowSeconds = 30LL * 24 * 3600;
  // Grace period after notAfter during which renewal is still accepted.
  std::int64_t renewalGraceSeconds = 0;
  // First enrollment must present a valid (unconsumed) challengePassword.
  bool requireChallengePassword = true;
  // When false (default), unknown signature OIDs are left to the injected
  // verifier; known MD5/SHA-1 family OIDs are always rejected.
  bool rejectUnknownSignatureAlgorithm = false;
  // Require CMS content-type + message-digest authenticated attributes and
  // re-check the eContent digest through the injected digest callback.
  bool enforceCmsDigestAttributes = true;
};

enum class TxState { Pending, Issued, Rejected, Consumed };

struct PendingTransaction {
  std::string transactionId;
  Bytes csrDer;
  Bytes spkiDer;
  bool renewal = false;
  std::string oldCertSpkiHex;
  std::int64_t createdAt = 0;
  std::int64_t expiresAt = 0;
  TxState state = TxState::Pending;
  Bytes serverNonce;  // senderNonce of the last CertRep PENDING we emitted
  Bytes issuedCertificateDer;
};

struct RegisteredCertificate {
  Certificate certificate;
  bool revoked = false;
};

enum class ChallengeResult { Ok, Unknown, Consumed };

// Result of an inbound SCEP message authorization.  `accepted` is true only
// when every protocol and policy check passed.  For accepted enrollment the
// RA must emit a CertRep carrying responseRecipientNonce (= inbound
// senderNonce) and responseSenderNonce (fresh server nonce).
struct Decision {
  bool accepted = false;
  ErrorCode code = ErrorCode::Ok;
  std::string reason;

  enum class Flow {
    None,
    FirstEnrollment,
    Renewal,
    CertPollPending,
    CertPollIssued,
    GenericMessage
  };
  Flow flow = Flow::None;

  std::string transactionId;
  Bytes responseRecipientNonce;
  Bytes responseSenderNonce;
  Bytes issuedCertificate;
  std::string identityCanonical;
  std::set<std::string> sanCanonical;

  static Decision reject(ErrorCode error, std::string reason);
};

// In-memory replay cache for 16-byte senderNonces.  Replaceable by a
// persistent implementation at the service boundary if needed.
class NonceReplayCache {
public:
  // Returns true when `nonce` is fresh and has now been recorded; false when
  // it was already observed inside the TTL window (replay).
  bool observe(const Bytes& nonce, std::int64_t nowSeconds,
               std::int64_t ttlSeconds);
  std::size_t size() const;

private:
  mutable std::mutex mutex_;
  std::map<Bytes, std::int64_t> seenUntil_;
};

// Single-use challengePassword store.
class ChallengeStore {
public:
  void add(std::string password);
  ChallengeResult consume(const std::string& password);
  std::size_t size() const;

private:
  mutable std::mutex mutex_;
  std::map<std::string, bool> consumed_;  // false = available, true = used
};

// Pending / issued transaction table keyed by the SCEP transactionID.
class PendingTable {
public:
  void put(PendingTransaction transaction);
  std::optional<PendingTransaction> get(const std::string& transactionId) const;
  bool updateServerNonce(const std::string& transactionId, Bytes nonce);
  bool markIssued(const std::string& transactionId, Bytes certificateDer);
  bool markRejected(const std::string& transactionId);
  bool markConsumed(const std::string& transactionId);
  void expireBefore(std::int64_t nowSeconds);

private:
  mutable std::mutex mutex_;
  std::map<std::string, PendingTransaction> transactions_;
};

// Registered device / old-certificate registry with revocation flags.
class CertificateRegistry {
public:
  void registerBySpkiHex(const std::string& spkiSha256Hex,
                         Certificate certificate, bool revoked = false);
  std::optional<RegisteredCertificate> findBySpkiHex(
      const std::string& spkiSha256Hex) const;
  std::optional<RegisteredCertificate> findByIssuerAndSerial(
      const std::string& issuerCanonical, const Bytes& serial) const;
  bool setRevokedBySpkiHex(const std::string& spkiSha256Hex, bool revoked);
  std::size_t size() const;

private:
  mutable std::mutex mutex_;
  std::map<std::string, RegisteredCertificate> bySpki_;
  std::map<std::string, std::string> serialIndex_;  // issuer|serialHex -> spki
};

// The RA-facing SCEP registration authentication service.
//
// Thread-safe for the state stores; configure trust anchors / callbacks
// before serving traffic.  All cryptographic operations go through the
// injected CryptoCallbacks, so the library links with no crypto library.
class ScepRaService {
public:
  ScepRaService(RaConfig config, CryptoCallbacks callbacks);

  const RaConfig& config() const { return config_; }
  const CryptoCallbacks& callbacks() const { return callbacks_; }

  // ---- RA provisioning -------------------------------------------------
  void setClock(ClockFn clock);
  void setRevocationChecker(std::function<bool(const Certificate&)> checker);
  void addChallengePassword(std::string password);
  void addTrustAnchorDer(ByteView certificateDer);
  void addIntermediateDer(ByteView certificateDer);
  void registerDeviceCertificateDer(ByteView certificateDer,
                                     bool revoked = false);
  bool revokeDeviceBySpkiHex(const std::string& spkiSha256Hex);

  NonceReplayCache& nonces() { return nonceCache_; }
  ChallengeStore& challenges() { return challengeStore_; }
  PendingTable& pending() { return pendingTable_; }
  CertificateRegistry& certificates() { return certRegistry_; }

  // ---- Inbound protocol entry points ----------------------------------
  // Handles messageType PKCSReq(19) and RenewalReq(17).  Type 19 with a
  // registered signer certificate is treated as renewal; otherwise the
  // shared-secret first-enrollment path applies.
  Decision handlePkcsReq(ByteView pkiMessageDer);

  // Handles messageType CertPoll / GetCertInitial (20).
  Decision handleCertPoll(ByteView pkiMessageDer);

  // Strict common validation for GetCert(21)/GetCRL(22) and any other
  // signed SCEP message; performs attribute, DER and nonce checks only.
  Decision handleOtherMessage(ByteView pkiMessageDer);

  // ---- RA workflow helpers --------------------------------------------
  // Mark a pending transaction as issued after the RA approves it; the
  // next CertPoll then returns the certificate.
  bool issuePending(const std::string& transactionId, Bytes certificateDer);
  bool rejectPending(const std::string& transactionId);

  // Validates a CertRep the RA is about to send: its recipientNonce must
  // echo the inbound request senderNonce and it must carry a fresh 16-byte
  // senderNonce.
  static Decision validateCertRepNonces(ByteView requestSenderNonce,
                                       const PkiMessage& certRep);

  // Generates a 16-byte nonce via the injected RNG or the default PRNG.
  Bytes generateNonce() const;

  // SHA-256 hex fingerprint of a SubjectPublicKeyInfo DER (the transactionID
  // binding value), using the injected digest callback.
  std::string spkiSha256Hex(ByteView spkiDer) const;

private:
  Decision handleEnrollment(ByteView pkiMessageDer, bool allowRenewalType);
  Decision processFirstEnrollment(const PkiMessage& message, const Csr& csr);
  Decision processRenewal(const PkiMessage& message, const Csr& csr,
                          const Certificate& presentedSigner,
                          const RegisteredCertificate& registered);

  // Verifies CMS authenticated-attribute digest + SignerInfo signature.
  // On success returns the SPKI used and optionally the matched signer
  // certificate from the CMS certificates bag.
  Decision verifyPkiMessageCrypto(const PkiMessage& message,
                                  ByteView fallbackSpki,
                                  const Certificate*& matchedSignerCert,
                                  Bytes& resolvedSpki) const;

  ErrorCode verifyCertificateChain(const Certificate& leaf,
                                   std::int64_t nowSeconds,
                                   std::string& reason) const;

  std::int64_t nowSeconds() const;
  Bytes randomBytes(std::size_t count) const;
  Decision failFromError(const ScepError& error) const;

  RaConfig config_;
  CryptoCallbacks callbacks_;
  ClockFn clock_;
  std::function<bool(const Certificate&)> revocationChecker_;

  NonceReplayCache nonceCache_;
  ChallengeStore challengeStore_;
  PendingTable pendingTable_;
  CertificateRegistry certRegistry_;

  mutable std::mutex trustMutex_;
  std::vector<Certificate> trustAnchors_;
  std::vector<Certificate> intermediates_;

  mutable std::mutex rngMutex_;
  mutable std::uint64_t rngState_ = 0x9E3779B97F4A7C15ULL;
};

}  // namespace scep
