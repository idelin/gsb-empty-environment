#include "bpf_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace seccomp_verifier::internal {

bool isLegalOpcode(std::uint16_t code) {
    switch (bpfClass(code)) {
    case kBPF_LD: {
        switch (bpfSize(code)) {
        case kBPF_W:
        case kBPF_H:
        case kBPF_B:
            break;
        default:
            return false; // BPF_DW is not a classic-BPF load width
        }
        switch (bpfMode(code)) {
        case kBPF_IMM:
        case kBPF_ABS:
        case kBPF_IND:
        case kBPF_MEM:
        case kBPF_LEN:
        case kBPF_MSH:
            return true;
        default:
            return false; // modes 0xc0 / 0xe0 undefined
        }
    }
    case kBPF_LDX: {
        switch (bpfSize(code)) {
        case kBPF_W:
            switch (bpfMode(code)) {
            case kBPF_IMM:
            case kBPF_MEM:
                return true;
            default:
                return false;
            }
        case kBPF_B:
            return bpfMode(code) == kBPF_MSH;
        default:
            return false;
        }
    }
    case kBPF_ST:
    case kBPF_STX:
        return true; // scratch index range checked by the validator
    case kBPF_ALU:
        switch (bpfOp(code)) {
        case kBPF_ADD:
        case kBPF_SUB:
        case kBPF_MUL:
        case kBPF_DIV:
        case kBPF_OR:
        case kBPF_AND:
        case kBPF_LSH:
        case kBPF_RSH:
        case kBPF_NEG:
        case kBPF_MOD:
        case kBPF_XOR:
            return true;
        default:
            return false;
        }
    case kBPF_JMP:
        switch (bpfOp(code)) {
        case kBPF_JA:
        case kBPF_JEQ:
        case kBPF_JGT:
        case kBPF_JGE:
        case kBPF_JSET:
            return true;
        default:
            return false;
        }
    case kBPF_RET:
        return bpfRval(code) == kBPF_RVAL_K || bpfRval(code) == kBPF_RVAL_A;
    case kBPF_MISC:
        return code == static_cast<std::uint16_t>(kBPF_MISC | kBPF_TAX) ||
               code == static_cast<std::uint16_t>(kBPF_MISC | kBPF_TXA);
    default:
        return false;
    }
}

std::uint32_t logicalShiftLeft(std::uint32_t value, std::uint32_t amount) {
    return amount >= 32u ? 0u : static_cast<std::uint32_t>(value << amount);
}

std::uint32_t logicalShiftRight(std::uint32_t value, std::uint32_t amount) {
    return amount >= 32u ? 0u : static_cast<std::uint32_t>(value >> amount);
}

std::uint32_t aluExecute(std::uint16_t op, std::uint32_t a, std::uint32_t b) {
    switch (op) {
    case kBPF_ADD: return static_cast<std::uint32_t>(a + b);
    case kBPF_SUB: return static_cast<std::uint32_t>(a - b);
    case kBPF_MUL: return static_cast<std::uint32_t>(a * b);
    case kBPF_DIV: return b == 0u ? 0u : static_cast<std::uint32_t>(a / b);
    case kBPF_OR: return static_cast<std::uint32_t>(a | b);
    case kBPF_AND: return static_cast<std::uint32_t>(a & b);
    case kBPF_LSH: return logicalShiftLeft(a, b);
    case kBPF_RSH: return logicalShiftRight(a, b);
    case kBPF_NEG: return static_cast<std::uint32_t>(0u - a);
    case kBPF_MOD: return b == 0u ? 0u : static_cast<std::uint32_t>(a % b);
    case kBPF_XOR: return static_cast<std::uint32_t>(a ^ b);
    default: return a;
    }
}

std::uint32_t ExprArena::absLoadExpr(std::uint32_t byteOffset,
                                    std::uint16_t sizeClass) {
    const std::uint32_t wordIndex = byteOffset / 4u;
    const std::uint32_t subShift = (byteOffset & 3u) * 8u;
    const std::uint32_t wordExpr = this->word(wordIndex);
    if (sizeClass == kBPF_W) {
        return wordExpr;
    }
    if (sizeClass == kBPF_H) {
        std::uint32_t half = wordExpr;
        if (subShift != 0u) {
            half = this->binary(kBPF_RSH, half, this->constant(subShift));
        }
        return this->binary(kBPF_AND, half, this->constant(0x0000FFFFu));
    }
    // BPF_B: single byte, little-endian extraction.
    std::uint32_t byte = wordExpr;
    if (subShift != 0u) {
        byte = this->binary(kBPF_RSH, byte, this->constant(subShift));
    }
    return this->binary(kBPF_AND, byte, this->constant(0x000000FFu));
}

std::uint32_t evalExpr(const ExprArena &arena, std::uint32_t id,
                       const WordModel &model) {
    const ExprNode &node = arena.get(id);
    switch (node.kind) {
    case ExprKind::Const:
        return node.lhs;
    case ExprKind::Word:
        return model[node.lhs];
    case ExprKind::Unary:
        return aluExecute(static_cast<std::uint16_t>(node.op),
                          evalExpr(arena, node.lhs, model), 0u);
    case ExprKind::Binary: {
        const std::uint32_t left = evalExpr(arena, node.lhs, model);
        const std::uint32_t right = evalExpr(arena, node.rhs, model);
        return aluExecute(static_cast<std::uint16_t>(node.op), left, right);
    }
    }
    return 0;
}

bool constraintHolds(const ExprArena &arena, const Constraint &c,
                     const WordModel &model) {
    const std::uint32_t left = evalExpr(arena, c.lhs, model);
    const std::uint32_t right = evalExpr(arena, c.rhs, model);
    switch (c.rel) {
    case RelOp::Eq: return left == right;
    case RelOp::Ne: return left != right;
    case RelOp::Ugt: return left > right;
    case RelOp::Uge: return left >= right;
    case RelOp::Ult: return left < right;
    case RelOp::Ule: return left <= right;
    }
    return false;
}

bool allConstraintsHold(const ExprArena &arena,
                       const std::vector<Constraint> &constraints,
                       const WordModel &model) {
    for (const Constraint &c : constraints) {
        if (!constraintHolds(arena, c, model)) {
            return false;
        }
    }
    return true;
}

namespace {

bool asWord(const ExprArena &arena, std::uint32_t id, std::uint32_t &index) {
    const ExprNode &node = arena.get(id);
    if (node.kind == ExprKind::Word) {
        index = node.lhs;
        return true;
    }
    return false;
}

bool asConst(const ExprArena &arena, std::uint32_t id, std::uint32_t &value) {
    const ExprNode &node = arena.get(id);
    if (node.kind == ExprKind::Const) {
        value = node.lhs;
        return true;
    }
    return false;
}

// Normalize a constraint that compares one bare Word to one constant into
// (word index, relation as "word REL const", constant). Returns false for
// other shapes.
bool normalizeWordConst(const ExprArena &arena, const Constraint &c,
                        std::uint32_t &wordIndex, RelOp &rel,
                        std::uint32_t &constant) {
    std::uint32_t v = 0;
    std::uint32_t k = 0;
    if (asWord(arena, c.lhs, v) && asConst(arena, c.rhs, k)) {
        wordIndex = v;
        rel = c.rel;
        constant = k;
        return true;
    }
    if (asConst(arena, c.lhs, k) && asWord(arena, c.rhs, v)) {
        wordIndex = v;
        constant = k;
        switch (c.rel) {
        case RelOp::Eq: rel = RelOp::Eq; break;
        case RelOp::Ne: rel = RelOp::Ne; break;
        case RelOp::Ugt: rel = RelOp::Ult; break; // k > v  <=>  v < k
        case RelOp::Uge: rel = RelOp::Ule; break;
        case RelOp::Ult: rel = RelOp::Ugt; break;
        case RelOp::Ule: rel = RelOp::Uge; break;
        }
        return true;
    }
    return false;
}

bool relationHolds(RelOp rel, std::uint32_t value, std::uint32_t constant) {
    switch (rel) {
    case RelOp::Eq: return value == constant;
    case RelOp::Ne: return value != constant;
    case RelOp::Ugt: return value > constant;
    case RelOp::Uge: return value >= constant;
    case RelOp::Ult: return value < constant;
    case RelOp::Ule: return value <= constant;
    }
    return false;
}

// Recognize (Word(v) & mask) REL constant, the canonical masked comparison.
bool normalizeMaskedWordConst(const ExprArena &arena, const Constraint &c,
                              std::uint32_t &wordIndex, std::uint32_t &mask,
                              RelOp &rel, std::uint32_t &constant) {
    const ExprNode &lhs = arena.get(c.lhs);
    if (c.rel != RelOp::Eq && c.rel != RelOp::Ne) {
        return false;
    }
    if (lhs.kind != ExprKind::Binary ||
        static_cast<std::uint16_t>(lhs.op) != kBPF_AND) {
        return false;
    }
    std::uint32_t v = 0;
    std::uint32_t m = 0;
    if (asWord(arena, lhs.lhs, v) && asConst(arena, lhs.rhs, m)) {
        std::uint32_t k = 0;
        if (!asConst(arena, c.rhs, k)) {
            return false;
        }
        wordIndex = v;
        mask = m;
        rel = c.rel;
        constant = k;
        return true;
    }
    return false;
}

} // namespace

bool quickFeasible(const ExprArena &arena,
                   const std::vector<Constraint> &constraints) {
    std::array<bool, kSeccompDataWordCount> hasEq{};
    std::array<std::uint32_t, kSeccompDataWordCount> eq{};

    for (const Constraint &c : constraints) {
        std::uint32_t v = 0;
        RelOp rel = RelOp::Eq;
        std::uint32_t k = 0;
        if (normalizeWordConst(arena, c, v, rel, k)) {
            if (rel == RelOp::Eq) {
                if (hasEq[v] && eq[v] != k) {
                    return false;
                }
                hasEq[v] = true;
                eq[v] = k;
            } else if (hasEq[v] && !relationHolds(rel, eq[v], k)) {
                return false;
            } else if (rel == RelOp::Ult && k == 0u) {
                return false; // unsigned value < 0 is impossible
            }
            continue;
        }

        std::uint32_t mv = 0;
        std::uint32_t mask = 0;
        RelOp mrel = RelOp::Eq;
        std::uint32_t mc = 0;
        if (normalizeMaskedWordConst(arena, c, mv, mask, mrel, mc)) {
            if (hasEq[mv]) {
                const std::uint32_t masked = eq[mv] & mask;
                if (mrel == RelOp::Eq && masked != (mc & mask)) {
                    return false;
                }
                if (mrel == RelOp::Ne && masked == (mc & mask)) {
                    return false;
                }
            }
        }
    }

    // Definitive check for constraints whose variables all have known values.
    WordModel model{};
    std::array<bool, kSeccompDataWordCount> used{};
    for (std::size_t i = 0; i < kSeccompDataWordCount; ++i) {
        if (hasEq[i]) {
            model[i] = eq[i];
        }
    }
    for (const Constraint &c : constraints) {
        used.fill(false);
        collectReferencedWords(arena, c.lhs, used);
        collectReferencedWords(arena, c.rhs, used);
        bool allKnown = true;
        for (std::size_t i = 0; i < kSeccompDataWordCount; ++i) {
            if (used[i] && !hasEq[i]) {
                allKnown = false;
                break;
            }
        }
        if (allKnown && !constraintHolds(arena, c, model)) {
            return false;
        }
    }
    return true;
}

void collectReferencedWords(const ExprArena &arena, std::uint32_t id,
                            std::array<bool, kSeccompDataWordCount> &used) {
    const ExprNode &node = arena.get(id);
    switch (node.kind) {
    case ExprKind::Const:
        break;
    case ExprKind::Word:
        if (node.lhs < kSeccompDataWordCount) {
            used[node.lhs] = true;
        }
        break;
    case ExprKind::Unary:
        collectReferencedWords(arena, node.lhs, used);
        break;
    case ExprKind::Binary:
        collectReferencedWords(arena, node.lhs, used);
        collectReferencedWords(arena, node.rhs, used);
        break;
    }
}

namespace {

struct SolverState {
    const ExprArena &arena;
    const std::vector<Constraint> &constraints;
    std::array<std::vector<std::uint32_t>, kSeccompDataWordCount> candidates;
    std::array<std::uint32_t, kSeccompDataWordCount> model{};
    std::array<bool, kSeccompDataWordCount> assigned{};
    std::size_t nodes = 0;
    static constexpr std::size_t kNodeBudget = 200000;

    bool checkAssignedConstraints() const {
        std::array<bool, kSeccompDataWordCount> used{};
        for (const Constraint &c : constraints) {
            used.fill(false);
            collectReferencedWords(arena, c.lhs, used);
            collectReferencedWords(arena, c.rhs, used);
            bool allAssigned = true;
            for (std::size_t i = 0; i < kSeccompDataWordCount; ++i) {
                if (used[i] && !assigned[i]) {
                    allAssigned = false;
                    break;
                }
            }
            if (allAssigned && !constraintHolds(arena, c, model)) {
                return false;
            }
        }
        return true;
    }

    bool search(const std::vector<std::uint32_t> &order, std::size_t pos) {
        if (++nodes > kNodeBudget) {
            return false;
        }
        if (pos == order.size()) {
            return allConstraintsHold(arena, constraints, model);
        }
        const std::uint32_t var = order[pos];
        for (std::uint32_t value : candidates[var]) {
            model[var] = value;
            assigned[var] = true;
            if (checkAssignedConstraints() && search(order, pos + 1)) {
                return true;
            }
        }
        assigned[var] = false;
        return false;
    }
};

void addCandidate(std::vector<std::uint32_t> &list, std::uint32_t value) {
    if (list.size() >= 48) {
        return;
    }
    if (std::find(list.begin(), list.end(), value) == list.end()) {
        list.push_back(value);
    }
}

} // namespace

bool solveModel(const ExprArena &arena,
                const std::vector<Constraint> &constraints,
                const std::vector<std::pair<std::uint32_t, std::uint32_t>> &pins,
                WordModel &modelOut) {
    SolverState state{arena, constraints, {}, {}, {}, 0};

    std::array<bool, kSeccompDataWordCount> used{};
    for (const Constraint &c : constraints) {
        collectReferencedWords(arena, c.lhs, used);
        collectReferencedWords(arena, c.rhs, used);
    }

    for (std::uint32_t v = 0; v < kSeccompDataWordCount; ++v) {
        if (!used[v]) {
            continue;
        }
        addCandidate(state.candidates[v], 0u);
        addCandidate(state.candidates[v], 1u);
        addCandidate(state.candidates[v], 0xFFFFFFFFu);
    }

    // Seeds from every direct word/constant comparison and masked test.
    for (const Constraint &c : constraints) {
        std::uint32_t v = 0;
        RelOp rel = RelOp::Eq;
        std::uint32_t k = 0;
        if (normalizeWordConst(arena, c, v, rel, k) && used[v]) {
            addCandidate(state.candidates[v], k);
            if (rel == RelOp::Ugt || rel == RelOp::Uge) {
                addCandidate(state.candidates[v], k);
                if (k < 0xFFFFFFFFu) {
                    addCandidate(state.candidates[v], k + 1u);
                }
            }
            if (rel == RelOp::Ult || rel == RelOp::Ule) {
                addCandidate(state.candidates[v], k == 0u ? 0u : k - 1u);
            }
            if (rel == RelOp::Ne) {
                addCandidate(state.candidates[v], k == 0u ? 1u : 0u);
            }
        }
        std::uint32_t mv = 0;
        std::uint32_t mask = 0;
        RelOp mrel = RelOp::Eq;
        std::uint32_t mc = 0;
        if (normalizeMaskedWordConst(arena, c, mv, mask, mrel, mc) && used[mv]) {
            addCandidate(state.candidates[mv], mc);
            addCandidate(state.candidates[mv], mc | mask);
            const std::uint32_t bit = static_cast<std::uint32_t>(mask &
                                                                  (~mask + 1u));
            if (bit != 0u) {
                addCandidate(state.candidates[mv], bit);
            }
        }
    }

    // Attack-input pins are fixed assignments: the caller also adds matching
    // EQ constraints, so restrict the search to exactly the pinned value.
    std::vector<std::uint32_t> order;
    for (const auto &pin : pins) {
        const std::uint32_t v = pin.first;
        if (v >= kSeccompDataWordCount) {
            continue;
        }
        state.candidates[v].clear();
        state.candidates[v].push_back(pin.second);
        state.model[v] = pin.second;
        state.assigned[v] = true;
    }
    for (std::uint32_t v = 0; v < kSeccompDataWordCount; ++v) {
        const bool pinned =
            std::any_of(pins.begin(), pins.end(),
                        [v](const std::pair<std::uint32_t, std::uint32_t> &p) {
                            return p.first == v;
                        });
        if (used[v] && !pinned) {
            order.push_back(v);
        }
    }

    if (!state.search(order, 0)) {
        return false;
    }
    modelOut = state.model;
    return true;
}

} // namespace seccomp_verifier::internal
