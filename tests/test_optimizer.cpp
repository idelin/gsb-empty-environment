#include "gvn_pre/Interpreter.hpp"
#include "gvn_pre/Optimizer.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace gvnpre;

int g_checkFailures = 0;

#define GVN_CHECK(condition)                                                    \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << "CHECK failed: " #condition << " at " << __FILE__ <<    \
                         ':' << __LINE__ << '\n';                              \
            ++g_checkFailures;                                                  \
        }                                                                       \
    } while (0)

#define GVN_CHECK_EQ(actual, expected)                                           \
    do {                                                                        \
        auto gvn_check_actual = (actual);                                       \
        auto gvn_check_expected = (expected);                                   \
        if (!(gvn_check_actual == gvn_check_expected)) {                       \
            std::cerr << "CHECK_EQ failed: " #actual " != " #expected            \
                      << " (" << gvn_check_actual << " vs "                     \
                      << gvn_check_expected << ") at " << __FILE__ << ':'       \
                      << __LINE__ << '\n';                                       \
            ++g_checkFailures;                                                  \
        }                                                                       \
    } while (0)

template <typename TestFunction>
void runCase(const char* name, TestFunction&& test) {
    std::cout << "RUN  " << name << '\n';
    try {
        test();
        std::cout << "PASS " << name << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        ++g_checkFailures;
    } catch (...) {
        std::cerr << "FAIL " << name << ": unknown exception\n";
        ++g_checkFailures;
    }
}

struct Comparison {
    OptimizeStats stats;
    Interpreter::Result before;
    Interpreter::Result after;
};

Comparison compareOptimization(const Function& source,
                              const std::vector<int64_t>& arguments) {
    Function before = source;
    Function optimized = source;

    Interpreter beforeInterpreter(before);
    Interpreter::Result beforeResult = beforeInterpreter.run(arguments);

    OptimizeStats stats = optimizeFunction(optimized);

    Interpreter afterInterpreter(optimized);
    Interpreter::Result afterResult = afterInterpreter.run(arguments);
    return Comparison{std::move(stats), std::move(beforeResult),
                      std::move(afterResult)};
}

void checkNormalEquivalence(const Comparison& comparison,
                            int64_t expectedValue) {
    GVN_CHECK(!comparison.before.trapped);
    GVN_CHECK(!comparison.after.trapped);
    GVN_CHECK(comparison.before.returned);
    GVN_CHECK(comparison.after.returned);
    GVN_CHECK_EQ(comparison.before.returnValue, expectedValue);
    GVN_CHECK_EQ(comparison.after.returnValue, expectedValue);
}

Function buildScopedGvnIr() {
    Function function;
    function.name = "scoped_gvn";

    const uint32_t entry = function.newBlock("entry");
    const uint32_t left = function.newBlock("left");
    const uint32_t right = function.newBlock("right");
    const uint32_t merge = function.newBlock("merge");

    const uint32_t a = function.addParameter("a");
    const uint32_t b = function.addParameter("b");
    const uint32_t flag = function.addParameter("flag");

    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t one = function.addConst(entry, 1);
    const uint32_t addAb = function.addBinary(entry, Op::Add, a, b);
    function.addBinary(entry, Op::Add, b, a);
    function.addBinary(entry, Op::Mul, a, b);
    function.addBinary(entry, Op::Mul, b, a);
    function.addBinary(entry, Op::Add, zero, one);
    const uint32_t flagCompare =
        function.addBinary(entry, Op::Ne, flag, one);

    function.setConditionalBranch(entry, flagCompare, left, right);
    function.setBranch(left, merge);
    function.setBranch(right, merge);
    function.addPhi(merge, {{addAb, left}, {addAb, right}});
    function.setReturn(merge, addAb);
    function.computeCfg();
    return function;
}

Function buildPartialDiamond() {
    Function function;
    function.name = "partial_diamond";

    const uint32_t entry = function.newBlock("entry");
    const uint32_t left = function.newBlock("left_with_expression");
    const uint32_t right = function.newBlock("right_without_expression");
    const uint32_t merge = function.newBlock("merge");

    const uint32_t x = function.addParameter("x");
    const uint32_t y = function.addParameter("y");
    const uint32_t flag = function.addParameter("flag");

    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t flagCompare =
        function.addBinary(entry, Op::Ne, flag, zero);
    function.setConditionalBranch(entry, flagCompare, left, right);

    const Op operations[4] = {Op::Add, Op::Mul, Op::And, Op::Or};
    for (Op operation : operations) {
        function.addBinary(left, operation, x, y);
    }
    function.setBranch(left, merge);
    function.setBranch(right, merge);

    std::vector<uint32_t> merged;
    for (Op operation : operations) {
        merged.push_back(function.addBinary(merge, operation, x, y));
    }

    uint32_t combined = merged.front();
    for (size_t index = 1; index < merged.size(); ++index) {
        combined = function.addBinary(merge, Op::Add, combined, merged[index]);
    }
    function.setReturn(merge, combined);
    function.computeCfg();
    return function;
}

struct PhiDiamondIr {
    Function function;
    uint32_t left = 0;
    uint32_t right = 0;
    uint32_t merge = 0;
    uint32_t leftValue = 0;
    uint32_t rightValue = 0;
    uint32_t commonValue = 0;
    uint32_t phiResult = 0;
    uint32_t mergedExpression = 0;
    uint32_t leftExpression = 0;
};

PhiDiamondIr buildPhiTranslationDiamond() {
    PhiDiamondIr ir;
    ir.function.name = "phi_translation_diamond";

    const uint32_t entry = ir.function.newBlock("entry");
    ir.left = ir.function.newBlock("left");
    ir.right = ir.function.newBlock("right");
    ir.merge = ir.function.newBlock("merge");

    ir.leftValue = ir.function.addParameter("left_value");
    ir.rightValue = ir.function.addParameter("right_value");
    ir.commonValue = ir.function.addParameter("common");
    const uint32_t flag = ir.function.addParameter("flag");
    const uint32_t zero = ir.function.addConst(entry, 0);
    const uint32_t flagCompare =
        ir.function.addBinary(entry, Op::Ne, flag, zero);
    ir.function.setConditionalBranch(entry, flagCompare, ir.left, ir.right);

    ir.leftExpression =
        ir.function.addBinary(ir.left, Op::Add, ir.leftValue, ir.commonValue);
    ir.function.setBranch(ir.left, ir.merge);
    ir.function.setBranch(ir.right, ir.merge);

    ir.phiResult = ir.function.addPhi(
        ir.merge,
        {{ir.leftValue, ir.left}, {ir.rightValue, ir.right}});
    ir.mergedExpression = ir.function.addBinary(
        ir.merge, Op::Add, ir.phiResult, ir.commonValue);
    ir.function.setReturn(ir.merge, ir.mergedExpression);
    ir.function.computeCfg();
    return ir;
}

Function buildGuardedDivisionDiamond() {
    Function function;
    function.name = "guarded_division_diamond";

    const uint32_t entry = function.newBlock("guard_entry");
    const uint32_t guarded = function.newBlock("guarded_region");
    const uint32_t error = function.newBlock("division_zero_error");
    const uint32_t left = function.newBlock("left_division");
    const uint32_t right = function.newBlock("right_no_division");
    const uint32_t merge = function.newBlock("merge_division");

    const uint32_t numerator = function.addParameter("numerator");
    const uint32_t denominator = function.addParameter("denominator");
    const uint32_t flag = function.addParameter("flag");

    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t nonzeroGuard =
        function.addBinary(entry, Op::Ne, denominator, zero);
    function.setConditionalBranch(entry, nonzeroGuard, guarded, error);

    const uint32_t errorValue = function.addConst(error, -1);
    function.setReturn(error, errorValue);

    const uint32_t flagZero = zero;
    const uint32_t flagCompare =
        function.addBinary(guarded, Op::Ne, flag, flagZero);
    function.setConditionalBranch(guarded, flagCompare, left, right);

    function.addBinary(left, Op::Div, numerator, denominator);
    function.setBranch(left, merge);
    function.setBranch(right, merge);

    const uint32_t mergedDivision =
        function.addBinary(merge, Op::Div, numerator, denominator);
    function.setReturn(merge, mergedDivision);
    function.computeCfg();
    return function;
}

Function buildUnguardedDivisionDiamond() {
    Function function;
    function.name = "unguarded_division_diamond";

    const uint32_t entry = function.newBlock("entry");
    const uint32_t left = function.newBlock("left_division");
    const uint32_t right = function.newBlock("right_no_division");
    const uint32_t merge = function.newBlock("merge_division");

    const uint32_t numerator = function.addParameter("numerator");
    const uint32_t denominator = function.addParameter("denominator");
    const uint32_t flag = function.addParameter("flag");

    const uint32_t one = function.addConst(entry, 1);
    const uint32_t flagCompare =
        function.addBinary(entry, Op::Ne, flag, one);
    function.setConditionalBranch(entry, flagCompare, left, right);

    function.addBinary(left, Op::Div, numerator, denominator);
    function.setBranch(left, merge);
    function.setBranch(right, merge);

    const uint32_t mergedDivision =
        function.addBinary(merge, Op::Div, numerator, denominator);
    function.setReturn(merge, mergedDivision);
    function.computeCfg();
    return function;
}

Function buildLoopInvariantGvn() {
    Function function;
    function.name = "loop_invariant_gvn";

    const uint32_t entry = function.newBlock("entry_preheader");
    const uint32_t header = function.newBlock("loop_header");
    const uint32_t body = function.newBlock("loop_body_latch");
    const uint32_t exit = function.newBlock("loop_exit");

    const uint32_t limit = function.addParameter("n");
    const uint32_t a = function.addParameter("a");
    const uint32_t b = function.addParameter("b");

    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t one = function.addConst(entry, 1);
    const uint32_t invariantAdd = function.addBinary(entry, Op::Add, a, b);
    const uint32_t invariantMul = function.addBinary(entry, Op::Mul, a, b);
    const uint32_t invariantAnd = function.addBinary(entry, Op::And, a, b);
    const uint32_t invariantOr = function.addBinary(entry, Op::Or, a, b);
    function.setBranch(entry, header);

    const uint32_t induction = function.newValue();
    const uint32_t accumulator = function.newValue();
    Phi inductionPhi;
    inductionPhi.result = induction;
    inductionPhi.incoming = {{zero, entry}, {kInvalidId, body}};
    function.block(header).phis.push_back(std::move(inductionPhi));
    Phi accumulatorPhi;
    accumulatorPhi.result = accumulator;
    accumulatorPhi.incoming = {{zero, entry}, {kInvalidId, body}};
    function.block(header).phis.push_back(std::move(accumulatorPhi));

    const uint32_t done = function.addBinary(header, Op::Ne, induction, limit);
    function.setConditionalBranch(header, done, body, exit);

    const uint32_t redundantAdd = function.addBinary(body, Op::Add, a, b);
    const uint32_t redundantMul = function.addBinary(body, Op::Mul, a, b);
    const uint32_t redundantAnd = function.addBinary(body, Op::And, a, b);
    const uint32_t redundantOr = function.addBinary(body, Op::Or, a, b);

    uint32_t payload =
        function.addBinary(body, Op::Add, redundantAdd, redundantMul);
    payload = function.addBinary(body, Op::Add, payload, redundantAnd);
    payload = function.addBinary(body, Op::Add, payload, redundantOr);
    const uint32_t nextAccumulator =
        function.addBinary(body, Op::Add, accumulator, payload);
    const uint32_t nextInduction =
        function.addBinary(body, Op::Add, induction, one);
    function.setBranch(body, header);

    function.setReturn(exit, accumulator);
    for (Phi& phi : function.block(header).phis) {
        if (phi.result == induction) {
            phi.incoming[1].value = nextInduction;
        } else if (phi.result == accumulator) {
            phi.incoming[1].value = nextAccumulator;
        }
    }
    function.computeCfg();
    GVN_CHECK_EQ(invariantAdd != kInvalidId, true);
    GVN_CHECK_EQ(invariantMul != kInvalidId, true);
    GVN_CHECK_EQ(invariantAnd != kInvalidId, true);
    GVN_CHECK_EQ(invariantOr != kInvalidId, true);
    return function;
}

Function buildLoopPartialRedundancy() {
    Function function;
    function.name = "loop_partial_redundancy";

    const uint32_t entry = function.newBlock("entry");
    const uint32_t header = function.newBlock("loop_header");
    const uint32_t body = function.newBlock("loop_condition_body");
    const uint32_t computeArm = function.newBlock("compute_arm");
    const uint32_t skipArm = function.newBlock("skip_arm");
    const uint32_t merge = function.newBlock("loop_merge_latch");
    const uint32_t exit = function.newBlock("loop_exit");

    const uint32_t limit = function.addParameter("n");
    const uint32_t a = function.addParameter("a");
    const uint32_t b = function.addParameter("b");

    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t one = function.addConst(entry, 1);
    function.setBranch(entry, header);

    const uint32_t induction = function.newValue();
    const uint32_t accumulator = function.newValue();
    Phi inductionPhi;
    inductionPhi.result = induction;
    inductionPhi.incoming = {{zero, entry}, {kInvalidId, merge}};
    function.block(header).phis.push_back(std::move(inductionPhi));
    Phi accumulatorPhi;
    accumulatorPhi.result = accumulator;
    accumulatorPhi.incoming = {{zero, entry}, {kInvalidId, merge}};
    function.block(header).phis.push_back(std::move(accumulatorPhi));

    const uint32_t done = function.addBinary(header, Op::Ne, induction, limit);
    function.setConditionalBranch(header, done, body, exit);

    const uint32_t parity = function.addBinary(body, Op::And, induction, one);
    const uint32_t odd = function.addBinary(body, Op::Ne, parity, zero);
    function.setConditionalBranch(body, odd, computeArm, skipArm);

    const Op operations[4] = {Op::Add, Op::Mul, Op::And, Op::Or};
    for (Op operation : operations) {
        function.addBinary(computeArm, operation, a, b);
    }
    function.setBranch(computeArm, merge);
    function.setBranch(skipArm, merge);

    std::vector<uint32_t> merged;
    for (Op operation : operations) {
        merged.push_back(function.addBinary(merge, operation, a, b));
    }
    uint32_t payload = merged.front();
    for (size_t index = 1; index < merged.size(); ++index) {
        payload = function.addBinary(merge, Op::Add, payload, merged[index]);
    }
    const uint32_t nextAccumulator =
        function.addBinary(merge, Op::Add, accumulator, payload);
    const uint32_t nextInduction =
        function.addBinary(merge, Op::Add, induction, one);
    function.setBranch(merge, header);

    function.setReturn(exit, accumulator);
    for (Phi& phi : function.block(header).phis) {
        if (phi.result == induction) {
            phi.incoming[1].value = nextInduction;
        } else if (phi.result == accumulator) {
            phi.incoming[1].value = nextAccumulator;
        }
    }
    function.computeCfg();
    return function;
}

Function buildLoopCarriedPhiPreIr() {
    Function function;
    function.name = "loop_carried_phi_pre";

    const uint32_t entry = function.newBlock("preheader");
    const uint32_t header = function.newBlock("loop_header");
    const uint32_t body = function.newBlock("body_latch");
    const uint32_t exit = function.newBlock("loop_exit");

    const uint32_t limit = function.addParameter("n");
    const uint32_t base = function.addParameter("base");
    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t one = function.addConst(entry, 1);
    function.addBinary(entry, Op::Add, zero, base);
    function.setBranch(entry, header);

    const uint32_t induction = function.newValue();
    const uint32_t accumulator = function.newValue();
    Phi inductionPhi;
    inductionPhi.result = induction;
    inductionPhi.incoming = {{zero, entry}, {kInvalidId, body}};
    function.block(header).phis.push_back(std::move(inductionPhi));
    Phi accumulatorPhi;
    accumulatorPhi.result = accumulator;
    accumulatorPhi.incoming = {{zero, entry}, {kInvalidId, body}};
    function.block(header).phis.push_back(std::move(accumulatorPhi));

    const uint32_t carriedExpression =
        function.addBinary(header, Op::Add, induction, base);
    const uint32_t done = function.addBinary(header, Op::Ne, induction, limit);
    function.setConditionalBranch(header, done, body, exit);

    const uint32_t nextInduction =
        function.addBinary(body, Op::Add, induction, one);
    const uint32_t nextAccumulator =
        function.addBinary(body, Op::Add, accumulator, carriedExpression);
    function.setBranch(body, header);
    function.setReturn(exit, accumulator);

    for (Phi& phi : function.block(header).phis) {
        if (phi.result == induction) {
            phi.incoming[1].value = nextInduction;
        } else if (phi.result == accumulator) {
            phi.incoming[1].value = nextAccumulator;
        }
    }
    function.computeCfg();
    return function;
}

Function buildConditionalEdgeSplitIr() {
    Function function;
    function.name = "conditional_edge_split";

    const uint32_t entry = function.newBlock("entry");
    const uint32_t pending = function.newBlock("pending_conditional");
    const uint32_t arm = function.newBlock("available_arm");
    const uint32_t cold = function.newBlock("cold_return");
    const uint32_t merge = function.newBlock("merge");

    const uint32_t x = function.addParameter("x");
    const uint32_t y = function.addParameter("y");
    const uint32_t outer = function.addParameter("outer");
    const uint32_t inner = function.addParameter("inner");
    const uint32_t zero = function.addConst(entry, 0);

    const uint32_t outerCompare =
        function.addBinary(entry, Op::Ne, outer, zero);
    function.setConditionalBranch(entry, outerCompare, pending, arm);

    const uint32_t innerCompare =
        function.addBinary(pending, Op::Ne, inner, zero);
    function.setConditionalBranch(pending, innerCompare, merge, cold);

    const uint32_t coldValue = function.addConst(cold, -7);
    function.setReturn(cold, coldValue);

    function.addBinary(arm, Op::Add, x, y);
    function.setBranch(arm, merge);

    const uint32_t mergedAdd = function.addBinary(merge, Op::Add, x, y);
    function.setReturn(merge, mergedAdd);
    function.computeCfg();
    return function;
}

void testScopedGvn() {
    Function ir = buildScopedGvnIr();
    const size_t entryInstructionsBefore = ir.block(0).instructions.size();

    GvnReport report = runScopedGvn(ir);
    GVN_CHECK(report.changed);
    GVN_CHECK_EQ(report.identityPhis, 1U);
    GVN_CHECK_EQ(report.constantFolds, 1U);
    GVN_CHECK(report.replacements >= 4U);
    GVN_CHECK(ir.block(0).instructions.size() < entryInstructionsBefore);

    const ExprKey addKey = makeKey(Op::Add, {0U, 1U});
    GVN_CHECK(report.availOut[0].find(addKey) != report.availOut[0].end());
    const ExprKey mulKey = makeKey(Op::Mul, {0U, 1U});
    GVN_CHECK(report.availOut[0].find(mulKey) != report.availOut[0].end());

    Interpreter interpreter(ir);
    Interpreter::Result result =
        interpreter.run(std::vector<int64_t>{2, 3, 1});
    GVN_CHECK(!result.trapped);
    GVN_CHECK(result.returned);
    GVN_CHECK_EQ(result.returnValue, 5);

    Comparison comparison =
        compareOptimization(buildScopedGvnIr(), {4, 5, 0});
    checkNormalEquivalence(comparison, 9);
    GVN_CHECK(comparison.stats.gvnReplacements >= 4U);
}

void testAnticipationAndPhiTranslation() {
    Function diamond = buildPartialDiamond();
    GvnReport gvn = runScopedGvn(diamond);
    AnticipationReport antic = computeAnticipation(diamond);

    const ExprKey addKey = makeKey(Op::Add, {0U, 1U});
    GVN_CHECK(gvn.availOut[1].find(addKey) != gvn.availOut[1].end());
    GVN_CHECK(gvn.availOut[2].find(addKey) == gvn.availOut[2].end());
    GVN_CHECK(antic.anticIn[3].find(addKey) != antic.anticIn[3].end());
    GVN_CHECK(antic.anticOut[1].find(addKey) != antic.anticOut[1].end());
    GVN_CHECK(antic.anticOut[2].find(addKey) != antic.anticOut[2].end());

    PhiDiamondIr phiIr = buildPhiTranslationDiamond();
    AnticipationReport phiAntic = computeAnticipation(phiIr.function);
    const ExprKey mergedKey =
        makeKey(Op::Add, {phiIr.phiResult, phiIr.commonValue});
    GVN_CHECK(phiAntic.anticIn[phiIr.merge].find(mergedKey) !=
              phiAntic.anticIn[phiIr.merge].end());

    const ExprKey leftTranslated =
        makeKey(Op::Add, {phiIr.leftValue, phiIr.commonValue});
    const ExprKey rightTranslated =
        makeKey(Op::Add, {phiIr.rightValue, phiIr.commonValue});
    GVN_CHECK(phiAntic.anticOut[phiIr.left].find(leftTranslated) !=
              phiAntic.anticOut[phiIr.left].end());
    GVN_CHECK(phiAntic.anticOut[phiIr.right].find(rightTranslated) !=
              phiAntic.anticOut[phiIr.right].end());

    Comparison leftPath = compareOptimization(
        buildPhiTranslationDiamond().function, {10, 20, 5, 1});
    checkNormalEquivalence(leftPath, 15);
    GVN_CHECK_EQ(leftPath.stats.preRewrites, 1U);
    GVN_CHECK_EQ(leftPath.stats.insertedExpressions, 1U);
    GVN_CHECK_EQ(leftPath.stats.newPhis, 1U);
    GVN_CHECK_EQ(leftPath.after.ordinaryInstructions,
                 leftPath.before.ordinaryInstructions - 1U);

    Comparison rightPath = compareOptimization(
        buildPhiTranslationDiamond().function, {10, 20, 5, 0});
    checkNormalEquivalence(rightPath, 25);
    GVN_CHECK_EQ(rightPath.after.ordinaryInstructions,
                 rightPath.before.ordinaryInstructions);
}

void testPartialDiamond() {
    const int64_t inputs[3][2] = {{3, 5}, {6, 3}, {0, 0}};
    const int64_t expected[3] = {31, 36, 0};

    for (size_t caseIndex = 0; caseIndex < 3; ++caseIndex) {
        for (int64_t flag = 0; flag <= 1; ++flag) {
            Comparison comparison = compareOptimization(
                buildPartialDiamond(),
                {inputs[caseIndex][0], inputs[caseIndex][1], flag});
            checkNormalEquivalence(comparison, expected[caseIndex]);
            GVN_CHECK_EQ(comparison.stats.preRewrites, 4U);
            GVN_CHECK_EQ(comparison.stats.insertedExpressions, 4U);
            GVN_CHECK_EQ(comparison.stats.newPhis, 4U);
        }
    }

    Comparison hot = compareOptimization(buildPartialDiamond(), {3, 5, 1});
    GVN_CHECK(hot.after.ordinaryInstructions < hot.before.ordinaryInstructions);
    GVN_CHECK_EQ(hot.before.ordinaryInstructions -
                     hot.after.ordinaryInstructions,
                 4U);
    std::cout << "  partial diamond dynamic ordinary instructions: before="
              << hot.before.ordinaryInstructions
              << " after=" << hot.after.ordinaryInstructions << '\n';

    Comparison cold = compareOptimization(buildPartialDiamond(), {3, 5, 0});
    GVN_CHECK_EQ(cold.before.ordinaryInstructions,
                 cold.after.ordinaryInstructions);
}

void testConditionalEdgeSplit() {
    Comparison availableArm =
        compareOptimization(buildConditionalEdgeSplitIr(), {2, 3, 0, 1});
    checkNormalEquivalence(availableArm, 5);
    GVN_CHECK_EQ(availableArm.stats.splitEdges, 1U);

    Comparison splitEdge =
        compareOptimization(buildConditionalEdgeSplitIr(), {2, 3, 1, 1});
    checkNormalEquivalence(splitEdge, 5);
    GVN_CHECK_EQ(splitEdge.stats.splitEdges, 1U);
    GVN_CHECK_EQ(splitEdge.stats.preRewrites, 1U);
    GVN_CHECK_EQ(splitEdge.stats.insertedExpressions, 1U);
    GVN_CHECK_EQ(splitEdge.stats.newPhis, 1U);

    Comparison coldPath =
        compareOptimization(buildConditionalEdgeSplitIr(), {2, 3, 1, 0});
    checkNormalEquivalence(coldPath, -7);
    GVN_CHECK_EQ(coldPath.after.returnValue, -7);
}

void testGuardedDivision() {
    Comparison nonzeroLeft = compareOptimization(
        buildGuardedDivisionDiamond(), {42, 2, 1});
    checkNormalEquivalence(nonzeroLeft, 21);
    GVN_CHECK_EQ(nonzeroLeft.stats.preRewrites, 1U);
    GVN_CHECK_EQ(nonzeroLeft.stats.unsafeDivisionSkips, 0U);
    GVN_CHECK_EQ(nonzeroLeft.before.countOp("div"), 2U);
    GVN_CHECK_EQ(nonzeroLeft.after.countOp("div"), 1U);

    Comparison nonzeroRight = compareOptimization(
        buildGuardedDivisionDiamond(), {42, 2, 0});
    checkNormalEquivalence(nonzeroRight, 21);
    GVN_CHECK_EQ(nonzeroRight.before.countOp("div"), 1U);
    GVN_CHECK_EQ(nonzeroRight.after.countOp("div"), 1U);

    Comparison zeroDenominator = compareOptimization(
        buildGuardedDivisionDiamond(), {42, 0, 1});
    checkNormalEquivalence(zeroDenominator, -1);
    GVN_CHECK_EQ(zeroDenominator.before.countOp("div"), 0U);
    GVN_CHECK_EQ(zeroDenominator.after.countOp("div"), 0U);

    Comparison zeroOtherFlag = compareOptimization(
        buildGuardedDivisionDiamond(), {42, 0, 0});
    checkNormalEquivalence(zeroOtherFlag, -1);
}

void testUnguardedDivisionIsNotMoved() {
    Function source = buildUnguardedDivisionDiamond();
    Function optimized = source;
    Interpreter before(source);
    Interpreter::Result beforeNonZero =
        before.run(std::vector<int64_t>{42, 2, 1});
    OptimizeStats stats = optimizeFunction(optimized);
    Interpreter after(optimized);
    Interpreter::Result afterNonZero =
        after.run(std::vector<int64_t>{42, 2, 1});

    GVN_CHECK(!beforeNonZero.trapped);
    GVN_CHECK(!afterNonZero.trapped);
    GVN_CHECK_EQ(beforeNonZero.returnValue, 21);
    GVN_CHECK_EQ(afterNonZero.returnValue, 21);
    GVN_CHECK_EQ(stats.preRewrites, 0U);
    GVN_CHECK(stats.unsafeDivisionSkips >= 1U);

    Interpreter beforeZero(source);
    Interpreter::Result beforeZeroResult =
        beforeZero.run(std::vector<int64_t>{42, 0, 1});
    Interpreter afterZero(optimized);
    Interpreter::Result afterZeroResult =
        afterZero.run(std::vector<int64_t>{42, 0, 1});
    GVN_CHECK(beforeZeroResult.trapped);
    GVN_CHECK(afterZeroResult.trapped);
    GVN_CHECK_EQ(beforeZeroResult.trapReason, "division by zero");
    GVN_CHECK_EQ(afterZeroResult.trapReason, "division by zero");
}

void testLoopGvn() {
    const int64_t limits[] = {0, 1, 2, 4, 7};
    for (int64_t limit : limits) {
        Comparison comparison = compareOptimization(
            buildLoopInvariantGvn(), {limit, 3, 5});
        checkNormalEquivalence(comparison, 31 * limit);
        GVN_CHECK_EQ(comparison.stats.preRewrites, 0U);
        GVN_CHECK(comparison.stats.gvnReplacements >= 4U);
        GVN_CHECK(comparison.after.allIRInstructions() <=
                  comparison.before.allIRInstructions());
    }

    Comparison hot = compareOptimization(buildLoopInvariantGvn(), {4, 3, 5});
    GVN_CHECK_EQ(hot.before.ordinaryInstructions -
                     hot.after.ordinaryInstructions,
                 16U);
    GVN_CHECK_EQ(hot.before.allIRInstructions() -
                     hot.after.allIRInstructions(),
                 16U);
    std::cout << "  loop GVN dynamic instructions: before="
              << hot.before.allIRInstructions()
              << " after=" << hot.after.allIRInstructions() << '\n';
}

void testLoopPartialRedundancy() {
    const int64_t limits[] = {0, 1, 2, 4, 5, 8};
    for (int64_t limit : limits) {
        Comparison comparison = compareOptimization(
            buildLoopPartialRedundancy(), {limit, 3, 5});
        checkNormalEquivalence(comparison, 31 * limit);
        GVN_CHECK_EQ(comparison.stats.preRewrites, 4U);
        GVN_CHECK_EQ(comparison.stats.insertedExpressions, 4U);
        GVN_CHECK_EQ(comparison.stats.newPhis, 4U);
        GVN_CHECK(!comparison.after.trapped);
        GVN_CHECK(comparison.after.ordinaryInstructions <=
                  comparison.before.ordinaryInstructions);
    }

    Comparison hot =
        compareOptimization(buildLoopPartialRedundancy(), {4, 3, 5});
    GVN_CHECK_EQ(hot.before.returnValue, 124);
    GVN_CHECK_EQ(hot.after.returnValue, 124);
    GVN_CHECK_EQ(hot.before.ordinaryInstructions -
                     hot.after.ordinaryInstructions,
                 8U);
    GVN_CHECK(hot.after.ordinaryInstructions <
              hot.before.ordinaryInstructions);
    GVN_CHECK(hot.stats.loopInsertions >= 4U);
    std::cout << "  loop PRE dynamic ordinary instructions: before="
              << hot.before.ordinaryInstructions
              << " after=" << hot.after.ordinaryInstructions << '\n';
}

void testLoopCarriedPhiPre() {
    const int64_t limits[] = {0, 1, 2, 4, 8};
    for (int64_t limit : limits) {
        Comparison comparison = compareOptimization(
            buildLoopCarriedPhiPreIr(), {limit, 2});
        const int64_t expected =
            (limit * (limit - 1)) / 2 + 2 * limit;
        checkNormalEquivalence(comparison, expected);
        GVN_CHECK_EQ(comparison.stats.preRewrites, 1U);
        GVN_CHECK_EQ(comparison.stats.insertedExpressions, 1U);
        GVN_CHECK_EQ(comparison.stats.newPhis, 1U);
        GVN_CHECK(comparison.stats.loopInsertions >= 1U);
        GVN_CHECK(comparison.after.ordinaryInstructions <=
                  comparison.before.ordinaryInstructions);
    }

    Comparison hot =
        compareOptimization(buildLoopCarriedPhiPreIr(), {4, 2});
    checkNormalEquivalence(hot, 14);
    GVN_CHECK_EQ(hot.before.ordinaryInstructions -
                     hot.after.ordinaryInstructions,
                 1U);
    std::cout << "  loop-carried phi PRE ordinary instructions: before="
              << hot.before.ordinaryInstructions
              << " after=" << hot.after.ordinaryInstructions << '\n';
}

void testRandomLikeInputs() {
    const int64_t xs[] = {1, 2, 7, 15, 16};
    const int64_t ys[] = {1, 3, 8, 15, 16};
    for (int64_t x : xs) {
        for (int64_t y : ys) {
            const int64_t expected =
                (x + y) + (x * y) + (x & y) + (x | y);
            for (int64_t flag = 0; flag <= 1; ++flag) {
                Comparison comparison = compareOptimization(
                    buildPartialDiamond(), {x, y, flag});
                checkNormalEquivalence(comparison, expected);
            }

            Comparison phiComparison = compareOptimization(
                buildPhiTranslationDiamond().function, {x, y, y + 1, 1});
            checkNormalEquivalence(phiComparison, x + (y + 1));
        }
    }
}

} // namespace

int main() {
    runCase("scoped hash GVN, folding and identity phi", testScopedGvn);
    runCase("anticipation sets and phi translation",
            testAnticipationAndPhiTranslation);
    runCase("complex partial diamond PRE", testPartialDiamond);
    runCase("conditional edge splitting", testConditionalEdgeSplit);
    runCase("division zero guard safety", testGuardedDivision);
    runCase("unguarded division remains unmoved",
            testUnguardedDivisionIsNotMoved);
    runCase("loop invariant GVN", testLoopGvn);
    runCase("loop partial redundancy PRE", testLoopPartialRedundancy);
    runCase("loop-carried phi translation PRE", testLoopCarriedPhiPre);
    runCase("deterministic multi-input semantic matrix",
            testRandomLikeInputs);

    if (g_checkFailures == 0) {
        std::cout << "\nAll GVN-PRE tests passed.\n";
        return 0;
    }
    std::cerr << "\n" << g_checkFailures << " check(s) failed.\n";
    return 1;
}
