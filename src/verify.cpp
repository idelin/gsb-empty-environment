#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nftguard {
namespace {

struct RegisterFile {
    std::array<std::uint8_t, NFT_REG32_COUNT> initialized{};  // one 4-bit byte mask per slot
};

struct RegisterRange {
    std::size_t offset = 0;
    std::uint32_t capacity = 0;
};

bool register_range(std::uint32_t reg, std::uint32_t length,
                    RegisterRange& range) noexcept {
    if (length == 0U) {
        return false;
    }

    if (reg >= NFT_REG_1 && reg <= NFT_REG_4) {
        range.offset =
            static_cast<std::size_t>(reg - NFT_REG_1) * NFT_REG_SIZE;
        range.capacity = static_cast<std::uint32_t>(NFT_REG_SIZE);
    } else if (reg >= NFT_REG32_00 && reg <= NFT_REG32_15) {
        range.offset =
            static_cast<std::size_t>(reg - NFT_REG32_00) * NFT_REG32_SIZE;
        range.capacity = static_cast<std::uint32_t>(NFT_REG32_SIZE);
    } else {
        return false;
    }

    if (length > range.capacity) {
        return false;
    }

    const std::size_t end = range.offset + static_cast<std::size_t>(length);
    return end <= NFT_REG_FILE_SIZE;
}

void set_context(detail::Context& context, std::string table, std::string chain,
                 std::optional<std::size_t> rule_index,
                 std::optional<std::size_t> expression_index,
                 std::size_t offset) {
    context.table = std::move(table);
    context.chain = std::move(chain);
    context.rule = rule_index;
    context.expression = expression_index;
    context.offset = offset;
}

bool check_store(std::uint32_t reg, std::uint32_t length, RegisterFile& registers,
                 detail::Context& context, std::string_view operation) {
    if (reg == NFT_REG_VERDICT) {
        detail::report(context, DiagnosticCode::VERDICT_REG_STORE,
                       std::string(operation) +
                           " attempts to store ordinary data in NFT_REG_VERDICT");
        return false;
    }

    RegisterRange range;
    if (!register_range(reg, length, range)) {
        detail::report(context, DiagnosticCode::REG_OUT_OF_BOUNDS,
                       std::string(operation) + " to register " +
                           std::to_string(reg) + " with length " +
                           std::to_string(length) + " is out of bounds");
        return false;
    }

    for (std::size_t byte = range.offset;
         byte < range.offset + static_cast<std::size_t>(length); ++byte) {
        const std::size_t slot = byte / NFT_REG32_SIZE;
        const unsigned int bit =
            static_cast<unsigned int>(byte % NFT_REG32_SIZE);
        registers.initialized[slot] = static_cast<std::uint8_t>(
            registers.initialized[slot] | (1U << bit));
    }
    return true;
}

bool check_load(std::uint32_t reg, std::uint32_t length,
                const RegisterFile& registers, detail::Context& context,
                bool check_initialization, std::string_view operation) {
    if (reg == NFT_REG_VERDICT) {
        detail::report(context, DiagnosticCode::VERDICT_REG_LOAD,
                       std::string(operation) +
                           " must not read NFT_REG_VERDICT as ordinary data");
        return false;
    }

    RegisterRange range;
    if (!register_range(reg, length, range)) {
        detail::report(context, DiagnosticCode::REG_OUT_OF_BOUNDS,
                       std::string(operation) + " from register " +
                           std::to_string(reg) + " with length " +
                           std::to_string(length) + " is out of bounds");
        return false;
    }

    if (!check_initialization) {
        return true;
    }

    for (std::size_t byte = range.offset;
         byte < range.offset + static_cast<std::size_t>(length); ++byte) {
        const std::size_t slot = byte / NFT_REG32_SIZE;
        const unsigned int bit =
            static_cast<unsigned int>(byte % NFT_REG32_SIZE);
        if ((registers.initialized[slot] & (1U << bit)) == 0U) {
            detail::report(context, DiagnosticCode::UNINITIALIZED_REGISTER,
                           std::string(operation) + " reads uninitialized byte " +
                               std::to_string(byte) + " through register " +
                               std::to_string(reg));
            return false;
        }
    }
    return true;
}

std::uint32_t data_length(const Expression& expression) noexcept {
    return static_cast<std::uint32_t>(expression.data.size());
}

bool immediate_terminal(const Expression& expression, bool& short_circuit) {
    short_circuit = false;
    if (expression.type != ExpressionType::Immediate ||
        !expression.verdict.has_value()) {
        return false;
    }

    switch (expression.verdict->code) {
        case VerdictCode::Accept:
        case VerdictCode::Drop:
            short_circuit = true;
            return true;
        case VerdictCode::Goto:
            short_circuit = true;
            return true;
        case VerdictCode::Return:
            return true;
        case VerdictCode::Jump:
        case VerdictCode::Continue:
            return false;
    }
    return false;
}

bool is_drop_action(const Expression& expression) noexcept {
    return (expression.type == ExpressionType::Immediate ||
            expression.type == ExpressionType::Lookup) &&
           expression.verdict.has_value() &&
           expression.verdict->code == VerdictCode::Drop;
}

bool validate_expression(const Expression& expression, RegisterFile& registers,
                         bool track_initialization, const Policy& policy,
                         detail::Context& context) {
    switch (expression.type) {
        case ExpressionType::Payload: {
            if (expression.base > 5U) {
                detail::report(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                               "payload base is outside the supported header set");
                return false;
            }
            const std::uint64_t end =
                static_cast<std::uint64_t>(expression.offset) +
                static_cast<std::uint64_t>(expression.len);
            if (end > static_cast<std::uint64_t>(
                          policy.max_header_read_size)) {
                detail::report(
                    context, DiagnosticCode::PAYLOAD_OUT_OF_BOUNDS,
                    "payload range [" + std::to_string(expression.offset) +
                        ", " + std::to_string(end) +
                        ") exceeds the policy header boundary " +
                        std::to_string(policy.max_header_read_size));
                return false;
            }
            return check_store(expression.dreg, expression.len, registers,
                               context, "payload");
        }
        case ExpressionType::Meta:
            return check_store(expression.dreg, 4U, registers, context, "meta");
        case ExpressionType::Immediate: {
            if (expression.verdict.has_value()) {
                if (expression.dreg == NFT_REG_VERDICT) {
                    return true;
                }
                detail::report(context, DiagnosticCode::REG_TYPE_MISMATCH,
                               "verdict may only be written to "
                               "NFT_REG_VERDICT");
                return false;
            }
            return check_store(expression.dreg, data_length(expression),
                               registers, context, "immediate");
        }
        case ExpressionType::Cmp: {
            if (expression.op > 5U) {
                detail::report(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                               "cmp operation is outside the supported range");
                return false;
            }
            if (expression.data.empty()) {
                detail::report(context, DiagnosticCode::INVALID_ATTRIBUTE_LENGTH,
                               "cmp data must not be empty");
                return false;
            }
            return check_load(expression.sreg, data_length(expression),
                              registers, context, track_initialization, "cmp");
        }
        case ExpressionType::Bitwise: {
            const std::uint32_t word_size =
                expression.size == 0U ? 1U : expression.size;
            if (expression.len == 0U ||
                expression.len % word_size != 0U) {
                detail::report(context, DiagnosticCode::LENGTH_ALIGNMENT,
                               "bitwise length is not aligned to its word size");
                return false;
            }
            if (expression.mask.size() != expression.len ||
                expression.xor_data.size() != expression.len) {
                detail::report(context, DiagnosticCode::INVALID_ATTRIBUTE_LENGTH,
                               "bitwise mask/xor lengths must equal NFTA_BITWISE_LEN");
                return false;
            }
            if (!check_load(expression.sreg, expression.len, registers,
                            context, track_initialization, "bitwise")) {
                return false;
            }
            return check_store(expression.dreg, expression.len, registers,
                               context, "bitwise");
        }
        case ExpressionType::Lookup: {
            const std::uint32_t read_length =
                expression.len == 0U ? 4U : expression.len;
            if (!check_load(expression.sreg, read_length, registers,
                            context, track_initialization, "lookup")) {
                return false;
            }
            if (expression.verdict.has_value()) {
                if (expression.dreg != NFT_REG_VERDICT) {
                    detail::report(context, DiagnosticCode::REG_TYPE_MISMATCH,
                                   "lookup verdict requires NFT_REG_VERDICT "
                                   "as its destination");
                    return false;
                }
                return true;
            }
            if (expression.dreg == NFT_REG_VERDICT) {
                return true;
            }
            return check_store(expression.dreg, read_length, registers,
                               context, "lookup");
        }
        case ExpressionType::Byteorder: {
            if (expression.size != 2U && expression.size != 4U &&
                expression.size != 8U) {
                detail::report(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                               "byteorder word size must be 2, 4, or 8 bytes");
                return false;
            }
            if (expression.len == 0U ||
                expression.len % expression.size != 0U) {
                detail::report(context, DiagnosticCode::LENGTH_ALIGNMENT,
                               "byteorder length is not a multiple of its word size");
                return false;
            }
            if (expression.op > 1U) {
                detail::report(context, DiagnosticCode::INVALID_ATTRIBUTE_VALUE,
                               "byteorder operation is outside the supported range");
                return false;
            }
            if (!check_load(expression.sreg, expression.len, registers,
                            context, track_initialization, "byteorder")) {
                return false;
            }
            return check_store(expression.dreg, expression.len, registers,
                               context, "byteorder");
        }
        case ExpressionType::Counter:
            return true;
    }
    return false;
}

std::optional<std::size_t> find_chain(const Ruleset& ruleset,
                                      std::string_view table,
                                      std::string_view chain) noexcept {
    for (std::size_t index = 0; index < ruleset.chains.size(); ++index) {
        if (ruleset.chains[index].table == table &&
            ruleset.chains[index].name == chain) {
            return index;
        }
    }
    return std::nullopt;
}

struct Edge {
    std::size_t target = 0;
    bool is_jump = false;
    std::size_t rule_index = 0;
    std::size_t expression_index = 0;
    std::size_t offset = 0;
};

void build_edges(const Ruleset& ruleset, std::vector<std::vector<Edge>>& adjacency,
                 std::vector<Diagnostic>& diagnostics) {
    adjacency.assign(ruleset.chains.size(), {});

    for (std::size_t rule_index = 0; rule_index < ruleset.rules.size();
         ++rule_index) {
        const Rule& rule = ruleset.rules[rule_index];
        const std::optional<std::size_t> source =
            find_chain(ruleset, rule.table, rule.chain);
        if (!source.has_value()) {
            continue;
        }

        for (std::size_t expression_index = 0;
             expression_index < rule.expressions.size(); ++expression_index) {
            const Expression& expression = rule.expressions[expression_index];
            if ((expression.type != ExpressionType::Immediate &&
                 expression.type != ExpressionType::Lookup) ||
                !expression.verdict.has_value()) {
                continue;
            }
            const VerdictCode code = expression.verdict->code;
            if (code != VerdictCode::Jump && code != VerdictCode::Goto) {
                continue;
            }

            detail::Context context;
            context.diagnostics = &diagnostics;
            set_context(context, rule.table, rule.chain, rule_index,
                        expression_index, expression.source_offset);

            const std::optional<std::size_t> target =
                find_chain(ruleset, rule.table, expression.verdict->chain);
            if (!target.has_value()) {
                detail::report(context, DiagnosticCode::UNKNOWN_CHAIN,
                               "jump/goto target chain '" +
                                   expression.verdict->chain +
                                   "' does not exist in table '" + rule.table +
                                   "'");
                continue;
            }
            if (ruleset.chains[*target].is_base_chain) {
                detail::report(context, DiagnosticCode::JUMP_TO_BASE_CHAIN,
                               "jump/goto target chain '" +
                                   expression.verdict->chain +
                                   "' is a base hook chain");
                continue;
            }

            Edge edge;
            edge.target = *target;
            edge.is_jump = code == VerdictCode::Jump;
            edge.rule_index = rule_index;
            edge.expression_index = expression_index;
            edge.offset = expression.source_offset;
            adjacency[*source].push_back(edge);
        }
    }
}

bool detect_cycles(const Ruleset& ruleset,
                   const std::vector<std::vector<Edge>>& adjacency,
                   std::vector<Diagnostic>& diagnostics) {
    enum class Color : std::uint8_t { White, Gray, Black };
    std::vector<Color> colors(ruleset.chains.size(), Color::White);
    struct Frame {
        std::size_t node = 0;
        std::size_t next = 0;
    };

    bool found = false;
    for (std::size_t root = 0; root < adjacency.size(); ++root) {
        if (colors[root] != Color::White) {
            continue;
        }

        std::vector<Frame> stack;
        stack.push_back(Frame{root, 0});
        colors[root] = Color::Gray;
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (frame.next >= adjacency[frame.node].size()) {
                colors[frame.node] = Color::Black;
                stack.pop_back();
                continue;
            }

            const Edge edge = adjacency[frame.node][frame.next];
            ++frame.next;
            if (colors[edge.target] == Color::Gray) {
                const Chain& source_chain = ruleset.chains[frame.node];
                const Chain& target_chain = ruleset.chains[edge.target];
                detail::Context context;
                context.diagnostics = &diagnostics;
                set_context(context, source_chain.table, source_chain.name,
                            edge.rule_index, edge.expression_index, edge.offset);
                detail::report(
                    context, DiagnosticCode::JUMP_CYCLE,
                    "control-flow cycle detected: " + source_chain.name +
                        " -> " + target_chain.name);
                found = true;
            } else if (colors[edge.target] == Color::White) {
                colors[edge.target] = Color::Gray;
                stack.push_back(Frame{edge.target, 0});
            }
        }
    }
    return found;
}

void check_jump_depth(const Ruleset& ruleset,
                      const std::vector<std::vector<Edge>>& adjacency,
                      const Policy& policy,
                      std::vector<Diagnostic>& diagnostics) {
    if (adjacency.empty()) {
        return;
    }

    std::vector<std::size_t> indegree(adjacency.size(), 0);
    for (const std::vector<Edge>& edges : adjacency) {
        for (const Edge& edge : edges) {
            ++indegree[edge.target];
        }
    }

    std::deque<std::size_t> ready;
    for (std::size_t index = 0; index < indegree.size(); ++index) {
        if (indegree[index] == 0U) {
            ready.push_back(index);
        }
    }

    std::vector<std::size_t> order;
    order.reserve(adjacency.size());
    while (!ready.empty()) {
        const std::size_t node = ready.front();
        ready.pop_front();
        order.push_back(node);
        for (const Edge& edge : adjacency[node]) {
            --indegree[edge.target];
            if (indegree[edge.target] == 0U) {
                ready.push_back(edge.target);
            }
        }
    }

    std::vector<std::size_t> depth(adjacency.size(), 0);
    std::size_t worst = 0;
    for (auto iterator = order.rbegin(); iterator != order.rend(); ++iterator) {
        const std::size_t node = *iterator;
        for (const Edge& edge : adjacency[node]) {
            const std::size_t candidate =
                depth[edge.target] + (edge.is_jump ? 1U : 0U);
            depth[node] = std::max(depth[node], candidate);
        }
        if (depth[node] > depth[worst]) {
            worst = node;
        }
    }

    if (depth[worst] > policy.max_jump_depth) {
        const Chain& chain = ruleset.chains[worst];
        detail::Context context;
        context.diagnostics = &diagnostics;
        set_context(context, chain.table, chain.name, std::nullopt,
                    std::nullopt, chain.source_offset);
        detail::report(
            context, DiagnosticCode::JUMP_STACK_OVERFLOW,
            "maximum NFT_JUMP nesting depth " + std::to_string(depth[worst]) +
                " exceeds the kernel limit of " +
                std::to_string(policy.max_jump_depth));
    }
}

}  // namespace

ValidationReport validate(const Ruleset& ruleset, const Policy& policy) {
    ValidationReport report;
    report.ruleset = ruleset;
    std::vector<Diagnostic>& diagnostics = report.diagnostics;

    std::vector<bool> chain_flow_dead(ruleset.chains.size(), false);
    std::vector<bool> chain_short_circuit(ruleset.chains.size(), false);

    for (std::size_t rule_index = 0; rule_index < ruleset.rules.size();
         ++rule_index) {
        const Rule& rule = ruleset.rules[rule_index];
        const std::optional<std::size_t> chain_index =
            find_chain(ruleset, rule.table, rule.chain);

        detail::Context context;
        context.diagnostics = &diagnostics;
        set_context(context, rule.table, rule.chain, rule_index, std::nullopt,
                    rule.source_offset);
        if (!chain_index.has_value()) {
            detail::report(context, DiagnosticCode::UNKNOWN_CHAIN,
                           "rule references chain '" + rule.chain +
                               "' that is not defined in table '" + rule.table +
                               "'");
        }

        const bool prior_short_circuit =
            chain_index.has_value() && chain_short_circuit[*chain_index];
        bool flow_active =
            !(chain_index.has_value() && chain_flow_dead[*chain_index]);
        bool short_circuit = prior_short_circuit;

        RegisterFile registers;
        for (std::size_t expression_index = 0;
             expression_index < rule.expressions.size(); ++expression_index) {
            const Expression& expression = rule.expressions[expression_index];
            set_context(context, rule.table, rule.chain, rule_index,
                        expression_index, expression.source_offset);

            if (policy.audit_unreachable_drop && !flow_active &&
                short_circuit && is_drop_action(expression)) {
                detail::report(
                    context, DiagnosticCode::UNREACHABLE_DROP,
                    "unconditional drop is unreachable after an earlier "
                    "accept/drop/goto short circuit");
            }

            (void)validate_expression(expression, registers, flow_active,
                                      policy, context);

            if (!flow_active) {
                continue;
            }

            bool triggers_short_circuit = false;
            if (immediate_terminal(expression, triggers_short_circuit)) {
                flow_active = false;
                if (triggers_short_circuit) {
                    short_circuit = true;
                }
            }
        }

        if (chain_index.has_value()) {
            if (!flow_active) {
                chain_flow_dead[*chain_index] = true;
            }
            if (short_circuit) {
                chain_short_circuit[*chain_index] = true;
            }
        }
    }

    std::vector<std::vector<Edge>> adjacency;
    build_edges(ruleset, adjacency, diagnostics);
    const bool cyclic = detect_cycles(ruleset, adjacency, diagnostics);
    if (!cyclic) {
        check_jump_depth(ruleset, adjacency, policy, diagnostics);
    }

    return report;
}

ValidationReport validate(ByteView input, const Policy& policy) {
    DecodeResult decoded = decode(input);
    ValidationReport report;
    report.ruleset = std::move(decoded.ruleset);
    report.diagnostics = std::move(decoded.diagnostics);
    if (!report.diagnostics.empty()) {
        return report;
    }

    ValidationReport semantic = validate(report.ruleset, policy);
    report.diagnostics = std::move(semantic.diagnostics);
    return report;
}

}  // namespace nftguard
