#include "sepolicy_gate/parser.h"

#include "tokenizer.h"

#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace sepgate {
namespace {

using detail::Token;
using detail::TokenKind;

class Parser {
public:
    Parser(std::vector<Token> tokens, std::string sourceName)
        : tokens_(std::move(tokens)), sourceName_(std::move(sourceName)) {}

    ParseResult parse() {
        ParseResult result;
        result.policy.sourceName = sourceName_;
        while (!atEnd()) {
            parseStatement(result);
        }
        result.diagnostics = std::move(diagnostics_);
        result.ok = !hasError();
        return result;
    }

private:
    std::vector<Token> tokens_;
    std::string sourceName_;
    std::size_t pos_ = 0;
    std::vector<Finding> diagnostics_;

    bool hasError() const {
        for (const Finding& finding : diagnostics_) {
            if (finding.severity == Severity::Error) {
                return true;
            }
        }
        return false;
    }

    void addError(std::string message, SourceLocation loc) {
        diagnostics_.push_back(makeFinding("PARSE_ERROR", Severity::Error,
                                            std::move(message), std::move(loc)));
    }

    const Token& peek(std::size_t offset = 0) const {
        std::size_t index = pos_ + offset;
        if (index >= tokens_.size()) {
            return tokens_.back(); // EOF token sentinel
        }
        return tokens_[index];
    }

    const Token& current() const { return peek(0); }

    Token advance() {
        Token token = tokens_[pos_];
        if (pos_ + 1 < tokens_.size()) {
            ++pos_;
        }
        return token;
    }

    bool atEnd() const { return current().kind == TokenKind::EndOfFile; }

    bool isPunct(char ch, std::size_t offset = 0) const {
        const Token& token = peek(offset);
        return token.kind == TokenKind::Punctuation && token.text.size() == 1 &&
               token.text[0] == ch;
    }

    bool isIdent(const std::string& value, std::size_t offset = 0) const {
        const Token& token = peek(offset);
        return token.kind == TokenKind::Identifier && token.text == value;
    }

    bool acceptPunct(char ch) {
        if (isPunct(ch)) {
            advance();
            return true;
        }
        return false;
    }

    void expectPunct(char ch) {
        if (!acceptPunct(ch)) {
            addError(std::string("Expected '") + ch + "' but found '" +
                     current().text + "'.", current().loc);
            recoverToSemicolon();
        }
    }

    // Consume and return the next identifier; records an error otherwise.
    std::string expectIdentifier(const char* what) {
        if (current().kind == TokenKind::Identifier) {
            std::string value = current().text;
            advance();
            return value;
        }
        addError(std::string("Expected ") + what + " but found '" +
                 current().text + "'.", current().loc);
        return {};
    }

    // Skip tokens until the next semicolon and consume it (error recovery).
    void recoverToSemicolon() {
        while (!atEnd() && !isPunct(';')) {
            advance();
        }
        if (isPunct(';')) {
            advance();
        }
    }

    // Parse a type-set expression: atom | '*' | '~' expr | '{' items '}'
    // with binary '-' difference at every level.
    SetExprPtr parseSetExpr() { return parseDifference(); }

    SetExprPtr parseDifference() {
        SetExprPtr left = parsePrimarySet();
        while (isPunct('-')) {
            SourceLocation loc = current().loc;
            advance(); // '-'
            SetExprPtr right = parsePrimarySet();
            left = SetExpr::difference(std::move(left), std::move(right), loc);
        }
        return left;
    }

    SetExprPtr parsePrimarySet() {
        const Token& token = current();
        if (token.kind == TokenKind::Identifier) {
            SourceLocation loc = token.loc;
            std::string name = token.text;
            advance();
            return SetExpr::atom(std::move(name), loc);
        }
        if (isPunct('*')) {
            SourceLocation loc = token.loc;
            advance();
            return SetExpr::all(loc);
        }
        if (isPunct('~') || isPunct('!')) {
            SourceLocation loc = token.loc;
            advance();
            SetExprPtr inner = parsePrimarySet();
            return SetExpr::complement(std::move(inner), loc);
        }
        if (isPunct('{')) {
            return parseBracedSet();
        }
        addError("Expected a type set (type, attribute or '{ ... }') but found '" +
                 token.text + "'.", token.loc);
        advance();
        return SetExpr::atom(std::string("__parse_error__"), token.loc);
    }

    SetExprPtr parseBracedSet() {
        SourceLocation loc = current().loc;
        advance(); // '{'
        std::vector<SetExprPtr> items;
        while (!atEnd() && !isPunct('}')) {
            if (acceptPunct(',')) {
                continue;
            }
            items.push_back(parseSetExpr());
        }
        if (!acceptPunct('}')) {
            addError("Unterminated type set: missing '}'.", loc);
            recoverToSemicolon();
        }
        return SetExpr::unionOf(std::move(items), loc);
    }

    // Permission list: NAME | '*' | '{ NAME ... }' (commas optional).
    std::vector<std::string> parsePermList() {
        std::vector<std::string> perms;
        if (acceptPunct('{')) {
            while (!atEnd() && !isPunct('}')) {
                if (acceptPunct(',')) {
                    continue;
                }
                if (isPunct('*')) {
                    advance();
                    perms.push_back("*");
                    continue;
                }
                if (current().kind == TokenKind::Identifier) {
                    perms.push_back(current().text);
                    advance();
                } else {
                    addError("Expected permission name but found '" + current().text + "'.",
                             current().loc);
                    advance();
                }
            }
            expectPunct('}');
        } else if (isPunct('*')) {
            advance();
            perms.push_back("*");
        } else if (current().kind == TokenKind::Identifier) {
            perms.push_back(current().text);
            advance();
        } else {
            addError("Expected permission list but found '" + current().text + "'.",
                     current().loc);
        }
        return perms;
    }

    // Identifier list terminated by ';', optionally wrapped in braces and
    // separated by commas.
    std::vector<std::string> parseIdentifierList() {
        std::vector<std::string> names;
        acceptPunct('{');
        while (!atEnd() && !isPunct(';') && !isPunct('}')) {
            if (acceptPunct(',')) {
                continue;
            }
            if (current().kind == TokenKind::Identifier) {
                names.push_back(current().text);
                advance();
            } else {
                addError("Expected identifier but found '" + current().text + "'.",
                         current().loc);
                advance();
            }
        }
        acceptPunct('}');
        return names;
    }

    static bool isLevelToken(const std::string& name) {
        if (name.size() < 2 || name[0] != 's') {
            return false;
        }
        for (std::size_t i = 1; i < name.size(); ++i) {
            if (name[i] < '0' || name[i] > '9') {
                return false;
            }
        }
        return true;
    }

    // Category list for mcs_label, accepting `{ c1 c2 }`, `c1,c2` and
    // level prefixes such as `s0:c1,c2`.
    std::vector<std::string> parseCategoryList() {
        std::vector<std::string> categories;
        acceptPunct('{');
        while (!atEnd() && !isPunct(';') && !isPunct('}')) {
            if (isPunct(',') || isPunct(':')) {
                advance();
                continue;
            }
            if (current().kind == TokenKind::Identifier) {
                std::string name = current().text;
                SourceLocation loc = current().loc;
                advance();
                if (!isLevelToken(name)) {
                    categories.push_back(std::move(name));
                }
                (void)loc;
            } else {
                addError("Expected MCS category but found '" + current().text + "'.",
                         current().loc);
                advance();
            }
        }
        acceptPunct('}');
        return categories;
    }

    void parseStatement(ParseResult& result) {
        if (current().kind != TokenKind::Identifier) {
            addError("Expected a policy statement but found '" + current().text + "'.",
                     current().loc);
            recoverToSemicolon();
            return;
        }
        Token keyword = advance();
        const std::string& key = keyword.text;

        if (key == "type") {
            parseTypeDecl(result.policy, keyword.loc);
        } else if (key == "attribute") {
            parseAttributeDecl(result.policy, keyword.loc);
        } else if (key == "typeattribute") {
            parseTypeAttribute(result.policy, keyword.loc);
        } else if (key == "role") {
            parseRoleDecl(result.policy, keyword.loc);
        } else if (key == "roletype") {
            parseRoleTypeBind(result.policy, keyword.loc);
        } else if (key == "user") {
            parseUserDecl(result.policy, keyword.loc);
        } else if (key == "userrole") {
            parseUserRoleBind(result.policy, keyword.loc);
        } else if (key == "permissive") {
            parsePermissive(result.policy, keyword.loc);
        } else if (key == "mcs_category" || key == "category") {
            parseCategoryDecls(result.policy, keyword.loc);
        } else if (key == "mcs_label") {
            parseMcsLabel(result.policy, keyword.loc);
        } else if (key == "allow" || key == "dontaudit" ||
                   key == "auditallow" || key == "neverallow") {
            parseTeRule(result.policy, key, keyword.loc);
        } else if (key == "type_transition") {
            parseTypeTransition(result.policy, keyword.loc);
        } else if (isIgnoredStatement(key)) {
            // Standard declaration/constraint statements outside the core
            // TE matrix are accepted and skipped.
            recoverToSemicolon();
        } else {
            addError("Unknown policy statement '" + key + "'.", keyword.loc);
            recoverToSemicolon();
        }
    }

    static bool isIgnoredStatement(const std::string& key) {
        static const char* const ignored[] = {
            "class", "common", "sensitivity", "sensitivityalias",
            "categoryalias", "level", "levelrange", "range", "sid", "sidorder",
            "classorder", "categoryorder", "sensitivityorder", "constrain",
            "mlsconstrain", "validatetrans", "mlsvalidatetrans", "type_change",
            "type_member", "genfscon", "fs_use_xattr", "fs_use_task",
            "fs_use_trans", "gen_user", "bool", "boolean", "tunable", "alias",
            "typealias", "policy_module", "module", "optional", "require",
            "attribute_role", "roleattribute"
        };
        for (const char* candidate : ignored) {
            if (key == candidate) {
                return true;
            }
        }
        return false;
    }

    void parseTypeDecl(Policy& policy, SourceLocation loc) {
        std::string name = expectIdentifier("type name");
        if (!name.empty()) {
            ensureTypeDecl(policy, name, loc);
        }
        while (acceptPunct(',')) {
            std::string extra = expectIdentifier("type name");
            if (!extra.empty()) {
                ensureTypeDecl(policy, extra, loc);
            }
        }
        expectPunct(';');
    }

    void parseAttributeDecl(Policy& policy, SourceLocation loc) {
        std::string name = expectIdentifier("attribute name");
        if (name.empty()) {
            expectPunct(';');
            return;
        }
        policy.attributes.push_back(AttributeDecl{name, loc});
        // `attribute <attr> { <types...> };` expansion table form.
        if (isPunct('{')) {
            std::vector<std::string> members = parseIdentifierList();
            for (std::string& member : members) {
                ensureTypeDecl(policy, member, loc);
                policy.typeAttributes.push_back(
                    TypeAttributeBind{member, name, loc});
            }
        }
        expectPunct(';');
    }

    void parseTypeAttribute(Policy& policy, SourceLocation loc) {
        std::string typeName = expectIdentifier("type name");
        if (typeName.empty()) {
            expectPunct(';');
            return;
        }
        acceptPunct('{');
        std::vector<std::string> attrs;
        while (!atEnd() && !isPunct(';') && !isPunct('}')) {
            if (acceptPunct(',')) {
                continue;
            }
            if (current().kind == TokenKind::Identifier) {
                attrs.push_back(current().text);
                advance();
            } else {
                addError("Expected attribute name but found '" + current().text + "'.",
                         current().loc);
                advance();
            }
        }
        acceptPunct('}');
        for (const std::string& attr : attrs) {
            policy.typeAttributes.push_back(
                TypeAttributeBind{typeName, attr, loc});
        }
        expectPunct(';');
    }

    static void ensureTypeDecl(Policy& policy, const std::string& name,
                               SourceLocation loc) {
        for (const TypeDecl& existing : policy.types) {
            if (existing.name == name) {
                return;
            }
        }
        policy.types.push_back(TypeDecl{name, loc});
    }

    void parseRoleDecl(Policy& policy, SourceLocation loc) {
        std::string name = expectIdentifier("role name");
        if (!name.empty()) {
            policy.roles.push_back(RoleDecl{std::move(name), loc});
        }
        // SELinux form: `role <r> types { <t...> };`
        if (isIdent("types")) {
            advance();
            std::vector<std::string> typeNames = parseIdentifierList();
            for (const std::string& typeName : typeNames) {
                policy.roleTypes.push_back(RoleTypeBind{name, typeName, loc});
            }
        }
        expectPunct(';');
    }

    void parseRoleTypeBind(Policy& policy, SourceLocation loc) {
        std::string role = expectIdentifier("role name");
        std::vector<std::string> typeNames;
        acceptPunct('{');
        while (!atEnd() && !isPunct(';') && !isPunct('}')) {
            if (acceptPunct(',')) {
                continue;
            }
            if (current().kind == TokenKind::Identifier) {
                typeNames.push_back(current().text);
                advance();
            } else {
                advance();
            }
        }
        acceptPunct('}');
        for (const std::string& typeName : typeNames) {
            policy.roleTypes.push_back(RoleTypeBind{role, typeName, loc});
        }
        expectPunct(';');
    }

    void parseUserDecl(Policy& policy, SourceLocation loc) {
        std::string name = expectIdentifier("user name");
        if (!name.empty()) {
            policy.users.push_back(UserDecl{std::move(name), loc});
        }
        // SELinux form: `user <u> roles { <r...> };`
        if (isIdent("roles")) {
            advance();
            std::vector<std::string> roleNames = parseIdentifierList();
            for (const std::string& roleName : roleNames) {
                policy.userRoles.push_back(UserRoleBind{name, roleName, loc});
            }
        }
        expectPunct(';');
    }

    void parseUserRoleBind(Policy& policy, SourceLocation loc) {
        std::string user = expectIdentifier("user name");
        std::string role = expectIdentifier("role name");
        if (!user.empty() && !role.empty()) {
            policy.userRoles.push_back(UserRoleBind{user, role, loc});
        }
        expectPunct(';');
    }

    void parsePermissive(Policy& policy, SourceLocation loc) {
        SetExprPtr domains = parseSetExpr();
        policy.permissive.push_back(PermissiveDecl{std::move(domains), loc});
        expectPunct(';');
    }

    void parseCategoryDecls(Policy& policy, SourceLocation loc) {
        std::vector<std::string> names = parseIdentifierList();
        for (const std::string& name : names) {
            policy.mcsCategories.push_back(McsCategoryDecl{name, loc});
        }
        expectPunct(';');
    }

    void parseMcsLabel(Policy& policy, SourceLocation loc) {
        std::string typeName = expectIdentifier("type name");
        std::vector<std::string> categories = parseCategoryList();
        if (!typeName.empty()) {
            policy.mcsLabels.push_back(
                McsLabelDecl{typeName, std::move(categories), loc});
        }
        expectPunct(';');
    }

    void parseTeRule(Policy& policy, const std::string& keyword, SourceLocation loc) {
        RuleKind kind = RuleKind::Allow;
        if (keyword == "dontaudit") {
            kind = RuleKind::DontAudit;
        } else if (keyword == "auditallow") {
            kind = RuleKind::AuditAllow;
        } else if (keyword == "neverallow") {
            kind = RuleKind::NeverAllow;
        }

        TeRule rule;
        rule.kind = kind;
        rule.loc = loc;
        rule.source = parseSetExpr();
        rule.target = parseSetExpr();
        expectPunct(':');
        rule.clazz = expectIdentifier("object class");
        rule.perms = parsePermList();
        expectPunct(';');
        policy.rules.push_back(std::move(rule));
    }

    void parseTypeTransition(Policy& policy, SourceLocation loc) {
        TeRule rule;
        rule.kind = RuleKind::TypeTransition;
        rule.loc = loc;
        rule.source = parseSetExpr();
        rule.target = parseSetExpr();
        expectPunct(':');
        rule.clazz = expectIdentifier("object class (expected process)");
        rule.transitionDefault = expectIdentifier("default transition type");
        if (current().kind == TokenKind::Identifier) {
            rule.objectName = current().text;
            advance();
        }
        expectPunct(';');
        policy.rules.push_back(std::move(rule));
    }
};

std::string readFileToString(const std::string& path, bool& ok) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream.good()) {
        ok = false;
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    ok = true;
    return buffer.str();
}

} // namespace

ParseResult parsePolicyText(const std::string& text, const std::string& sourceName) {
    std::vector<Finding> lexErrors;
    std::vector<detail::Token> tokens = detail::tokenize(text, sourceName, lexErrors);
    Parser parser(std::move(tokens), sourceName);
    ParseResult result = parser.parse();
    result.diagnostics.insert(result.diagnostics.begin(),
                              std::make_move_iterator(lexErrors.begin()),
                              std::make_move_iterator(lexErrors.end()));
    result.ok = true;
    for (const Finding& finding : result.diagnostics) {
        if (finding.severity == Severity::Error) {
            result.ok = false;
            break;
        }
    }
    return result;
}

ParseResult parsePolicyFile(const std::string& path) {
    bool readable = false;
    std::string text = readFileToString(path, readable);
    if (!readable) {
        ParseResult result;
        result.ok = false;
        result.policy.sourceName = path;
        result.diagnostics.push_back(makeFinding(
            "PARSE_IO_ERROR", Severity::Error,
            "Cannot read policy file '" + path + "'.", SourceLocation{path, 0, 0}));
        return result;
    }
    return parsePolicyText(text, path);
}

void mergePolicyInto(Policy& merged, Policy&& other) {
    auto moveRange = [&](auto& destination, auto& source) {
        destination.insert(destination.end(),
                           std::make_move_iterator(source.begin()),
                           std::make_move_iterator(source.end()));
    };
    moveRange(merged.types, other.types);
    moveRange(merged.attributes, other.attributes);
    moveRange(merged.typeAttributes, other.typeAttributes);
    moveRange(merged.roles, other.roles);
    moveRange(merged.roleTypes, other.roleTypes);
    moveRange(merged.users, other.users);
    moveRange(merged.userRoles, other.userRoles);
    moveRange(merged.permissive, other.permissive);
    moveRange(merged.mcsCategories, other.mcsCategories);
    moveRange(merged.mcsLabels, other.mcsLabels);
    moveRange(merged.rules, other.rules);
}

ParseResult parsePolicyFiles(const std::vector<std::string>& paths) {
    ParseResult merged;
    merged.policy.sourceName = paths.size() == 1 ? paths.front() : "merged-policy";
    for (const std::string& path : paths) {
        ParseResult one = parsePolicyFile(path);
        mergePolicyInto(merged.policy, std::move(one.policy));
        merged.diagnostics.insert(merged.diagnostics.end(),
                                  std::make_move_iterator(one.diagnostics.begin()),
                                  std::make_move_iterator(one.diagnostics.end()));
    }
    merged.ok = true;
    for (const Finding& finding : merged.diagnostics) {
        if (finding.severity == Severity::Error) {
            merged.ok = false;
            break;
        }
    }
    return merged;
}

} // namespace sepgate
