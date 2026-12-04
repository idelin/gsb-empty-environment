#include "gvn_pre/Interpreter.hpp"
#include "gvn_pre/Optimizer.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

using namespace gvnpre;

namespace {

Function buildPartialDiamond() {
    Function function;
    function.name = "embedding_example";

    const uint32_t entry = function.newBlock("entry");
    const uint32_t left = function.newBlock("left");
    const uint32_t right = function.newBlock("right");
    const uint32_t merge = function.newBlock("merge");

    const uint32_t x = function.addParameter("x");
    const uint32_t y = function.addParameter("y");
    const uint32_t flag = function.addParameter("flag");
    const uint32_t zero = function.addConst(entry, 0);
    const uint32_t flagCompare =
        function.addBinary(entry, Op::Ne, flag, zero);
    function.setConditionalBranch(entry, flagCompare, left, right);

    function.addBinary(left, Op::Add, x, y);
    function.addBinary(left, Op::Mul, x, y);
    function.setBranch(left, merge);
    function.setBranch(right, merge);

    const uint32_t addAtMerge = function.addBinary(merge, Op::Add, x, y);
    const uint32_t mulAtMerge = function.addBinary(merge, Op::Mul, x, y);
    const uint32_t combined =
        function.addBinary(merge, Op::Add, addAtMerge, mulAtMerge);
    function.setReturn(merge, combined);
    function.computeCfg();
    return function;
}

} // namespace

int main() {
    Function optimized = buildPartialDiamond();
    Function original = optimized;
    const std::vector<int64_t> arguments{3, 5, 1};

    Interpreter originalInterpreter(original);
    const Interpreter::Result before = originalInterpreter.run(arguments);

    const OptimizeStats stats = optimizeFunction(optimized);

    Interpreter optimizedInterpreter(optimized);
    const Interpreter::Result after = optimizedInterpreter.run(arguments);

    std::cout << "before return=" << before.returnValue
              << " ordinary instructions=" << before.ordinaryInstructions
              << '\n';
    std::cout << "after  return=" << after.returnValue
              << " ordinary instructions=" << after.ordinaryInstructions
              << '\n';
    std::cout << "PRE rewrites=" << stats.preRewrites
              << " inserted=" << stats.insertedExpressions
              << " new phis=" << stats.newPhis << '\n';

    if (before.trapped || after.trapped ||
        before.returnValue != after.returnValue ||
        after.ordinaryInstructions >= before.ordinaryInstructions) {
        std::cerr << "example verification failed\n";
        return 1;
    }
    return 0;
}
