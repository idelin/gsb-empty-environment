#pragma once

#include "sepolicy_gate/diagnostic.h"

#include <memory>
#include <string>
#include <vector>

namespace sepgate {

// ---------------------------------------------------------------------------
// Structured TE policy model
//
// The parser accepts a compact, documented TE-like DSL (see README). All
// rule type sets are retained as expression trees so that attribute macros,
// unions, difference ("A - B") and complement ("~A") can be expanded after
// the whole policy (including forward declarations) has been parsed.
// ---------------------------------------------------------------------------

struct SetExpr {
    enum class Kind { Atom, All, Union, Difference, Complement };

    Kind kind = Kind::Atom;
    std::string name;                 // Atom: raw type/attribute/self identifier.
    std::vector<std::unique_ptr<SetExpr>> children;
    SourceLocation loc;

    // Build helpers.
    static std::unique_ptr<SetExpr> atom(std::string name, SourceLocation loc = {});
    static std::unique_ptr<SetExpr> all(SourceLocation loc = {});
    static std::unique_ptr<SetExpr> unionOf(std::vector<std::unique_ptr<SetExpr>> items,
                                            SourceLocation loc = {});
    static std::unique_ptr<SetExpr> difference(std::unique_ptr<SetExpr> left,
                                               std::unique_ptr<SetExpr> right,
                                               SourceLocation loc = {});
    static std::unique_ptr<SetExpr> complement(std::unique_ptr<SetExpr> inner,
                                               SourceLocation loc = {});

    // Render back to a compact textual form (used in diagnostics/JSON).
    std::string toString() const;
};

using SetExprPtr = std::unique_ptr<SetExpr>;

enum class RuleKind {
    Allow,
    DontAudit,
    AuditAllow,
    NeverAllow,
    TypeTransition,
};

const char* ruleKindName(RuleKind kind);

// One TE statement. For TypeTransition the source/target expressions are the
// source domain and the target object type; `transitionDefault` is the
// default new domain (the 4th token) and `objectName` the optional 5th token.
struct TeRule {
    RuleKind kind = RuleKind::Allow;
    SourceLocation loc;
    SetExprPtr source;
    SetExprPtr target;
    std::string clazz;                       // e.g. "file", "process", "security".
    std::vector<std::string> perms;          // Permission names; "*" is wildcard.
    std::string transitionDefault;           // type_transition only.
    std::string objectName;                  // type_transition name transition only.
};

struct TypeDecl {
    std::string name;
    SourceLocation loc;
};

struct AttributeDecl {
    std::string name;
    SourceLocation loc;
};

// `typeattribute <type> <attr> ...` and `attribute <attr> { <types...> }`.
struct TypeAttributeBind {
    std::string type;
    std::string attribute;
    SourceLocation loc;
};

struct RoleDecl {
    std::string name;
    SourceLocation loc;
};

struct RoleTypeBind {
    std::string role;
    std::string type;
    SourceLocation loc;
};

struct UserDecl {
    std::string name;
    SourceLocation loc;
};

struct UserRoleBind {
    std::string user;
    std::string role;
    SourceLocation loc;
};

struct PermissiveDecl {
    SetExprPtr domains;
    SourceLocation loc;
};

struct McsCategoryDecl {
    std::string name;
    SourceLocation loc;
};

// `mcs_label <type> <categories...>` records the tenant categories a type is
// instantiated under (e.g. c1 / c2 for per-tenant containers).
struct McsLabelDecl {
    std::string type;
    std::vector<std::string> categories;
    SourceLocation loc;
};

// Aggregate of one or more parsed policy documents.
struct Policy {
    std::string sourceName;
    std::vector<TypeDecl> types;
    std::vector<AttributeDecl> attributes;
    std::vector<TypeAttributeBind> typeAttributes;
    std::vector<RoleDecl> roles;
    std::vector<RoleTypeBind> roleTypes;
    std::vector<UserDecl> users;
    std::vector<UserRoleBind> userRoles;
    std::vector<PermissiveDecl> permissive;
    std::vector<McsCategoryDecl> mcsCategories;
    std::vector<McsLabelDecl> mcsLabels;
    std::vector<TeRule> rules;
};

} // namespace sepgate
