#pragma once

#include "gvn_pre/IR.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gvnpre {

using AvailableValues =
    std::unordered_map<ExprKey, uint32_t, ExprKeyHash>;
using ExpressionSet =
    std::unordered_set<ExprKey, ExprKeyHash>;

struct DominatorInfo {
    std::vector<uint32_t> immediateDominator;
    std::vector<std::vector<uint32_t>> children;
    std::vector<uint32_t> preorder;
    std::vector<std::vector<bool>> dominatesBit;

    bool dominates(uint32_t ancestor, uint32_t descendant) const;
};

struct GvnReport {
    bool changed = false;
    size_t replacements = 0;
    size_t constantFolds = 0;
    size_t identityPhis = 0;
    DominatorInfo dominators;
    std::vector<AvailableValues> availOut;
};

struct AnticipationReport {
    std::vector<ExpressionSet> anticIn;
    std::vector<ExpressionSet> anticOut;
    std::vector<std::vector<ExprKey>> localExpressions;
};

struct PreRewriteReport {
    bool changed = false;
    size_t rewrites = 0;
    size_t insertedExpressions = 0;
    size_t newPhis = 0;
    size_t splitEdges = 0;
    size_t unsafeDivisionSkips = 0;
    size_t loopInsertions = 0;
};

struct OptimizeStats {
    bool changed = false;
    uint64_t iterations = 0;
    size_t gvnReplacements = 0;
    size_t constantFolds = 0;
    size_t identityPhis = 0;
    size_t preRewrites = 0;
    size_t insertedExpressions = 0;
    size_t newPhis = 0;
    size_t splitEdges = 0;
    size_t unsafeDivisionSkips = 0;
    size_t loopInsertions = 0;
    std::vector<AvailableValues> availOut;
    std::vector<ExpressionSet> anticIn;
    std::vector<ExpressionSet> anticOut;
};

DominatorInfo computeDominators(const Function& function);

GvnReport runScopedGvn(Function& function);

AnticipationReport computeAnticipation(const Function& function);

OptimizeStats optimizeFunction(Function& function);

} // namespace gvnpre
