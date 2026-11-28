#ifndef LANDLOCK_SIM_AUDIT_HPP
#define LANDLOCK_SIM_AUDIT_HPP

#include <cstddef>
#include <string>
#include <vector>

#include "landlock_sim/access.hpp"
#include "landlock_sim/rules.hpp"
#include "landlock_sim/tree.hpp"

namespace landlock_sim {

enum class IsolationKind {
  kDenyPathAccess,
  kDenyEscape,
  kDenyRenameGain,
  kDenyLinkGain,
};

std::string to_string(IsolationKind kind) noexcept;

struct IsolationAssertion {
  std::string id;
  IsolationKind kind = IsolationKind::kDenyPathAccess;
  // Target path for kDenyPathAccess, sandbox root for kDenyEscape, and
  // restricted source root for kDenyRenameGain / kDenyLinkGain.
  std::string path;
  // Required for kDenyRenameGain and kDenyLinkGain.
  std::string destination_root;
  AccessMask forbidden_access = 0u;
};

struct AuditViolation {
  std::string assertion_id;
  IsolationKind kind = IsolationKind::kDenyPathAccess;
  std::string operation;
  std::string requested_path;
  std::string resolved_path;
  std::vector<std::size_t> weak_layers;
  std::string detail;
};

struct AuditReport {
  std::vector<AuditViolation> violations;

  bool clean() const noexcept { return violations.empty(); }
  std::string to_string() const;
};

AuditReport audit(const FsTree& tree, const Domain& domain,
                  const std::vector<IsolationAssertion>& assertions);

}  // namespace landlock_sim

#endif  // LANDLOCK_SIM_AUDIT_HPP
