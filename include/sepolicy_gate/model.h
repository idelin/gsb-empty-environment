#pragma once

#include "sepolicy_gate/policy.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace sepgate {

// One fully expanded concrete TE rule: every type-set expression has been
// materialized into concrete type names (attributes and set differences
// unfolded).
struct ConcreteRule {
    RuleKind kind = RuleKind::Allow;
    std::size_t ruleIndex = 0;
    SourceLocation loc;
    std::string source;
    std::string target;
    std::string clazz;
    std::set<std::string> perms;
    // TypeTransition only:
    std::string newDomain;
    std::string objectName;
};

// Policy with all attribute tables and set expressions expanded.
struct ResolvedPolicy {
    const Policy* policy = nullptr;
    std::set<std::string> allTypes;
    std::set<std::string> allAttributes;
    std::map<std::string, std::set<std::string>> attrMembers;   // attr -> concrete types
    std::map<std::string, std::set<std::string>> typeAttrs;     // type  -> attrs
    std::set<std::string> permissiveTypes;                      // expanded
    std::map<std::string, std::set<std::string>> mcsCategories; // type -> categories
    std::vector<ConcreteRule> rules;
    std::vector<Finding> diagnostics;
};

// Build the expansion tables and the concrete rule list.
ResolvedPolicy resolvePolicy(const Policy& policy);

// Evaluate a type-set expression against the expanded tables.
// `selfType` enables the SELinux `self` atom (source type of a rule).
std::set<std::string> evaluateSet(const SetExpr& expression,
                                  const ResolvedPolicy& resolved,
                                  const std::string* selfType = nullptr);

// True when `granted` and `wanted` share a permission, or either side uses
// the "*" wildcard.
bool permissionsOverlap(const std::set<std::string>& granted,
                        const std::vector<std::string>& wanted);

// Permission groups used by the escape-graph derivation.
bool isWritePermission(const std::string& perm);
bool isRelabelToPermission(const std::string& perm);
bool isExecutePermission(const std::string& perm);
bool isEntrypointPermission(const std::string& perm);
bool isTransitionPermission(const std::string& perm);
bool isInjectionPermission(const std::string& perm);
bool isPolicyControlPermission(const std::string& perm);

} // namespace sepgate
