#pragma once

#include <string>
#include <vector>

#include "xfrm_audit/sa_check.hpp"
#include "xfrm_audit/shadow.hpp"
#include "xfrm_audit/tenant.hpp"

namespace xfrm {

// Run the full audit and return all findings.
inline std::vector<Finding> audit(const AuditInput& in) {
  std::vector<Finding> out;

  // 1) Shadowing / plaintext-leak analysis.
  for (const Policy& p : in.policies) {
    if (p.action != Action::PROTECT) {
      continue;
    }
    for (const LeakRegion& leak : leaked_regions(p, in.policies)) {
      Finding f;
      f.sev = Severity::ERR;
      f.cat = Category::SHADOW_LEAK;
      f.policy_id = p.id;
      f.related_id = leak.bypass_policy_id;
      f.message = std::string("higher-priority BYPASS/ALLOW policy ") +
                  std::to_string(leak.bypass_policy_id) + " shadows PROTECT policy " +
                  std::to_string(p.id) + ": sensitive traffic leaves in plaintext";
      f.src_cidrs = src_prefixes_of(leak.cubes);
      f.dst_cidrs = dst_prefixes_of(leak.cubes);
      out.push_back(std::move(f));
    }
    if (effective_cubes(p, in.policies).empty()) {
      Finding f;
      f.sev = Severity::WARN;
      f.cat = Category::DEAD_POLICY;
      f.policy_id = p.id;
      f.message = "PROTECT policy is fully shadowed by higher-priority "
                  "policies and can never match";
      out.push_back(std::move(f));
    }
  }

  // 2) SA template <-> SAD consistency and crypto policy.
  for (const Policy& p : in.policies) {
    check_policy_sa_binding(p, in.sad, out);
  }
  for (const SadEntry& sa : in.sad) {
    check_sa_crypto(sa, in.opts, out);
  }
  check_esn_pairing(in.sad, out);

  // 3) Tenant isolation and direction symmetry.
  for (const Policy& p : in.policies) {
    check_tenant_isolation(p, in.tenants, out);
    check_direction_symmetry(p, in.policies, out);
  }

  return out;
}

}  // namespace xfrm
