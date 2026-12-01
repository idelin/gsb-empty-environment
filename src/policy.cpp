#include "sepolicy_gate/policy.h"

#include <utility>

namespace sepgate {

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info:    return "info";
        case Severity::Warning: return "warning";
        case Severity::Error:   return "error";
    }
    return "unknown";
}

Finding makeFinding(std::string code, Severity severity, std::string message,
                    SourceLocation location) {
    Finding finding;
    finding.code = std::move(code);
    finding.severity = severity;
    finding.message = std::move(message);
    finding.location = std::move(location);
    return finding;
}

const char* ruleKindName(RuleKind kind) {
    switch (kind) {
        case RuleKind::Allow:         return "allow";
        case RuleKind::DontAudit:     return "dontaudit";
        case RuleKind::AuditAllow:    return "auditallow";
        case RuleKind::NeverAllow:    return "neverallow";
        case RuleKind::TypeTransition: return "type_transition";
    }
    return "?";
}

std::unique_ptr<SetExpr> SetExpr::atom(std::string name, SourceLocation loc) {
    auto expr = std::make_unique<SetExpr>();
    expr->kind = Kind::Atom;
    expr->name = std::move(name);
    expr->loc = loc;
    return expr;
}

std::unique_ptr<SetExpr> SetExpr::all(SourceLocation loc) {
    auto expr = std::make_unique<SetExpr>();
    expr->kind = Kind::All;
    expr->loc = loc;
    return expr;
}

std::unique_ptr<SetExpr> SetExpr::unionOf(std::vector<std::unique_ptr<SetExpr>> items,
                                          SourceLocation loc) {
    auto expr = std::make_unique<SetExpr>();
    expr->kind = Kind::Union;
    expr->children = std::move(items);
    expr->loc = loc;
    return expr;
}

std::unique_ptr<SetExpr> SetExpr::difference(std::unique_ptr<SetExpr> left,
                                             std::unique_ptr<SetExpr> right,
                                             SourceLocation loc) {
    auto expr = std::make_unique<SetExpr>();
    expr->kind = Kind::Difference;
    expr->children.push_back(std::move(left));
    expr->children.push_back(std::move(right));
    expr->loc = loc;
    return expr;
}

std::unique_ptr<SetExpr> SetExpr::complement(std::unique_ptr<SetExpr> inner,
                                              SourceLocation loc) {
    auto expr = std::make_unique<SetExpr>();
    expr->kind = Kind::Complement;
    expr->children.push_back(std::move(inner));
    expr->loc = loc;
    return expr;
}

std::string SetExpr::toString() const {
    switch (kind) {
        case Kind::Atom:
            return name;
        case Kind::All:
            return "*";
        case Kind::Union: {
            std::string result = "{";
            for (std::size_t i = 0; i < children.size(); ++i) {
                if (i != 0) {
                    result.push_back(' ');
                }
                result += children[i]->toString();
            }
            result.push_back('}');
            return result;
        }
        case Kind::Difference:
            return children[0]->toString() + " - " + children[1]->toString();
        case Kind::Complement:
            return "~" + children[0]->toString();
    }
    return "";
}

} // namespace sepgate
