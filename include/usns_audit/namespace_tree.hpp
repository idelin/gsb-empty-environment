#pragma once

#include <vector>

#include "usns_audit/types.hpp"

namespace usns_audit {

// Validates the parent/child structure of the namespace tree:
// unique IDs, single init_user_ns root, no dangling parents, no cycles,
// nesting depth <= 32, direct-parent inside-range coverage of every child
// outside range, and the unprivileged setgroups=deny / creator-egid policy.
AuditResult validate_namespace_tree(const std::vector<NamespaceConfig>& nss);

}  // namespace usns_audit
