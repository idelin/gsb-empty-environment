#include "sepolicy_gate/analyzer.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace sepgate {
namespace {

std::string joinStrings(const std::vector<std::string>& values, const std::string& separator) {
    std::ostringstream out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out << separator;
        }
        out << values[i];
    }
    return out.str();
}

std::string sortedJoin(const std::set<std::string>& values, const std::string& separator) {
    return joinStrings(std::vector<std::string>(values.begin(), values.end()), separator);
}

bool isGranting(RuleKind kind) {
    return kind == RuleKind::Allow || kind == RuleKind::AuditAllow;
}

// Merge key for primitive edges.
struct EdgeKey {
    std::string from;
    std::string to;
    std::string kind;
    std::string clazz;
    bool operator<(const EdgeKey& other) const {
        return std::tie(from, to, kind, clazz) <
               std::tie(other.from, other.to, other.kind, other.clazz);
    }
};

} // namespace

bool isRestrictedNetworkDomain(const std::string& typeName,
                               const ResolvedPolicy& resolved,
                               const GateOptions& options) {
    for (const std::string& name : options.restrictedDomains) {
        if (name == typeName) {
            return true;
        }
    }
    for (const std::string& prefix : options.restrictedPrefixes) {
        if (typeName.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    auto attrsIt = resolved.typeAttrs.find(typeName);
    if (attrsIt != resolved.typeAttrs.end()) {
        if (attrsIt->second.count("restricted_net_domain") != 0 ||
            attrsIt->second.count("restricted_network_domain") != 0) {
            return true;
        }
    }
    return false;
}

GraphModel buildGraph(const ResolvedPolicy& resolved) {
    GraphModel graph;
    std::map<EdgeKey, GraphEdge> merged;

    auto addEdge = [&](const ConcreteRule& rule, const std::string& kind,
                       const std::vector<std::string>& matchedPerms) {
        if (matchedPerms.empty()) {
            return;
        }
        EdgeKey key{rule.source, rule.target, kind, rule.clazz};
        auto it = merged.find(key);
        if (it == merged.end()) {
            GraphEdge edge;
            edge.from = rule.source;
            edge.to = rule.target;
            edge.kind = kind;
            edge.clazz = rule.clazz;
            edge.perms = matchedPerms;
            edge.locations.push_back(rule.loc);
            merged.emplace(key, std::move(edge));
        } else {
            for (const std::string& perm : matchedPerms) {
                if (std::find(it->second.perms.begin(), it->second.perms.end(), perm) ==
                    it->second.perms.end()) {
                    it->second.perms.push_back(perm);
                }
            }
            bool knownLoc = false;
            for (const SourceLocation& loc : it->second.locations) {
                if (loc.file == rule.loc.file && loc.line == rule.loc.line) {
                    knownLoc = true;
                    break;
                }
            }
            if (!knownLoc) {
                it->second.locations.push_back(rule.loc);
            }
        }
        graph.nodes.insert(rule.source);
        graph.nodes.insert(rule.target);
    };

    for (const ConcreteRule& rule : resolved.rules) {
        if (!isGranting(rule.kind)) {
            continue;
        }
        std::vector<std::string> matched;
        if (rule.clazz == "file") {
            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isWritePermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "file-write", matched);

            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isRelabelToPermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "file-relabelto", matched);

            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isExecutePermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "file-execute", matched);

            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isEntrypointPermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "file-entrypoint", matched);

            matched.clear();
            if (rule.perms.count("read") != 0) {
                matched.push_back("read");
            }
            addEdge(rule, "file-read", matched);
        } else if (rule.clazz == "process") {
            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isTransitionPermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "process-transition", matched);

            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isInjectionPermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "process-inject", matched);
        } else if (rule.clazz == "security") {
            matched.clear();
            for (const std::string& perm : rule.perms) {
                if (isPolicyControlPermission(perm)) {
                    matched.push_back(perm);
                }
            }
            addEdge(rule, "policy-modify", matched);
        }
    }

    for (auto& entry : merged) {
        graph.edges.push_back(std::move(entry.second));
    }
    for (std::size_t i = 0; i < graph.edges.size(); ++i) {
        const GraphEdge& edge = graph.edges[i];
        graph.nodes.insert(edge.from);
        graph.nodes.insert(edge.to);
        graph.outgoing[edge.from].push_back(i);
    }
    return graph;
}

namespace {

using PermMap = std::map<std::pair<std::string, std::string>, std::set<std::string>>;

void addPerms(PermMap& map, const std::string& from, const std::string& to,
              const std::vector<std::string>& perms) {
    std::set<std::string>& slot = map[{from, to}];
    slot.insert(perms.begin(), perms.end());
}

bool hasExactPerm(const PermMap& map, const std::string& from, const std::string& to,
                  const std::string& perm) {
    auto it = map.find({from, to});
    return it != map.end() && it->second.count(perm) != 0;
}

void mergeStep(std::vector<EscapeStep>& steps, const EscapeStep& candidate) {
    for (EscapeStep& existing : steps) {
        if (existing.mechanism == candidate.mechanism &&
            existing.from == candidate.from && existing.to == candidate.to &&
            existing.fileType == candidate.fileType) {
            for (const std::string& perm : candidate.permissions) {
                if (std::find(existing.permissions.begin(), existing.permissions.end(),
                              perm) == existing.permissions.end()) {
                    existing.permissions.push_back(perm);
                }
            }
            for (const SourceLocation& loc : candidate.locations) {
                bool known = false;
                for (const SourceLocation& existingLoc : existing.locations) {
                    if (existingLoc.file == loc.file && existingLoc.line == loc.line) {
                        known = true;
                        break;
                    }
                }
                if (!known) {
                    existing.locations.push_back(loc);
                }
            }
            return;
        }
    }
    steps.push_back(candidate);
}

} // namespace

std::vector<EscapeStep> deriveEscalationSteps(const ResolvedPolicy& resolved,
                                              const GraphModel& graph) {
    std::vector<EscapeStep> steps;

    PermMap plantCap;    // domain -> executable/file type : write/relabel perms
    PermMap executeCap;  // domain -> file type : execute perms
    PermMap entryCap;    // target domain -> file type : entrypoint
    PermMap transitionCap; // source domain -> target domain : transition

    for (const GraphEdge& edge : graph.edges) {
        if (edge.kind == "file-write" || edge.kind == "file-relabelto") {
            addPerms(plantCap, edge.from, edge.to, edge.perms);
        } else if (edge.kind == "file-execute") {
            addPerms(executeCap, edge.from, edge.to, edge.perms);
        } else if (edge.kind == "file-entrypoint") {
            addPerms(entryCap, edge.from, edge.to, edge.perms);
        } else if (edge.kind == "process-transition") {
            addPerms(transitionCap, edge.from, edge.to, edge.perms);
        } else if (edge.kind == "process-inject") {
            EscapeStep step;
            step.from = edge.from;
            step.to = edge.to;
            step.mechanism = "process-injection";
            step.permissions = edge.perms;
            step.locations = edge.locations;
            step.evidence = edge.from + " may use process:" +
                            joinStrings(edge.perms, ",") + " against " + edge.to +
                            " (runtime injection / dynamic transition).";
            mergeStep(steps, step);
        } else if (edge.kind == "policy-modify") {
            EscapeStep step;
            step.from = edge.from;
            step.to = kPolicyControlNode;
            step.mechanism = "policy-control";
            step.permissions = edge.perms;
            step.locations = edge.locations;
            step.evidence = edge.from + " holds security:" +
                            joinStrings(edge.perms, ",") + " on " + edge.to +
                            " (can load or disable the policy matrix).";
            mergeStep(steps, step);
        }
    }

    // Write/relabel-to executable + domain transition + entrypoint composition.
    for (const ConcreteRule& rule : resolved.rules) {
        if (rule.kind != RuleKind::TypeTransition) {
            continue;
        }
        const std::string& source = rule.source;
        const std::string& fileType = rule.target;
        const std::string& newDomain = rule.newDomain;

        auto plantIt = plantCap.find({source, fileType});
        bool plantable = plantIt != plantCap.end() && !plantIt->second.empty();
        bool canTransition = hasExactPerm(transitionCap, source, newDomain, "transition");
        bool hasEntrypoint = hasExactPerm(entryCap, newDomain, fileType, "entrypoint");
        bool canExecute = hasExactPerm(executeCap, source, fileType, "execute");

        if (!plantable || !canTransition || !hasEntrypoint || !canExecute) {
            continue;
        }

        EscapeStep step;
        step.from = source;
        step.to = newDomain;
        step.mechanism = "write-transition";
        step.fileType = fileType;
        step.locations.push_back(rule.loc);
        step.permissions = std::vector<std::string>(plantIt->second.begin(),
                                                     plantIt->second.end());
        // Attach supporting rule locations from the graph edges.
        for (const GraphEdge& edge : graph.edges) {
            bool supporting =
                (edge.kind == "process-transition" && edge.from == source &&
                 edge.to == newDomain) ||
                (edge.kind == "file-entrypoint" && edge.from == newDomain &&
                 edge.to == fileType) ||
                ((edge.kind == "file-write" || edge.kind == "file-relabelto" ||
                  edge.kind == "file-execute") &&
                 edge.from == source && edge.to == fileType);
            if (supporting) {
                step.locations.insert(step.locations.end(), edge.locations.begin(),
                                      edge.locations.end());
            }
        }
        std::vector<std::string> evidencePerms = step.permissions;
        evidencePerms.push_back("transition");
        evidencePerms.push_back("entrypoint");
        step.permissions = evidencePerms;
        std::sort(step.permissions.begin(), step.permissions.end());
        step.permissions.erase(std::unique(step.permissions.begin(),
                                            step.permissions.end()),
                                step.permissions.end());
        step.evidence = source + " can write/relabel executable type " + fileType +
                        " (" + sortedJoin(plantIt->second, ",") + "), and "
                        "type_transition " + source + " " + fileType + ":process " +
                        newDomain + " is backed by process:transition and " +
                        newDomain + " file:entrypoint on " + fileType + ".";
        mergeStep(steps, step);
    }

    std::sort(steps.begin(), steps.end(), [](const EscapeStep& left,
                                              const EscapeStep& right) {
        if (left.from != right.from) return left.from < right.from;
        if (left.to != right.to) return left.to < right.to;
        if (left.mechanism != right.mechanism) return left.mechanism < right.mechanism;
        return left.fileType < right.fileType;
    });
    return steps;
}

namespace {

void dfsEscapePath(const std::string& node,
                   const std::map<std::string, std::vector<std::size_t>>& adjacency,
                   const std::vector<EscapeStep>& steps,
                   const std::set<std::string>& targets,
                   int maxDepth,
                   std::vector<std::string>& pathNodes,
                   std::vector<std::size_t>& pathStepIndices,
                   std::set<std::string>& visited,
                   std::vector<EscapePath>& out,
                   std::size_t cap) {
    if (out.size() >= cap) {
        return;
    }
    if (pathStepIndices.size() > static_cast<std::size_t>(maxDepth)) {
        return;
    }
    if (!pathStepIndices.empty() && targets.count(node) != 0) {
        EscapePath path;
        path.nodes = pathNodes;
        path.target = node;
        path.hops = static_cast<int>(pathStepIndices.size());
        for (std::size_t index : pathStepIndices) {
            path.steps.push_back(steps[index]);
        }
        out.push_back(std::move(path));
        return; // A privileged sink is terminal for escape search.
    }

    auto adjIt = adjacency.find(node);
    if (adjIt == adjacency.end()) {
        return;
    }
    for (std::size_t stepIndex : adjIt->second) {
        const EscapeStep& step = steps[stepIndex];
        if (visited.count(step.to) != 0) {
            continue;
        }
        visited.insert(step.to);
        pathNodes.push_back(step.to);
        pathStepIndices.push_back(stepIndex);
        dfsEscapePath(step.to, adjacency, steps, targets, maxDepth, pathNodes,
                      pathStepIndices, visited, out, cap);
        pathStepIndices.pop_back();
        pathNodes.pop_back();
        visited.erase(step.to);
        if (out.size() >= cap) {
            return;
        }
    }
}

} // namespace

std::vector<EscapePath> findEscapePaths(const ResolvedPolicy& resolved,
                                        const std::vector<EscapeStep>& steps,
                                        const GateOptions& options) {
    (void)resolved;
    std::map<std::string, std::vector<std::size_t>> adjacency;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        adjacency[steps[i].from].push_back(i);
    }
    std::set<std::string> targets(options.privilegedDomains.begin(),
                                  options.privilegedDomains.end());
    targets.insert(kPolicyControlNode);

    std::vector<EscapePath> paths;
    for (const std::string& start : options.startDomains) {
        if (adjacency.count(start) == 0) {
            continue;
        }
        std::vector<std::string> pathNodes = {start};
        std::vector<std::size_t> pathStepIndices;
        std::set<std::string> visited = {start};
        dfsEscapePath(start, adjacency, steps, targets, options.maxPathDepth,
                       pathNodes, pathStepIndices, visited, paths,
                       options.maxPathsPerStart);
    }
    std::sort(paths.begin(), paths.end(), [](const EscapePath& left,
                                             const EscapePath& right) {
        if (left.hops != right.hops) return left.hops < right.hops;
        return left.nodes < right.nodes;
    });
    return paths;
}

namespace {

void auditNeverallow(const ResolvedPolicy& resolved, const GateOptions& options,
                     AnalysisResult& result) {
    if (!options.checkNeverallow) {
        return;
    }
    for (const TeRule& rule : resolved.policy->rules) {
        if (rule.kind == RuleKind::NeverAllow) {
            ++result.neverallowRules;
        }
    }

    std::set<std::string> emitted;
    for (const ConcreteRule& constraint : resolved.rules) {
        if (constraint.kind != RuleKind::NeverAllow) {
            continue;
        }
        for (const ConcreteRule& grant : resolved.rules) {
            if (!isGranting(grant.kind)) {
                continue;
            }
            if (grant.clazz != constraint.clazz) {
                continue;
            }
            if (grant.source != constraint.source || grant.target != constraint.target) {
                continue;
            }
            if (!permissionsOverlap(grant.perms,
                                    std::vector<std::string>(constraint.perms.begin(),
                                                             constraint.perms.end()))) {
                continue;
            }
            std::string key = std::to_string(constraint.ruleIndex) + "|" +
                              std::to_string(grant.ruleIndex) + "|" + grant.source +
                              "|" + grant.target + "|" + grant.clazz;
            if (!emitted.insert(key).second) {
                continue;
            }
            ++result.neverallowViolations;
            std::ostringstream message;
            message << "neverallow 安全底线被违反：" << ruleKindName(grant.kind) << " "
                    << grant.source << " " << grant.target << ":" << grant.clazz << " {"
                    << sortedJoin(grant.perms, " ") << "} 命中第 "
                    << constraint.loc.line << " 行的 neverallow（Attribute/差集已展开）。";
            Finding finding = makeFinding("NEVERALLOW_VIOLATION", Severity::Error,
                                          message.str(), constraint.loc);
            finding.evidence.push_back(grant.loc);
            std::ostringstream detail;
            detail << "expanded pair: " << grant.source << " -> " << grant.target
                   << " class=" << grant.clazz << " granted={"
                   << sortedJoin(grant.perms, ",") << "} neverallow_line="
                   << constraint.loc.line;
            finding.detail = detail.str();
            result.findings.push_back(std::move(finding));
        }
    }
}

void auditPermissive(const ResolvedPolicy& resolved, const GateOptions& options,
                     AnalysisResult& result) {
    if (!options.checkPermissive) {
        return;
    }
    std::set<std::string> whitelist(options.permissiveWhitelist.begin(),
                                   options.permissiveWhitelist.end());
    std::set<std::string> reported;

    for (const PermissiveDecl& decl : resolved.policy->permissive) {
        std::set<std::string> domains = evaluateSet(*decl.domains, resolved);
        result.permissiveCount += domains.size();
        for (const std::string& domain : domains) {
            if (isRestrictedNetworkDomain(domain, resolved, options)) {
                std::string key = "restricted|" + domain;
                if (reported.insert(key).second) {
                    Finding finding = makeFinding(
                        "PERMISSIVE_RESTRICTED_DOMAIN", Severity::Error,
                        "生产策略中受限网络服务域 '" + domain +
                            "' 被标记为 permissive；宽容模式会绕过强制访问控制，"
                            "发布门禁必须阻断。",
                        decl.loc);
                    finding.detail = "permissive domain is classified as restricted "
                                     "network service (explicit list/prefix/attribute).";
                    result.findings.push_back(std::move(finding));
                }
            }
            if (!whitelist.empty() && whitelist.count(domain) == 0) {
                std::string key = "whitelist|" + domain;
                if (reported.insert(key).second) {
                    Finding finding = makeFinding(
                        "PERMISSIVE_NOT_WHITELISTED", Severity::Error,
                        "permissive 域 '" + domain +
                            "' 不在 permissive 白名单内；白名单仅允许显式登记的迁移域。",
                        decl.loc);
                    finding.detail = "allowed permissive whitelist: " +
                                     sortedJoin(whitelist, ",");
                    result.findings.push_back(std::move(finding));
                }
            }
        }
    }
}

void auditMcs(const ResolvedPolicy& resolved, const GateOptions& options,
              AnalysisResult& result) {
    if (!options.checkMcs) {
        return;
    }

    for (const auto& entry : resolved.mcsCategories) {
        if (!entry.second.empty()) {
            ++result.mcsLabeledTypes;
        }
    }

    auto isConstrained = [&](const std::string& typeName) {
        auto attrsIt = resolved.typeAttrs.find(typeName);
        return attrsIt != resolved.typeAttrs.end() &&
               attrsIt->second.count("mcs_constrained_type") != 0;
    };
    auto labelLocation = [&](const std::string& typeName) -> SourceLocation {
        for (const McsLabelDecl& label : resolved.policy->mcsLabels) {
            if (label.type == typeName) {
                return label.loc;
            }
        }
        return {};
    };

    std::set<std::string> emitted;

    // Rule 1: every type carrying tenant categories must be MCS-constrained.
    for (const auto& entry : resolved.mcsCategories) {
        const std::string& typeName = entry.first;
        const std::set<std::string>& categories = entry.second;
        if (categories.empty() || isConstrained(typeName)) {
            continue;
        }
        std::string key = "unconstrained|" + typeName;
        if (!emitted.insert(key).second) {
            continue;
        }
        Finding finding = makeFinding(
            "MCS_TYPE_NOT_CONSTRAINED", Severity::Error,
            "携带 MCS 类别 " + sortedJoin(categories, ",") + " 的容器/租户类型 '" +
                typeName + "' 未带 mcs_constrained_type 属性；MCS 类别边界不会在"
                "内核执行，跨租户容器可互相访问。",
            labelLocation(typeName));
        finding.detail = "add `typeattribute " + typeName +
                         " mcs_constrained_type;` to enforce category isolation.";
        result.findings.push_back(std::move(finding));
    }

    // Rule 2: granting rules that cross disjoint category sets are leaks.
    for (const ConcreteRule& grant : resolved.rules) {
        if (!isGranting(grant.kind)) {
            continue;
        }
        auto catsSIt = resolved.mcsCategories.find(grant.source);
        auto catsTIt = resolved.mcsCategories.find(grant.target);
        const std::set<std::string>* catsS =
            catsSIt == resolved.mcsCategories.end() ? nullptr : &catsSIt->second;
        const std::set<std::string>* catsT =
            catsTIt == resolved.mcsCategories.end() ? nullptr : &catsTIt->second;

        bool disjointCross = catsS != nullptr && catsT != nullptr &&
                             !catsS->empty() && !catsT->empty();
        if (disjointCross) {
            for (const std::string& category : *catsS) {
                if (catsT->count(category) != 0) {
                    disjointCross = false; // shared category: same tenant lane
                    break;
                }
            }
        }
        bool multiCategorySelf = grant.source == grant.target && catsS != nullptr &&
                                 catsS->size() >= 2;
        if (!disjointCross && !multiCategorySelf) {
            continue;
        }

        bool constrainedS = isConstrained(grant.source);
        bool constrainedT = isConstrained(grant.target);
        bool enforced = constrainedS && constrainedT;

        std::ostringstream keyStream;
        keyStream << "flow|" << grant.ruleIndex << "|" << grant.source << "|"
                  << grant.target << "|" << grant.clazz;
        std::string key = keyStream.str();
        if (!emitted.insert(key).second) {
            continue;
        }

        std::string categoryTrace;
        if (disjointCross) {
            categoryTrace = sortedJoin(*catsS, ",") + " vs " + sortedJoin(*catsT, ",");
        } else {
            categoryTrace = "multi-category type " + grant.source + " spans " +
                            sortedJoin(*catsS, ",");
        }

        if (enforced) {
            Finding finding = makeFinding(
                "MCS_CROSS_TENANT_ALLOW", Severity::Info,
                "规则 " + grant.source + " -> " + grant.target + ":" + grant.clazz +
                    " 跨类别（" + categoryTrace +
                    "），但两端均带 mcs_constrained_type，由 MCS 约束在内核拦截。",
                grant.loc);
            result.findings.push_back(std::move(finding));
        } else {
            Finding finding = makeFinding(
                "MCS_CROSS_TENANT_FLOW", Severity::Error,
                "检出跨租户 MCS 类别互访：" + grant.source + "(" + categoryTrace +
                    ") 经 " + ruleKindName(grant.kind) + " 规则获得对 " + grant.target +
                    " 的 " + sortedJoin(grant.perms, ",") + " 权限，且缺少 "
                    "mcs_constrained_type 强制边界（类别 "
                    "c1/c2 隔离失效）。",
                grant.loc);
            finding.detail = "constrained source=" + std::to_string(constrainedS) +
                             " target=" + std::to_string(constrainedT);
            result.findings.push_back(std::move(finding));
        }
    }
}

void auditEscapePaths(const GateOptions& options, AnalysisResult& result) {
    if (!options.checkEscapeGraph) {
        return;
    }
    for (const EscapePath& path : result.escapePaths) {
        std::ostringstream message;
        message << "检出多跳域提权逃逸路径（" << path.hops << " 跳）：";
        for (std::size_t i = 0; i < path.nodes.size(); ++i) {
            if (i != 0) {
                message << " -> ";
            }
            message << path.nodes[i];
        }
        std::string firstMechanism = path.steps.empty() ? "unknown"
                                                        : path.steps.front().mechanism;
        Finding finding = makeFinding("PRIV_ESCAPE_PATH", Severity::Error,
                                       message.str(),
                                       path.steps.empty() ? SourceLocation{}
                                                          : path.steps.front().locations.empty()
                                                                ? SourceLocation{}
                                                                : path.steps.front().locations.front());
        finding.detail = "mechanisms: ";
        for (std::size_t i = 0; i < path.steps.size(); ++i) {
            if (i != 0) {
                finding.detail += "; ";
            }
            finding.detail += path.steps[i].mechanism;
            if (!path.steps[i].fileType.empty()) {
                finding.detail += " via " + path.steps[i].fileType;
            }
        }
        finding.detail += " | first_mechanism=" + firstMechanism;
        result.findings.push_back(std::move(finding));
    }
}

} // namespace

AnalysisResult analyzePolicy(const ResolvedPolicy& resolved,
                             const GateOptions& options) {
    AnalysisResult result;
    result.graph = buildGraph(resolved);
    result.escalationSteps = deriveEscalationSteps(resolved, result.graph);
    result.escapePaths = findEscapePaths(resolved, result.escalationSteps, options);

    auditNeverallow(resolved, options, result);
    auditPermissive(resolved, options, result);
    auditMcs(resolved, options, result);
    auditEscapePaths(options, result);

    std::sort(result.findings.begin(), result.findings.end(),
              [](const Finding& left, const Finding& right) {
                  if (left.code != right.code) return left.code < right.code;
                  if (left.location.line != right.location.line) {
                      return left.location.line < right.location.line;
                  }
                  return left.message < right.message;
              });
    return result;
}

} // namespace sepgate
