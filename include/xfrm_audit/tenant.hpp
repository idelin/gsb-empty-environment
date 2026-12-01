#pragma once

#include <string>
#include <vector>

#include "xfrm_audit/cube.hpp"

namespace xfrm {

// Find the tenant owning the network that contains `addr` (longest match).
// Returns tenant id, or -1 when unassigned.
inline long tenant_of(U128 addr, bool v6, const std::vector<TenantNet>& tenants) {
  long best = -1;
  unsigned best_len = 0;
  bool found = false;
  for (const TenantNet& t : tenants) {
    if (t.pfx.v6 != v6 || !t.pfx.contains(addr)) {
      continue;
    }
    if (!found || t.pfx.len >= best_len) {
      best = static_cast<long>(t.tenant);
      best_len = t.pfx.len;
      found = true;
    }
  }
  return best;
}

// Detect tunnel-mode selector overreach: the outer tunnel endpoint belongs to
// tenant A, but the inner selector overlaps tenant B's networks, which would
// let tenant B's traffic be injected into / routed out of tenant A's tunnel.
inline void check_tenant_isolation(const Policy& p,
                                   const std::vector<TenantNet>& tenants,
                                   std::vector<Finding>& out) {
  if (p.action != Action::PROTECT || tenants.empty()) {
    return;
  }
  for (const SaTemplate& t : p.tmpl) {
    if (t.mode != Mode::TUNNEL) {
      continue;
    }
    const long owner = tenant_of(t.tunnel_dst.first(), t.tunnel_dst.v6, tenants);
    if (owner < 0) {
      continue;  // endpoint not attributed to any tenant: nothing to compare
    }
    for (const TenantNet& net : tenants) {
      if (static_cast<long>(net.tenant) == owner) {
        continue;
      }
      for (const Prefix* inner : {&p.src, &p.dst}) {
        if (!inner->overlaps(net.pfx)) {
          continue;
        }
        // Evidence: the overlapping part of the foreign tenant's network.
        const Prefix& wider = inner->len <= net.pfx.len ? *inner : net.pfx;
        const Prefix& narrower = inner->len <= net.pfx.len ? net.pfx : *inner;
        U128 lo = wider.first() > narrower.first() ? wider.first() : narrower.first();
        U128 hi = wider.last() < narrower.last() ? wider.last() : narrower.last();
        Finding f;
        f.sev = Severity::ERR;
        f.cat = Category::TENANT_VIOLATION;
        f.policy_id = p.id;
        f.related_id = net.tenant;
        f.message = std::string("tunnel endpoint owned by tenant ") +
                    std::to_string(owner) + " but inner selector " +
                    to_string(*inner) + " overlaps tenant " +
                    std::to_string(net.tenant) + " network " +
                    to_string(net.pfx);
        std::vector<Prefix> ev =
            interval_to_prefixes(lo, hi, net.pfx.v6);
        if (inner == &p.src) {
          f.src_cidrs = std::move(ev);
        } else {
          f.dst_cidrs = std::move(ev);
        }
        out.push_back(std::move(f));
      }
    }
  }
}

// Mirrored selector cube: src/dst and ports swapped (for IN counterpart of
// an OUT policy).
inline Cube mirror_of(const Policy& p) {
  Cube c = cube_of(p);
  std::swap(c.src_lo, c.dst_lo);
  std::swap(c.src_hi, c.dst_hi);
  std::swap(c.sport_lo, c.dport_lo);
  std::swap(c.sport_hi, c.dport_hi);
  c.dir = p.dir == Dir::OUT ? Dir::IN : Dir::OUT;
  return c;
}

// Detect direction asymmetry: an OUT PROTECT policy without a matching IN
// PROTECT policy (whose mirrored selector covers it) lets plaintext packets
// enter the host unverified on the return path.
inline void check_direction_symmetry(const Policy& p,
                                     const std::vector<Policy>& all,
                                     std::vector<Finding>& out) {
  if (p.action != Action::PROTECT || p.dir != Dir::OUT) {
    return;
  }
  const Cube want = mirror_of(p);
  for (const Policy& q : all) {
    if (q.id == p.id || q.action != Action::PROTECT || q.dir != Dir::IN) {
      continue;
    }
    if (cube_covers(cube_of(q), want)) {
      return;  // symmetric IN protection exists
    }
  }
  Finding f;
  f.sev = Severity::ERR;
  f.cat = Category::ASYMMETRY;
  f.policy_id = p.id;
  f.message = std::string("OUT PROTECT policy has no covering IN PROTECT "
                          "counterpart: plaintext can bypass decryption on "
                          "the inbound path");
  f.src_cidrs = interval_to_prefixes(want.src_lo, want.src_hi, want.v6);
  f.dst_cidrs = interval_to_prefixes(want.dst_lo, want.dst_hi, want.v6);
  out.push_back(std::move(f));
}

}  // namespace xfrm
