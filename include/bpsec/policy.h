#pragma once

#include "bpsec/asb.h"
#include "bpsec/eid.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bpsec {

// A local security policy binding: a security block of `secBlockType`
// (BIB=11 / BCB=12) using `contextId` and sourced by `source` MUST protect
// exactly the listed target block numbers.
struct RequiredBinding {
  std::uint64_t secBlockType = 0;
  std::uint64_t contextId = 0;
  EID source;
  std::vector<std::uint64_t> targets;
};

struct SecurityPolicy {
  // Every ASB security source must equal the Primary Block source (the
  // cross-EID forgery check). When `allowedSources` is non-empty the ASB
  // source must additionally be one of those EIDs.
  bool enforceSourceEqualsPrimary = true;
  std::vector<EID> allowedSources;

  // Reject two security blocks of the same type whose target lists overlap
  // (or a duplicated target inside one list).
  bool enforceUniqueSameTypeTargets = true;

  // Require every parsed ASB to use a context the engine implements.
  bool enforceKnownContexts = true;

  std::vector<RequiredBinding> required;

  void requireBib(const EID& source, std::vector<std::uint64_t> targets,
                  std::uint64_t contextId = kCtxBibHmacSha256);
  void requireBcb(const EID& source, std::vector<std::uint64_t> targets,
                   std::uint64_t contextId = kCtxBcbAesGcm);
};

// Supplies cryptographic keys to the engine. Implementations may resolve keys
// from a KMS, HSM, or per-source key table.
class KeyProvider {
 public:
  virtual ~KeyProvider() = default;
  virtual bool keyFor(std::uint64_t contextId, const EID& source,
                      const Asb& asb, Bytes& keyOut) const = 0;
};

// Simple in-memory key table keyed by (security context id, source EID string).
class StaticKeyProvider : public KeyProvider {
 public:
  void putKey(std::uint64_t contextId, const EID& source, Bytes key);
  void putKey(std::uint64_t contextId, const EID& source, const std::string& hexKey);

  bool keyFor(std::uint64_t contextId, const EID& source,
              const Asb& asb, Bytes& keyOut) const override;

 private:
  std::map<std::string, Bytes> keys_;
  static std::string mapKey(std::uint64_t contextId, const EID& source);
};

}  // namespace bpsec
