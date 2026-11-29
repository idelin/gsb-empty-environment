#include "usns_audit/policy_audit.hpp"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

#include "usns_audit/map_validator.hpp"
#include "usns_audit/namespace_tree.hpp"

namespace usns_audit {

namespace {

bool hits_ranges(const IdInterval& interval,
                 const std::vector<IdRange>& ranges) {
  for (const IdRange& range : ranges) {
    const IdInterval candidate{range.start, range.length};
    if (intervals_intersect(interval, candidate)) {
      return true;
    }
  }
  return false;
}

const TenantPool* find_pool(
    const std::string& tenant,
    const std::vector<TenantPool>& pools) {
  for (const TenantPool& pool : pools) {
    if (pool.tenant_group == tenant) {
      return &pool;
    }
  }
  return nullptr;
}

void check_protected_and_pools(
    const NamespaceConfig& ns,
    const SecurityPolicy& policy,
    const IdResolver& resolver,
    AuditResult& result) {
  struct KindSpec {
    IdKind kind;
    const std::vector<IdRange>* protected_ranges;
  };
  const KindSpec specs[] = {
      {IdKind::Uid, &policy.protected_uid_ranges},
      {IdKind::Gid, &policy.protected_gid_ranges},
  };

  for (const KindSpec& spec : specs) {
    const std::vector<IdInterval> host_intervals =
        resolver.resolve_to_host(ns.id, spec.kind);
    for (const IdInterval& interval : host_intervals) {
      if (hits_ranges(interval, *spec.protected_ranges)) {
        AuditIssue issue;
        issue.code = AuditCode::ProtectedHostIdLeak;
        issue.namespace_id = ns.id;
        issue.id_kind = spec.kind;
        issue.interval_start = interval.start;
        issue.interval_length = interval.length;
        issue.detail =
            "inside ids transitively resolve to a protected host id";
        result.issues.push_back(issue);
      }
    }

    if (ns.tenant_group.empty()) {
      continue;
    }
    const TenantPool* pool = find_pool(ns.tenant_group, policy.tenant_pools);
    if (pool == nullptr) {
      continue;
    }
    const std::vector<IdRange>& allowed =
        spec.kind == IdKind::Uid ? pool->uid_ranges : pool->gid_ranges;
    for (const IdInterval& interval : host_intervals) {
      if (!is_fully_covered(interval.start, interval.length, allowed)) {
        AuditIssue issue;
        issue.code = AuditCode::TenantPoolViolation;
        issue.namespace_id = ns.id;
        issue.id_kind = spec.kind;
        issue.interval_start = interval.start;
        issue.interval_length = interval.length;
        issue.tenant_a = ns.tenant_group;
        issue.detail =
            "resolved host ids escape the tenant's authorized id pool";
        result.issues.push_back(issue);
      }
    }
  }
}

void check_cross_tenant(const std::vector<NamespaceConfig>& nss,
                        const IdResolver& resolver,
                        AuditResult& result) {
  std::unordered_map<std::string,
                     std::unordered_map<int, std::vector<IdInterval>>>
      tenant_host;

  for (const NamespaceConfig& ns : nss) {
    if (ns.tenant_group.empty() || ns.is_root) {
      continue;
    }
    const int uid_index = static_cast<int>(IdKind::Uid);
    const int gid_index = static_cast<int>(IdKind::Gid);
    auto& uid_bucket = tenant_host[ns.tenant_group][uid_index];
    auto& gid_bucket = tenant_host[ns.tenant_group][gid_index];
    const std::vector<IdInterval> uid_host =
        resolver.resolve_to_host(ns.id, IdKind::Uid);
    const std::vector<IdInterval> gid_host =
        resolver.resolve_to_host(ns.id, IdKind::Gid);
    uid_bucket.insert(uid_bucket.end(), uid_host.begin(), uid_host.end());
    gid_bucket.insert(gid_bucket.end(), gid_host.begin(), gid_host.end());
  }

  for (auto& tenant_entry : tenant_host) {
    for (auto& kind_entry : tenant_entry.second) {
      kind_entry.second = merge_intervals(kind_entry.second);
    }
  }

  std::vector<std::string> tenants;
  tenants.reserve(tenant_host.size());
  for (auto& entry : tenant_host) {
    tenants.push_back(entry.first);
  }
  std::sort(tenants.begin(), tenants.end());

  for (std::size_t i = 0; i < tenants.size(); ++i) {
    for (std::size_t j = i + 1; j < tenants.size(); ++j) {
      const auto& map_a = tenant_host[tenants[i]];
      const auto& map_b = tenant_host[tenants[j]];
      for (int kind_index = 0; kind_index <= 1; ++kind_index) {
        const auto bucket_a = map_a.find(kind_index);
        const auto bucket_b = map_b.find(kind_index);
        if (bucket_a == map_a.end() || bucket_b == map_b.end()) {
          continue;
        }
        for (const IdInterval& interval_a : bucket_a->second) {
          for (const IdInterval& interval_b : bucket_b->second) {
            if (intervals_intersect(interval_a, interval_b)) {
              AuditIssue issue;
              issue.code = AuditCode::CrossTenantOverlap;
              issue.id_kind = kind_index == 0 ? IdKind::Uid : IdKind::Gid;
              issue.tenant_a = tenants[i];
              issue.tenant_b = tenants[j];
              issue.interval_start =
                  interval_a.start > interval_b.start
                      ? interval_a.start
                      : interval_b.start;
              issue.interval_length = 1;
              issue.detail =
                  "tenant subuid/subgid host ranges collide";
              result.issues.push_back(issue);
            }
          }
        }
      }
    }
  }
}

}  // namespace

AuditResult audit_policy(const std::vector<NamespaceConfig>& nss,
                         const SecurityPolicy& policy,
                         const IdResolver& resolver) {
  AuditResult result;
  for (const NamespaceConfig& ns : nss) {
    if (ns.is_root) {
      continue;
    }
    check_protected_and_pools(ns, policy, resolver, result);
  }
  check_cross_tenant(nss, resolver, result);
  return result;
}

AuditResult audit_snapshot(const std::vector<NamespaceConfig>& nss,
                           const SecurityPolicy& policy) {
  AuditResult result;

  for (const NamespaceConfig& ns : nss) {
    if (ns.uid_map.has_value()) {
      const AuditResult uid_result =
          validate_map_table(ns.uid_map.value(), IdKind::Uid, ns.id);
      result.issues.insert(result.issues.end(),
                           uid_result.issues.begin(),
                           uid_result.issues.end());
    }
    if (ns.gid_map.has_value()) {
      const AuditResult gid_result =
          validate_map_table(ns.gid_map.value(), IdKind::Gid, ns.id);
      result.issues.insert(result.issues.end(),
                           gid_result.issues.begin(),
                           gid_result.issues.end());
    }
  }
  if (!result.ok()) {
    return result;
  }

  const AuditResult tree_result = validate_namespace_tree(nss);
  result.issues.insert(result.issues.end(),
                       tree_result.issues.begin(),
                       tree_result.issues.end());
  if (!result.ok()) {
    return result;
  }

  const IdResolver resolver(nss);
  const AuditResult policy_result = audit_policy(nss, policy, resolver);
  result.issues.insert(result.issues.end(),
                       policy_result.issues.begin(),
                       policy_result.issues.end());
  return result;
}

}  // namespace usns_audit
