#include "nft_audit/audit.hpp"
#include "nft_audit/intervals.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace nft_audit {

std::string RuleRef::display() const {
    std::ostringstream stream;
    stream << table << '/' << chain << '#' << rule_index;
    if (!rule_id.empty()) {
        stream << " [" << rule_id << ']';
    }
    return stream.str();
}

const char* issueCodeName(IssueCode code) {
    switch (code) {
    case IssueCode::UnknownHook: return "UNKNOWN_HOOK";
    case IssueCode::DuplicateChain: return "DUPLICATE_CHAIN";
    case IssueCode::MissingJumpTarget: return "MISSING_JUMP_TARGET";
    case IssueCode::InvalidJumpTarget: return "INVALID_JUMP_TARGET";
    case IssueCode::JumpCycle: return "JUMP_CYCLE";
    case IssueCode::ChainDepthExceeded: return "CHAIN_DEPTH_EXCEEDED";
    case IssueCode::RuleShadowed: return "RULE_SHADOWED";
    case IssueCode::FragmentBypassRisk: return "FRAGMENT_BYPASS_RISK";
    case IssueCode::CtInvalidDropMissing: return "CT_INVALID_DROP_MISSING";
    case IssueCode::DefaultAcceptWithoutFallback:
        return "DEFAULT_ACCEPT_WITHOUT_FALLBACK";
    case IssueCode::ParseError: return "PARSE_ERROR";
    case IssueCode::InvalidModel: return "INVALID_MODEL";
    }
    return "INVALID_MODEL";
}

const char* issueSeverityName(IssueSeverity severity) {
    switch (severity) {
    case IssueSeverity::Error: return "ERROR";
    case IssueSeverity::Warning: return "WARNING";
    case IssueSeverity::Info: return "INFO";
    }
    return "INFO";
}

bool AuditReport::hasErrors() const {
    return std::any_of(issues.begin(), issues.end(),
                       [](const Issue& issue) { return issue.severity == IssueSeverity::Error; });
}

bool AuditReport::hasWarnings() const {
    return std::any_of(issues.begin(), issues.end(),
                       [](const Issue& issue) { return issue.severity == IssueSeverity::Warning; });
}

bool AuditReport::clean() const {
    return issues.empty();
}

std::vector<const Issue*> AuditReport::byCode(IssueCode code) const {
    std::vector<const Issue*> result;
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            result.push_back(&issue);
        }
    }
    return result;
}

std::string formatIssue(const Issue& issue) {
    std::ostringstream stream;
    stream << '[' << issueSeverityName(issue.severity) << "] "
           << issueCodeName(issue.code) << ": " << issue.message;
    if (issue.primary.has_value()) {
        stream << "\n  primary: " << issue.primary->display();
    }
    if (issue.related.has_value()) {
        stream << "\n  related: " << issue.related->display();
    }
    if (!issue.execution_path.empty()) {
        stream << "\n  path: ";
        for (std::size_t i = 0; i < issue.execution_path.size(); ++i) {
            if (i != 0) {
                stream << " -> ";
            }
            stream << issue.execution_path[i];
        }
    }
    if (!issue.detail.empty()) {
        stream << "\n  detail: " << issue.detail;
    }
    return stream.str();
}

std::string formatReport(const AuditReport& report) {
    std::ostringstream stream;
    if (report.issues.empty()) {
        stream << "nftables policy audit: no findings\n";
        return stream.str();
    }
    for (const Issue& issue : report.issues) {
        stream << formatIssue(issue) << "\n\n";
    }
    stream << "nftables policy audit: " << report.issues.size() << " finding(s), "
           << (report.hasErrors() ? "errors present" : "no errors") << '\n';
    return stream.str();
}

namespace {

struct ChainKey {
    std::string table;
    std::string name;

    bool operator<(const ChainKey& other) const {
        return std::tie(table, name) < std::tie(other.table, other.name);
    }

    bool operator==(const ChainKey& other) const {
        return table == other.table && name == other.name;
    }
};

ChainKey chainKeyOf(const Chain& chain) {
    return ChainKey{chain.table, chain.name};
}

std::string chainKeyDisplay(const ChainKey& key) {
    return qualifiedChainName(key.table, key.name);
}

using RuleKey = std::tuple<std::string, std::string, std::size_t>;

struct BitTest {
    FieldId field = FieldId::Unknown;
    std::uint64_t mask = 0;
    std::uint64_t xor_value = 0;
    std::uint64_t value = 0;
    ComparisonOp op = ComparisonOp::Equal;
};

struct FieldDomain {
    FieldId field = FieldId::Unknown;
    bool has_ranges = false;
    std::vector<Interval> ranges;
    std::vector<BitTest> bits;
    std::vector<CtState> ct_states;
    bool has_opaque = false;
    std::vector<std::string> opaque_values;
};

struct RulePredicate {
    const Chain* chain = nullptr;
    std::size_t rule_index = 0;
    std::string rule_id;
    VerdictKind verdict = VerdictKind::Continue;
    std::string target_table;
    std::string target_chain;
    std::map<FieldId, FieldDomain> fields;

    bool universal() const {
        return fields.empty();
    }
};

struct AnalyzedRule {
    RuleRef ref;
    RulePredicate predicate;
};

struct Occurrence {
    std::size_t analyzed_index;
    std::size_t sequence;
    std::vector<ChainKey> path;
    int depth;
};

struct HookExecution {
    HookType hook = HookType::Other;
    std::vector<Occurrence> occurrences;
};

struct GraphEdge {
    std::size_t rule_index;
    ChainKey target;
    VerdictKind kind;
};

std::uint64_t fieldMaximum(FieldId field) {
    switch (field) {
    case FieldId::IPv4Source:
    case FieldId::IPv4Destination:
        return std::numeric_limits<std::uint32_t>::max();
    case FieldId::TCPSourcePort:
    case FieldId::TCPDestinationPort:
    case FieldId::UDPSourcePort:
    case FieldId::UDPDestinationPort:
    case FieldId::IPv4FragmentOffset:
        return std::numeric_limits<std::uint16_t>::max();
    case FieldId::TCPFlags:
    case FieldId::IPv4Protocol:
    case FieldId::TransportProtocol:
        return 0xffU;
    case FieldId::IPv6Source:
    case FieldId::IPv6Destination:
    case FieldId::ConnectionState:
    case FieldId::InterfaceName:
    case FieldId::Unknown:
        return 0;
    }
    return 0;
}

std::vector<Interval> comparisonRanges(ComparisonOp op, std::uint64_t value,
                                       std::uint64_t maximum) {
    std::vector<Interval> ranges;
    auto add_range = [&](std::uint64_t low, std::uint64_t high) {
        if (low <= high && high <= maximum) {
            ranges.push_back(Interval{low, high});
        }
    };

    switch (op) {
    case ComparisonOp::Equal:
        add_range(value, value);
        break;
    case ComparisonOp::NotEqual:
        if (value > maximum) {
            add_range(0, maximum);
        } else {
            if (value > 0) {
                add_range(0, value - 1U);
            }
            if (value < maximum) {
                add_range(value + 1U, maximum);
            }
        }
        break;
    case ComparisonOp::Less:
        if (value > 0) {
            add_range(0, std::min(value - 1U, maximum));
        }
        break;
    case ComparisonOp::LessEqual:
        add_range(0, std::min(value, maximum));
        break;
    case ComparisonOp::Greater:
        if (value < maximum) {
            add_range(value + 1U, maximum);
        }
        break;
    case ComparisonOp::GreaterEqual:
        if (value <= maximum) {
            add_range(value, maximum);
        }
        break;
    }
    return normalizeIntervals(std::move(ranges));
}

void addRangeConstraint(RulePredicate& predicate, FieldId field,
                        std::vector<Interval> ranges) {
    FieldDomain& domain = predicate.fields[field];
    domain.field = field;
    ranges = normalizeIntervals(std::move(ranges));
    if (!domain.has_ranges) {
        domain.has_ranges = true;
        domain.ranges = std::move(ranges);
    } else {
        domain.ranges = intersectIntervals(domain.ranges, ranges);
    }
}

void addBitConstraint(RulePredicate& predicate, FieldId field,
                      std::uint64_t mask, std::uint64_t xor_value,
                      std::uint64_t value, ComparisonOp op) {
    FieldDomain& domain = predicate.fields[field];
    domain.field = field;
    domain.bits.push_back(BitTest{field, mask, xor_value, value, op});
}

void addCtConstraint(RulePredicate& predicate, const std::vector<CtState>& states) {
    FieldDomain& domain = predicate.fields[FieldId::ConnectionState];
    domain.field = FieldId::ConnectionState;
    if (domain.ct_states.empty()) {
        domain.ct_states = states;
    } else {
        std::vector<CtState> intersection;
        for (CtState state : states) {
            if (std::find(domain.ct_states.begin(), domain.ct_states.end(), state) !=
                domain.ct_states.end()) {
                intersection.push_back(state);
            }
        }
        domain.ct_states = std::move(intersection);
    }
    std::sort(domain.ct_states.begin(), domain.ct_states.end());
    domain.ct_states.erase(std::unique(domain.ct_states.begin(), domain.ct_states.end()),
                           domain.ct_states.end());
}

void addOpaqueConstraint(RulePredicate& predicate, FieldId field,
                         const std::vector<std::string>& values) {
    FieldDomain& domain = predicate.fields[field];
    domain.field = field;
    domain.has_opaque = true;
    domain.opaque_values.insert(domain.opaque_values.end(), values.begin(), values.end());
}

RulePredicate lowerRule(const Chain& chain, std::size_t rule_index, const Rule& rule) {
    RulePredicate predicate;
    predicate.chain = &chain;
    predicate.rule_index = rule_index;
    predicate.rule_id = rule.id;

    std::optional<FieldId> last_field;
    std::optional<BitwiseExpression> pending_bitwise;

    for (const Expression& expression : rule.expressions) {
        std::visit([&](const auto& item) {
            using ItemType = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<ItemType, PayloadExpression>) {
                last_field = item.field;
            } else if constexpr (std::is_same_v<ItemType, MetaExpression>) {
                last_field = item.field;
            } else if constexpr (std::is_same_v<ItemType, BitwiseExpression>) {
                pending_bitwise = item;
                if (item.source != FieldId::Unknown) {
                    last_field = item.source;
                }
            } else if constexpr (std::is_same_v<ItemType, CompareExpression>) {
                FieldId field = item.field;
                if (field == FieldId::Unknown && last_field.has_value()) {
                    field = *last_field;
                }
                if (pending_bitwise.has_value() &&
                    (pending_bitwise->source == FieldId::Unknown ||
                     pending_bitwise->source == field)) {
                    addBitConstraint(predicate, field, pending_bitwise->mask,
                                      pending_bitwise->xor_value, item.value, item.op);
                } else {
                    addRangeConstraint(
                        predicate, field,
                        comparisonRanges(item.op, item.value, fieldMaximum(field)));
                }
                pending_bitwise.reset();
            } else if constexpr (std::is_same_v<ItemType, LookupExpression>) {
                addRangeConstraint(predicate, item.field, item.ranges);
                last_field = item.field;
            } else if constexpr (std::is_same_v<ItemType, OpaqueMatchExpression>) {
                addOpaqueConstraint(predicate, item.field, item.values);
                last_field = item.field;
            } else if constexpr (std::is_same_v<ItemType, CtStateExpression>) {
                addCtConstraint(predicate, item.states);
            } else if constexpr (std::is_same_v<ItemType, VerdictExpression>) {
                predicate.verdict = item.kind;
                predicate.target_table = item.target_table;
                predicate.target_chain = item.target_chain;
            }
        }, expression);
    }
    return predicate;
}

bool bitTestMatches(const BitTest& bit, std::uint64_t value) {
    const std::uint64_t transformed = (value & bit.mask) ^ bit.xor_value;
    switch (bit.op) {
    case ComparisonOp::Equal: return transformed == bit.value;
    case ComparisonOp::NotEqual: return transformed != bit.value;
    case ComparisonOp::Less: return transformed < bit.value;
    case ComparisonOp::LessEqual: return transformed <= bit.value;
    case ComparisonOp::Greater: return transformed > bit.value;
    case ComparisonOp::GreaterEqual: return transformed >= bit.value;
    }
    return false;
}

bool numericDomainMatches(const FieldDomain& domain, std::uint64_t value) {
    if (domain.has_ranges && !intervalSetContains(domain.ranges, value)) {
        return false;
    }
    for (const BitTest& bit : domain.bits) {
        if (!bitTestMatches(bit, value)) {
            return false;
        }
    }
    return true;
}

bool numericDomainImplies(const FieldDomain& early, const FieldDomain& late,
                         std::uint64_t maximum) {
    if (early.has_ranges) {
        if (late.bits.empty()) {
            const std::vector<Interval> late_ranges =
                late.has_ranges ? late.ranges
                                : std::vector<Interval>{Interval{0, maximum}};
            if (!intervalSetCovers(early.ranges, late_ranges)) {
                return false;
            }
        } else if (maximum > 0xffffU) {
            return false;
        } else {
            for (std::uint64_t value = 0; value <= maximum; ++value) {
                if (numericDomainMatches(late, value) &&
                    !intervalSetContains(early.ranges, value)) {
                    return false;
                }
            }
        }
    }

    for (const BitTest& early_bit : early.bits) {
        if (maximum > 0xffffU) {
            return false;
        }
        for (std::uint64_t value = 0; value <= maximum; ++value) {
            if (numericDomainMatches(late, value) && !bitTestMatches(early_bit, value)) {
                return false;
            }
        }
    }
    return true;
}

std::vector<CtState> allCtStates() {
    return {CtState::New, CtState::Established, CtState::Related,
            CtState::Invalid, CtState::Untracked};
}

bool predicateCovers(const RulePredicate& early, const RulePredicate& late) {
    if (early.fields.empty()) {
        return true;
    }

    for (const auto& entry : early.fields) {
        const FieldId field = entry.first;
        const FieldDomain& early_domain = entry.second;
        const auto late_iterator = late.fields.find(field);

        if (field == FieldId::ConnectionState) {
            const std::vector<CtState> late_states =
                late_iterator == late.fields.end()
                    ? allCtStates()
                    : late_iterator->second.ct_states;
            for (CtState state : late_states) {
                if (std::find(early_domain.ct_states.begin(), early_domain.ct_states.end(),
                              state) == early_domain.ct_states.end()) {
                    return false;
                }
            }
            continue;
        }

        if (early_domain.has_opaque) {
            if (late_iterator == late.fields.end() || !late_iterator->second.has_opaque) {
                return false;
            }
            for (const std::string& value : late_iterator->second.opaque_values) {
                if (std::find(early_domain.opaque_values.begin(),
                              early_domain.opaque_values.end(),
                              value) == early_domain.opaque_values.end()) {
                    return false;
                }
            }
            continue;
        }

        const FieldDomain empty_late_domain;
        const FieldDomain& late_domain =
            late_iterator == late.fields.end() ? empty_late_domain : late_iterator->second;
        if (!numericDomainImplies(early_domain, late_domain, fieldMaximum(field))) {
            return false;
        }
    }
    return true;
}

RuleRef ruleRefFromPredicate(const RulePredicate& predicate) {
    RuleRef ref;
    if (predicate.chain != nullptr) {
        ref.table = predicate.chain->table;
        ref.chain = predicate.chain->name;
    }
    ref.rule_index = predicate.rule_index;
    ref.rule_id = predicate.rule_id;
    return ref;
}

std::vector<std::string> pathToStrings(const std::vector<ChainKey>& path) {
    std::vector<std::string> result;
    result.reserve(path.size());
    for (const ChainKey& key : path) {
        result.push_back(chainKeyDisplay(key));
    }
    return result;
}

bool isFragmentGuard(const RulePredicate& predicate) {
    if (predicate.verdict != VerdictKind::Drop) {
        return false;
    }
    const auto iterator = predicate.fields.find(FieldId::IPv4FragmentOffset);
    if (iterator == predicate.fields.end()) {
        return false;
    }
    const FieldDomain& domain = iterator->second;
    for (const BitTest& bit : domain.bits) {
        const bool non_first_offset_test =
            bit.xor_value == 0 && (bit.mask & 0x1fffU) != 0 && bit.value == 0 &&
            (bit.op == ComparisonOp::NotEqual || bit.op == ComparisonOp::Greater);
        if (non_first_offset_test) {
            return true;
        }
    }
    if (domain.has_ranges) {
        const std::vector<Interval> nonzero = {
            Interval{1, fieldMaximum(FieldId::IPv4FragmentOffset)}};
        if (intervalSetCovers(domain.ranges, nonzero)) {
            return true;
        }
    }
    return false;
}

bool hasL4Selector(const RulePredicate& predicate) {
    static const FieldId l4_fields[] = {
        FieldId::TCPSourcePort, FieldId::TCPDestinationPort,
        FieldId::UDPSourcePort, FieldId::UDPDestinationPort,
        FieldId::TCPFlags};
    for (FieldId field : l4_fields) {
        const auto iterator = predicate.fields.find(field);
        if (iterator != predicate.fields.end() &&
            (iterator->second.has_ranges || !iterator->second.bits.empty())) {
            return true;
        }
    }
    return false;
}

bool domainContainsCtState(const FieldDomain& domain, CtState state) {
    return std::find(domain.ct_states.begin(), domain.ct_states.end(), state) !=
           domain.ct_states.end();
}

class AuditEngine {
public:
    AuditEngine(const PolicyModel& model, AuditOptions options)
        : model_(model), options_(options) {}

    AuditReport run() {
        buildChainIndex();
        validateTopology();
        buildPredicates();
        if (options_.detect_shadowing) {
            detectShadowing();
        }
        if (options_.detect_fragment_bypass) {
            detectFragmentBypass();
        }
        if (options_.detect_ct_invalid) {
            detectCtInvalidMissing();
        }
        if (options_.detect_default_policy_fallback) {
            detectDefaultAcceptWithoutFallback();
        }
        report_.structural_valid = structural_valid_;
        return std::move(report_);
    }

private:
    const PolicyModel& model_;
    AuditOptions options_;
    AuditReport report_;
    bool structural_valid_ = true;

    std::map<ChainKey, const Chain*> chain_index_;
    std::map<ChainKey, std::vector<const Chain*>> chain_groups_;
    std::map<ChainKey, std::vector<GraphEdge>> graph_;
    std::vector<AnalyzedRule> analyzed_;
    std::map<RuleKey, std::size_t> rule_index_;
    std::set<std::string> reported_shadow_pairs_;

    void addIssue(IssueSeverity severity, IssueCode code, std::string message,
                  std::optional<RuleRef> primary = std::nullopt,
                  std::optional<RuleRef> related = std::nullopt,
                  std::vector<std::string> path = {},
                  std::string detail = {}) {
        Issue issue;
        issue.severity = severity;
        issue.code = code;
        issue.message = std::move(message);
        issue.primary = std::move(primary);
        issue.related = std::move(related);
        issue.execution_path = std::move(path);
        issue.detail = std::move(detail);
        report_.issues.push_back(std::move(issue));

        if (severity == IssueSeverity::Error &&
            (code == IssueCode::UnknownHook || code == IssueCode::DuplicateChain ||
             code == IssueCode::MissingJumpTarget || code == IssueCode::InvalidJumpTarget ||
             code == IssueCode::JumpCycle || code == IssueCode::ChainDepthExceeded ||
             code == IssueCode::InvalidModel)) {
            structural_valid_ = false;
        }
    }

    RuleRef makeRuleRef(const Chain& chain, std::size_t index) const {
        RuleRef ref;
        ref.table = chain.table;
        ref.chain = chain.name;
        ref.rule_index = index;
        if (index < chain.rules.size()) {
            ref.rule_id = chain.rules[index].id;
        }
        return ref;
    }

    void buildChainIndex() {
        for (const Table& table : model_.tables) {
            for (const Chain& chain : table.chains) {
                ChainKey key = chainKeyOf(chain);
                chain_index_[key] = &chain;
                chain_groups_[key].push_back(&chain);
            }
        }
    }

    const Chain* resolveTarget(const Chain& source,
                               const VerdictExpression& verdict,
                               ChainKey& target_key) const {
        std::string table = verdict.target_table;
        std::string name = verdict.target_chain;
        if (table.empty()) {
            const std::size_t slash = name.find('/');
            if (slash != std::string::npos) {
                table = name.substr(0, slash);
                name = name.substr(slash + 1);
            } else {
                table = source.table;
            }
        }
        target_key = ChainKey{table, name};
        const auto iterator = chain_index_.find(target_key);
        return iterator == chain_index_.end() ? nullptr : iterator->second;
    }

    void validateTopology() {
        for (const auto& entry : chain_groups_) {
            if (entry.second.size() > 1) {
                const Chain& first = *entry.second.front();
                std::ostringstream message;
                message << "Duplicate chain " << qualifiedChainName(first)
                        << " appears " << entry.second.size() << " times in the model";
                addIssue(IssueSeverity::Error, IssueCode::DuplicateChain, message.str(),
                         makeRuleRef(first, 0));
            }
        }

        for (const Chain* chain_ptr : allChains(model_)) {
            const Chain& chain = *chain_ptr;
            if (chain.kind == ChainKind::Base && chain.hook == HookType::Other) {
                addIssue(IssueSeverity::Error, IssueCode::UnknownHook,
                         "Base chain " + qualifiedChainName(chain) +
                             " has no supported hook type",
                         makeRuleRef(chain, 0));
            }

            for (std::size_t rule_index = 0; rule_index < chain.rules.size(); ++rule_index) {
                const Rule& rule = chain.rules[rule_index];
                for (const Expression& expression : rule.expressions) {
                    const auto* verdict = std::get_if<VerdictExpression>(&expression);
                    if (verdict == nullptr ||
                        (verdict->kind != VerdictKind::Jump &&
                         verdict->kind != VerdictKind::Goto)) {
                        continue;
                    }

                    ChainKey target_key;
                    const Chain* target = resolveTarget(chain, *verdict, target_key);
                    RuleRef source_ref = makeRuleRef(chain, rule_index);
                    if (target == nullptr) {
                        addIssue(IssueSeverity::Error, IssueCode::MissingJumpTarget,
                                 std::string(verdictName(verdict->kind)) + " target chain " +
                                     chainKeyDisplay(target_key) + " does not exist",
                                 source_ref);
                        continue;
                    }
                    if (target->table != chain.table) {
                        addIssue(IssueSeverity::Error, IssueCode::InvalidJumpTarget,
                                 std::string(verdictName(verdict->kind)) +
                                     " crosses table boundary from " +
                                     qualifiedChainName(chain) + " to " +
                                     qualifiedChainName(*target),
                                 source_ref);
                    }
                    if (target->kind == ChainKind::Base) {
                        addIssue(IssueSeverity::Error, IssueCode::InvalidJumpTarget,
                                 std::string(verdictName(verdict->kind)) +
                                     " targets base chain " +
                                     qualifiedChainName(*target) +
                                     "; only regular chains may be called",
                                 source_ref);
                    }
                    graph_[chainKeyOf(chain)].push_back(
                        GraphEdge{rule_index, target_key, verdict->kind});
                }
            }
        }

        detectCycles();
        detectDepth();
    }

    void detectCycles() {
        std::map<ChainKey, int> color;
        std::vector<ChainKey> stack;
        std::set<std::string> reported_fingerprints;

        std::function<void(const ChainKey&)> visit = [&](const ChainKey& key) {
            color[key] = 1;
            stack.push_back(key);

            const auto edges_iterator = graph_.find(key);
            if (edges_iterator != graph_.end()) {
                for (const GraphEdge& edge : edges_iterator->second) {
                    const int target_color = color[edge.target];
                    if (target_color == 0) {
                        visit(edge.target);
                    } else if (target_color == 1) {
                        const auto cycle_start =
                            std::find(stack.begin(), stack.end(), edge.target);
                        std::vector<std::string> path;
                        for (auto it = cycle_start; it != stack.end(); ++it) {
                            path.push_back(chainKeyDisplay(*it));
                        }
                        path.push_back(chainKeyDisplay(edge.target));

                        std::ostringstream fingerprint;
                        for (std::size_t i = 0; i < path.size(); ++i) {
                            if (i != 0) {
                                fingerprint << " -> ";
                            }
                            fingerprint << path[i];
                        }
                        if (reported_fingerprints.insert(fingerprint.str()).second) {
                            const Chain* source = chain_index_.at(key);
                            std::ostringstream message;
                            message << "Subchain " << verdictName(edge.kind)
                                    << " reference forms a cycle: " << fingerprint.str();
                            addIssue(IssueSeverity::Error, IssueCode::JumpCycle, message.str(),
                                     makeRuleRef(*source, edge.rule_index), std::nullopt, path);
                        }
                    }
                }
            }

            color[key] = 2;
            stack.pop_back();
        };

        for (const auto& entry : chain_index_) {
            if (color[entry.first] == 0) {
                visit(entry.first);
            }
        }
    }

    void detectDepth() {
        for (const auto& entry : chain_index_) {
            if (entry.second->kind != ChainKind::Base) {
                continue;
            }
            std::vector<ChainKey> stack;
            checkDepth(*entry.second, stack);
        }
    }

    void checkDepth(const Chain& chain, std::vector<ChainKey>& stack) {
        const ChainKey key = chainKeyOf(chain);
        if (std::find(stack.begin(), stack.end(), key) != stack.end()) {
            return;
        }
        stack.push_back(key);

        if (static_cast<int>(stack.size()) > options_.max_chain_depth) {
            std::vector<std::string> path = pathToStrings(stack);
            std::ostringstream message;
            message << "Chain nesting depth " << stack.size()
                    << " exceeds kernel audit limit " << options_.max_chain_depth;
            addIssue(IssueSeverity::Error, IssueCode::ChainDepthExceeded, message.str(),
                     makeRuleRef(chain, 0), std::nullopt, std::move(path));
            stack.pop_back();
            return;
        }

        const auto iterator = graph_.find(key);
        if (iterator != graph_.end()) {
            for (const GraphEdge& edge : iterator->second) {
                const auto target_iterator = chain_index_.find(edge.target);
                if (target_iterator != chain_index_.end()) {
                    checkDepth(*target_iterator->second, stack);
                }
            }
        }
        stack.pop_back();
    }

    void buildPredicates() {
        for (const Table& table : model_.tables) {
            for (const Chain& chain : table.chains) {
                for (std::size_t index = 0; index < chain.rules.size(); ++index) {
                    AnalyzedRule analyzed;
                    analyzed.ref = makeRuleRef(chain, index);
                    analyzed.predicate = lowerRule(chain, index, chain.rules[index]);
                    rule_index_[RuleKey{chain.table, chain.name, index}] = analyzed_.size();
                    analyzed_.push_back(std::move(analyzed));
                }
            }
        }
    }

    const RulePredicate& predicateAt(const Chain& chain, std::size_t index) const {
        const auto iterator = rule_index_.find(RuleKey{chain.table, chain.name, index});
        return analyzed_.at(iterator->second).predicate;
    }

    void appendOccurrences(const Chain& chain, std::vector<Occurrence>& occurrences,
                           std::vector<ChainKey>& stack, int depth) const {
        const ChainKey key = chainKeyOf(chain);
        stack.push_back(key);

        for (std::size_t index = 0; index < chain.rules.size(); ++index) {
            const std::size_t analyzed_index =
                rule_index_.at(RuleKey{chain.table, chain.name, index});
            occurrences.push_back(Occurrence{analyzed_index, occurrences.size(), stack, depth});

            const RulePredicate& predicate = analyzed_[analyzed_index].predicate;
            if (predicate.verdict == VerdictKind::Jump ||
                predicate.verdict == VerdictKind::Goto) {
                ChainKey target_key;
                const VerdictExpression verdict{predicate.verdict, predicate.target_chain,
                                                predicate.target_table};
                const Chain* target = resolveTarget(chain, verdict, target_key);
                if (target != nullptr &&
                    std::find(stack.begin(), stack.end(), chainKeyOf(*target)) == stack.end()) {
                    appendOccurrences(*target, occurrences, stack, depth + 1);
                }
            }
        }
        stack.pop_back();
    }

    std::vector<HookExecution> buildHookExecutions() const {
        std::map<HookType, std::vector<const Chain*>> bases_by_hook;
        for (const Chain* chain : allChains(model_)) {
            if (chain->kind == ChainKind::Base && chain->hook != HookType::Other) {
                bases_by_hook[chain->hook].push_back(chain);
            }
        }

        std::vector<HookExecution> executions;
        for (auto& entry : bases_by_hook) {
            std::stable_sort(entry.second.begin(), entry.second.end(),
                             [](const Chain* left, const Chain* right) {
                                 return left->priority < right->priority;
                             });
            HookExecution execution;
            execution.hook = entry.first;
            std::vector<ChainKey> stack;
            for (const Chain* root : entry.second) {
                appendOccurrences(*root, execution.occurrences, stack, 1);
            }
            executions.push_back(std::move(execution));
        }
        return executions;
    }

    void detectShadowing() {
        const std::vector<HookExecution> executions = buildHookExecutions();
        for (const HookExecution& execution : executions) {
            const std::vector<Occurrence>& occurrences = execution.occurrences;
            for (std::size_t early_position = 0; early_position < occurrences.size();
                 ++early_position) {
                const RulePredicate& early =
                    analyzed_[occurrences[early_position].analyzed_index].predicate;
                if (early.verdict != VerdictKind::Accept) {
                    continue;
                }
                for (std::size_t late_position = early_position + 1;
                     late_position < occurrences.size(); ++late_position) {
                    const RulePredicate& late =
                        analyzed_[occurrences[late_position].analyzed_index].predicate;
                    if (late.verdict != VerdictKind::Drop) {
                        continue;
                    }
                    if (!predicateCovers(early, late)) {
                        continue;
                    }

                    const RuleRef early_ref = ruleRefFromPredicate(early);
                    const RuleRef late_ref = ruleRefFromPredicate(late);
                    const std::string pair_key =
                        early_ref.table + '\0' + early_ref.chain + '\0' +
                        std::to_string(early_ref.rule_index) + '\0' + late_ref.table + '\0' +
                        late_ref.chain + '\0' + std::to_string(late_ref.rule_index);
                    if (!reported_shadow_pairs_.insert(pair_key).second) {
                        continue;
                    }

                    std::ostringstream message;
                    message << "Broad accept rule " << early_ref.display()
                            << " semantically covers later drop rule " << late_ref.display()
                            << "; the sensitive drop is unreachable for its complete selector "
                               "domain";
                    addIssue(IssueSeverity::Error, IssueCode::RuleShadowed, message.str(),
                             early_ref, late_ref,
                             pathToStrings(occurrences[early_position].path),
                             "Interval/prefix intersection proves the earlier predicate is a "
                             "superset of the later predicate.");
                }
            }
        }
    }

    void detectFragmentBypass() {
        if (model_.capabilities.fragment_reassembly_enabled) {
            return;
        }
        for (const Chain* chain_ptr : allChains(model_)) {
            const Chain& chain = *chain_ptr;
            bool fragment_guard_seen = false;
            for (std::size_t index = 0; index < chain.rules.size(); ++index) {
                const RulePredicate& predicate = predicateAt(chain, index);
                if (isFragmentGuard(predicate)) {
                    fragment_guard_seen = true;
                }
                if (hasL4Selector(predicate) && !fragment_guard_seen) {
                    std::ostringstream message;
                    message << "Chain " << qualifiedChainName(chain)
                            << " filters L4 ports or TCP flags before an IPv4 non-first/"
                               "tiny-fragment guard (ip frag-off), and fragment reassembly "
                               "is not enabled; fragmented packets can bypass the selector";
                    addIssue(IssueSeverity::Warning, IssueCode::FragmentBypassRisk,
                             message.str(), makeRuleRef(chain, index), std::nullopt, {},
                             "Add an early 'ip frag-off & 0x1fff != 0 drop' rule or enable "
                             "connection-track fragment reassembly before L4 filtering.");
                    break;
                }
            }
        }
    }

    bool reachableHasInvalidCtDrop(const Chain& chain,
                                    std::set<ChainKey>& visited) const {
        const ChainKey key = chainKeyOf(chain);
        if (!visited.insert(key).second) {
            return false;
        }
        for (std::size_t index = 0; index < chain.rules.size(); ++index) {
            const RulePredicate& predicate = predicateAt(chain, index);
            const auto iterator = predicate.fields.find(FieldId::ConnectionState);
            if (iterator != predicate.fields.end() &&
                predicate.verdict == VerdictKind::Drop &&
                domainContainsCtState(iterator->second, CtState::Invalid)) {
                return true;
            }
            if (predicate.verdict == VerdictKind::Jump ||
                predicate.verdict == VerdictKind::Goto) {
                ChainKey target_key;
                const VerdictExpression verdict{predicate.verdict, predicate.target_chain,
                                                predicate.target_table};
                const Chain* target = resolveTarget(chain, verdict, target_key);
                if (target != nullptr && reachableHasInvalidCtDrop(*target, visited)) {
                    return true;
                }
            }
        }
        return false;
    }

    void detectCtInvalidMissing() {
        for (const Chain* chain_ptr : allChains(model_)) {
            const Chain& chain = *chain_ptr;
            bool has_ct_rule = false;
            std::optional<RuleRef> first_ct_ref;
            for (std::size_t index = 0; index < chain.rules.size(); ++index) {
                const RulePredicate& predicate = predicateAt(chain, index);
                if (predicate.fields.find(FieldId::ConnectionState) != predicate.fields.end()) {
                    has_ct_rule = true;
                    if (!first_ct_ref.has_value()) {
                        first_ct_ref = makeRuleRef(chain, index);
                    }
                }
            }
            if (!has_ct_rule) {
                continue;
            }
            std::set<ChainKey> visited;
            if (reachableHasInvalidCtDrop(chain, visited)) {
                continue;
            }
            std::ostringstream message;
            message << "Chain " << qualifiedChainName(chain)
                    << " uses ct state rules but never drops CT state INVALID; malformed "
                       "TCP combinations such as SYN+FIN may bypass the state firewall";
            addIssue(IssueSeverity::Warning, IssueCode::CtInvalidDropMissing, message.str(),
                     first_ct_ref, std::nullopt, {},
                     "Add an early 'ct state invalid drop' rule before state accept rules.");
        }
    }

    bool tailCatchAllDrop(const Chain& chain, int depth,
                          std::set<ChainKey>& visited) const {
        if (depth > options_.max_chain_depth || chain.rules.empty()) {
            return false;
        }
        const ChainKey key = chainKeyOf(chain);
        if (!visited.insert(key).second) {
            return false;
        }

        const std::size_t last_index = chain.rules.size() - 1;
        const RulePredicate& last = predicateAt(chain, last_index);
        if (last.verdict == VerdictKind::Drop && last.fields.empty()) {
            return true;
        }
        if ((last.verdict == VerdictKind::Jump || last.verdict == VerdictKind::Goto) &&
            last.fields.empty()) {
            ChainKey target_key;
            const VerdictExpression verdict{last.verdict, last.target_chain,
                                            last.target_table};
            const Chain* target = resolveTarget(chain, verdict, target_key);
            if (target != nullptr) {
                return tailCatchAllDrop(*target, depth + 1, visited);
            }
        }
        return false;
    }

    void detectDefaultAcceptWithoutFallback() {
        for (const Chain* chain_ptr : allChains(model_)) {
            const Chain& chain = *chain_ptr;
            if (chain.kind != ChainKind::Base ||
                chain.policy == ChainPolicy::Drop) {
                continue;
            }
            std::set<ChainKey> visited;
            if (tailCatchAllDrop(chain, 1, visited)) {
                continue;
            }
            std::ostringstream message;
            message << "Base chain " << qualifiedChainName(chain)
                    << " has default policy " << policyName(chain.policy)
                    << " but no unconditional tail drop/fallback verdict";
            const std::size_t tail_rule_index =
                chain.rules.empty() ? 0U : chain.rules.size() - 1U;
            addIssue(IssueSeverity::Warning,
                     IssueCode::DefaultAcceptWithoutFallback, message.str(),
                     makeRuleRef(chain, tail_rule_index), std::nullopt, {},
                     "Append a final unconditional 'drop' rule or jump/goto to a chain "
                     "whose last rule is an unconditional drop.");
        }
    }
};

} // namespace

AuditReport auditPolicy(const PolicyModel& model, const AuditOptions& options) {
    AuditEngine engine(model, options);
    return engine.run();
}

} // namespace nft_audit
