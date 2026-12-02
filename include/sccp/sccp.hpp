#pragma once

// SCCP: Sparse Conditional Constant Propagation (Wegman & Zadeck, 1991).
//
// A self-contained, header-only C++17 library implementing sparse conditional
// constant propagation on an SSA-form control-flow graph.  There are no
// external dependencies: only the C++17 standard library is used.
//
// The engine keeps the classic three-level lattice
//
//      Top (undefined / not yet reached)
//       |
//   Constant(v)
//       |
//    Bottom (provably non-constant)
//
// together with two worklists:
//   * a CFG worklist of reachable control-flow edges, and
//   * an SSA worklist of def-use chains whose lattice cell may change.
//
// Phi nodes are evaluated only over incoming edges that have been marked
// reachable, so values flowing in through dead branches are ignored.  All
// 32/64-bit signed and unsigned integer arithmetic follows two's-complement
// wrapping semantics with exact truncation; a potential division by zero
// degrades the result to Bottom instead of crashing.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sccp {

using Id = std::uint32_t;

inline constexpr Id NONE = std::numeric_limits<Id>::max();

// Supported integer types.  i1 is used for branch conditions and comparisons.
enum class Ty { i1, i32, i64 };

// Instruction opcodes.  Binary instructions store their operands in
// Value::a / Value::b.  Phi nodes store parallel (pred block, value) lists.
enum class Op {
    Param,
    Const,
    Copy,
    Phi,
    Add,
    Sub,
    Mul,
    Sdiv,
    Udiv,
    Srem,
    Urem,
    And,
    Or,
    Xor,
    Shl,
    AShr,
    LShr,
    Eq,
    Ne,
    Slt,
    Sle,
    Ult,
    Ule,
    Trunc,
    SExt,
    ZExt
};

enum class TermKind { Ret, Br };

constexpr unsigned widthOf(Ty ty) noexcept {
    switch (ty) {
        case Ty::i1: return 1U;
        case Ty::i32: return 32U;
        case Ty::i64: return 64U;
    }
    return 64U;
}

constexpr std::uint64_t maskOf(Ty ty) noexcept {
    const unsigned width = widthOf(ty);
    if (width == 64U) {
        return ~std::uint64_t{0};
    }
    return (std::uint64_t{1} << width) - 1U;
}

constexpr std::uint64_t truncate(std::uint64_t value, Ty ty) noexcept {
    return value & maskOf(ty);
}

// Reinterpret the (already truncated) bit pattern as a signed integer.
inline std::int64_t toSigned(std::uint64_t value, Ty ty) noexcept {
    const unsigned width = widthOf(ty);
    if (width == 64U) {
        return static_cast<std::int64_t>(value);
    }
    const std::uint64_t signBit = std::uint64_t{1} << (width - 1U);
    if ((value & signBit) == 0U) {
        return static_cast<std::int64_t>(value);
    }
    return static_cast<std::int64_t>(value | ~maskOf(ty));
}

struct Value {
    Id id = NONE;
    Ty ty = Ty::i32;
    Op op = Op::Const;
    Id a = NONE;
    Id b = NONE;
    std::uint64_t imm = 0;

    // Parallel arrays used only by Phi nodes.
    std::vector<Id> phiBlocks;
    std::vector<Id> phiInputs;

    std::string name;  // Optional debug name.
};

struct Terminator {
    TermKind kind = TermKind::Ret;
    Id cond = NONE;     // Conditional branch condition (i1).
    Id retVal = NONE;  // Return value.
    Id trueDest = NONE;
    Id falseDest = NONE;
};

struct Block {
    Id id = NONE;
    std::vector<Id> preds;
    std::vector<Id> insts;
    Terminator term;
    bool alive = true;
    std::string name;  // Optional debug name.
};

// ---------------------------------------------------------------------------
// Pure two's-complement evaluators, shared by the SCCP engine and by any
// reference interpreter / client code.
// ---------------------------------------------------------------------------

// Evaluates a constant binary operation.  Returns std::nullopt when the
// operation traps (division / remainder by zero); the caller is expected to
// degrade the lattice cell to Bottom.
//
// operandTy is the bit width shared by the two inputs.  It differs from
// resTy for comparison instructions, whose result is an i1: truncating the
// operands with the i1 mask would otherwise destroy their values.
inline std::optional<std::uint64_t> computeBinary(Op op, Ty resTy,
                                                  Ty operandTy,
                                                  std::uint64_t lhs,
                                                  std::uint64_t rhs) {
    const bool isComparison = op == Op::Eq || op == Op::Ne ||
                              op == Op::Slt || op == Op::Sle ||
                              op == Op::Ult || op == Op::Ule;
    const bool isShift = op == Op::Shl || op == Op::LShr ||
                         op == Op::AShr;
    // Comparisons keep their operands' width; every other operation,
    // including shifts, works in the result width.
    const Ty arithmeticTy = isComparison ? operandTy : resTy;
    const unsigned width = widthOf(arithmeticTy);
    lhs = truncate(lhs, arithmeticTy);
    // For shifts the shift amount keeps its own operand width; the shift
    // count is reduced modulo the destination width below.
    if (!isShift) {
        rhs = truncate(rhs, arithmeticTy);
    }

    using U64 = std::uint64_t;
    using I64 = std::int64_t;

    switch (op) {
        case Op::Add:
            return truncate(lhs + rhs, resTy);
        case Op::Sub:
            return truncate(lhs - rhs, resTy);
        case Op::Mul:
            return truncate(lhs * rhs, resTy);

        case Op::Sdiv:
        case Op::Srem: {
            if (width == 64U) {
                const I64 x = static_cast<I64>(lhs);
                const I64 y = static_cast<I64>(rhs);
                if (y == 0) {
                    return std::nullopt;  // Potential divide-by-zero.
                }
                // INT_MIN / -1 overflows and wraps to INT_MIN in two's
                // complement; INT_MIN % -1 is defined as 0.
                if (x == std::numeric_limits<I64>::min() && y == -1) {
                    return op == Op::Sdiv ? truncate(static_cast<U64>(x), resTy)
                                          : U64{0};
                }
                const I64 result = op == Op::Sdiv ? (x / y) : (x % y);
                return truncate(static_cast<U64>(result), resTy);
            }
            const auto x = static_cast<std::int32_t>(
                static_cast<std::uint32_t>(lhs));
            const auto y = static_cast<std::int32_t>(
                static_cast<std::uint32_t>(rhs));
            if (y == 0) {
                return std::nullopt;
            }
            if (x == std::numeric_limits<std::int32_t>::min() && y == -1) {
                return op == Op::Sdiv
                           ? truncate(static_cast<U64>(
                                          static_cast<std::uint32_t>(x)),
                                      resTy)
                           : U64{0};
            }
            const std::int32_t result = op == Op::Sdiv ? (x / y) : (x % y);
            return truncate(
                static_cast<U64>(static_cast<std::uint32_t>(result)), resTy);
        }

        case Op::Udiv:
        case Op::Urem:
            if (rhs == 0U) {
                return std::nullopt;  // Potential divide-by-zero.
            }
            return op == Op::Udiv ? truncate(lhs / rhs, resTy)
                                  : truncate(lhs % rhs, resTy);

        case Op::And:
            return truncate(lhs & rhs, resTy);
        case Op::Or:
            return truncate(lhs | rhs, resTy);
        case Op::Xor:
            return truncate(lhs ^ rhs, resTy);

        case Op::Shl: {
            const unsigned shift =
                static_cast<unsigned>(rhs) & (width - 1U);
            return truncate(lhs << shift, resTy);
        }
        case Op::LShr: {
            const unsigned shift =
                static_cast<unsigned>(rhs) & (width - 1U);
            return truncate(lhs >> shift, resTy);
        }
        case Op::AShr: {
            const unsigned shift =
                static_cast<unsigned>(rhs) & (width - 1U);
            U64 result = lhs >> shift;
            if (shift != 0U && (lhs & (U64{1} << (width - 1U))) != 0U) {
                result |= (~U64{0} << (width - shift));
            }
            return truncate(result, resTy);
        }

        case Op::Eq:
            return lhs == rhs ? U64{1} : U64{0};
        case Op::Ne:
            return lhs != rhs ? U64{1} : U64{0};
        case Op::Slt:
            return toSigned(lhs, arithmeticTy) <
                               toSigned(rhs, arithmeticTy)
                       ? U64{1}
                       : U64{0};
        case Op::Sle:
            return toSigned(lhs, arithmeticTy) <=
                               toSigned(rhs, arithmeticTy)
                       ? U64{1}
                       : U64{0};
        case Op::Ult:
            return lhs < rhs ? U64{1} : U64{0};
        case Op::Ule:
            return lhs <= rhs ? U64{1} : U64{0};

        default:
            throw std::invalid_argument(
                "computeBinary: opcode is not a binary operation");
    }
}

// Evaluates a constant conversion between two integer types.
inline std::uint64_t computeConv(Op op, Ty fromTy, Ty toTy,
                                 std::uint64_t value) {
    value = truncate(value, fromTy);
    switch (op) {
        case Op::Trunc:
            return truncate(value, toTy);
        case Op::ZExt:
            return value;
        case Op::SExt: {
            const std::int64_t signedValue = toSigned(value, fromTy);
            return truncate(static_cast<std::uint64_t>(signedValue), toTy);
        }
        default:
            throw std::invalid_argument(
                "computeConv: opcode is not a conversion operation");
    }
}

// ---------------------------------------------------------------------------
// SSA control-flow graph.
// ---------------------------------------------------------------------------

class CFG {
public:
    CFG() = default;

    Id addBlock(std::string name = "") {
        const Id id = static_cast<Id>(blocks_.size());
        Block block;
        block.id = id;
        block.name = std::move(name);
        blocks_.push_back(std::move(block));
        return id;
    }

    Id makeConst(Ty ty, std::uint64_t value, std::string name = "") {
        Value valueDef;
        valueDef.id = nextValueId();
        valueDef.ty = ty;
        valueDef.op = Op::Const;
        valueDef.imm = truncate(value, ty);
        valueDef.name = std::move(name);
        values_.push_back(std::move(valueDef));
        return values_.back().id;
    }

    Id makeParam(Ty ty, std::string name = "") {
        const Id id = makeValue(ty, Op::Param);
        values_[id].name = std::move(name);
        paramIds_.push_back(id);
        return id;
    }

    Id makeValue(Ty ty, Op op, Id a = NONE, Id b = NONE,
                 std::string name = "") {
        Value value;
        value.id = nextValueId();
        value.ty = ty;
        value.op = op;
        value.a = a;
        value.b = b;
        value.name = std::move(name);
        values_.push_back(std::move(value));
        return values_.back().id;
    }

    Id addInst(Id blockId, Ty ty, Op op, Id a = NONE, Id b = NONE,
               std::string name = "") {
        const Id id = makeValue(ty, op, a, b, std::move(name));
        blocks_.at(blockId).insts.push_back(id);
        return id;
    }

    Id addPhi(Id blockId, Ty ty, std::string name = "") {
        return addInst(blockId, ty, Op::Phi, NONE, NONE, std::move(name));
    }

    void addPhiInput(Id phi, Id predBlock, Id input) {
        Value &phiValue = values_.at(phi);
        if (phiValue.op != Op::Phi) {
            throw std::invalid_argument("addPhiInput: value is not a phi");
        }
        phiValue.phiBlocks.push_back(predBlock);
        phiValue.phiInputs.push_back(input);
    }

    void setReturn(Id blockId, Id retVal = NONE) {
        Terminator term;
        term.kind = TermKind::Ret;
        term.retVal = retVal;
        blocks_.at(blockId).term = term;
    }

    void setJump(Id blockId, Id destBlock) {
        Terminator term;
        term.kind = TermKind::Br;
        term.trueDest = destBlock;
        blocks_.at(blockId).term = term;
    }

    void setBranch(Id blockId, Id cond, Id trueBlock, Id falseBlock) {
        Terminator term;
        term.kind = TermKind::Br;
        term.cond = cond;
        term.trueDest = trueBlock;
        term.falseDest = falseBlock;
        blocks_.at(blockId).term = term;
    }

    // Recomputes predecessor lists from the current terminators.  Called
    // automatically by the engine, but exposed for clients that mutate the
    // graph and want consistent preds before running a pass.
    void seal() {
        for (Block &block : blocks_) {
            block.preds.clear();
        }
        for (const Block &block : blocks_) {
            const Terminator &term = block.term;
            if (term.kind != TermKind::Br) {
                continue;
            }
            if (term.trueDest != NONE) {
                blocks_[term.trueDest].preds.push_back(block.id);
            }
            if (term.falseDest != NONE) {
                blocks_[term.falseDest].preds.push_back(block.id);
            }
        }
        sealed_ = true;
    }

    const std::vector<Block> &blocks() const noexcept { return blocks_; }
    std::vector<Block> &blocks() noexcept { return blocks_; }

    const std::vector<Value> &values() const noexcept { return values_; }
    std::vector<Value> &values() noexcept { return values_; }

    const Block &block(Id id) const { return blocks_.at(id); }
    Block &block(Id id) { return blocks_.at(id); }

    const Value &value(Id id) const { return values_.at(id); }
    Value &value(Id id) { return values_.at(id); }

    const std::vector<Id> &params() const noexcept { return paramIds_; }
    bool sealed() const noexcept { return sealed_; }

private:
    Id nextValueId() const noexcept {
        return static_cast<Id>(values_.size());
    }

    std::vector<Block> blocks_;
    std::vector<Value> values_;
    std::vector<Id> paramIds_;
    bool sealed_ = false;
};

// ---------------------------------------------------------------------------
// Three-level lattice cells.
//
//   Top      : no value has been derived yet (the definition is unreachable
//              or has not been visited).
//   Constant : a single runtime value is forced.
//   Bottom   : more than one value is possible (provably non-constant).
// ---------------------------------------------------------------------------

enum class LV { Top, Constant, Bottom };

struct Cell {
    LV kind = LV::Top;
    std::uint64_t value = 0;  // Valid only when kind == LV::Constant.

    static Cell top() { return Cell{LV::Top, 0}; }
    static Cell constant(std::uint64_t value) {
        return Cell{LV::Constant, value};
    }
    static Cell bottom() { return Cell{LV::Bottom, 0}; }

    bool isConstant() const noexcept { return kind == LV::Constant; }
    bool isBottom() const noexcept { return kind == LV::Bottom; }
    bool isTop() const noexcept { return kind == LV::Top; }
};

// Lattice rank used to assert monotonicity (Top < Constant < Bottom).
constexpr unsigned latticeRank(LV kind) noexcept {
    return kind == LV::Top ? 0U : (kind == LV::Constant ? 1U : 2U);
}

// Greatest-lower-bound meet of two cells:
//   Top meet x          = x
//   Bottom meet x       = Bottom
//   Constant(a) meet b  = Constant(a) if b is Top or the same constant,
//                         otherwise Bottom.
inline Cell meetCells(const Cell &x, const Cell &y) {
    if (x.isTop()) {
        return y;
    }
    if (y.isTop()) {
        return x;
    }
    if (x.isBottom() || y.isBottom()) {
        return Cell::bottom();
    }
    if (x.value == y.value) {
        return x;
    }
    return Cell::bottom();
}

// A conditional branch that the engine proved is taken unconditionally.
struct FoldedBranch {
    Id blockId = NONE;
    Id takenTarget = NONE;   // The sole reachable successor.
    Id deadTarget = NONE;    // The successor that can never execute.
    bool takenOnTrue = true; // True when the true successor is taken.
};

// Full result of an SCCP run.
struct FoldResult {
    // Instructions proven constant, mapped to their forced bit pattern.
    std::unordered_map<Id, std::uint64_t> constants;
    std::vector<FoldedBranch> foldedBranches;
    std::vector<Id> unreachableBlocks;
};

// One observed lattice transition, useful for monotonicity tests.
struct Transition {
    Id valueId = NONE;
    LV from = LV::Top;
    LV to = LV::Top;
};

struct ApplyStats {
    std::size_t constantsMaterialized = 0;
    std::size_t branchesFolded = 0;
    std::size_t blocksRemoved = 0;
    std::size_t phiInputsDropped = 0;
    std::size_t phiSimplified = 0;
};

// ---------------------------------------------------------------------------
// SCCP engine (Wegman-Zadeck).
//
// The algorithm interleaves two worklists until both are empty:
//
//   1. The CFG worklist holds edges (predBlock, succBlock) that have just
//      become executable.  Reaching a block for the first time schedules its
//      terminator; every reachable edge additionally re-evaluates the phi
//      nodes at the destination so that back edges are handled correctly.
//
//   2. The SSA worklist holds instruction ids whose lattice cell changed.
//      Every use is re-evaluated, and blocks whose conditional terminator
//      depends on the value are re-scheduled.
// ---------------------------------------------------------------------------

class Engine {
public:
    explicit Engine(CFG &cfg) : cfg_(cfg) {
        cfg_.seal();
        buildUseChains();
        cells_.assign(cfg_.values().size(), Cell::top());
        inSsaQueue_.assign(cfg_.values().size(), false);
        blockLive_.assign(cfg_.blocks().size(), false);
        inTermQueue_.assign(cfg_.blocks().size(), false);
        // Function parameters are externally supplied: start at Bottom.
        for (Id param : cfg_.params()) {
            cells_[param] = Cell::bottom();
        }
    }

    void run() {
        if (cfg_.blocks().empty()) {
            return;
        }
        // Constants are block-independent definitions (often kept in a
        // global constant pool); seed their lattice cells up front.
        for (const Value &value : cfg_.values()) {
            if (value.op == Op::Const) {
                setCell(value.id, Cell::constant(value.imm));
            }
        }
        scheduleEdge(NONE, 0U);

        while (!cfgWorklist_.empty() || !ssaWorklist_.empty() ||
               !termWorklist_.empty()) {
            // CFG edges first: reaching a block marks it live and evaluates
            // its instructions, which enqueues SSA updates.  Terminators
            // are examined after SSA cells so a condition is never read
            // before its defining instruction has been visited.
            if (!cfgWorklist_.empty()) {
                const Edge edge = cfgWorklist_.front();
                cfgWorklist_.pop_front();
                visitEdge(edge);
            } else if (!termWorklist_.empty()) {
                const Id blockId = termWorklist_.front();
                termWorklist_.pop_front();
                inTermQueue_[blockId] = false;
                visitTerminator(blockId);
            } else {
                const Id valueId = ssaWorklist_.front();
                ssaWorklist_.pop_front();
                inSsaQueue_[valueId] = false;
                for (Id user : users_[valueId]) {
                    evaluate(user);
                }
                for (Id blockId : condUsers_[valueId]) {
                    scheduleTerminator(blockId);
                }
            }
        }
    }

    const Cell &cell(Id valueId) const { return cells_.at(valueId); }
    const std::vector<Cell> &cells() const noexcept { return cells_; }
    bool blockReachable(Id blockId) const { return blockLive_.at(blockId); }
    const std::vector<Transition> &transitions() const noexcept {
        return transitions_;
    }

    FoldResult result() const {
        FoldResult result;
        for (const Value &value : cfg_.values()) {
            const Cell &cellState = cells_[value.id];
            if (cellState.isConstant() && value.op != Op::Const) {
                result.constants.emplace(value.id, cellState.value);
            }
        }

        for (const Block &block : cfg_.blocks()) {
            if (!blockLive_[block.id]) {
                result.unreachableBlocks.push_back(block.id);
                continue;
            }
            const Terminator &term = block.term;
            if (term.kind != TermKind::Br || term.cond == NONE) {
                continue;
            }
            const Cell &condCell = cells_[term.cond];
            if (!condCell.isConstant()) {
                continue;
            }
            const bool condition = condCell.value != 0U;
            FoldedBranch folded;
            folded.blockId = block.id;
            folded.takenOnTrue = condition;
            if (condition) {
                folded.takenTarget = term.trueDest;
                folded.deadTarget = term.falseDest;
            } else {
                folded.takenTarget = term.falseDest;
                folded.deadTarget = term.trueDest;
            }
            result.foldedBranches.push_back(folded);
        }
        return result;
    }

private:
    struct Edge {
        Id pred = NONE;
        Id succ = NONE;
    };

    static std::uint64_t edgeKey(Id pred, Id succ) {
        return (static_cast<std::uint64_t>(pred) << 32) |
               static_cast<std::uint64_t>(succ);
    }

    void buildUseChains() {
        users_.assign(cfg_.values().size(), {});
        condUsers_.assign(cfg_.values().size(), {});
        definingBlock_.assign(cfg_.values().size(), NONE);

        for (const Block &block : cfg_.blocks()) {
            for (Id instId : block.insts) {
                const Value &inst = cfg_.value(instId);
                definingBlock_[instId] = block.id;
                if (inst.op == Op::Phi) {
                    for (Id input : inst.phiInputs) {
                        users_[input].push_back(instId);
                    }
                    continue;
                }
                if (inst.a != NONE) {
                    users_[inst.a].push_back(instId);
                }
                if (inst.b != NONE) {
                    users_[inst.b].push_back(instId);
                }
            }
            const Terminator &term = block.term;
            if (term.kind == TermKind::Br && term.cond != NONE) {
                condUsers_[term.cond].push_back(block.id);
            }
        }
    }

    void scheduleEdge(Id pred, Id succ) {
        const std::uint64_t key = edgeKey(pred, succ);
        if (liveEdges_.find(key) != liveEdges_.end()) {
            return;
        }
        liveEdges_.insert(key);
        cfgWorklist_.push_back(Edge{pred, succ});
    }

    void scheduleTerminator(Id blockId) {
        // Only reachable blocks own executable terminators.  The queue flag
        // deduplicates within one draining round; once popped it may be
        // scheduled again whenever its condition cell changes.
        if (!blockLive_[blockId] || inTermQueue_[blockId]) {
            return;
        }
        inTermQueue_[blockId] = true;
        termWorklist_.push_back(blockId);
    }

    // Assigns a new cell, enforcing monotonicity: a cell may only move
    // Top -> Constant -> Bottom (or stay unchanged).
    void setCell(Id valueId, const Cell &next) {
        const Cell &current = cells_[valueId];
        if (latticeRank(next.kind) < latticeRank(current.kind)) {
            throw std::logic_error(
                "SCCP lattice monotonicity violated (rank decreased)");
        }
        if (current.kind == next.kind &&
            (!current.isConstant() || current.value == next.value)) {
            return;
        }
        transitions_.push_back(
            Transition{valueId, current.kind, next.kind});
        cells_[valueId] = next;
        if (!inSsaQueue_[valueId]) {
            inSsaQueue_[valueId] = true;
            ssaWorklist_.push_back(valueId);
        }
    }

    void visitEdge(const Edge &edge) {
        const Id succ = edge.succ;
        const bool firstVisit = !blockLive_[succ];
        blockLive_[succ] = true;

        // Phi nodes meet only the values arriving on reachable incoming
        // edges; inputs from dead predecessor blocks are ignored.
        for (Id instId : cfg_.block(succ).insts) {
            const Value &inst = cfg_.value(instId);
            if (inst.op != Op::Phi) {
                break;  // Phi nodes always lead a block.
            }
            evaluatePhi(instId);
        }

        if (firstVisit) {
            for (Id instId : cfg_.block(succ).insts) {
                if (cfg_.value(instId).op == Op::Phi) {
                    continue;
                }
                evaluate(instId);
            }
            // The block is now live; schedule its terminator.  A still-Top
            // condition makes visitTerminator wait, and the SSA def-use
            // queue re-schedules it once the condition cell is resolved.
            scheduleTerminator(succ);
        }
    }

    void evaluatePhi(Id phiId) {
        const Value &phi = cfg_.value(phiId);
        Cell merged = Cell::top();
        bool foundActiveInput = false;
        for (std::size_t i = 0; i < phi.phiBlocks.size(); ++i) {
            const Id pred = phi.phiBlocks[i];
            if (liveEdges_.find(edgeKey(pred, definingBlock_[phiId])) ==
                liveEdges_.end()) {
                continue;  // Incoming edge is not executable.
            }
            foundActiveInput = true;
            merged = meetCells(merged, cells_[phi.phiInputs[i]]);
        }
        if (!foundActiveInput) {
            return;
        }
        setCell(phiId, merged);
    }

    void visitTerminator(Id blockId) {
        const Block &block = cfg_.block(blockId);
        const Terminator &term = block.term;
        if (term.kind == TermKind::Ret) {
            return;
        }
        if (term.cond == NONE) {
            scheduleEdge(blockId, term.trueDest);
            return;
        }
        const Cell &condCell = cells_[term.cond];
        if (condCell.isTop()) {
            return;  // Condition not resolved yet; wait for the SSA queue.
        }
        if (condCell.isBottom()) {
            scheduleEdge(blockId, term.trueDest);
            scheduleEdge(blockId, term.falseDest);
            return;
        }
        if (condCell.value != 0U) {
            scheduleEdge(blockId, term.trueDest);
        } else {
            scheduleEdge(blockId, term.falseDest);
        }
    }

    void evaluate(Id instId) {
        const Value &inst = cfg_.value(instId);
        switch (inst.op) {
            case Op::Const:
                setCell(instId, Cell::constant(inst.imm));
                return;
            case Op::Param:
                setCell(instId, Cell::bottom());
                return;
            case Op::Phi:
                evaluatePhi(instId);
                return;
            case Op::Copy:
                setCell(instId, cells_[inst.a]);
                return;
            case Op::Trunc:
            case Op::SExt:
            case Op::ZExt:
                evaluateConversion(instId, inst);
                return;
            default:
                evaluateBinary(instId, inst);
                return;
        }
    }

    void evaluateConversion(Id instId, const Value &inst) {
        const Cell &input = cells_[inst.a];
        if (!input.isConstant()) {
            setCell(instId, Cell::bottom());
            return;
        }
        const std::uint64_t converted =
            computeConv(inst.op, cfg_.value(inst.a).ty, inst.ty, input.value);
        setCell(instId, Cell::constant(converted));
    }

    // A handful of always-valid identities still fold when one operand is
    // Bottom, e.g. x * 0 == 0, x & 0 == 0, x ^ x == 0, x - x == 0.
    void evaluateBinary(Id instId, const Value &inst) {
        const Cell &lhs = cells_[inst.a];
        const Cell &rhs = cells_[inst.b];

        if (lhs.isTop() || rhs.isTop()) {
            return;  // Operand definition not reached yet.
        }

        if (lhs.isConstant() && rhs.isConstant()) {
            const bool shiftOp = inst.op == Op::Shl ||
                                 inst.op == Op::LShr ||
                                 inst.op == Op::AShr;
            const Ty operandTy =
                shiftOp ? inst.ty : cfg_.value(inst.a).ty;
            const auto folded =
                computeBinary(inst.op, inst.ty, operandTy,
                              lhs.value, rhs.value);
            if (!folded.has_value()) {
                setCell(instId, Cell::bottom());  // Trap: never crash.
            } else {
                setCell(instId, Cell::constant(*folded));
            }
            return;
        }

        if (const Cell *folded = foldIdentity(inst, lhs, rhs)) {
            setCell(instId, *folded);
            return;
        }
        setCell(instId, Cell::bottom());
    }

    const Cell *foldIdentity(const Value &inst, const Cell &lhs,
                             const Cell &rhs) {
        const auto constantZero = [&](const Cell &cell) {
            return cell.isConstant() && cell.value == 0U;
        };
        const bool sameOperand = inst.a == inst.b;

        switch (inst.op) {
            case Op::Mul:
                if (constantZero(lhs) || constantZero(rhs)) {
                    return &zeroCell_;
                }
                break;
            case Op::And:
                if (constantZero(lhs) || constantZero(rhs)) {
                    return &zeroCell_;
                }
                break;
            case Op::Or:
                if (constantZero(lhs)) {
                    return &rhs;
                }
                if (constantZero(rhs)) {
                    return &lhs;
                }
                break;
            case Op::Xor:
                if (sameOperand) {
                    return &zeroCell_;
                }
                break;
            case Op::Sub:
                if (sameOperand) {
                    return &zeroCell_;
                }
                break;
            default:
                break;
        }
        return nullptr;
    }

    CFG &cfg_;
    std::vector<Cell> cells_;
    std::vector<bool> blockLive_;
    std::vector<std::vector<Id>> users_;
    std::vector<std::vector<Id>> condUsers_;
    std::vector<Id> definingBlock_;

    std::deque<Edge> cfgWorklist_;
    std::deque<Id> ssaWorklist_;
    std::deque<Id> termWorklist_;
    std::vector<bool> inSsaQueue_;
    std::vector<bool> inTermQueue_;
    std::unordered_set<std::uint64_t> liveEdges_;

    std::vector<Transition> transitions_;
    const Cell zeroCell_ = Cell::constant(0);
};

// ---------------------------------------------------------------------------
// Applying an SCCP result to the CFG in place.
//
// Value and block ids are kept stable.  Dead blocks are marked
// Block::alive = false rather than erased, so existing references stay
// valid; predecessor lists are rebuilt afterwards.
// ---------------------------------------------------------------------------

inline ApplyStats applySccp(CFG &cfg, const FoldResult &result) {
    ApplyStats stats;

    // 1. Materialize every proven constant as an Op::Const definition.
    for (const auto &[valueId, constant] : result.constants) {
        Value &inst = cfg.value(valueId);
        inst.op = Op::Const;
        inst.imm = truncate(constant, inst.ty);
        inst.a = NONE;
        inst.b = NONE;
        inst.phiBlocks.clear();
        inst.phiInputs.clear();
        ++stats.constantsMaterialized;
    }

    // 2. Rewrite folded conditional branches as unconditional jumps.
    for (const FoldedBranch &folded : result.foldedBranches) {
        Terminator &term = cfg.block(folded.blockId).term;
        term.kind = TermKind::Br;
        term.cond = NONE;
        term.trueDest = folded.takenTarget;
        term.falseDest = NONE;
        ++stats.branchesFolded;
    }

    // 3. Mark unreachable blocks as dead.
    for (Id blockId : result.unreachableBlocks) {
        cfg.block(blockId).alive = false;
        ++stats.blocksRemoved;
    }

    // 3b. A jump whose destination was removed must be redirected to the
    //     first live successor reachable through the dead chain, keeping
    //     every terminator of a live block well formed.
    for (Block &block : cfg.blocks()) {
        if (!block.alive || block.term.kind != TermKind::Br ||
            block.term.cond != NONE) {
            continue;
        }
        Id target = block.term.trueDest;
        while (target != NONE && !cfg.block(target).alive) {
            const Terminator &deadTerm = cfg.block(target).term;
            target = deadTerm.kind == TermKind::Br ? deadTerm.trueDest
                                                    : NONE;
        }
        block.term.trueDest = target;
    }

    // 4. Drop phi inputs whose incoming edge originates in a dead block.
    for (Block &block : cfg.blocks()) {
        for (Id instId : block.insts) {
            Value &phi = cfg.value(instId);
            if (phi.op != Op::Phi) {
                continue;
            }
            std::vector<Id> keptBlocks;
            std::vector<Id> keptInputs;
            for (std::size_t i = 0; i < phi.phiBlocks.size(); ++i) {
                if (!cfg.block(phi.phiBlocks[i]).alive) {
                    ++stats.phiInputsDropped;
                    continue;
                }
                keptBlocks.push_back(phi.phiBlocks[i]);
                keptInputs.push_back(phi.phiInputs[i]);
            }
            phi.phiBlocks = std::move(keptBlocks);
            phi.phiInputs = std::move(keptInputs);
        }
    }

    // 5. A phi with a single remaining live input is a plain copy.
    for (Block &block : cfg.blocks()) {
        for (Id instId : block.insts) {
            Value &phi = cfg.value(instId);
            if (phi.op != Op::Phi || phi.phiInputs.size() != 1) {
                continue;
            }
            phi.op = Op::Copy;
            phi.a = phi.phiInputs.front();
            phi.phiBlocks.clear();
            phi.phiInputs.clear();
            ++stats.phiSimplified;
        }
    }

    cfg.seal();
    return stats;
}

}  // namespace sccp
