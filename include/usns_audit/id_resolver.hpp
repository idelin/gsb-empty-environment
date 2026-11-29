#pragma once

#include <vector>

#include "usns_audit/types.hpp"

namespace usns_audit {

// Projects inside-id intervals of arbitrary nested user namespaces up to the
// init_user_ns host id space through the full parent chain.
class IdResolver {
 public:
  explicit IdResolver(std::vector<NamespaceConfig> namespaces);

  // Returns the merged host (init_user_ns) intervals that the given
  // namespace's inside ids of `kind` resolve to. Returns an empty vector when
  // the namespace or map does not exist.
  std::vector<IdInterval> resolve_to_host(const std::string& ns_id,
                                          IdKind kind) const;

 private:
  std::vector<NamespaceConfig> namespaces_;

  const NamespaceConfig* find(const std::string& id) const noexcept;
  std::vector<IdInterval> project_up(const NamespaceConfig& ns,
                                     IdKind kind,
                                     std::uint64_t start,
                                     std::uint64_t length) const;
};

}  // namespace usns_audit
