#pragma once

#include "bpsec/bundle.h"
#include "bpsec/policy.h"

#include <memory>
#include <string>
#include <vector>

namespace bpsec {

enum class BpsecErrorCode {
  Ok = 0,
  CborParse,
  NonCanonicalInteger,
  BundleStructure,
  AsbStructure,
  UnsupportedContext,
  UnsupportedAlgorithm,
  MissingParameter,
  BadParameter,
  KeyNotFound,
  SecuritySourceMismatch,
  MissingRequiredSecurityBlock,
  DuplicateSecurityTarget,
  TargetBlockNotFound,
  TargetSubstitution,
  SecurityBlockSelfTarget,
  BibVerifyFailed,
  BcbAuthenticationFailed,
  InvalidOperation,
};

const char* errorCodeName(BpsecErrorCode code);

struct BpsecIssue {
  BpsecErrorCode code = BpsecErrorCode::Ok;
  std::string message;
};

struct VerifyReport {
  bool ok = true;
  std::vector<std::string> trace;
  std::vector<BpsecIssue> issues;
  std::vector<std::uint64_t> bcbBlocksDecrypted;
  std::vector<std::uint64_t> bibBlocksVerified;

  void add(BpsecErrorCode code, std::string message);
  void fail(BpsecErrorCode code, std::string message);
};

struct ProtectOptions {
  std::uint64_t bibBlockNumber = 2;
  std::uint64_t bcbBlockNumber = 3;
  std::uint64_t bibControlFlags = 0;
  std::uint64_t bcbControlFlags = 0;
  std::uint64_t bibScopeFlags = kScopeAll;
  std::uint64_t bcbAadScope = kScopeAll;
  std::uint64_t shaVariant = kShaVariantHmac256;
  std::uint64_t aesVariant = kAesVariantA128Gcm;
  Bytes bcbIv;  // MUST be 12 bytes for AES-128-GCM
};

struct ProtectOutcome {
  bool ok = false;
  Bytes bundle;
  Bytes bibTag;
  Bytes bcbTag;
  BpsecIssue issue;
};

class BpsecEngine {
 public:
  BpsecEngine(std::shared_ptr<KeyProvider> keys, SecurityPolicy policy = SecurityPolicy{});

  // Verify a serialized BPv7 bundle. This is the router-host entry point.
  VerifyReport verify(ByteView bundleBytes) const;
  VerifyReport verify(const Bytes& bundleBytes) const {
    return verify(ByteView(bundleBytes));
  }

  // Verify an already-parsed bundle. Successful BCB processing decrypts target
  // block data in place so the subsequent BIB phase sees plaintext.
  VerifyReport verifyBundle(Bundle& bundle) const;

  // Sender operations. Each appends a security block to `bundle` and returns
  // the canonical encoding of the new block (also stored in the block list).
  // The HMAC/AES key is supplied directly for the sending host's key store.
  Bytes addBib(Bundle& bundle, std::uint64_t blockNumber, std::uint64_t controlFlags,
               const std::vector<std::uint64_t>& targets, std::uint64_t scopeFlags,
               const EID& source, ByteView hmacKey,
               std::uint64_t shaVariant = kShaVariantHmac256) const;

  Bytes addBcb(Bundle& bundle, std::uint64_t blockNumber, std::uint64_t controlFlags,
                const std::vector<std::uint64_t>& targets, std::uint64_t aadScope,
                const EID& source, ByteView aesKey, ByteView iv,
                std::uint64_t aesVariant = kAesVariantA128Gcm) const;

  // One-shot construction of the canonical nested BIB-then-BCB bundle:
  // `payload` is placed in block number 1 (the mandatory Payload Block), a BIB
  // signs primary+headers+plaintext payload, then a BCB encrypts the payload.
  // Verification order is therefore BCB decrypt/auth first, BIB verify second.
  ProtectOutcome protectNested(const PrimaryBlock& primary, ByteView payload,
                                const EID& securitySource, ByteView hmacKey,
                                ByteView aesKey, const ProtectOptions& options) const;

 private:
  std::shared_ptr<KeyProvider> keys_;
  SecurityPolicy policy_;
};

// Canonical scope byte construction shared by sender and verifier.
// BIB Integrity Protected Plain Text (RFC 9173): primary block (bit 0), the
// security block's own header triple (bit 2), target header triples (bit 1),
// then each target's raw block-type-specific data.
Bytes buildIppt(const Bundle& bundle, const Block& securityBlock, const Asb& asb);

// BCB Additional Authenticated Data using the AAD Scope Flags (same bits).
Bytes buildBcbAad(const Bundle& bundle, const Block& securityBlock, const Asb& asb);

}  // namespace bpsec
