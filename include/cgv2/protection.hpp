#pragma once

#include "cgv2/cgroup_tree.hpp"

namespace cgv2 {

// Apportions a parent's protection quota among siblings in proportion to
// their configured protection.  The result never exceeds either the
// configured value or the quota.  All arithmetic is integer Q32.32.
Bytes apportionProtection(Bytes quota, Bytes setting,
                          Bytes siblingsSum) noexcept;

// Computes effective memory.min and memory.low for a node using the Linux
// cgroup v2 hierarchical propagation rule:
//
//   quota      = max(0, effective(parent) - direct_usage(parent))
//   effective  = setting                         if sum(siblings) <= quota
//              = floor(setting * quota / sum)    otherwise
//
// The root's effective value is its configured value.
EffectiveProtection effectiveProtection(const Node& node);

}  // namespace cgv2
