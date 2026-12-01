#include "test_framework.hpp"
#include "xfrm_audit/audit.hpp"

using namespace xfrm;

namespace {

Policy protect_policy(std::uint32_t id, std::uint32_t prio, std::uint32_t dst,
                      unsigned len) {
  Policy p;
  p.id = id;
  p.dir = Dir::OUT;
  p.action = Action::PROTECT;
  p.priority = prio;
  p.src = Prefix::from_v4(0, 0);
  p.dst = Prefix::from_v4(dst, len);
  SaTemplate t;
  t.reqid = 1;
  t.spi = 0x100;
  t.mode = Mode::TRANSPORT;
  p.tmpl.push_back(t);
  return p;
}

Policy bypass_policy(std::uint32_t id, std::uint32_t prio, std::uint32_t dst,
                     unsigned len, Action act) {
  Policy p;
  p.id = id;
  p.dir = Dir::OUT;
  p.action = act;
  p.priority = prio;
  p.src = Prefix::from_v4(0, 0);
  p.dst = Prefix::from_v4(dst, len);
  return p;
}

bool has_cat(const std::vector<Finding>& fs, Category c) {
  for (const Finding& f : fs) {
    if (f.cat == c) {
      return true;
    }
  }
  return false;
}

const Finding* find_cat(const std::vector<Finding>& fs, Category c) {
  for (const Finding& f : fs) {
    if (f.cat == c) {
      return &f;
    }
  }
  return nullptr;
}

}  // namespace

TEST(shadow_bypass_leaks_sensitive_subnet) {
  AuditInput in;
  // PROTECT all of 10.1.0.0/16 at priority 100 ...
  in.policies.push_back(protect_policy(1, 100, 0x0A010000u, 16));
  // ... but BYPASS 10.1.5.0/24 at priority 50 (wins).
  in.policies.push_back(bypass_policy(2, 50, 0x0A010500u, 24, Action::BYPASS));

  const std::vector<Finding> fs = audit(in);
  const Finding* leak = find_cat(fs, Category::SHADOW_LEAK);
  CHECK(leak != nullptr);
  if (leak != nullptr) {
    CHECK(leak->policy_id == 1);
    CHECK(leak->related_id == 2);
    CHECK(leak->dst_cidrs.size() == 1);
    CHECK(leak->dst_cidrs[0] == Prefix::from_v4(0x0A010500u, 24));
  }
}

TEST(shadow_allow_also_leaks) {
  AuditInput in;
  in.policies.push_back(protect_policy(1, 100, 0x0A010000u, 16));
  in.policies.push_back(bypass_policy(2, 10, 0x0A018000u, 17, Action::ALLOW));
  const std::vector<Finding> fs = audit(in);
  const Finding* leak = find_cat(fs, Category::SHADOW_LEAK);
  CHECK(leak != nullptr);
  if (leak != nullptr) {
    CHECK(leak->dst_cidrs[0] == Prefix::from_v4(0x0A018000u, 17));
  }
}

TEST(no_leak_when_higher_protect_covers_bypass) {
  AuditInput in;
  in.policies.push_back(protect_policy(1, 100, 0x0A010000u, 16));
  in.policies.push_back(bypass_policy(2, 50, 0x0A010500u, 24, Action::BYPASS));
  // Even higher-priority PROTECT for exactly the bypassed /24.
  in.policies.push_back(protect_policy(3, 10, 0x0A010500u, 24));
  const std::vector<Finding> fs = audit(in);
  CHECK(!has_cat(fs, Category::SHADOW_LEAK));
}

TEST(no_leak_when_bypass_lower_priority) {
  AuditInput in;
  in.policies.push_back(protect_policy(1, 100, 0x0A010000u, 16));
  in.policies.push_back(bypass_policy(2, 200, 0x0A010500u, 24, Action::BYPASS));
  const std::vector<Finding> fs = audit(in);
  CHECK(!has_cat(fs, Category::SHADOW_LEAK));
}

TEST(partial_overlap_reports_only_leaked_part) {
  AuditInput in;
  // PROTECT 10.1.0.0/24
  in.policies.push_back(protect_policy(1, 100, 0x0A010000u, 24));
  // BYPASS 10.1.0.128/25 (inside the /24)
  in.policies.push_back(bypass_policy(2, 50, 0x0A010080u, 25, Action::BYPASS));
  const std::vector<Finding> fs = audit(in);
  const Finding* leak = find_cat(fs, Category::SHADOW_LEAK);
  CHECK(leak != nullptr);
  if (leak != nullptr) {
    CHECK(leak->dst_cidrs.size() == 1);
    CHECK(leak->dst_cidrs[0] == Prefix::from_v4(0x0A010080u, 25));
  }
}

TEST(dead_policy_detected) {
  AuditInput in;
  in.policies.push_back(protect_policy(1, 100, 0x0A010000u, 16));
  // Higher-priority BLOCK covering the whole /16.
  in.policies.push_back(bypass_policy(2, 50, 0x0A010000u, 16, Action::BLOCK));
  const std::vector<Finding> fs = audit(in);
  CHECK(has_cat(fs, Category::DEAD_POLICY));
  // BLOCK does not leak plaintext.
  CHECK(!has_cat(fs, Category::SHADOW_LEAK));
}

TEST(effective_set_excludes_higher_priority_space) {
  std::vector<Policy> all;
  all.push_back(protect_policy(1, 100, 0x0A010000u, 16));
  all.push_back(bypass_policy(2, 50, 0x0A010500u, 24, Action::BYPASS));
  const std::vector<Cube> eff = effective_cubes(all[0], all);
  CHECK(!eff.empty());
  // The effective set must not intersect the bypass /24.
  const Cube bc = cube_of(all[1]);
  for (const Cube& c : eff) {
    Cube tmp;
    CHECK(!intersect(c, bc, tmp));
  }
}

TEST(ipv6_shadow_leak) {
  AuditInput in;
  Policy p;
  p.id = 1;
  p.dir = Dir::OUT;
  p.action = Action::PROTECT;
  p.priority = 100;
  p.src = Prefix::from_v6(U128{0, 0}, 0);
  p.dst = Prefix::from_v6(U128{0x20010db8ull, 0}, 32);
  SaTemplate t;
  t.reqid = 1;
  p.tmpl.push_back(t);
  in.policies.push_back(p);

  Policy b;
  b.id = 2;
  b.dir = Dir::OUT;
  b.action = Action::BYPASS;
  b.priority = 50;
  b.src = Prefix::from_v6(U128{0, 0}, 0);
  b.dst = Prefix::from_v6(U128{0x20010db8ull, 0}, 48);
  in.policies.push_back(b);

  const std::vector<Finding> fs = audit(in);
  const Finding* leak = find_cat(fs, Category::SHADOW_LEAK);
  CHECK(leak != nullptr);
  if (leak != nullptr) {
    CHECK(leak->dst_cidrs.size() == 1);
    CHECK(leak->dst_cidrs[0] == Prefix::from_v6(U128{0x20010db8ull, 0}, 48));
  }
}
