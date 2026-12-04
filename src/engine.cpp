#include "bpsec/engine.h"

#include "bpsec/aes_gcm.h"
#include "bpsec/sha256.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace bpsec {

const char* errorCodeName(BpsecErrorCode code) {
  switch (code) {
    case BpsecErrorCode::Ok: return "Ok";
    case BpsecErrorCode::CborParse: return "CborParse";
    case BpsecErrorCode::NonCanonicalInteger: return "NonCanonicalInteger";
    case BpsecErrorCode::BundleStructure: return "BundleStructure";
    case BpsecErrorCode::AsbStructure: return "AsbStructure";
    case BpsecErrorCode::UnsupportedContext: return "UnsupportedContext";
    case BpsecErrorCode::UnsupportedAlgorithm: return "UnsupportedAlgorithm";
    case BpsecErrorCode::MissingParameter: return "MissingParameter";
    case BpsecErrorCode::BadParameter: return "BadParameter";
    case BpsecErrorCode::KeyNotFound: return "KeyNotFound";
    case BpsecErrorCode::SecuritySourceMismatch: return "SecuritySourceMismatch";
    case BpsecErrorCode::MissingRequiredSecurityBlock: return "MissingRequiredSecurityBlock";
    case BpsecErrorCode::DuplicateSecurityTarget: return "DuplicateSecurityTarget";
    case BpsecErrorCode::TargetBlockNotFound: return "TargetBlockNotFound";
    case BpsecErrorCode::TargetSubstitution: return "TargetSubstitution";
    case BpsecErrorCode::SecurityBlockSelfTarget: return "SecurityBlockSelfTarget";
    case BpsecErrorCode::BibVerifyFailed: return "BibVerifyFailed";
    case BpsecErrorCode::BcbAuthenticationFailed: return "BcbAuthenticationFailed";
    case BpsecErrorCode::InvalidOperation: return "InvalidOperation";
  }
  return "Unknown";
}

void VerifyReport::add(BpsecErrorCode code, std::string message) {
  ok = false;
  issues.push_back(BpsecIssue{code, std::move(message)});
}

void VerifyReport::fail(BpsecErrorCode code, std::string message) { add(code, std::move(message)); }

namespace {

void appendHeaderTriple(Bytes& out, std::uint64_t type, std::uint64_t number,
                        std::uint64_t controlFlags) {
  cborAppendUInt(out, type);
  cborAppendUInt(out, number);
  cborAppendUInt(out, controlFlags);
}

std::string joinTargets(const std::vector<std::uint64_t>& targets) {
  std::ostringstream stream;
  stream << "[";
  for (std::size_t i = 0; i < targets.size(); ++i) {
    if (i) stream << ",";
    stream << targets[i];
  }
  stream << "]";
  return stream.str();
}

}  // namespace

Bytes buildIppt(const Bundle& bundle, const Block& securityBlock, const Asb& asb) {
  const std::uint64_t scope =
      asb.uintParameter(kBibParamIntegrityScopeFlags, kScopeAll);
  Bytes ippt;

  if (scope & kScopePrimaryBlock) {
    Bytes primary = bundle.primary.encodeCbor();
    ippt.insert(ippt.end(), primary.begin(), primary.end());
  }

  if (scope & kScopeSecurityHeader) {
    appendHeaderTriple(ippt, securityBlock.type, securityBlock.number,
                       securityBlock.controlFlags);
  }

  if (scope & kScopeTargetHeader) {
    for (std::uint64_t targetNumber : asb.targets) {
      if (targetNumber == 0) continue;  // Primary Block has no canonical block triple.
      const Block* target = bundle.findBlock(targetNumber);
      if (target == nullptr)
        throw std::runtime_error("IPPT construction: target block " +
                                 std::to_string(targetNumber) + " is missing");
      appendHeaderTriple(ippt, target->type, target->number, target->controlFlags);
    }
  }

  for (std::uint64_t targetNumber : asb.targets) {
    if (targetNumber == 0) continue;  // Primary bytes already covered above.
    const Block* target = bundle.findBlock(targetNumber);
    if (target == nullptr)
      throw std::runtime_error("IPPT construction: target block " +
                               std::to_string(targetNumber) + " is missing");
    ippt.insert(ippt.end(), target->data.begin(), target->data.end());
  }
  return ippt;
}

Bytes buildBcbAad(const Bundle& bundle, const Block& securityBlock, const Asb& asb) {
  const std::uint64_t scope = asb.uintParameter(kCbcParamAadScopeFlags, kScopeAll);
  Bytes aad;

  if (scope & kScopePrimaryBlock) {
    Bytes primary = bundle.primary.encodeCbor();
    aad.insert(aad.end(), primary.begin(), primary.end());
  }

  if (scope & kScopeSecurityHeader) {
    appendHeaderTriple(aad, securityBlock.type, securityBlock.number,
                       securityBlock.controlFlags);
  }

  if (scope & kScopeTargetHeader) {
    for (std::uint64_t targetNumber : asb.targets) {
      if (targetNumber == 0) continue;
      const Block* target = bundle.findBlock(targetNumber);
      if (target == nullptr)
        throw std::runtime_error("AAD construction: target block " +
                                 std::to_string(targetNumber) + " is missing");
      appendHeaderTriple(aad, target->type, target->number, target->controlFlags);
    }
  }
  return aad;
}

BpsecEngine::BpsecEngine(std::shared_ptr<KeyProvider> keys, SecurityPolicy policy)
    : keys_(std::move(keys)), policy_(std::move(policy)) {}

VerifyReport BpsecEngine::verify(ByteView bundleBytes) const {
  VerifyReport report;
  Bundle bundle;
  try {
    bundle = parseBundle(bundleBytes);
  } catch (const CborCanonicalError& e) {
    report.fail(BpsecErrorCode::NonCanonicalInteger, e.what());
    return report;
  } catch (const CborError& e) {
    report.fail(BpsecErrorCode::CborParse, std::string("Bundle CBOR parse failed: ") + e.what());
    return report;
  }
  report.trace.push_back("Parsed BPv7 bundle: 1 primary + " +
                         std::to_string(bundle.blocks.size()) + " blocks");
  return verifyBundle(bundle);
}

VerifyReport BpsecEngine::verifyBundle(Bundle& bundle) const {
  VerifyReport report;

  std::vector<Block*> bcbBlocks = bundle.securityBlocks(kBlockTypeBcb);
  std::vector<Block*> bibBlocks = bundle.securityBlocks(kBlockTypeBib);

  // --- Phase 0: policy-required security block types must still be present. ---
  for (const RequiredBinding& binding : policy_.required) {
    std::vector<Block*> present = bundle.securityBlocks(binding.secBlockType);
    if (present.empty()) {
      report.fail(BpsecErrorCode::MissingRequiredSecurityBlock,
                  "Policy requires security block type " +
                      std::to_string(binding.secBlockType) + " but none is present; "
                      "the security block was likely stripped by a relay");
      return report;
    }
  }

  // --- Phase 1: parse ASBs, then process BCB (decrypt + GCM verify) FIRST. ---
  std::map<Block*, Asb> asbByBlock;
  std::set<std::uint64_t> bcbTargetNumbers;

  auto parseSecurityAsb = [&](Block* block, BpsecErrorCode structureCode) -> bool {
    try {
      Asb asb = parseAsb(ByteView(block->data));
      asbByBlock[block] = std::move(asb);
      return true;
    } catch (const CborCanonicalError& e) {
      report.fail(BpsecErrorCode::NonCanonicalInteger,
                  std::string("Security block #") + std::to_string(block->number) + ": " + e.what());
      return false;
    } catch (const std::exception& e) {
      report.fail(structureCode,
                  std::string("Security block #") + std::to_string(block->number) +
                      " ASB decode failed: " + e.what());
      return false;
    }
  };

  for (Block* bcb : bcbBlocks) {
    if (!parseSecurityAsb(bcb, BpsecErrorCode::AsbStructure)) return report;
    const Asb& asb = asbByBlock[bcb];
    if (policy_.enforceKnownContexts && asb.contextId != kCtxBcbAesGcm) {
      report.fail(BpsecErrorCode::UnsupportedContext,
                  "BCB block #" + std::to_string(bcb->number) + " uses unsupported context " +
                      std::to_string(asb.contextId));
      return report;
    }
    for (std::uint64_t target : asb.targets) bcbTargetNumbers.insert(target);
  }

  // BIBs that are not themselves BCB targets carry plaintext ASBs.
  for (Block* bib : bibBlocks) {
    if (bcbTargetNumbers.count(bib->number) != 0) continue;
    if (!parseSecurityAsb(bib, BpsecErrorCode::AsbStructure)) return report;
    const Asb& asb = asbByBlock[bib];
    if (policy_.enforceKnownContexts && asb.contextId != kCtxBibHmacSha256) {
      report.fail(BpsecErrorCode::UnsupportedContext,
                  "BIB block #" + std::to_string(bib->number) + " uses unsupported context " +
                      std::to_string(asb.contextId));
      return report;
    }
  }

  for (Block* bcb : bcbBlocks) {
    Asb& asb = asbByBlock[bcb];
    report.trace.push_back("BCB block #" + std::to_string(bcb->number) +
                           " context=" + std::to_string(asb.contextId) +
                           " targets=" + joinTargets(asb.targets));

    if (asb.targets.empty()) {
      report.fail(BpsecErrorCode::AsbStructure,
                  "BCB block #" + std::to_string(bcb->number) + " has no target blocks");
      return report;
    }

    Bytes iv = asb.bytesParameter(kCbcParamIv);
    if (iv.size() != 12) {
      report.fail(BpsecErrorCode::BadParameter,
                  "BCB block #" + std::to_string(bcb->number) +
                      " requires a 12-byte GCM IV (got " + std::to_string(iv.size()) + ")");
      return report;
    }
    std::uint64_t aesVariant =
        asb.uintParameter(kCbcParamAesVariant, kAesVariantA128Gcm);
    if (aesVariant != kAesVariantA128Gcm) {
      report.fail(BpsecErrorCode::UnsupportedAlgorithm,
                  "This engine implements AES-128-GCM only; BCB #" +
                      std::to_string(bcb->number) + " requests variant " +
                      std::to_string(aesVariant));
      return report;
    }

    Bytes key;
    if (!keys_ || !keys_->keyFor(kCtxBcbAesGcm, asb.source, asb, key)) {
      report.fail(BpsecErrorCode::KeyNotFound,
                  "No AES key for BCB #" + std::to_string(bcb->number) + " source " +
                      asb.source.toString());
      return report;
    }
    if (key.size() != 16) {
      report.fail(BpsecErrorCode::BadParameter,
                  "AES-128 key for BCB #" + std::to_string(bcb->number) +
                      " must be 16 bytes");
      return report;
    }

    Bytes aad;
    try {
      aad = buildBcbAad(bundle, *bcb, asb);
    } catch (const std::exception& e) {
      report.fail(BpsecErrorCode::TargetBlockNotFound, e.what());
      return report;
    }

    for (std::size_t i = 0; i < asb.targets.size(); ++i) {
      std::uint64_t targetNumber = asb.targets[i];
      if (targetNumber == bcb->number) {
        report.fail(BpsecErrorCode::SecurityBlockSelfTarget,
                    "BCB block #" + std::to_string(bcb->number) + " targets itself");
        return report;
      }
      Block* target = (targetNumber == 0) ? nullptr : bundle.findBlock(targetNumber);
      if (targetNumber != 0 && target == nullptr) {
        report.fail(BpsecErrorCode::TargetBlockNotFound,
                    "BCB block #" + std::to_string(bcb->number) + " references missing "
                    "target block #" + std::to_string(targetNumber));
        return report;
      }
      if (targetNumber == 0) {
        report.fail(BpsecErrorCode::InvalidOperation,
                    "BCB block #" + std::to_string(bcb->number) +
                        " targets the implicit Primary Block (number 0); Primary Block "
                        "confidentiality is not implemented (use a BIB with the Primary "
                        "Block Integrity Scope flag for primary protection)");
        return report;
      }
      Bytes tag = asb.tagForTarget(i);
      if (tag.size() != 16) {
        report.fail(BpsecErrorCode::AsbStructure,
                    "BCB block #" + std::to_string(bcb->number) + " target #" +
                        std::to_string(targetNumber) +
                        " has no 16-byte authentication tag result");
        return report;
      }

      Bytes plaintext;
      bool authenticated = aes128GcmDecrypt(ByteView(key), ByteView(iv), ByteView(aad),
                                            ByteView(target->data), ByteView(tag), plaintext);
      if (!authenticated) {
        report.fail(BpsecErrorCode::BcbAuthenticationFailed,
                    "BCB block #" + std::to_string(bcb->number) + " target #" +
                        std::to_string(targetNumber) +
                        " AES-128-GCM tag verification failed: ciphertext, AAD, IV or tag "
                        "was tampered");
        return report;
      }
      target->data = std::move(plaintext);
      report.trace.push_back("  BCB #" + std::to_string(bcb->number) +
                             " decrypted and authenticated target block #" +
                             std::to_string(targetNumber));

      // A BIB wrapped by this BCB now exposes its ASB for the later BIB phase.
      if (target->type == kBlockTypeBib && asbByBlock.find(target) == asbByBlock.end()) {
        if (!parseSecurityAsb(target, BpsecErrorCode::AsbStructure)) return report;
        const Asb& innerBib = asbByBlock[target];
        if (policy_.enforceKnownContexts && innerBib.contextId != kCtxBibHmacSha256) {
          report.fail(BpsecErrorCode::UnsupportedContext,
                      "Wrapped BIB block #" + std::to_string(target->number) +
                          " uses unsupported context " + std::to_string(innerBib.contextId));
          return report;
        }
        report.trace.push_back("  Recovered wrapped BIB ASB from BCB #" +
                               std::to_string(bcb->number));
      }
    }
    report.bcbBlocksDecrypted.push_back(bcb->number);
  }

  // Any remaining BIB (defensive) must now have a parseable ASB.
  for (Block* bib : bibBlocks) {
    if (asbByBlock.find(bib) == asbByBlock.end()) {
      if (!parseSecurityAsb(bib, BpsecErrorCode::AsbStructure)) return report;
    }
  }

  // --- Phase 2: source binding, duplicate-target, existence and policy checks. ---
  for (const auto& entry : asbByBlock) {
    const Block* block = entry.first;
    const Asb& asb = entry.second;
    if (policy_.enforceSourceEqualsPrimary && asb.source != bundle.primary.source) {
      report.fail(BpsecErrorCode::SecuritySourceMismatch,
                  "Security block #" + std::to_string(block->number) + " source EID " +
                      asb.source.toString() + " does not match Primary Block source " +
                      bundle.primary.source.toString() +
                      " (cross-EID source forgery blocked)");
      return report;
    }
    if (!policy_.allowedSources.empty()) {
      bool allowed = false;
      for (const EID& candidate : policy_.allowedSources)
        if (candidate == asb.source) allowed = true;
      if (!allowed) {
        report.fail(BpsecErrorCode::SecuritySourceMismatch,
                    "Security block #" + std::to_string(block->number) + " source " +
                        asb.source.toString() + " is not in the policy allowed-source list");
        return report;
      }
    }
  }

  {
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> targetOwner;
    std::vector<Block*> allSecurity;
    allSecurity.insert(allSecurity.end(), bcbBlocks.begin(), bcbBlocks.end());
    allSecurity.insert(allSecurity.end(), bibBlocks.begin(), bibBlocks.end());
    for (Block* securityBlock : allSecurity) {
      const Asb& asb = asbByBlock.at(securityBlock);
      std::set<std::uint64_t> localTargets;
      for (std::uint64_t targetNumber : asb.targets) {
        if (targetNumber == securityBlock->number) {
          report.fail(BpsecErrorCode::SecurityBlockSelfTarget,
                      "Security block #" + std::to_string(securityBlock->number) +
                          " lists its own block number as a target");
          return report;
        }
        if (!localTargets.insert(targetNumber).second) {
          report.fail(BpsecErrorCode::DuplicateSecurityTarget,
                      "Target block #" + std::to_string(targetNumber) +
                          " appears twice in the target list of security block #" +
                          std::to_string(securityBlock->number));
          return report;
        }
        auto key = std::make_pair(securityBlock->type, targetNumber);
        auto existing = targetOwner.find(key);
        if (existing != targetOwner.end()) {
          report.fail(BpsecErrorCode::DuplicateSecurityTarget,
                      "Target block #" + std::to_string(targetNumber) +
                          " is pointed to by two type-" +
                          std::to_string(securityBlock->type) +
                          " security blocks: #" + std::to_string(existing->second) +
                          " and #" + std::to_string(securityBlock->number));
          return report;
        }
        targetOwner[key] = securityBlock->number;
      }
    }
  }

  for (Block* bib : bibBlocks) {
    const Asb& asb = asbByBlock.at(bib);
    for (std::uint64_t targetNumber : asb.targets) {
      if (targetNumber != 0 && bundle.findBlock(targetNumber) == nullptr) {
        report.fail(BpsecErrorCode::TargetBlockNotFound,
                    "BIB block #" + std::to_string(bib->number) + " references missing "
                    "target block #" + std::to_string(targetNumber) +
                    " (target block number substitution?)");
        return report;
      }
    }
  }

  for (const RequiredBinding& binding : policy_.required) {
    std::vector<Block*> candidates =
        (binding.secBlockType == kBlockTypeBib) ? bibBlocks : bcbBlocks;
    bool matched = false;
    for (Block* candidate : candidates) {
      const Asb& asb = asbByBlock.at(candidate);
      if (binding.contextId != 0 && asb.contextId != binding.contextId) continue;
      if (asb.source != binding.source) continue;
      if (asb.targets != binding.targets) continue;
      matched = true;
      break;
    }
    if (matched) {
      report.trace.push_back("Policy binding satisfied for block type " +
                             std::to_string(binding.secBlockType) + " targets=" +
                             joinTargets(binding.targets));
      continue;
    }

    for (Block* candidate : candidates) {
      const Asb& asb = asbByBlock.at(candidate);
      if (binding.contextId != 0 && asb.contextId != binding.contextId) continue;
      if (asb.source != binding.source) continue;
      if (asb.targets != binding.targets) {
        report.fail(BpsecErrorCode::TargetSubstitution,
                    "Policy requires type " + std::to_string(binding.secBlockType) +
                        " block sourced by " + binding.source.toString() + " to target " +
                        joinTargets(binding.targets) + " but block #" +
                        std::to_string(candidate->number) + " targets " +
                        joinTargets(asb.targets) + "; target block number substitution blocked");
        return report;
      }
    }
    report.fail(BpsecErrorCode::MissingRequiredSecurityBlock,
                "Policy security binding for type " +
                    std::to_string(binding.secBlockType) + " source " +
                    binding.source.toString() + " targets " +
                    joinTargets(binding.targets) + " was not satisfied");
    return report;
  }

  // --- Phase 3: BIB HMAC verification, only after all BCB processing. ---
  for (Block* bib : bibBlocks) {
    const Asb& asb = asbByBlock.at(bib);
    if (asb.contextId != kCtxBibHmacSha256) {
      report.fail(BpsecErrorCode::UnsupportedContext,
                  "BIB block #" + std::to_string(bib->number) + " is not BIB-HMAC-SHA2");
      return report;
    }
    std::uint64_t shaVariant =
        asb.uintParameter(kBibParamShaVariant, kShaVariantHmac256);
    if (shaVariant != kShaVariantHmac256) {
      report.fail(BpsecErrorCode::UnsupportedAlgorithm,
                  "This engine implements HMAC-SHA-256 (SHA variant 5) only; BIB #" +
                      std::to_string(bib->number) + " requests variant " +
                      std::to_string(shaVariant));
      return report;
    }

    Bytes key;
    if (!keys_ || !keys_->keyFor(kCtxBibHmacSha256, asb.source, asb, key)) {
      report.fail(BpsecErrorCode::KeyNotFound,
                  "No HMAC key for BIB #" + std::to_string(bib->number) + " source " +
                      asb.source.toString());
      return report;
    }

    Bytes ippt;
    try {
      ippt = buildIppt(bundle, *bib, asb);
    } catch (const std::exception& e) {
      report.fail(BpsecErrorCode::TargetBlockNotFound, e.what());
      return report;
    }

    Bytes mac = hmacSha256(ByteView(key), ByteView(ippt));
    Bytes expected = asb.tagForTarget(0);
    if (expected.size() != 32) {
      report.fail(BpsecErrorCode::AsbStructure,
                  "BIB block #" + std::to_string(bib->number) +
                      " HMAC result must be a 32-byte byte string");
      return report;
    }

    report.trace.push_back("BIB block #" + std::to_string(bib->number) +
                           " verifying HMAC-SHA256 over " + std::to_string(ippt.size()) +
                           " IPPT bytes (scope=0x" +
                           std::to_string(asb.uintParameter(kBibParamIntegrityScopeFlags,
                                                             kScopeAll)) + ")");
    if (!constantTimeEqual(ByteView(mac), ByteView(expected))) {
      report.fail(BpsecErrorCode::BibVerifyFailed,
                  "BIB block #" + std::to_string(bib->number) +
                      " HMAC mismatch: Primary Block, target header or payload was "
                      "modified, or the wrong key/source was used");
      return report;
    }
    report.trace.push_back("BIB block #" + std::to_string(bib->number) +
                           " HMAC-SHA256 verified");
    report.bibBlocksVerified.push_back(bib->number);
  }

  report.ok = report.issues.empty();
  return report;
}

Bytes BpsecEngine::addBib(Bundle& bundle, std::uint64_t blockNumber,
                         std::uint64_t controlFlags,
                         const std::vector<std::uint64_t>& targets,
                         std::uint64_t scopeFlags, const EID& source,
                         ByteView hmacKey, std::uint64_t shaVariant) const {
  if (targets.empty()) throw std::invalid_argument("BIB requires at least one target");
  if (bundle.findBlock(blockNumber) != nullptr)
    throw std::invalid_argument("BIB block number already in use");
  for (std::uint64_t target : targets)
    if (target != 0 && bundle.findBlock(target) == nullptr)
      throw std::invalid_argument("BIB target block does not exist");

  Asb asb = Asb::bibHmac(targets, source, scopeFlags, shaVariant);
  Block bibBlock;
  bibBlock.type = kBlockTypeBib;
  bibBlock.number = blockNumber;
  bibBlock.controlFlags = controlFlags;
  bibBlock.crcType = 0;
  bundle.blocks.push_back(bibBlock);
  Block& stored = bundle.blocks.back();

  Bytes ippt = buildIppt(bundle, stored, asb);
  Bytes mac = hmacSha256(hmacKey, ByteView(ippt));
  asb.setSingleTag(std::move(mac));
  stored.data = asb.encode();
  return stored.data;
}

Bytes BpsecEngine::addBcb(Bundle& bundle, std::uint64_t blockNumber,
                          std::uint64_t controlFlags,
                          const std::vector<std::uint64_t>& targets,
                          std::uint64_t aadScope, const EID& source,
                          ByteView aesKey, ByteView iv,
                          std::uint64_t aesVariant) const {
  if (targets.size() != 1)
    throw std::invalid_argument("This engine's BCB sender binds one GCM operation per BCB target");
  const std::uint64_t targetNumber = targets.front();
  if (bundle.findBlock(blockNumber) != nullptr)
    throw std::invalid_argument("BCB block number already in use");
  if (targetNumber == blockNumber)
    throw std::invalid_argument("BCB cannot target its own block");
  Block* target = bundle.findBlock(targetNumber);
  if (target == nullptr) throw std::invalid_argument("BCB target block does not exist");
  if (aesVariant != kAesVariantA128Gcm)
    throw std::invalid_argument("Only AES-128-GCM (variant 1) is implemented");
  if (aesKey.len != 16) throw std::invalid_argument("AES-128 key must be 16 bytes");
  if (iv.len != 12) throw std::invalid_argument("GCM IV must be exactly 12 bytes");

  Asb asb = Asb::bcbAesGcm(targets, source, iv.toBytes(), aesVariant, aadScope);

  Block bcbBlock;
  bcbBlock.type = kBlockTypeBcb;
  bcbBlock.number = blockNumber;
  bcbBlock.controlFlags = controlFlags;
  bcbBlock.crcType = 0;

  Bytes aad = buildBcbAad(bundle, bcbBlock, asb);
  GcmResult sealed =
      aes128GcmEncrypt(aesKey, iv, ByteView(aad), ByteView(target->data));

  // Replace the target's block-type-specific data with the GCM ciphertext.
  target->data = std::move(sealed.ciphertext);

  asb.setSingleTag(std::move(sealed.tag));
  bcbBlock.data = asb.encode();
  bundle.blocks.push_back(std::move(bcbBlock));
  return bundle.blocks.back().data;
}

ProtectOutcome BpsecEngine::protectNested(const PrimaryBlock& primary, ByteView payload,
                                           const EID& securitySource,
                                           ByteView hmacKey, ByteView aesKey,
                                           const ProtectOptions& options) const {
  ProtectOutcome outcome;
  try {
    Bundle bundle;
    bundle.primary = primary;
    Block payloadBlock;
    payloadBlock.type = kBlockTypePayload;
    payloadBlock.number = kPayloadBlockNumber;
    payloadBlock.controlFlags = 0;
    payloadBlock.crcType = 0;
    payloadBlock.data = payload.toBytes();
    bundle.blocks.push_back(std::move(payloadBlock));

    addBib(bundle, options.bibBlockNumber, options.bibControlFlags,
           {kPayloadBlockNumber}, options.bibScopeFlags, securitySource, hmacKey,
           options.shaVariant);
    addBcb(bundle, options.bcbBlockNumber, options.bcbControlFlags,
           {kPayloadBlockNumber}, options.bcbAadScope, securitySource, aesKey,
           options.bcbIv, options.aesVariant);

    outcome.bundle = bundle.encode();
    for (const Block& block : bundle.blocks) {
      if (block.type == kBlockTypeBib) {
        try { outcome.bibTag = parseAsb(ByteView(block.data)).tagResult(); }
        catch (...) {}
      } else if (block.type == kBlockTypeBcb) {
        try { outcome.bcbTag = parseAsb(ByteView(block.data)).tagResult(); }
        catch (...) {}
      }
    }
    outcome.ok = true;
  } catch (const std::exception& e) {
    outcome.ok = false;
    outcome.issue.code = BpsecErrorCode::InvalidOperation;
    outcome.issue.message = e.what();
  }
  return outcome;
}

}  // namespace bpsec
