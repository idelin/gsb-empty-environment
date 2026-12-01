#include "nft_audit/parser.hpp"

#include <cctype>
#include <map>
#include <sstream>
#include <utility>

namespace nft_audit {
namespace {

enum class TokenType {
    Word,
    Punctuation,
    Newline,
    String
};

struct Token {
    std::string text;
    TokenType type = TokenType::Word;
    int line = 1;
};

bool isWordCharacter(char character) {
    const auto unsigned_character = static_cast<unsigned char>(character);
    return std::isalnum(unsigned_character) != 0 || character == '_' ||
           character == '.' || character == ':' || character == '/' ||
           character == '-' || character == '+';
}

std::vector<Token> tokenize(const std::string& text) {
    std::vector<Token> tokens;
    std::size_t index = 0;
    int line = 1;

    while (index < text.size()) {
        const char current = text[index];
        if (current == '\n') {
            tokens.push_back(Token{"\n", TokenType::Newline, line});
            ++line;
            ++index;
            continue;
        }
        if (current == '\r' || current == ' ' || current == '\t') {
            ++index;
            continue;
        }
        if (current == '#') {
            while (index < text.size() && text[index] != '\n') {
                ++index;
            }
            continue;
        }
        if (current == '"') {
            ++index;
            std::string value;
            while (index < text.size() && text[index] != '"') {
                if (text[index] == '\\' && index + 1 < text.size()) {
                    ++index;
                }
                value.push_back(text[index]);
                ++index;
            }
            if (index < text.size()) {
                ++index;
            }
            tokens.push_back(Token{std::move(value), TokenType::String, line});
            continue;
        }

        if (isWordCharacter(current)) {
            std::size_t start = index;
            while (index < text.size() && isWordCharacter(text[index])) {
                ++index;
            }
            tokens.push_back(Token{text.substr(start, index - start), TokenType::Word, line});
            continue;
        }

        if ((current == '!' || current == '<' || current == '>') && index + 1 < text.size() &&
            text[index + 1] == '=') {
            tokens.push_back(Token{text.substr(index, 2), TokenType::Punctuation, line});
            index += 2;
            continue;
        }

        if (current == '{' || current == '}' || current == ';' || current == ',' ||
            current == '&' || current == '|' || current == '(' || current == ')' ||
            current == '=' || current == '<' || current == '>' || current == '!') {
            tokens.push_back(Token{std::string(1, current), TokenType::Punctuation, line});
            ++index;
            continue;
        }

        ++index;
    }
    return tokens;
}

std::uint64_t tcpFlagBit(const std::string& name) {
    if (name == "fin") return 0x01U;
    if (name == "syn") return 0x02U;
    if (name == "rst") return 0x04U;
    if (name == "psh") return 0x08U;
    if (name == "ack") return 0x10U;
    if (name == "urg") return 0x20U;
    if (name == "ece") return 0x40U;
    if (name == "cwr") return 0x80U;
    return 0;
}

bool parseFlagExpression(const std::string& text, std::uint64_t& value) {
    std::uint64_t result = 0;
    std::string token;
    bool found = false;
    for (char character : text) {
        if (character == '|' || character == '+' || character == ',' || character == ' ') {
            if (!token.empty()) {
                const std::uint64_t bit = tcpFlagBit(token);
                if (bit == 0 && token != "0") {
                    return false;
                }
                result |= bit;
                found = true;
                token.clear();
            }
        } else {
            token.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        }
    }
    if (!token.empty()) {
        const std::uint64_t bit = tcpFlagBit(token);
        if (bit == 0 && token != "0") {
            return false;
        }
        result |= bit;
        found = true;
    }
    value = result;
    return found;
}

bool parseProtocolName(const std::string& text, std::uint64_t& value) {
    const std::string lower = [&] {
        std::string result = text;
        for (char& character : result) {
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        }
        return result;
    }();
    if (lower == "tcp") { value = 6; return true; }
    if (lower == "udp") { value = 17; return true; }
    if (lower == "icmp") { value = 1; return true; }
    if (lower == "icmpv6") { value = 58; return true; }
    if (lower == "sctp") { value = 132; return true; }
    return parseUInt64(text, value);
}

bool parseNumericOrSymbolicInterval(const std::string& text, FieldId field,
                                    Interval& interval) {
    const std::size_t dash = text.find('-');
    if (dash != std::string::npos && dash > 0 && dash + 1 < text.size() &&
        text[dash - 1] != '+') {
        std::uint64_t low = 0;
        std::uint64_t high = 0;
        if (parseUInt64(text.substr(0, dash), low) &&
            parseUInt64(text.substr(dash + 1), high) && low <= high) {
            interval = Interval{low, high};
            return true;
        }
    }

    std::uint64_t value = 0;
    if (field == FieldId::TCPFlags && parseFlagExpression(text, value)) {
        interval = Interval{value, value};
        return true;
    }
    if ((field == FieldId::IPv4Protocol || field == FieldId::TransportProtocol) &&
        parseProtocolName(text, value)) {
        interval = Interval{value, value};
        return true;
    }
    if (parseUInt64(text, value)) {
        interval = Interval{value, value};
        return true;
    }
    if (field == FieldId::TCPFlags && parseFlagExpression(text, value)) {
        interval = Interval{value, value};
        return true;
    }
    return false;
}

ComparisonOp parseComparisonOperator(const std::string& text, bool& valid) {
    valid = true;
    if (text == "==") return ComparisonOp::Equal;
    if (text == "!=") return ComparisonOp::NotEqual;
    if (text == "<") return ComparisonOp::Less;
    if (text == "<=") return ComparisonOp::LessEqual;
    if (text == ">") return ComparisonOp::Greater;
    if (text == ">=") return ComparisonOp::GreaterEqual;
    valid = false;
    return ComparisonOp::Equal;
}

bool isFamilyToken(const std::string& text) {
    return text == "ip" || text == "ip6" || text == "inet" || text == "arp" ||
           text == "bridge" || text == "netdev";
}

class TextPolicyParser {
public:
    explicit TextPolicyParser(std::string text)
        : tokens_(tokenize(text)) {}

    ParseResult parse() {
        ParseResult result;
        skipNewlines();
        while (!eof()) {
            const Token& current = peek();
            if (current.text == "table") {
                parseTable();
            } else if (current.text == "option" || current.text == "options") {
                parseOptions();
            } else if (current.type == TokenType::Punctuation && current.text == "}") {
                addError(current.line, "unexpected closing brace");
                advance();
            } else {
                addError(current.line, "unexpected token '" + current.text + "'");
                skipStatementEnd();
            }
            skipNewlines();
        }
        result.model = std::move(model_);
        result.diagnostics = std::move(report_);
        return result;
    }

private:
    std::vector<Token> tokens_;
    std::size_t position_ = 0;
    PolicyModel model_;
    AuditReport report_;

    bool eof() const {
        return position_ >= tokens_.size();
    }

    const Token& peek(std::size_t offset = 0) const {
        const std::size_t index = std::min(position_ + offset, tokens_.size() - 1);
        return tokens_[index];
    }

    Token advance() {
        return tokens_[position_++];
    }

    bool peekText(const std::string& text) const {
        return !eof() && peek().text == text;
    }

    void skipNewlines() {
        while (!eof() && peek().type == TokenType::Newline) {
            advance();
        }
    }

    bool isStatementEnd(const Token& token) const {
        return token.type == TokenType::Newline ||
               (token.type == TokenType::Punctuation &&
                (token.text == ";" || token.text == "}"));
    }

    void consumeStatementEnd() {
        if (!eof() && peek().type == TokenType::Newline) {
            advance();
        } else if (!eof() && peek().type == TokenType::Punctuation && peek().text == ";") {
            advance();
        }
        skipNewlines();
    }

    void skipStatementEnd() {
        while (!eof() && !isStatementEnd(peek())) {
            advance();
        }
        consumeStatementEnd();
    }

    void addError(int line, const std::string& message) {
        Issue issue;
        issue.severity = IssueSeverity::Error;
        issue.code = IssueCode::ParseError;
        issue.message = "line " + std::to_string(line) + ": " + message;
        report_.issues.push_back(std::move(issue));
        report_.structural_valid = false;
    }

    void addWarning(int line, const std::string& message) {
        Issue issue;
        issue.severity = IssueSeverity::Warning;
        issue.code = IssueCode::ParseError;
        issue.message = "line " + std::to_string(line) + ": " + message;
        report_.issues.push_back(std::move(issue));
    }

    bool expectPunctuation(const std::string& text) {
        if (!eof() && peek().type == TokenType::Punctuation && peek().text == text) {
            advance();
            return true;
        }
        addError(eof() ? 0 : peek().line, "expected '" + text + "'");
        return false;
    }

    std::vector<Token> collectStatement() {
        std::vector<Token> statement;
        int brace_depth = 0;
        while (!eof()) {
            const Token& token = peek();
            if (brace_depth == 0 && isStatementEnd(token)) {
                break;
            }
            if (token.type == TokenType::Punctuation && token.text == "{") {
                ++brace_depth;
            } else if (token.type == TokenType::Punctuation && token.text == "}" &&
                       brace_depth > 0) {
                --brace_depth;
            }
            statement.push_back(advance());
        }
        return statement;
    }

    void skipBlockOrStatement() {
        int brace_depth = 0;
        while (!eof()) {
            const Token token = peek();
            if (brace_depth == 0 && isStatementEnd(token)) {
                consumeStatementEnd();
                return;
            }
            if (token.type == TokenType::Punctuation && token.text == "{") {
                ++brace_depth;
                advance();
            } else if (token.type == TokenType::Punctuation && token.text == "}") {
                if (brace_depth > 0) {
                    --brace_depth;
                    advance();
                    if (brace_depth == 0) {
                        skipNewlines();
                        return;
                    }
                } else {
                    advance();
                    return;
                }
            } else {
                advance();
            }
        }
    }

    void parseOptions() {
        advance(); // option(s)
        skipNewlines();
        if (peekText("{")) {
            advance();
            while (!eof()) {
                skipNewlines();
                if (peekText("}")) {
                    advance();
                    break;
                }
                const std::vector<Token> statement = collectStatement();
                applyOptionStatement(statement);
                consumeStatementEnd();
            }
        } else {
            const std::vector<Token> statement = collectStatement();
            applyOptionStatement(statement);
            consumeStatementEnd();
        }
    }

    void applyOptionStatement(const std::vector<Token>& statement) {
        std::string joined;
        for (const Token& token : statement) {
            if (!joined.empty()) joined.push_back(' ');
            joined += token.text;
        }
        const bool enabled = joined.find("enabled") != std::string::npos ||
                             joined.find("on") != std::string::npos ||
                             joined.find("true") != std::string::npos ||
                             joined.find("= 1") != std::string::npos;
        if (joined.find("fragment") != std::string::npos ||
            joined.find("reassembly") != std::string::npos ||
            joined.find("defrag") != std::string::npos) {
            model_.capabilities.fragment_reassembly_enabled = enabled;
        }
        if (joined.find("conntrack") != std::string::npos ||
            joined.find("ct ") != std::string::npos || joined.find("ct-") != std::string::npos) {
            model_.capabilities.conntrack_enabled = enabled;
        }
    }

    void parseTable() {
        const int line = peek().line;
        advance(); // table
        if (!eof() && peek().type == TokenType::Word && isFamilyToken(peek().text)) {
            advance();
        }
        if (eof() || peek().type != TokenType::Word) {
            addError(line, "expected table name");
            skipStatementEnd();
            return;
        }
        Table table;
        table.name = advance().text;
        if (!expectPunctuation("{")) {
            skipStatementEnd();
            model_.tables.push_back(std::move(table));
            return;
        }

        skipNewlines();
        while (!eof()) {
            skipNewlines();
            if (eof()) {
                addError(line, "unterminated table '" + table.name + "'");
                break;
            }
            if (peek().type == TokenType::Punctuation && peek().text == "}") {
                advance();
                break;
            }
            if (peek().text == "chain") {
                parseChain(table);
            } else if (peek().text == "option" || peek().text == "options") {
                parseOptions();
            } else {
                skipBlockOrStatement();
            }
            skipNewlines();
        }
        model_.tables.push_back(std::move(table));
    }

    void parseChain(Table& table) {
        const int line = peek().line;
        advance(); // chain
        if (eof() || peek().type != TokenType::Word) {
            addError(line, "expected chain name");
            skipStatementEnd();
            return;
        }
        Chain chain;
        chain.table = table.name;
        chain.name = advance().text;
        chain.source_line = static_cast<std::size_t>(line);
        if (!expectPunctuation("{")) {
            skipStatementEnd();
            table.chains.push_back(std::move(chain));
            return;
        }

        skipNewlines();
        while (!eof()) {
            skipNewlines();
            if (eof()) {
                addError(line, "unterminated chain '" + chain.name + "'");
                break;
            }
            if (peek().type == TokenType::Punctuation && peek().text == "}") {
                advance();
                break;
            }
            const std::vector<Token> statement = collectStatement();
            if (!statement.empty()) {
                parseChainStatement(statement, chain);
            }
            consumeStatementEnd();
        }
        table.chains.push_back(std::move(chain));
    }

    void parseChainStatement(const std::vector<Token>& tokens, Chain& chain) {
        if (tokens.empty()) {
            return;
        }
        const std::string& first = tokens.front().text;
        if (first == "type" || first == "hook" || first == "priority" || first == "policy") {
            parseChainConfig(tokens, chain);
            return;
        }
        Rule rule = parseRuleTokens(tokens);
        if (!rule.expressions.empty()) {
            chain.rules.push_back(std::move(rule));
        }
    }

    void parseChainConfig(const std::vector<Token>& tokens, Chain& chain) {
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            const std::string& keyword = tokens[i].text;
            if (keyword == "hook" && i + 1 < tokens.size()) {
                chain.hook = parseHookName(tokens[i + 1].text);
                chain.kind = ChainKind::Base;
                if (chain.hook == HookType::Other) {
                    addWarning(tokens[i + 1].line, "unknown hook '" + tokens[i + 1].text + "'");
                }
            } else if (keyword == "priority" && i + 1 < tokens.size()) {
                std::int32_t priority = 0;
                if (parseInt32(tokens[i + 1].text, priority)) {
                    chain.priority = priority;
                    chain.has_priority = true;
                    chain.kind = ChainKind::Base;
                } else {
                    addWarning(tokens[i + 1].line, "invalid priority '" + tokens[i + 1].text + "'");
                }
            } else if (keyword == "policy" && i + 1 < tokens.size()) {
                chain.policy = parsePolicyName(tokens[i + 1].text);
                if (chain.policy == ChainPolicy::Unspecified) {
                    addWarning(tokens[i + 1].line,
                               "unknown chain policy '" + tokens[i + 1].text + "'");
                }
            }
        }
    }

    Rule parseRuleTokens(const std::vector<Token>& tokens) {
        Rule rule;
        if (!tokens.empty()) {
            rule.source_line = static_cast<std::size_t>(tokens.front().line);
        }
        std::size_t index = 0;
        while (index < tokens.size()) {
            const Token& current = tokens[index];
            const std::string& word = current.text;

            if (word == "accept" || word == "drop" || word == "return") {
                VerdictKind kind = VerdictKind::Continue;
                if (word == "accept") kind = VerdictKind::Accept;
                if (word == "drop") kind = VerdictKind::Drop;
                if (word == "return") kind = VerdictKind::Return;
                rule.expressions.push_back(VerdictExpression{kind});
                ++index;
                break;
            }
            if (word == "jump" || word == "goto") {
                VerdictExpression verdict;
                verdict.kind = word == "jump" ? VerdictKind::Jump : VerdictKind::Goto;
                ++index;
                if (index < tokens.size() && tokens[index].type == TokenType::Word) {
                    verdict.target_chain = tokens[index].text;
                    ++index;
                } else {
                    addError(current.line, "missing " + word + " target chain");
                }
                rule.expressions.push_back(std::move(verdict));
                break;
            }

            if (word == "ct" && index + 1 < tokens.size() && tokens[index + 1].text == "state") {
                index += 2;
                CtStateExpression ct;
                if (index < tokens.size() && tokens[index].text == "{") {
                    ++index;
                    while (index < tokens.size() && tokens[index].text != "}") {
                        if (tokens[index].text == ",") {
                            ++index;
                            continue;
                        }
                        CtState state = CtState::New;
                        if (parseCtStateName(tokens[index].text, state)) {
                            ct.states.push_back(state);
                        } else {
                            addWarning(tokens[index].line,
                                         "unknown ct state '" + tokens[index].text + "'");
                        }
                        ++index;
                    }
                    if (index < tokens.size() && tokens[index].text == "}") {
                        ++index;
                    }
                } else if (index < tokens.size()) {
                    CtState state = CtState::New;
                    if (parseCtStateName(tokens[index].text, state)) {
                        ct.states.push_back(state);
                    } else {
                        addWarning(tokens[index].line, "unknown ct state '" + tokens[index].text + "'");
                    }
                    ++index;
                }
                rule.expressions.push_back(std::move(ct));
                continue;
            }

            if (word == "meta") {
                ++index;
                FieldId field = FieldId::Unknown;
                std::string field_name;
                if (index < tokens.size()) {
                    field_name = tokens[index].text;
                    ++index;
                    if (field_name == "l4proto" || field_name == "protocol") {
                        field = FieldId::TransportProtocol;
                    } else if (field_name == "iifname" || field_name == "oifname" ||
                               field_name == "iif" || field_name == "oif") {
                        field = FieldId::InterfaceName;
                    }
                }
                rule.expressions.push_back(MetaExpression{field, field_name});
                parseFieldCondition(tokens, index, field, rule);
                continue;
            }

            if (word == "ip" || word == "ip6" || word == "tcp" || word == "udp" ||
                word == "payload") {
                std::string protocol = word;
                ++index;
                if (word == "payload" && index < tokens.size()) {
                    protocol = tokens[index].text;
                    ++index;
                }
                if (index >= tokens.size()) {
                    addWarning(current.line, "missing payload field after '" + word + "'");
                    break;
                }
                const std::string field_name = tokens[index].text;
                ++index;
                FieldId field = FieldId::Unknown;
                if (protocol == "ip") {
                    if (field_name == "saddr") field = FieldId::IPv4Source;
                    else if (field_name == "daddr") field = FieldId::IPv4Destination;
                    else if (field_name == "frag-off") field = FieldId::IPv4FragmentOffset;
                    else if (field_name == "protocol") field = FieldId::IPv4Protocol;
                } else if (protocol == "ip6") {
                    if (field_name == "saddr") field = FieldId::IPv6Source;
                    else if (field_name == "daddr") field = FieldId::IPv6Destination;
                } else if (protocol == "tcp") {
                    if (field_name == "sport") field = FieldId::TCPSourcePort;
                    else if (field_name == "dport") field = FieldId::TCPDestinationPort;
                    else if (field_name == "flags") field = FieldId::TCPFlags;
                } else if (protocol == "udp") {
                    if (field_name == "sport") field = FieldId::UDPSourcePort;
                    else if (field_name == "dport") field = FieldId::UDPDestinationPort;
                }
                rule.expressions.push_back(PayloadExpression{field, protocol, field_name});
                parseFieldCondition(tokens, index, field, rule);
                continue;
            }

            ++index;
        }
        return rule;
    }

    std::optional<std::uint64_t> parseMaskValue(const std::vector<Token>& tokens,
                                                 std::size_t& index) {
        if (index >= tokens.size()) {
            return std::nullopt;
        }
        if (tokens[index].text == "(") {
            ++index;
            std::uint64_t mask = 0;
            bool found = false;
            while (index < tokens.size() && tokens[index].text != ")") {
                if (tokens[index].text == "|" || tokens[index].text == "+") {
                    ++index;
                    continue;
                }
                std::uint64_t bit = 0;
                if (parseFlagExpression(tokens[index].text, bit) ||
                    parseUInt64(tokens[index].text, bit)) {
                    mask |= bit;
                    found = true;
                }
                ++index;
            }
            if (index < tokens.size() && tokens[index].text == ")") {
                ++index;
            }
            return found ? std::optional<std::uint64_t>{mask} : std::nullopt;
        }
        std::uint64_t value = 0;
        if (parseUInt64(tokens[index].text, value) ||
            parseFlagExpression(tokens[index].text, value)) {
            ++index;
            return value;
        }
        return std::nullopt;
    }

    void parseFieldCondition(const std::vector<Token>& tokens, std::size_t& index,
                             FieldId field, Rule& rule) {
        if (index >= tokens.size()) {
            return;
        }

        if (tokens[index].text == "&") {
            ++index;
            const auto mask = parseMaskValue(tokens, index);
            if (!mask.has_value()) {
                addWarning(tokens[index < tokens.size() ? index : tokens.size() - 1].line,
                           "invalid bitwise mask");
                return;
            }
            rule.expressions.push_back(BitwiseExpression{field, *mask, 0});
            if (index < tokens.size()) {
                bool valid_operator = false;
                const ComparisonOp op =
                    parseComparisonOperator(tokens[index].text, valid_operator);
                if (valid_operator) {
                    ++index;
                    std::uint64_t value = 0;
                    if (index < tokens.size() &&
                        (parseUInt64(tokens[index].text, value) ||
                         parseFlagExpression(tokens[index].text, value) ||
                         parseProtocolName(tokens[index].text, value))) {
                        ++index;
                        rule.expressions.push_back(CompareExpression{field, op, value});
                    }
                }
            }
            return;
        }

        if (isComparisonToken(tokens[index].text)) {
            bool valid_operator = false;
            const ComparisonOp op =
                parseComparisonOperator(tokens[index].text, valid_operator);
            ++index;
            std::uint64_t value = 0;
            if (index < tokens.size() &&
                (parseUInt64(tokens[index].text, value) ||
                 parseFlagExpression(tokens[index].text, value) ||
                 parseProtocolName(tokens[index].text, value))) {
                ++index;
                rule.expressions.push_back(CompareExpression{field, op, value});
            } else {
                addWarning(tokens[index < tokens.size() ? index : tokens.size() - 1].line,
                           "invalid comparison value");
            }
            return;
        }

        if (tokens[index].text == "{") {
            ++index;
            std::vector<Interval> intervals;
            std::vector<std::string> opaque;
            bool numeric = true;
            while (index < tokens.size() && tokens[index].text != "}") {
                if (tokens[index].text == ",") {
                    ++index;
                    continue;
                }
                const std::string entry = tokens[index].text;
                ++index;
                Interval interval;
                if (field == FieldId::IPv4Source || field == FieldId::IPv4Destination) {
                    if (parseIpv4Interval(entry, interval)) {
                        intervals.push_back(interval);
                    } else {
                        numeric = false;
                        opaque.push_back(entry);
                    }
                } else if (parseNumericOrSymbolicInterval(entry, field, interval)) {
                    intervals.push_back(interval);
                } else {
                    numeric = false;
                    opaque.push_back(entry);
                }
            }
            if (index < tokens.size() && tokens[index].text == "}") {
                ++index;
            }
            if (numeric && !intervals.empty()) {
                rule.expressions.push_back(
                    LookupExpression{field, normalizeIntervals(std::move(intervals))});
            } else if (!opaque.empty()) {
                rule.expressions.push_back(OpaqueMatchExpression{field, std::move(opaque)});
            }
            return;
        }

        const Token value_token = tokens[index];
        ++index;
        Interval interval;
        if ((field == FieldId::IPv4Source || field == FieldId::IPv4Destination) &&
            parseIpv4Interval(value_token.text, interval)) {
            rule.expressions.push_back(
                LookupExpression{field, std::vector<Interval>{interval}});
        } else if ((field == FieldId::IPv6Source || field == FieldId::IPv6Destination ||
                    field == FieldId::InterfaceName) ||
                   !parseNumericOrSymbolicInterval(value_token.text, field, interval)) {
            rule.expressions.push_back(
                OpaqueMatchExpression{field, std::vector<std::string>{value_token.text}});
        } else {
            rule.expressions.push_back(
                LookupExpression{field, std::vector<Interval>{interval}});
        }
    }

    static bool isComparisonToken(const std::string& text) {
        return text == "==" || text == "!=" || text == "<" || text == "<=" ||
               text == ">" || text == ">=";
    }
};

} // namespace

ParseResult parseNftAuditText(const std::string& text) {
    TextPolicyParser parser(text);
    return parser.parse();
}

} // namespace nft_audit
