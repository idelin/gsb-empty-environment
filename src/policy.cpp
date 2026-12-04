#include "bpsec/policy.h"

#include "bpsec/bundle.h"

#include <utility>

namespace bpsec {

void SecurityPolicy::requireBib(const EID& source, std::vector<std::uint64_t> targets,
                                std::uint64_t contextId) {
  required.push_back(
      RequiredBinding{kBlockTypeBib, contextId, source, std::move(targets)});
}

void SecurityPolicy::requireBcb(const EID& source, std::vector<std::uint64_t> targets,
                                std::uint64_t contextId) {
  required.push_back(
      RequiredBinding{kBlockTypeBcb, contextId, source, std::move(targets)});
}

std::string StaticKeyProvider::mapKey(std::uint64_t contextId, const EID& source) {
  return std::to_string(contextId) + "|" + source.toString();
}

void StaticKeyProvider::putKey(std::uint64_t contextId, const EID& source, Bytes key) {
  keys_[mapKey(contextId, source)] = std::move(key);
}

void StaticKeyProvider::putKey(std::uint64_t contextId, const EID& source,
                               const std::string& hexKey) {
  putKey(contextId, source, hexDecode(hexKey));
}

bool StaticKeyProvider::keyFor(std::uint64_t contextId, const EID& source,
                                const Asb& /*asb*/, Bytes& keyOut) const {
  auto it = keys_.find(mapKey(contextId, source));
  if (it == keys_.end()) return false;
  keyOut = it->second;
  return true;
}

}  // namespace bpsec
