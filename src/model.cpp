#include "sepolicy_gate/model.h"

#include <algorithm>

namespace sepgate {

namespace {

void collectAtomNames(const SetExpr& expr, std::vector<std::string>& names) {
    if (expr.kind == SetExpr::Kind::Atom) {
        names.push_back(expr.name);
        return;
    }
    for (const auto& child : expr.children) {
        collectAtomNames(*child, names);
    }
}

bool nameResolves(const std::string& name, const ResolvedPolicy& resolved) {
    if (name == "self") {
        return true;
    }
    // Synthetic atom emitted by parser error recovery; its parse diagnostic
    // is already reported, so it must not spawn a resolution diagnostic.
    if (name == "__parse_error__") {
        return true;
    }
    return resolved.allTypes.count(name) != 0 ||
           resolved.allAttributes.count(name) != 0 ||
           resolved.attrMembers.count(name) != 0;
}

} // namespace

std::set<std::string> evaluateSet(const SetExpr& expression,
                                  const ResolvedPolicy& resolved,
                                  const std::string* selfType) {
    switch (expression.kind) {
        case SetExpr::Kind::Atom: {
            if (expression.name == "self") {
                std::set<std::string> result;
                if (selfType != nullptr && !selfType->empty()) {
                    result.insert(*selfType);
                }
                return result;
            }
            std::set<std::string> result;
            if (resolved.allTypes.count(expression.name) != 0) {
                result.insert(expression.name);
            }
            auto attrIt = resolved.attrMembers.find(expression.name);
            if (attrIt != resolved.attrMembers.end()) {
                result.insert(attrIt->second.begin(), attrIt->second.end());
            }
            return result;
        }
        case SetExpr::Kind::All:
            return resolved.allTypes;
        case SetExpr::Kind::Union: {
            std::set<std::string> result;
            for (const auto& child : expression.children) {
                std::set<std::string> part = evaluateSet(*child, resolved, selfType);
                result.insert(part.begin(), part.end());
            }
            return result;
        }
        case SetExpr::Kind::Difference: {
            std::set<std::string> left =
                evaluateSet(*expression.children[0], resolved, selfType);
            std::set<std::string> right =
                evaluateSet(*expression.children[1], resolved, selfType);
            for (const std::string& removed : right) {
                left.erase(removed);
            }
            return left;
        }
        case SetExpr::Kind::Complement: {
            std::set<std::string> inner =
                evaluateSet(*expression.children[0], resolved, selfType);
            std::set<std::string> result = resolved.allTypes;
            for (const std::string& excluded : inner) {
                result.erase(excluded);
            }
            return result;
        }
    }
    return {};
}

bool permissionsOverlap(const std::set<std::string>& granted,
                        const std::vector<std::string>& wanted) {
    if (granted.count("*") != 0) {
        return true;
    }
    for (const std::string& perm : wanted) {
        if (perm == "*" || granted.count(perm) != 0) {
            return true;
        }
    }
    return false;
}

bool isWritePermission(const std::string& perm) {
    return perm == "write" || perm == "append" || perm == "create";
}

bool isRelabelToPermission(const std::string& perm) {
    return perm == "relabelto";
}

bool isExecutePermission(const std::string& perm) {
    return perm == "execute" || perm == "execute_no_trans";
}

bool isEntrypointPermission(const std::string& perm) {
    return perm == "entrypoint";
}

bool isTransitionPermission(const std::string& perm) {
    return perm == "transition";
}

bool isInjectionPermission(const std::string& perm) {
    return perm == "ptrace" || perm == "setcurrent" || perm == "dyntransition";
}

bool isPolicyControlPermission(const std::string& perm) {
    return perm == "load_policy" || perm == "setenforce";
}

ResolvedPolicy resolvePolicy(const Policy& policy) {
    ResolvedPolicy resolved;
    resolved.policy = &policy;

    for (const TypeDecl& type : policy.types) {
        resolved.allTypes.insert(type.name);
    }
    for (const AttributeDecl& attribute : policy.attributes) {
        resolved.allAttributes.insert(attribute.name);
    }
    for (const TypeAttributeBind& bind : policy.typeAttributes) {
        resolved.allAttributes.insert(bind.attribute);
        resolved.attrMembers[bind.attribute].insert(bind.type);
        resolved.typeAttrs[bind.type].insert(bind.attribute);
    }

    auto addDiagnostic = [&](std::string code, Severity severity, std::string message,
                             SourceLocation loc) {
        resolved.diagnostics.push_back(
            makeFinding(std::move(code), severity, std::move(message), std::move(loc)));
    };

    // Referential integrity for attribute memberships.
    for (const TypeAttributeBind& bind : policy.typeAttributes) {
        if (resolved.allTypes.count(bind.type) == 0) {
            addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                          "typeattribute references undeclared type '" + bind.type + "'.",
                          bind.loc);
        }
    }

    // Role/User bindings.
    std::set<std::string> roleNames;
    for (const RoleDecl& role : policy.roles) {
        roleNames.insert(role.name);
    }
    std::set<std::string> userNames;
    for (const UserDecl& user : policy.users) {
        userNames.insert(user.name);
    }
    for (const RoleTypeBind& bind : policy.roleTypes) {
        if (roleNames.count(bind.role) == 0) {
            addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                          "role binding references undeclared role '" + bind.role + "'.",
                          bind.loc);
        }
        if (resolved.allTypes.count(bind.type) == 0) {
            addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                          "role binding references undeclared type '" + bind.type + "'.",
                          bind.loc);
        }
    }
    for (const UserRoleBind& bind : policy.userRoles) {
        if (userNames.count(bind.user) == 0) {
            addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                          "user-role binding references undeclared user '" + bind.user + "'.",
                          bind.loc);
        }
        if (roleNames.count(bind.role) == 0) {
            addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                          "user-role binding references undeclared role '" + bind.role + "'.",
                          bind.loc);
        }
    }

    // Permissive domains (expand attribute/set expressions).
    for (const PermissiveDecl& permissive : policy.permissive) {
        std::vector<std::string> atoms;
        collectAtomNames(*permissive.domains, atoms);
        for (const std::string& name : atoms) {
            if (!nameResolves(name, resolved)) {
                addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                              "permissive statement references unknown type/attribute '" +
                                  name + "'.",
                              permissive.loc);
            }
        }
        std::set<std::string> expanded = evaluateSet(*permissive.domains, resolved);
        resolved.permissiveTypes.insert(expanded.begin(), expanded.end());
    }

    // MCS category labels.
    for (const McsLabelDecl& label : policy.mcsLabels) {
        if (resolved.allTypes.count(label.type) == 0) {
            addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                          "mcs_label references undeclared type '" + label.type + "'.",
                          label.loc);
        }
        std::set<std::string>& categories = resolved.mcsCategories[label.type];
        for (const std::string& category : label.categories) {
            categories.insert(category);
        }
    }

    // Expand every TE rule into concrete type pairs.
    for (std::size_t ruleIndex = 0; ruleIndex < policy.rules.size(); ++ruleIndex) {
        const TeRule& rule = policy.rules[ruleIndex];

        std::vector<std::string> atoms;
        collectAtomNames(*rule.source, atoms);
        collectAtomNames(*rule.target, atoms);
        for (const std::string& name : atoms) {
            if (!nameResolves(name, resolved)) {
                addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                              std::string(ruleKindName(rule.kind)) +
                                  " rule references unknown type/attribute '" + name + "'.",
                              rule.loc);
            }
        }

        std::set<std::string> sources = evaluateSet(*rule.source, resolved);
        std::set<std::string> targets = evaluateSet(*rule.target, resolved);

        if (rule.kind == RuleKind::TypeTransition) {
            std::set<std::string> newDomains;
            if (!rule.transitionDefault.empty()) {
                if (resolved.allTypes.count(rule.transitionDefault) != 0) {
                    newDomains.insert(rule.transitionDefault);
                }
                auto attrIt = resolved.attrMembers.find(rule.transitionDefault);
                if (attrIt != resolved.attrMembers.end()) {
                    newDomains.insert(attrIt->second.begin(), attrIt->second.end());
                }
                if (newDomains.empty()) {
                    addDiagnostic("POLICY_UNRESOLVED_NAME", Severity::Error,
                                  "type_transition references unknown default type '" +
                                      rule.transitionDefault + "'.",
                                  rule.loc);
                }
            }
            for (const std::string& source : sources) {
                for (const std::string& objectType : targets) {
                    for (const std::string& newDomain : newDomains) {
                        ConcreteRule concrete;
                        concrete.kind = RuleKind::TypeTransition;
                        concrete.ruleIndex = ruleIndex;
                        concrete.loc = rule.loc;
                        concrete.source = source;
                        concrete.target = objectType;
                        concrete.clazz = rule.clazz;
                        concrete.perms.insert(rule.perms.begin(), rule.perms.end());
                        concrete.newDomain = newDomain;
                        concrete.objectName = rule.objectName;
                        resolved.rules.push_back(std::move(concrete));
                    }
                }
            }
            continue;
        }

        for (const std::string& source : sources) {
            for (const std::string& target : targets) {
                ConcreteRule concrete;
                concrete.kind = rule.kind;
                concrete.ruleIndex = ruleIndex;
                concrete.loc = rule.loc;
                concrete.source = source;
                concrete.target = target;
                concrete.clazz = rule.clazz;
                concrete.perms.insert(rule.perms.begin(), rule.perms.end());
                resolved.rules.push_back(std::move(concrete));
            }
        }
    }

    std::sort(resolved.diagnostics.begin(), resolved.diagnostics.end(),
              [](const Finding& left, const Finding& right) {
                  if (left.location.file != right.location.file) {
                      return left.location.file < right.location.file;
                  }
                  return left.location.line < right.location.line;
              });
    return resolved;
}

} // namespace sepgate
