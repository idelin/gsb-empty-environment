#pragma once

#include "seccomp_verifier/seccomp_bpf.hpp"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace seccomp_verifier::internal {

inline std::uint16_t bpfClass(std::uint16_t code) {
    return static_cast<std::uint16_t>(code & 0x0007u);
}
inline std::uint16_t bpfSize(std::uint16_t code) {
    return static_cast<std::uint16_t>(code & 0x0018u);
}
inline std::uint16_t bpfMode(std::uint16_t code) {
    return static_cast<std::uint16_t>(code & 0x00e0u);
}
inline std::uint16_t bpfOp(std::uint16_t code) {
    return static_cast<std::uint16_t>(code & 0x00f0u);
}
inline std::uint16_t bpfSrc(std::uint16_t code) {
    return static_cast<std::uint16_t>(code & 0x0008u);
}
inline std::uint16_t bpfRval(std::uint16_t code) {
    return static_cast<std::uint16_t>(code & 0x0018u);
}

// Full classic-BPF opcode legality table (the ISA accepted by the kernel
// cBPF interpreter / checker). Seccomp-specific data constraints are applied
// separately by the structural validator.
bool isLegalOpcode(std::uint16_t code);

// Build the forward-only control-flow graph for a decoded program.
// Each entry lists successor instruction indices; BPF_RET has none. Edges
// that would leave the array are omitted (the structural validator reports
// them). Intended for use after structural validation succeeds.
std::vector<std::vector<std::size_t>>
buildControlFlowGraph(const std::vector<SockFilter> &program);

struct StructuralResult {
    std::vector<Finding> findings;
};

// Run all per-instruction and whole-program structural checks from
// requirement (1): opcode legality, forward jump bounds, RET termination,
// ABS load alignment/range and scratch-register initialization.
StructuralResult validateStructure(const std::vector<SockFilter> &program);

// Unsigned 32-bit shift helpers with well-defined semantics for >= 32.
std::uint32_t logicalShiftLeft(std::uint32_t value, std::uint32_t amount);
std::uint32_t logicalShiftRight(std::uint32_t value, std::uint32_t amount);

// Evaluate a cBPF ALU operation on unsigned 32-bit values. Division/modulo
// by zero yields 0 (the filter cannot make progress on a trap).
std::uint32_t aluExecute(std::uint16_t op, std::uint32_t a, std::uint32_t b);

// ---------------------------------------------------------------------------
// Symbolic expressions over the 16 u32 words of struct seccomp_data.
// ---------------------------------------------------------------------------

enum class ExprKind : std::uint8_t { Const = 0, Word = 1, Unary = 2, Binary = 3 };

struct ExprNode {
    ExprKind kind = ExprKind::Const;
    std::uint8_t op = 0; // ALU op code (kBPF_*), used for Unary(BPF_NEG)/Binary
    std::uint32_t lhs = 0; // Const value / word index / child expr id
    std::uint32_t rhs = 0; // child expr id (Binary only)
};

// Append-only expression arena; expression ids are stable for the analysis.
class ExprArena {
public:
    std::uint32_t constant(std::uint32_t value) {
        ExprNode node{ExprKind::Const, 0, value, 0};
        nodes_.push_back(node);
        return static_cast<std::uint32_t>(nodes_.size() - 1);
    }

    std::uint32_t word(std::uint32_t wordIndex) {
        ExprNode node{ExprKind::Word, 0, wordIndex, 0};
        nodes_.push_back(node);
        return static_cast<std::uint32_t>(nodes_.size() - 1);
    }

    std::uint32_t unary(std::uint16_t op, std::uint32_t child) {
        ExprNode node{ExprKind::Unary, static_cast<std::uint8_t>(op), child, 0};
        nodes_.push_back(node);
        return static_cast<std::uint32_t>(nodes_.size() - 1);
    }

    std::uint32_t binary(std::uint16_t op, std::uint32_t left, std::uint32_t right) {
        ExprNode node{ExprKind::Binary, static_cast<std::uint8_t>(op), left, right};
        nodes_.push_back(node);
        return static_cast<std::uint32_t>(nodes_.size() - 1);
    }

    const ExprNode &get(std::uint32_t id) const { return nodes_[id]; }
    std::size_t size() const { return nodes_.size(); }

    // Lower a BPF W/H/B ABS load at a seccomp_data byte offset into an
    // expression over u32 words (explicit little-endian field extraction).
    std::uint32_t absLoadExpr(std::uint32_t byteOffset, std::uint16_t sizeClass);

private:
    std::vector<ExprNode> nodes_;
};

enum class RelOp : std::uint8_t {
    Eq = 0,
    Ne = 1,
    Ugt = 2,
    Uge = 3,
    Ult = 4,
    Ule = 5
};

struct Constraint {
    std::uint32_t lhs = 0;
    RelOp rel = RelOp::Eq;
    std::uint32_t rhs = 0;
};

using WordModel = std::array<std::uint32_t, kSeccompDataWordCount>;

// Concrete evaluation of an expression under a complete word assignment.
std::uint32_t evalExpr(const ExprArena &arena, std::uint32_t id,
                       const WordModel &model);

bool constraintHolds(const ExprArena &arena, const Constraint &constraint,
                     const WordModel &model);

bool allConstraintsHold(const ExprArena &arena,
                       const std::vector<Constraint> &constraints,
                       const WordModel &model);

// Cheap conservative contradiction check used to prune impossible path forks.
// Returns false only when a contradiction is proven; never false for a
// satisfiable store.
bool quickFeasible(const ExprArena &arena,
                   const std::vector<Constraint> &constraints);

// Search for a concrete word assignment satisfying all constraints. `pins`
// forces specific word indices (attack inputs such as arch/nr). Returns true
// and fills `model` on success. The caller is expected to re-validate the
// resulting witness with the real interpreter.
bool solveModel(const ExprArena &arena,
                const std::vector<Constraint> &constraints,
                const std::vector<std::pair<std::uint32_t, std::uint32_t>> &pins,
                WordModel &model);

// Collect the set of seccomp_data word indices referenced by an expression.
void collectReferencedWords(const ExprArena &arena, std::uint32_t id,
                            std::array<bool, kSeccompDataWordCount> &used);

// One reachable terminal BPF_RET that returns a SECCOMP_RET_ALLOW action,
// together with the accumulated path constraints and the executed pc path.
struct AllowLeaf {
    std::vector<Constraint> constraints;
    std::vector<std::size_t> path;
};

struct SymbolicResult {
    ExprArena arena;
    std::vector<AllowLeaf> leaves;
    bool complete = true;
    std::size_t exploredStates = 0;
    std::string incompleteReason;
};

// Path-sensitive symbolic execution over the forward-only CFG. Every
// reachable ALLOW terminal is recorded with its branch constraints.
SymbolicResult analyzeSymbolic(const std::vector<SockFilter> &program,
                               const VerifyOptions &options);

} // namespace seccomp_verifier::internal
