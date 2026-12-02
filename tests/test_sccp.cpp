#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <sccp/sccp.hpp>

#include "interp.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ' ' \
                      << #cond << '\n';                                 \
        }                                                               \
    } while (0)

#define CHECK_CONST(engine, id, expected)                              \
    do {                                                               \
        const auto &cellState = (engine).cell(id);                     \
        ++g_checks;                                                    \
        if (!cellState.isConstant() || cellState.value != (expected)) { \
            ++g_failures;                                              \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__        \
                      << " expected constant " << (expected)           \
                      << " for value " << (id) << '\n';                \
        }                                                              \
    } while (0)

#define CHECK_BOTTOM(engine, id)                                 \
    do {                                                         \
        const auto &cellState = (engine).cell(id);               \
        ++g_checks;                                              \
        if (!cellState.isBottom()) {                             \
            ++g_failures;                                        \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__  \
                      << " expected Bottom for value " << (id)   \
                      << '\n';                                   \
        }                                                        \
    } while (0)

constexpr std::uint64_t U32(std::uint32_t value) {
    return static_cast<std::uint64_t>(value);
}

constexpr std::uint64_t S32(std::int32_t value) {
    return static_cast<std::uint64_t>(
        static_cast<std::uint32_t>(value));
}

void testLattice() {
    using sccp::Cell;
    using sccp::LV;
    using sccp::latticeRank;
    using sccp::meetCells;

    CHECK(latticeRank(LV::Top) < latticeRank(LV::Constant));
    CHECK(latticeRank(LV::Constant) < latticeRank(LV::Bottom));

    const Cell top = Cell::top();
    const Cell c7 = Cell::constant(7);
    const Cell c9 = Cell::constant(9);
    const Cell bottom = Cell::bottom();

    CHECK(meetCells(top, c7).isConstant());
    CHECK(meetCells(top, c7).value == 7U);
    CHECK(meetCells(c7, top).value == 7U);
    CHECK(meetCells(c7, c9).isBottom());
    CHECK(meetCells(c7, Cell::constant(7)).value == 7U);
    CHECK(meetCells(c7, bottom).isBottom());
    CHECK(meetCells(bottom, c7).isBottom());
    CHECK(meetCells(top, bottom).isBottom());
    CHECK(meetCells(top, top).isTop());
}

void testArithmeticBoundaries() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");

    const auto c = [&](sccp::Ty ty, std::uint64_t value) {
        return cfg.makeConst(ty, value);
    };
    const auto bin = [&](sccp::Ty ty, sccp::Op op, sccp::Id a, sccp::Id b) {
        return cfg.addInst(entry, ty, op, a, b);
    };

    const sccp::Id max32 = c(sccp::Ty::i32, U32(0x7FFFFFFFU));
    const sccp::Id one32 = c(sccp::Ty::i32, 1U);
    const sccp::Id overflowAdd =
        bin(sccp::Ty::i32, sccp::Op::Add, max32, one32);
    const sccp::Id min32 = c(sccp::Ty::i32, S32(-2147483647 - 1));
    const sccp::Id overflowMul =
        bin(sccp::Ty::i32, sccp::Op::Mul, min32, c(sccp::Ty::i32, 2U));
    const sccp::Id negOne = c(sccp::Ty::i32, S32(-1));
    const sccp::Id minDivNegOne =
        bin(sccp::Ty::i32, sccp::Op::Sdiv, min32, negOne);
    const sccp::Id minRemNegOne =
        bin(sccp::Ty::i32, sccp::Op::Srem, min32, negOne);
    const sccp::Id zero32 = c(sccp::Ty::i32, 0U);
    const sccp::Id deadDiv =
        bin(sccp::Ty::i32, sccp::Op::Sdiv, one32, zero32);

    const sccp::Id bigA = c(sccp::Ty::i64, 0xFFFFFFFFFFFFFFFFULL);
    const sccp::Id bigB = c(sccp::Ty::i64, 1ULL);
    const sccp::Id wrap64 =
        bin(sccp::Ty::i64, sccp::Op::Add, bigA, bigB);
    const sccp::Id shiftAmount = c(sccp::Ty::i32, 33U);
    const sccp::Id lshr64 = cfg.addInst(
        entry, sccp::Ty::i64, sccp::Op::LShr, bigA, shiftAmount);
    const sccp::Id shl64 = cfg.addInst(
        entry, sccp::Ty::i64, sccp::Op::Shl, bigB, shiftAmount);
    const sccp::Id hugeShift = c(sccp::Ty::i32, 32U + 33U);  // Reduces to 1.
    const sccp::Id shlMasked = cfg.addInst(
        entry, sccp::Ty::i32, sccp::Op::Shl, one32, hugeShift);

    const sccp::Id signedCmp = cfg.addInst(
        entry, sccp::Ty::i1, sccp::Op::Slt, min32, one32);
    const sccp::Id unsignedCmp = cfg.addInst(
        entry, sccp::Ty::i1, sccp::Op::Ult, min32, one32);

    const sccp::Id signExtended = cfg.addInst(
        entry, sccp::Ty::i64, sccp::Op::SExt, min32, sccp::NONE);
    const sccp::Id zeroExtended = cfg.addInst(
        entry, sccp::Ty::i64, sccp::Op::ZExt, min32, sccp::NONE);
    const sccp::Id truncated = cfg.addInst(
        entry, sccp::Ty::i32, sccp::Op::Trunc, bigA, sccp::NONE);

    cfg.setReturn(entry, zero32);

    sccp::Engine engine(cfg);
    engine.run();

    CHECK_CONST(engine, overflowAdd, S32(-2147483647 - 1));
    CHECK_CONST(engine, overflowMul, 0U);
    CHECK_CONST(engine, minDivNegOne, S32(-2147483647 - 1));
    CHECK_CONST(engine, minRemNegOne, 0U);
    CHECK_BOTTOM(engine, deadDiv);

    CHECK_CONST(engine, wrap64, 0ULL);
    // (2^64 - 1) >> 33 == 2^31 - 1.
    CHECK_CONST(engine, lshr64, 0x7FFFFFFFULL);
    CHECK_CONST(engine, shl64, 0x200000000ULL);  // 1 << 33 == 2^33.
    CHECK_CONST(engine, shlMasked, 2U);

    CHECK_CONST(engine, signedCmp, 1U);
    CHECK_CONST(engine, unsignedCmp, 0U);
    CHECK_CONST(engine, signExtended, 0xFFFFFFFF80000000ULL);
    CHECK_CONST(engine, zeroExtended, 0x80000000ULL);
    CHECK_CONST(engine, truncated, 0xFFFFFFFFU);
}

struct NestedProgram {
    sccp::CFG cfg;
    sccp::Id returnValue = sccp::NONE;
    sccp::Id deadDiv = sccp::NONE;
    sccp::Id outerCond = sccp::NONE;
    sccp::Id innerCond = sccp::NONE;
    sccp::Id bLeft = sccp::NONE;
    sccp::Id bInnerDead = sccp::NONE;
    sccp::Id bJoin = sccp::NONE;
};

NestedProgram buildNestedProgram() {
    NestedProgram p;
    sccp::CFG &cfg = p.cfg;

    const sccp::Id b0 = cfg.addBlock("entry");
    p.bLeft = cfg.addBlock("left");
    const sccp::Id bRight = cfg.addBlock("right");
    p.bInnerDead = cfg.addBlock("inner_dead");
    p.bJoin = cfg.addBlock("join");

    const sccp::Id base = cfg.makeConst(sccp::Ty::i32, 10U);
    const sccp::Id one = cfg.makeConst(sccp::Ty::i32, 1U);
    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);

    p.outerCond =
        cfg.addInst(b0, sccp::Ty::i1, sccp::Op::Eq, base, one);
    cfg.setBranch(b0, p.outerCond, p.bLeft, bRight);

    const sccp::Id leftVal =
        cfg.addInst(p.bLeft, sccp::Ty::i32, sccp::Op::Add, base, one);
    p.innerCond = cfg.addInst(
        p.bLeft, sccp::Ty::i1, sccp::Op::Ne, zero, zero);
    cfg.setBranch(p.bLeft, p.innerCond, p.bInnerDead, p.bJoin);

    p.deadDiv = cfg.addInst(
        p.bInnerDead, sccp::Ty::i32, sccp::Op::Sdiv, one, zero);
    cfg.setJump(p.bInnerDead, p.bJoin);

    const sccp::Id rightVal = cfg.addInst(
        bRight, sccp::Ty::i32, sccp::Op::Mul, base, one);
    cfg.setJump(bRight, p.bJoin);

    p.returnValue = cfg.addPhi(p.bJoin, sccp::Ty::i32, "joined");
    cfg.addPhiInput(p.returnValue, p.bLeft, leftVal);
    cfg.addPhiInput(p.returnValue, p.bInnerDead, p.deadDiv);
    cfg.addPhiInput(p.returnValue, bRight, rightVal);
    cfg.setReturn(p.bJoin, p.returnValue);
    return p;
}

void testNestedDeadBranches() {
    NestedProgram p = buildNestedProgram();
    sccp::Engine engine(p.cfg);
    engine.run();
    const sccp::FoldResult result = engine.result();

    CHECK_CONST(engine, p.outerCond, 0U);
    CHECK_CONST(engine, p.innerCond, 0U);
    CHECK_BOTTOM(engine, p.deadDiv);
    CHECK_CONST(engine, p.returnValue, 10U);

    // Only the reachable entry block's branch is folded; the left block is
    // itself unreachable, so its inner terminator never needs rewriting.
    CHECK(result.foldedBranches.size() == 1U);
    CHECK(std::find(result.unreachableBlocks.begin(),
                    result.unreachableBlocks.end(),
                    p.bLeft) != result.unreachableBlocks.end());
    CHECK(std::find(result.unreachableBlocks.begin(),
                    result.unreachableBlocks.end(),
                    p.bInnerDead) != result.unreachableBlocks.end());
    CHECK(std::find(result.unreachableBlocks.begin(),
                    result.unreachableBlocks.end(),
                    p.bJoin) == result.unreachableBlocks.end());

    const auto before = sccp_test::interpret(p.cfg, {});
    CHECK(!before.trapped);
    CHECK(before.value == 10U);

    sccp::CFG optimized = p.cfg;
    const sccp::ApplyStats stats = sccp::applySccp(optimized, result);
    CHECK(stats.branchesFolded == 1U);
    CHECK(stats.blocksRemoved == result.unreachableBlocks.size());

    const auto after = sccp_test::interpret(optimized, {});
    CHECK(!after.trapped);
    CHECK(after.value == before.value);
}

struct LoopProgram {
    sccp::CFG cfg;
    sccp::Id phiI = sccp::NONE;
    sccp::Id phiSum = sccp::NONE;
    sccp::Id cond = sccp::NONE;
    sccp::Id bHeader = sccp::NONE;
    sccp::Id bLatch = sccp::NONE;
    sccp::Id bExit = sccp::NONE;
};

// Constant trip count: every loop-carried phi must resolve to a constant.
LoopProgram buildConstLoop() {
    LoopProgram p;
    sccp::CFG &cfg = p.cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    p.bHeader = cfg.addBlock("header");
    p.bLatch = cfg.addBlock("latch");
    p.bExit = cfg.addBlock("exit");

    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);
    const sccp::Id one = cfg.makeConst(sccp::Ty::i32, 1U);
    const sccp::Id limit = cfg.makeConst(sccp::Ty::i32, 5U);
    cfg.setJump(entry, p.bHeader);

    p.phiI = cfg.addPhi(p.bHeader, sccp::Ty::i32, "i");
    p.phiSum = cfg.addPhi(p.bHeader, sccp::Ty::i32, "sum");
    p.cond = cfg.addInst(
        p.bHeader, sccp::Ty::i1, sccp::Op::Slt, p.phiI, limit);
    cfg.setBranch(p.bHeader, p.cond, p.bLatch, p.bExit);

    const sccp::Id nextSum = cfg.addInst(
        p.bLatch, sccp::Ty::i32, sccp::Op::Add, p.phiSum, p.phiI);
    const sccp::Id nextI = cfg.addInst(
        p.bLatch, sccp::Ty::i32, sccp::Op::Add, p.phiI, one);
    cfg.setJump(p.bLatch, p.bHeader);

    cfg.addPhiInput(p.phiI, entry, zero);
    cfg.addPhiInput(p.phiI, p.bLatch, nextI);
    cfg.addPhiInput(p.phiSum, entry, zero);
    cfg.addPhiInput(p.phiSum, p.bLatch, nextSum);

    cfg.setReturn(p.bExit, p.phiSum);
    return p;
}

void testConstLoop() {
    LoopProgram p = buildConstLoop();
    sccp::Engine engine(p.cfg);
    engine.run();

    // Standard Wegman-Zadeck SCCP does not unroll loops: a carried
    // induction variable meets distinct entry/back-edge values and so
    // correctly degrades to Bottom; the loop stays fully reachable and no
    // branch is speculatively folded.
    CHECK_BOTTOM(engine, p.phiI);
    CHECK_BOTTOM(engine, p.phiSum);
    CHECK_BOTTOM(engine, p.cond);
    CHECK(engine.result().foldedBranches.empty());
    CHECK(engine.blockReachable(p.bHeader));
    CHECK(engine.blockReachable(p.bLatch));
    CHECK(engine.blockReachable(p.bExit));

    const auto before = sccp_test::interpret(p.cfg, {});
    CHECK(!before.trapped && before.value == 10U);

    sccp::CFG optimized = p.cfg;
    sccp::applySccp(optimized, engine.result());
    const auto after = sccp_test::interpret(optimized, {});
    CHECK(!after.trapped && after.value == 10U);
}

// A loop-carried phi whose back edge feeds the same constant is invariant:
// SCCP keeps it constant even across the back edge, while a genuine
// induction variable on the same header degrades to Bottom.
void testLoopInvariantPhi() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    const sccp::Id header = cfg.addBlock("header");
    const sccp::Id latch = cfg.addBlock("latch");
    const sccp::Id exitBlock = cfg.addBlock("exit");

    const sccp::Id c7 = cfg.makeConst(sccp::Ty::i32, 7U);
    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);
    const sccp::Id one = cfg.makeConst(sccp::Ty::i32, 1U);
    const sccp::Id limit = cfg.makeConst(sccp::Ty::i32, 3U);
    cfg.setJump(entry, header);

    const sccp::Id phiX = cfg.addPhi(header, sccp::Ty::i32, "x");
    const sccp::Id phiI = cfg.addPhi(header, sccp::Ty::i32, "i");
    const sccp::Id cond =
        cfg.addInst(header, sccp::Ty::i1, sccp::Op::Slt, phiI, limit);
    cfg.setBranch(header, cond, latch, exitBlock);

    const sccp::Id nextI =
        cfg.addInst(latch, sccp::Ty::i32, sccp::Op::Add, phiI, one);
    cfg.setJump(latch, header);
    cfg.addPhiInput(phiX, entry, c7);
    cfg.addPhiInput(phiX, latch, phiX);  // Carried unchanged.
    cfg.addPhiInput(phiI, entry, zero);  // Loop runs, so the back edge fires.
    cfg.addPhiInput(phiI, latch, nextI);
    cfg.setReturn(exitBlock, phiX);

    sccp::Engine engine(cfg);
    engine.run();

    CHECK_CONST(engine, phiX, 7U);  // Invariant across the back edge.
    CHECK_BOTTOM(engine, phiI);    // Real induction variable.

    const auto before = sccp_test::interpret(cfg, {});
    CHECK(!before.trapped && before.value == 7U);

    sccp::CFG optimized = cfg;
    sccp::applySccp(optimized, engine.result());
    const auto after = sccp_test::interpret(optimized, {});
    CHECK(!after.trapped && after.value == 7U);
}

// Parameter-driven loop: the back-edge phi must degrade to Bottom while
// straight-line invariants remain constant.
void testParamLoop() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    const sccp::Id header = cfg.addBlock("header");
    const sccp::Id latch = cfg.addBlock("latch");
    const sccp::Id exitBlock = cfg.addBlock("exit");

    const sccp::Id n = cfg.makeParam(sccp::Ty::i32, "n");
    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);
    const sccp::Id one = cfg.makeConst(sccp::Ty::i32, 1U);
    const sccp::Id hundred = cfg.makeConst(sccp::Ty::i32, 100U);
    cfg.setJump(entry, header);

    const sccp::Id phi = cfg.addPhi(header, sccp::Ty::i32, "i");
    const sccp::Id cond =
        cfg.addInst(header, sccp::Ty::i1, sccp::Op::Slt, phi, n);
    cfg.setBranch(header, cond, latch, exitBlock);

    const sccp::Id invariant =
        cfg.addInst(latch, sccp::Ty::i32, sccp::Op::Add, hundred, one);
    const sccp::Id next =
        cfg.addInst(latch, sccp::Ty::i32, sccp::Op::Add, phi, one);
    cfg.setJump(latch, header);
    cfg.addPhiInput(phi, entry, zero);
    cfg.addPhiInput(phi, latch, next);
    cfg.setReturn(exitBlock, invariant);

    sccp::Engine engine(cfg);
    engine.run();

    CHECK_BOTTOM(engine, n);
    CHECK_BOTTOM(engine, phi);
    CHECK_CONST(engine, invariant, 101U);
    CHECK(engine.result().foldedBranches.empty());
    CHECK(engine.result().unreachableBlocks.empty());
}

// A reachable divide-by-zero must produce Bottom in the lattice and a trap
// in the reference interpreter, never a crash or a bogus constant.
void testReachableDivZero() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    const sccp::Id x = cfg.makeParam(sccp::Ty::i32, "x");
    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);
    const sccp::Id quotient =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Udiv, x, zero);
    const sccp::Id safePath =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Add, x, zero);
    cfg.setReturn(entry, quotient);

    sccp::Engine engine(cfg);
    engine.run();
    CHECK_BOTTOM(engine, quotient);
    CHECK_BOTTOM(engine, safePath);

    const auto interpreted = sccp_test::interpret(cfg, {7U});
    CHECK(interpreted.trapped);
}

// Identities stay foldable even when an operand is Bottom:
//   p * 0 == 0, p & 0 == 0, p ^ p == 0, p - p == 0.
void testBottomIdentities() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    const sccp::Id p = cfg.makeParam(sccp::Ty::i32, "p");
    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);

    const sccp::Id mulZero =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Mul, p, zero);
    const sccp::Id andZero =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::And, p, zero);
    const sccp::Id xorSelf =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Xor, p, p);
    const sccp::Id subSelf =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Sub, p, p);
    const sccp::Id orZero =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Or, p, zero);
    const sccp::Id addP =
        cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Add, p, zero);
    cfg.setReturn(entry, mulZero);

    sccp::Engine engine(cfg);
    engine.run();
    CHECK_CONST(engine, mulZero, 0U);
    CHECK_CONST(engine, andZero, 0U);
    CHECK_CONST(engine, xorSelf, 0U);
    CHECK_CONST(engine, subSelf, 0U);
    CHECK_BOTTOM(engine, orZero);  // p | 0 == p, still non-constant.
    CHECK_BOTTOM(engine, addP);
}

// Every recorded cell transition must move up the lattice exactly
// (Top -> Constant -> Bottom), and re-running the engine must be a no-op.
void testMonotonicityAndIdempotence() {
    NestedProgram nested = buildNestedProgram();
    sccp::Engine first(nested.cfg);
    first.run();

    for (const sccp::Transition &transition : first.transitions()) {
        CHECK(sccp::latticeRank(transition.from) <
              sccp::latticeRank(transition.to));
    }

    sccp::Engine second(nested.cfg);
    second.run();
    for (std::size_t id = 0; id < first.cells().size(); ++id) {
        const sccp::Cell &a = first.cells()[id];
        const sccp::Cell &b = second.cells()[id];
        CHECK(a.kind == b.kind);
        if (a.isConstant()) {
            CHECK(a.value == b.value);
        }
    }

    LoopProgram loop = buildConstLoop();
    sccp::Engine loopEngine(loop.cfg);
    loopEngine.run();
    bool sawTopToConstant = false;
    for (const sccp::Transition &transition : loopEngine.transitions()) {
        CHECK(sccp::latticeRank(transition.from) <
              sccp::latticeRank(transition.to));
        if (transition.from == sccp::LV::Top &&
            transition.to == sccp::LV::Constant) {
            sawTopToConstant = true;
        }
    }
    CHECK(sawTopToConstant);
}

// End-to-end equivalence over boundary and pseudo-random inputs: the
// optimized CFG (constants materialized, branches folded, dead blocks cut)
// must return the same value / trap status as the original CFG.
void testEquivalenceFuzz() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    const sccp::Id constSide = cfg.addBlock("const_side");
    const sccp::Id dynCheck = cfg.addBlock("dyn_check");
    const sccp::Id dynTrue = cfg.addBlock("dyn_true");
    const sccp::Id dynFalse = cfg.addBlock("dyn_false");
    const sccp::Id merge = cfg.addBlock("merge");

    const sccp::Id x = cfg.makeParam(sccp::Ty::i32, "x");
    const sccp::Id y = cfg.makeParam(sccp::Ty::i32, "y");
    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0U);
    const sccp::Id one = cfg.makeConst(sccp::Ty::i32, 1U);
    const sccp::Id seven = cfg.makeConst(sccp::Ty::i32, 7U);

    // Always-true condition: 1 == 1.
    const sccp::Id constCond =
        cfg.addInst(entry, sccp::Ty::i1, sccp::Op::Eq, one, one);
    cfg.setBranch(entry, constCond, constSide, dynCheck);

    const sccp::Id sideValue =
        cfg.addInst(constSide, sccp::Ty::i32, sccp::Op::Add, seven, one);
    const sccp::Id dynamicCond =
        cfg.addInst(constSide, sccp::Ty::i1, sccp::Op::Slt, x, y);
    cfg.setBranch(constSide, dynamicCond, dynTrue, dynFalse);

    // dynCheck is unreachable but contains a divide-by-zero: proves that
    // dead trapping code is neither evaluated nor crashes the engine.
    const sccp::Id trapValue = cfg.addInst(
        dynCheck, sccp::Ty::i32, sccp::Op::Sdiv, one, zero);
    cfg.setJump(dynCheck, merge);

    const sccp::Id trueValue =
        cfg.addInst(dynTrue, sccp::Ty::i32, sccp::Op::Sub, x, sideValue);
    cfg.setJump(dynTrue, merge);
    const sccp::Id falseValue =
        cfg.addInst(dynFalse, sccp::Ty::i32, sccp::Op::Xor, y, one);
    cfg.setJump(dynFalse, merge);

    const sccp::Id phi = cfg.addPhi(merge, sccp::Ty::i32, "merged");
    cfg.addPhiInput(phi, dynCheck, trapValue);
    cfg.addPhiInput(phi, dynTrue, trueValue);
    cfg.addPhiInput(phi, dynFalse, falseValue);
    const sccp::Id doubled =
        cfg.addInst(merge, sccp::Ty::i32, sccp::Op::Mul, phi,
                    cfg.makeConst(sccp::Ty::i32, 2U));
    cfg.setReturn(merge, doubled);

    sccp::Engine engine(cfg);
    engine.run();
    const sccp::FoldResult result = engine.result();
    CHECK(!result.foldedBranches.empty());
    CHECK(std::find(result.unreachableBlocks.begin(),
                    result.unreachableBlocks.end(),
                    dynCheck) != result.unreachableBlocks.end());

    sccp::CFG optimized = cfg;
    sccp::applySccp(optimized, result);

    const std::vector<std::int64_t> boundary = {
        0, 1, -1, 7, 8, -8, 2147483647LL, -2147483648LL, 100, -100};
    std::uint32_t rng = 0x12345678U;
    for (int round = 0; round < 64; ++round) {
        std::vector<std::uint64_t> args(2);
        if (round < static_cast<int>(boundary.size())) {
            args[0] = S32(static_cast<std::int32_t>(boundary[round]));
            args[1] = S32(static_cast<std::int32_t>(
                boundary[(round + 3) % boundary.size()]));
        } else {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            args[0] = static_cast<std::uint64_t>(rng);
            args[1] = static_cast<std::uint64_t>(rng ^ 0xDEADBEEFU);
        }
        const auto before = sccp_test::interpret(cfg, args);
        const auto after = sccp_test::interpret(optimized, args);
        CHECK(before.trapped == after.trapped);
        if (!before.trapped) {
            CHECK(before.value == after.value);
        }
    }
}

}  // namespace

int main() {
    testLattice();
    testArithmeticBoundaries();
    testNestedDeadBranches();
    testConstLoop();
    testLoopInvariantPhi();
    testParamLoop();
    testReachableDivZero();
    testBottomIdentities();
    testMonotonicityAndIdempotence();
    testEquivalenceFuzz();

    std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
    return g_failures == 0 ? 0 : 1;
}
