#pragma once

#include "bpsec/cbor.h"
#include "bpsec/eid.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bpsec {

// BPSec security context identifiers (IANA BPSec Security Context IDs).
constexpr std::uint64_t kCtxBibHmacSha256 = 1;  // RFC 9173 BIB-HMAC-SHA2
constexpr std::uint64_t kCtxBcbAesGcm = 2;      // RFC 9173 BCB-AES-GCM

// ASB security flags (RFC 9172).
constexpr std::uint64_t kAsbFlagContextParametersPresent = 0x01;

// BIB-HMAC-SHA2 context parameter ids (RFC 9173 Table 2).
constexpr std::uint64_t kBibParamShaVariant = 1;
constexpr std::uint64_t kBibParamWrappedKey = 2;
constexpr std::uint64_t kBibParamIntegrityScopeFlags = 3;

// BCB-AES-GCM context parameter ids (RFC 9173).
constexpr std::uint64_t kCbcParamIv = 1;
constexpr std::uint64_t kCbcParamAesVariant = 2;
constexpr std::uint64_t kCbcParamWrappedKey = 3;
constexpr std::uint64_t kCbcParamAadScopeFlags = 4;

// Security result type ids for the default contexts: the single tag/MAC.
constexpr std::uint64_t kSecResultTag = 1;

// Integrity / AAD scope flag bits (RFC 9173 IANA registry).
constexpr std::uint64_t kScopePrimaryBlock = 0x01;
constexpr std::uint64_t kScopeTargetHeader = 0x02;
constexpr std::uint64_t kScopeSecurityHeader = 0x04;
constexpr std::uint64_t kScopeAll = 0x07;

// COSE/RFC 8152 HMAC algorithm values used by the SHA Variant parameter.
constexpr std::uint64_t kShaVariantHmac256 = 5;
constexpr std::uint64_t kShaVariantHmac384 = 6;
constexpr std::uint64_t kShaVariantHmac512 = 7;

// COSE/RFC 8152 AES-GCM algorithm values used by the AES Variant parameter.
constexpr std::uint64_t kAesVariantA128Gcm = 1;
constexpr std::uint64_t kAesVariantA192Gcm = 2;
constexpr std::uint64_t kAesVariantA256Gcm = 3;

struct SecurityParameter {
  std::uint64_t type = 0;
  CborValue value;

  std::uint64_t uintValue() const;
  const Bytes& bytesValue() const;
};

struct SecurityResult {
  std::uint64_t type = 0;
  Bytes value;
};

struct Asb {
  std::vector<std::uint64_t> targets;
  std::uint64_t contextId = 0;
  std::uint64_t flags = 0;
  EID source;
  std::vector<SecurityParameter> parameters;
  // RFC 9172 security-results: one result set per target, ordered identically
  // to `targets`; each set is a list of [result-id, result-value] pairs.
  std::vector<std::vector<SecurityResult>> resultSets;

  const SecurityParameter* findParameter(std::uint64_t type) const;
  std::uint64_t uintParameter(std::uint64_t type, std::uint64_t defaultValue) const;
  Bytes bytesParameter(std::uint64_t type) const;

  const std::vector<SecurityResult>* resultSetFor(std::size_t targetIndex) const;
  static const SecurityResult* findResult(const std::vector<SecurityResult>& set,
                                           std::uint64_t type);
  Bytes tagForTarget(std::size_t targetIndex) const;
  Bytes tagResult() const { return tagForTarget(0); }
  void setSingleTag(Bytes tag);

  Bytes encode() const;
  static Asb decode(const CborValue& value);

  static Asb bibHmac(const std::vector<std::uint64_t>& targets, const EID& source,
                     std::uint64_t scopeFlags, std::uint64_t shaVariant = kShaVariantHmac256);
  static Asb bcbAesGcm(const std::vector<std::uint64_t>& targets, const EID& source,
                        const Bytes& iv, std::uint64_t aesVariant = kAesVariantA128Gcm,
                        std::uint64_t aadScope = kScopeAll);
};

// Parses an ASB from a block-data byte string (one definite CBOR array).
Asb parseAsb(ByteView blockData);

}  // namespace bpsec
