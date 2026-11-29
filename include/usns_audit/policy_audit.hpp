#pragma once

#include <vector>

#include "usns_audit/id_resolver.hpp"
#include "usns_audit/types.hpp"

namespace usns_audit {

// Protected-host-id leakage, per-tenant authorized-pool containment and
// cross-tenant host subuid/subgid collision checks. The tree must already
// pass validate_namespace_tree before calling this.
AuditResult audit_policy(const std::vector<NamespaceConfig>& nss,
                         const SecurityPolicy& policy,
                         const IdResolver& resolver);

// One-shot facade: runs every validation stage in order.
AuditResult audit_snapshot(const std::vector<NamespaceConfig>& nss,
                           const SecurityPolicy& policy);

}  // namespace usns_audit
