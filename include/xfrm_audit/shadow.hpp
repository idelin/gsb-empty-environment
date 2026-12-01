#pragma once

#include <algorithm>
#include <vector>

#include "xfrm_audit/cube.hpp"

namespace xfrm {

// Effective reachable subset of policy `p`: the part of p's selector space
// not claimed by any strictly-higher-priority policy (smaller priority value
// wins in XFRM). Policies with equal priority have undefined order and are
// not subtracted from each other.
inline std::vector<Cube> effective_cubes(const Policy& p,
                                         const std::vector<Policy>& all) {
  std::vector<Cube> space{cube_of(p)};
  for (const Policy& g : all) {
    if (g.id == p.id || g.priority >= p.priority) {
      continue;
    }
    space = subtract_all(space, cube_of(g));
    if (space.empty()) {
      break;
    }
  }
  return space;
}

struct LeakRegion {
  std::uint32_t bypass_policy_id = 0;  // the BYPASS/ALLOW policy causing it
  std::vector<Cube> cubes;             // plaintext-reachable region of `p`
};

// Compute the subset of PROTECT policy `p`'s space whose winning action is
// BYPASS/ALLOW (i.e. sensitive traffic that would leave/enter in plaintext).
//
// For each higher-priority BYPASS/ALLOW policy h, the candidate region is
// h ∩ p, minus:
//   - every policy g with priority < h (g wins over h), and
//   - every PROTECT policy g with h < g < p (traffic is still encrypted).
inline std::vector<LeakRegion> leaked_regions(const Policy& p,
                                              const std::vector<Policy>& all) {
  std::vector<LeakRegion> leaks;
  if (p.action != Action::PROTECT) {
    return leaks;
  }
  const Cube pc = cube_of(p);
  for (const Policy& h : all) {
    if (h.priority >= p.priority) {
      continue;
    }
    if (h.action != Action::BYPASS && h.action != Action::ALLOW) {
      continue;
    }
    Cube inter;
    if (!intersect(pc, cube_of(h), inter)) {
      continue;
    }
    std::vector<Cube> region{inter};
    for (const Policy& g : all) {
      if (g.id == h.id || g.id == p.id || g.priority >= p.priority) {
        continue;
      }
      const bool wins_over_h = g.priority < h.priority;
      const bool protect_between =
          g.action == Action::PROTECT && g.priority > h.priority;
      if (!wins_over_h && !protect_between) {
        continue;
      }
      region = subtract_all(region, cube_of(g));
      if (region.empty()) {
        break;
      }
    }
    if (!region.empty()) {
      leaks.push_back(LeakRegion{h.id, std::move(region)});
    }
  }
  return leaks;
}

// Collect the union of src/dst prefixes covering a set of cubes (evidence).
inline std::vector<Prefix> src_prefixes_of(const std::vector<Cube>& cubes) {
  std::vector<Prefix> out;
  for (const Cube& c : cubes) {
    std::vector<Prefix> ps = interval_to_prefixes(c.src_lo, c.src_hi, c.v6);
    out.insert(out.end(), ps.begin(), ps.end());
  }
  return out;
}

inline std::vector<Prefix> dst_prefixes_of(const std::vector<Cube>& cubes) {
  std::vector<Prefix> out;
  for (const Cube& c : cubes) {
    std::vector<Prefix> ps = interval_to_prefixes(c.dst_lo, c.dst_hi, c.v6);
    out.insert(out.end(), ps.begin(), ps.end());
  }
  return out;
}

}  // namespace xfrm
