#include "test_framework.hpp"
#include "xfrm_audit/audit.hpp"

using namespace xfrm;

namespace {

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

Policy tunnel_out_policy(std::uint32_t id, Prefix src, Prefix dst,
                         std::uint32_t gw_local, std::uint32_t gw_remote) {
  Policy p;
  p.id = id;
  p.dir = Dir::OUT;
  p.action = Action::PROTECT;
  p.priority = 100;
  p.src = src;
  p.dst = dst;
  SaTemplate t;
  t.reqid = 10;
  t.spi = 0x200;
  t.mode = Mode::TUNNEL;
  t.proto = SecProto::ESP;
  t.tunnel_src = Prefix::from_v4(gw_local, 32);
  t.tunnel_dst = Prefix::from_v4(gw_remote, 32);
  p.tmpl.push_back(t);
  return p;
}

}  // namespace

TEST(tunnel_inner_selector_crossing_tenant_flagged) {
  AuditInput in;
  // Tenant 1 owns 10.1.0.0/16 (and the remote gateway 192.0.2.1).
  // Tenant 2 owns 10.2.0.0/16.
  in.tenants.push_back(TenantNet{1, Prefix::from_v4(0x0A010000u, 16)});
  in.tenants.push_back(TenantNet{1, Prefix::from_v4(0xC0000200u, 24)});
  in.tenants.push_back(TenantNet{2, Prefix::from_v4(0x0A020000u, 16)});

  // Tenant 1 tunnel, but inner dst covers tenant 2's /16.
  in.policies.push_back(tunnel_out_policy(1, Prefix::from_v4(0x0A010000u, 16),
                                          Prefix::from_v4(0x0A020000u, 16),
                                          0xC0000201u, 0xC0000202u));
  in.tenants.push_back(TenantNet{1, Prefix::from_v4(0xC0000202u, 32)});

  const std::vector<Finding> fs = audit(in);
  const Finding* f = find_cat(fs, Category::TENANT_VIOLATION);
  CHECK(f != nullptr);
  if (f != nullptr) {
    CHECK(f->related_id == 2);
    CHECK(!f->dst_cidrs.empty());
    CHECK(f->dst_cidrs[0] == Prefix::from_v4(0x0A020000u, 16));
  }
}

TEST(tunnel_within_own_tenant_ok) {
  AuditInput in;
  in.tenants.push_back(TenantNet{1, Prefix::from_v4(0x0A010000u, 16)});
  in.tenants.push_back(TenantNet{1, Prefix::from_v4(0xC0000200u, 24)});
  in.tenants.push_back(TenantNet{2, Prefix::from_v4(0x0A020000u, 16)});
  in.policies.push_back(tunnel_out_policy(1, Prefix::from_v4(0x0A010000u, 16),
                                          Prefix::from_v4(0x0A018000u, 17),
                                          0xC0000201u, 0xC0000202u));
  const std::vector<Finding> fs = audit(in);
  CHECK(!has_cat(fs, Category::TENANT_VIOLATION));
}

TEST(asymmetric_out_without_in_flagged) {
  AuditInput in;
  in.policies.push_back(tunnel_out_policy(1, Prefix::from_v4(0x0A010000u, 16),
                                          Prefix::from_v4(0x0A020000u, 16),
                                          0xC0000201u, 0xC0000202u));
  const std::vector<Finding> fs = audit(in);
  const Finding* f = find_cat(fs, Category::ASYMMETRY);
  CHECK(f != nullptr);
  if (f != nullptr) {
    CHECK(f->policy_id == 1);
    // Evidence is the mirrored (inbound) selector: src = 10.2.0.0/16.
    CHECK(!f->src_cidrs.empty());
    CHECK(f->src_cidrs[0] == Prefix::from_v4(0x0A020000u, 16));
  }
}

TEST(symmetric_pair_ok) {
  AuditInput in;
  Policy out = tunnel_out_policy(1, Prefix::from_v4(0x0A010000u, 16),
                                 Prefix::from_v4(0x0A020000u, 16), 0xC0000201u,
                                 0xC0000202u);
  Policy in_pol = out;
  in_pol.id = 2;
  in_pol.dir = Dir::IN;
  std::swap(in_pol.src, in_pol.dst);
  in.policies.push_back(out);
  in.policies.push_back(in_pol);
  const std::vector<Finding> fs = audit(in);
  CHECK(!has_cat(fs, Category::ASYMMETRY));
}

TEST(covering_in_policy_satisfies_symmetry) {
  AuditInput in;
  Policy out = tunnel_out_policy(1, Prefix::from_v4(0x0A010000u, 24),
                                 Prefix::from_v4(0x0A020000u, 24), 0xC0000201u,
                                 0xC0000202u);
  // IN policy with a wider selector still covers the mirror.
  Policy in_pol = out;
  in_pol.id = 2;
  in_pol.dir = Dir::IN;
  in_pol.src = Prefix::from_v4(0x0A020000u, 16);
  in_pol.dst = Prefix::from_v4(0x0A010000u, 16);
  in.policies.push_back(out);
  in.policies.push_back(in_pol);
  const std::vector<Finding> fs = audit(in);
  CHECK(!has_cat(fs, Category::ASYMMETRY));
}
