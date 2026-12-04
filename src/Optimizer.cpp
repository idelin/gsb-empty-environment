#include "gvn_pre/Optimizer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gvnpre {

bool DominatorInfo::dominates(uint32_t ancestor, uint32_t descendant) const {
    if (ancestor >= dominatesBit.size() || descendant >= dominatesBit.size()) {
        return false;
    }
    return dominatesBit[static_cast<size_t>(ancestor)]
               [static_cast<size_t>(descendant)];
}

DominatorInfo computeDominators(const Function& function) {
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    DominatorInfo info;
    info.immediateDominator.assign(blockCount, kInvalidId);
    info.children.assign(blockCount, {});
    info.dominatesBit.assign(
        blockCount, std::vector<bool>(static_cast<size_t>(blockCount), false));

    if (blockCount == 0) {
        return info;
    }

    const uint32_t entry = function.entryBlock();
    std::vector<bool> reachable(static_cast<size_t>(blockCount), false);
    std::vector<uint32_t> reachabilityStack;
    reachable[static_cast<size_t>(entry)] = true;
    reachabilityStack.push_back(entry);
    while (!reachabilityStack.empty()) {
        const uint32_t block = reachabilityStack.back();
        reachabilityStack.pop_back();
        for (uint32_t successor : function.successors(block)) {
            if (successor < blockCount &&
                !reachable[static_cast<size_t>(successor)]) {
                reachable[static_cast<size_t>(successor)] = true;
                reachabilityStack.push_back(successor);
            }
        }
    }

    std::vector<std::vector<bool>> dominators(
        blockCount, std::vector<bool>(static_cast<size_t>(blockCount), false));
    dominators[static_cast<size_t>(entry)][static_cast<size_t>(entry)] = true;
    for (uint32_t block = 1; block < blockCount; ++block) {
        if (reachable[static_cast<size_t>(block)]) {
            dominators[static_cast<size_t>(block)].assign(
                static_cast<size_t>(blockCount), true);
        }
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t block = 0; block < blockCount; ++block) {
            if (block == entry || !reachable[static_cast<size_t>(block)]) {
                continue;
            }

            const Block& current = function.block(block);
            std::vector<bool> next(
                static_cast<size_t>(blockCount), true);
            bool firstPredecessor = true;
            for (uint32_t predecessor : current.predecessors) {
                if (predecessor >= blockCount ||
                    !reachable[static_cast<size_t>(predecessor)]) {
                    continue;
                }
                if (firstPredecessor) {
                    next = dominators[static_cast<size_t>(predecessor)];
                    firstPredecessor = false;
                } else {
                    for (uint32_t index = 0; index < blockCount; ++index) {
                        next[static_cast<size_t>(index)] =
                            next[static_cast<size_t>(index)] &&
                            dominators[static_cast<size_t>(predecessor)]
                                      [static_cast<size_t>(index)];
                    }
                }
            }
            next[static_cast<size_t>(block)] = true;

            if (next != dominators[static_cast<size_t>(block)]) {
                dominators[static_cast<size_t>(block)] = std::move(next);
                changed = true;
            }
        }
    }

    for (uint32_t block = 0; block < blockCount; ++block) {
        if (block == entry || !reachable[static_cast<size_t>(block)]) {
            continue;
        }
        uint32_t immediate = kInvalidId;
        size_t immediateDominatorSetSize = 0;
        for (uint32_t candidate = 0; candidate < blockCount; ++candidate) {
            if (candidate == block ||
                !dominators[static_cast<size_t>(block)]
                    [static_cast<size_t>(candidate)]) {
                continue;
            }
            size_t setSize = 0;
            for (uint32_t index = 0; index < blockCount; ++index) {
                if (dominators[static_cast<size_t>(candidate)]
                              [static_cast<size_t>(index)]) {
                    ++setSize;
                }
            }
            if (immediate == kInvalidId ||
                setSize > immediateDominatorSetSize) {
                immediate = candidate;
                immediateDominatorSetSize = setSize;
            }
        }
        info.immediateDominator[static_cast<size_t>(block)] = immediate;
        if (immediate != kInvalidId) {
            info.children[static_cast<size_t>(immediate)].push_back(block);
        }
    }

    for (auto& children : info.children) {
        std::sort(children.begin(), children.end());
    }

    std::vector<uint32_t> treeStack;
    treeStack.push_back(entry);
    while (!treeStack.empty()) {
        const uint32_t block = treeStack.back();
        treeStack.pop_back();
        info.preorder.push_back(block);
        const auto& children = info.children[static_cast<size_t>(block)];
        for (auto iterator = children.rbegin(); iterator != children.rend();
             ++iterator) {
            treeStack.push_back(*iterator);
        }
    }

    info.dominatesBit = std::move(dominators);
    return info;
}

namespace {

struct ReversePostorderFrame {
    uint32_t block;
    std::vector<uint32_t> successors;
    size_t nextSuccessor = 0;
};

std::vector<uint32_t> computeReversePostorder(const Function& function) {
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    std::vector<char> visited(static_cast<size_t>(blockCount), false);
    std::vector<uint32_t> postorder;
    postorder.reserve(static_cast<size_t>(blockCount));

    const uint32_t entry = function.entryBlock();
    if (entry == kInvalidId) {
        return {};
    }

    std::vector<ReversePostorderFrame> stack;
    visited[static_cast<size_t>(entry)] = true;
    stack.push_back(ReversePostorderFrame{
        entry, function.successors(entry), 0});

    while (!stack.empty()) {
        ReversePostorderFrame& frame = stack.back();
        if (frame.nextSuccessor < frame.successors.size()) {
            const uint32_t successor =
                frame.successors[frame.nextSuccessor++];
            if (successor >= blockCount ||
                visited[static_cast<size_t>(successor)]) {
                continue;
            }
            visited[static_cast<size_t>(successor)] = true;
            stack.push_back(ReversePostorderFrame{
                successor, function.successors(successor), 0});
        } else {
            postorder.push_back(frame.block);
            stack.pop_back();
        }
    }

    std::reverse(postorder.begin(), postorder.end());
    return postorder;
}

uint32_t resolveAlias(std::vector<uint32_t>& alias, uint32_t id) {
    if (id >= alias.size()) {
        return id;
    }
    uint32_t root = id;
    while (alias[static_cast<size_t>(root)] != root) {
        root = alias[static_cast<size_t>(root)];
        if (root >= alias.size()) {
            return id;
        }
    }
    uint32_t current = id;
    while (alias[static_cast<size_t>(current)] != current) {
        const uint32_t next = alias[static_cast<size_t>(current)];
        alias[static_cast<size_t>(current)] = root;
        current = next;
    }
    return root;
}

class ScopedValueTable {
public:
    ScopedValueTable() {
        scopes_.emplace_back();
    }

    void pushScope() {
        scopes_.emplace_back();
    }

    void popScope() {
        scopes_.pop_back();
    }

    uint32_t findLeader(const ExprKey& key) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
            auto found = scope->find(key);
            if (found != scope->end()) {
                return found->second;
            }
        }
        return kInvalidId;
    }

    void insert(const ExprKey& key, uint32_t value) {
        scopes_.back().emplace(key, value);
    }

    AvailableValues snapshot() const {
        AvailableValues result;
        for (const AvailableValues& scope : scopes_) {
            for (const auto& entry : scope) {
                result[entry.first] = entry.second;
            }
        }
        return result;
    }

private:
    std::vector<AvailableValues> scopes_;
};

struct TraversalEvent {
    uint32_t block;
    bool exiting;
};

ExprKey translateKeyToPredecessor(const ExprKey& key, const Block& successor,
                                  uint32_t predecessor) {
    ExprKey translated = key;
    for (uint32_t& operand : translated.operands) {
        for (const Phi& phi : successor.phis) {
            if (phi.result != operand) {
                continue;
            }
            uint32_t incoming = kInvalidId;
            for (const PhiIncoming& incomingEntry : phi.incoming) {
                if (incomingEntry.predecessor == predecessor) {
                    incoming = incomingEntry.value;
                    break;
                }
            }
            if (incoming == kInvalidId) {
                throw std::runtime_error(
                    "PHI-translate found no incoming value for predecessor");
            }
            operand = incoming;
            break;
        }
    }
    return canonicalizeKey(std::move(translated));
}

void intersectExpressionSet(ExpressionSet& target,
                            const ExpressionSet& other) {
    for (auto iterator = target.begin(); iterator != target.end();) {
        if (other.find(*iterator) == other.end()) {
            iterator = target.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

const Instruction* findValueDefinition(const Function& function, uint32_t id) {
    for (const Block& block : function.blocks) {
        for (const Instruction& instruction : block.instructions) {
            if (instruction.result == id) {
                return &instruction;
            }
        }
    }
    return nullptr;
}

uint32_t findInstructionBlock(const Function& function, uint32_t valueId) {
    for (uint32_t blockId = 0; blockId < function.blocks.size(); ++blockId) {
        for (const Instruction& instruction :
             function.blocks[static_cast<size_t>(blockId)].instructions) {
            if (instruction.result == valueId) {
                return blockId;
            }
        }
    }
    return kInvalidId;
}

std::optional<uint32_t> detectNonZeroTest(const Function& function,
                                         const Terminator& terminator) {
    if (terminator.kind != TermKind::CondBranch ||
        terminator.value == kInvalidId) {
        return std::nullopt;
    }
    const Instruction* condition =
        findValueDefinition(function, terminator.value);
    if (condition == nullptr || condition->op != Op::Ne ||
        condition->operands.size() != 2) {
        return std::nullopt;
    }

    const uint32_t left = condition->operands[0];
    const uint32_t right = condition->operands[1];
    auto leftConstant = function.constantValues.find(left);
    auto rightConstant = function.constantValues.find(right);

    if (leftConstant != function.constantValues.end() &&
        leftConstant->second == 0) {
        return right;
    }
    if (rightConstant != function.constantValues.end() &&
        rightConstant->second == 0) {
        return left;
    }
    return std::nullopt;
}

struct NonZeroAnalysis {
    std::vector<std::unordered_set<uint32_t>> nonZeroIn;
    std::vector<std::unordered_set<uint32_t>> nonZeroOut;
};

NonZeroAnalysis computeNonZeroAnalysis(
    const Function& function, const std::vector<uint32_t>& reversePostorder) {
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    NonZeroAnalysis analysis;
    analysis.nonZeroIn.assign(blockCount, {});
    analysis.nonZeroOut.assign(blockCount, {});

    bool changed = true;
    while (changed) {
        changed = false;
        for (auto iterator = reversePostorder.rbegin();
             iterator != reversePostorder.rend(); ++iterator) {
            const uint32_t block = *iterator;
            const Block& current = function.block(block);
            std::unordered_set<uint32_t> incoming;
            bool firstPredecessor = true;

            for (uint32_t predecessor : current.predecessors) {
                std::unordered_set<uint32_t> edgeFacts =
                    analysis.nonZeroOut[static_cast<size_t>(predecessor)];
                const Terminator& predecessorTerminator =
                    function.block(predecessor).terminator;
                if (predecessorTerminator.kind == TermKind::CondBranch &&
                    predecessorTerminator.thenBlock == block) {
                    std::optional<uint32_t> tested =
                        detectNonZeroTest(function, predecessorTerminator);
                    if (tested.has_value()) {
                        edgeFacts.insert(*tested);
                    }
                }

                if (firstPredecessor) {
                    incoming = std::move(edgeFacts);
                    firstPredecessor = false;
                } else {
                    for (auto fact = incoming.begin();
                         fact != incoming.end();) {
                        if (edgeFacts.find(*fact) == edgeFacts.end()) {
                            fact = incoming.erase(fact);
                        } else {
                            ++fact;
                        }
                    }
                }
            }

            if (incoming != analysis.nonZeroIn[static_cast<size_t>(block)]) {
                analysis.nonZeroIn[static_cast<size_t>(block)] = incoming;
                analysis.nonZeroOut[static_cast<size_t>(block)] = incoming;
                changed = true;
            }
        }
    }
    return analysis;
}

bool divisorSafeOnEdge(const Function& function,
                       const NonZeroAnalysis& analysis, uint32_t predecessor,
                       uint32_t target, uint32_t divisor) {
    auto constant = function.constantValues.find(divisor);
    if (constant != function.constantValues.end() && constant->second != 0) {
        return true;
    }
    if (analysis.nonZeroOut[static_cast<size_t>(predecessor)].count(divisor) !=
        0) {
        return true;
    }
    const Terminator& terminator = function.block(predecessor).terminator;
    if (terminator.kind == TermKind::CondBranch &&
        terminator.thenBlock == target) {
        std::optional<uint32_t> tested = detectNonZeroTest(function, terminator);
        return tested.has_value() && *tested == divisor;
    }
    return false;
}

struct LoopAnalysis {
    std::vector<bool> inLoop;
    std::vector<uint32_t> loopHeader;
};

LoopAnalysis computeLoopAnalysis(const Function& function,
                                 const DominatorInfo& dominators) {
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    LoopAnalysis analysis;
    analysis.inLoop.assign(static_cast<size_t>(blockCount), false);
    analysis.loopHeader.assign(blockCount, kInvalidId);

    for (uint32_t latch = 0; latch < blockCount; ++latch) {
        for (uint32_t header : function.successors(latch)) {
            if (!dominators.dominates(header, latch)) {
                continue;
            }

            std::vector<bool> members(static_cast<size_t>(blockCount), false);
            members[static_cast<size_t>(header)] = true;
            std::vector<uint32_t> worklist;
            if (latch != header) {
                members[static_cast<size_t>(latch)] = true;
                worklist.push_back(latch);
            }

            while (!worklist.empty()) {
                const uint32_t block = worklist.back();
                worklist.pop_back();
                for (uint32_t predecessor :
                     function.block(block).predecessors) {
                    if (predecessor == header ||
                        members[static_cast<size_t>(predecessor)]) {
                        continue;
                    }
                    members[static_cast<size_t>(predecessor)] = true;
                    worklist.push_back(predecessor);
                }
            }

            for (uint32_t block = 0; block < blockCount; ++block) {
                if (members[static_cast<size_t>(block)]) {
                    analysis.inLoop[static_cast<size_t>(block)] = true;
                    if (analysis.loopHeader[static_cast<size_t>(block)] ==
                        kInvalidId) {
                        analysis.loopHeader[static_cast<size_t>(block)] = header;
                    }
                }
            }
        }
    }
    return analysis;
}

void replaceValueUses(Function& function, uint32_t oldValue,
                       uint32_t newValue) {
    for (Block& block : function.blocks) {
        for (Phi& phi : block.phis) {
            for (PhiIncoming& incoming : phi.incoming) {
                if (incoming.value == oldValue) {
                    incoming.value = newValue;
                }
            }
        }
        for (Instruction& instruction : block.instructions) {
            for (uint32_t& operand : instruction.operands) {
                if (operand == oldValue) {
                    operand = newValue;
                }
            }
        }
        if (block.terminator.value == oldValue) {
            block.terminator.value = newValue;
        }
    }
}

struct PreEdge {
    uint32_t predecessor = kInvalidId;
    ExprKey key;
    uint32_t leader = kInvalidId;
    bool available = false;
    uint32_t insertionBlock = kInvalidId;
    uint32_t insertedValue = kInvalidId;
    bool splitEdge = false;
    uint32_t splitBlock = kInvalidId;
};

PreRewriteReport applyNextPreRewrite(Function& function,
                                    const GvnReport& gvn,
                                    const AnticipationReport& anticipation) {
    PreRewriteReport report;
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    const std::vector<uint32_t> reversePostorder =
        computeReversePostorder(function);
    const NonZeroAnalysis nonZero =
        computeNonZeroAnalysis(function, reversePostorder);
    const LoopAnalysis loops = computeLoopAnalysis(function, gvn.dominators);

    for (uint32_t targetBlockId : gvn.dominators.preorder) {
        if (targetBlockId >= blockCount) {
            continue;
        }
        Block& targetBlock = function.block(targetBlockId);
        if (targetBlock.predecessors.size() < 2) {
            continue;
        }

            for (size_t instructionIndex = 0;
             instructionIndex < targetBlock.instructions.size();
             ++instructionIndex) {
            Instruction& candidate = targetBlock.instructions[instructionIndex];
            if (candidate.dead || !isExpressionOp(candidate.op)) {
                continue;
            }
            const uint32_t targetResult = candidate.result;

            const ExprKey targetKey = canonicalizeKey(
                ExprKey{candidate.op, candidate.operands, 0});
            if (anticipation.anticIn[static_cast<size_t>(targetBlockId)]
                    .find(targetKey) ==
                anticipation.anticIn[static_cast<size_t>(targetBlockId)].end()) {
                continue;
            }

            std::vector<PreEdge> edges;
            size_t availableCount = 0;
            size_t missingCount = 0;
            for (uint32_t predecessor : targetBlock.predecessors) {
                PreEdge edge;
                edge.predecessor = predecessor;
                edge.key = translateKeyToPredecessor(
                    targetKey, targetBlock, predecessor);
                const auto& availableMap =
                    gvn.availOut[static_cast<size_t>(predecessor)];
                auto leader = availableMap.find(edge.key);
                if (leader != availableMap.end() &&
                    leader->second != kInvalidId &&
                    leader->second < function.nextValue &&
                    leader->second != targetResult &&
                    findInstructionBlock(function, leader->second) !=
                        targetBlockId) {
                    edge.available = true;
                    edge.leader = leader->second;
                    ++availableCount;
                } else {
                    ++missingCount;
                }
                edges.push_back(std::move(edge));
            }

            if (availableCount == 0 || missingCount == 0) {
                continue;
            }

            bool safeToInsert = true;
            for (const PreEdge& edge : edges) {
                if (edge.available || !isTrappingOp(targetKey.op)) {
                    continue;
                }
                if (edge.key.operands.size() != 2) {
                    safeToInsert = false;
                    break;
                }
                const uint32_t divisor = edge.key.operands[1];
                if (!divisorSafeOnEdge(function, nonZero, edge.predecessor,
                                       targetBlockId, divisor)) {
                    safeToInsert = false;
                    break;
                }
            }
            if (!safeToInsert) {
                ++report.unsafeDivisionSkips;
                continue;
            }

            for (const PreEdge& edge : edges) {
                if (!edge.available &&
                    loops.inLoop[static_cast<size_t>(edge.predecessor)]) {
                    ++report.loopInsertions;
                }
            }

            for (PreEdge& edge : edges) {
                if (edge.available) {
                    continue;
                }
                const Terminator predecessorTerminator =
                    function.block(edge.predecessor).terminator;
                const bool targetsThroughConditional =
                    predecessorTerminator.kind == TermKind::CondBranch &&
                    (predecessorTerminator.thenBlock == targetBlockId ||
                     predecessorTerminator.elseBlock == targetBlockId);
                if (!targetsThroughConditional) {
                    continue;
                }

                const uint32_t splitBlockId = function.newBlock("gvn_pre_edge");
                function.setBranch(splitBlockId, targetBlockId);
                Terminator& mutableTerminator =
                    function.block(edge.predecessor).terminator;
                if (mutableTerminator.thenBlock == targetBlockId) {
                    mutableTerminator.thenBlock = splitBlockId;
                } else {
                    mutableTerminator.elseBlock = splitBlockId;
                }

                for (Phi& phi : function.block(targetBlockId).phis) {
                    for (PhiIncoming& incoming : phi.incoming) {
                        if (incoming.predecessor == edge.predecessor) {
                            incoming.predecessor = splitBlockId;
                        }
                    }
                }

                edge.splitEdge = true;
                edge.splitBlock = splitBlockId;
                ++report.splitEdges;
            }
            function.computeCfg();

            for (PreEdge& edge : edges) {
                if (edge.available) {
                    continue;
                }
                const uint32_t insertionBlock =
                    edge.splitEdge ? edge.splitBlock : edge.predecessor;
                const std::vector<uint32_t> insertionSuccessors =
                    function.successors(insertionBlock);
                if (insertionSuccessors.size() != 1 ||
                    insertionSuccessors.front() != targetBlockId) {
                    throw std::runtime_error(
                        "PRE insertion must be on a precise edge to the target");
                }
                const uint32_t insertedValue = function.newValue();
                Instruction insertion;
                insertion.result = insertedValue;
                insertion.op = edge.key.op;
                insertion.operands = edge.key.operands;
                function.block(insertionBlock).instructions.push_back(
                    std::move(insertion));
                edge.insertionBlock = insertionBlock;
                edge.insertedValue = insertedValue;
                ++report.insertedExpressions;
            }

            std::vector<PhiIncoming> phiIncoming;
            const std::vector<uint32_t>& currentPredecessors =
                function.block(targetBlockId).predecessors;
            phiIncoming.reserve(currentPredecessors.size());
            for (uint32_t currentPredecessor : currentPredecessors) {
                const PreEdge* matched = nullptr;
                for (const PreEdge& edge : edges) {
                    const uint32_t actualPredecessor =
                        edge.available
                            ? edge.predecessor
                            : (edge.splitEdge ? edge.splitBlock
                                              : edge.predecessor);
                    if (actualPredecessor == currentPredecessor) {
                        matched = &edge;
                        break;
                    }
                }
                if (matched == nullptr) {
                    throw std::runtime_error(
                        "PRE could not map a CFG predecessor to an edge value");
                }
                const uint32_t incomingValue =
                    matched->available ? matched->leader
                                       : matched->insertedValue;
                if (incomingValue == kInvalidId) {
                    throw std::runtime_error("PRE produced an invalid phi input");
                }
                phiIncoming.push_back(
                    PhiIncoming{incomingValue, currentPredecessor});
            }

            const uint32_t phiResult = function.newValue();
            Phi mergedPhi;
            mergedPhi.result = phiResult;
            mergedPhi.incoming = std::move(phiIncoming);
            function.block(targetBlockId).phis.push_back(std::move(mergedPhi));

            replaceValueUses(function, targetResult, phiResult);

            std::vector<Instruction>& instructions =
                function.block(targetBlockId).instructions;
            instructions.erase(
                std::remove_if(
                    instructions.begin(), instructions.end(),
                    [targetResult](const Instruction& item) {
                        return item.result == targetResult;
                    }),
                instructions.end());

            report.changed = true;
            report.rewrites = 1;
            report.newPhis = 1;
            function.computeCfg();
            return report;
        }
    }
    return report;
}

} // namespace

GvnReport runScopedGvn(Function& function) {
    GvnReport report;
    report.dominators = computeDominators(function);
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    report.availOut.resize(static_cast<size_t>(blockCount));

    std::vector<uint32_t> alias(static_cast<size_t>(function.nextValue));
    std::iota(alias.begin(), alias.end(), 0U);

    ScopedValueTable table;
    std::vector<TraversalEvent> traversal;
    const uint32_t root = report.dominators.preorder.empty()
                               ? function.entryBlock()
                               : report.dominators.preorder.front();
    if (root != kInvalidId) {
        traversal.push_back(TraversalEvent{root, false});
    }

    while (!traversal.empty()) {
        const TraversalEvent event = traversal.back();
        traversal.pop_back();
        Block& block = function.block(event.block);

        if (event.exiting) {
            table.popScope();
            continue;
        }

        table.pushScope();

        for (Phi& phi : block.phis) {
            for (PhiIncoming& incoming : phi.incoming) {
                incoming.value = resolveAlias(alias, incoming.value);
            }
            if (phi.incoming.empty()) {
                continue;
            }
            const uint32_t firstValue =
                resolveAlias(alias, phi.incoming.front().value);
            bool identity = true;
            for (const PhiIncoming& incoming : phi.incoming) {
                if (resolveAlias(alias, incoming.value) != firstValue) {
                    identity = false;
                    break;
                }
            }
            if (identity) {
                phi.dead = true;
                alias[static_cast<size_t>(phi.result)] = firstValue;
                ++report.identityPhis;
                ++report.replacements;
                report.changed = true;
            }
        }

        auto constantValue = [&](uint32_t valueId) -> std::optional<int64_t> {
            const uint32_t resolved = resolveAlias(alias, valueId);
            auto found = function.constantValues.find(resolved);
            if (found == function.constantValues.end()) {
                return std::nullopt;
            }
            return found->second;
        };

        for (Instruction& instruction : block.instructions) {
            for (uint32_t& operand : instruction.operands) {
                operand = resolveAlias(alias, operand);
            }

            if (instruction.op == Op::Const) {
                const ExprKey key = makeConstantKey(instruction.immediate);
                const uint32_t leader = table.findLeader(key);
                if (leader != kInvalidId) {
                    instruction.dead = true;
                    alias[static_cast<size_t>(instruction.result)] = leader;
                    ++report.replacements;
                    report.changed = true;
                } else {
                    table.insert(key, instruction.result);
                }
                continue;
            }

            if (!isExpressionOp(instruction.op)) {
                continue;
            }

            std::optional<int64_t> lhsConstant =
                instruction.operands.size() == 2
                    ? constantValue(instruction.operands[0])
                    : std::nullopt;
            std::optional<int64_t> rhsConstant =
                instruction.operands.size() == 2
                    ? constantValue(instruction.operands[1])
                    : std::nullopt;
            int64_t foldedValue = 0;
            if (lhsConstant.has_value() && rhsConstant.has_value() &&
                foldBinary(instruction.op, *lhsConstant, *rhsConstant,
                          foldedValue)) {
                instruction.op = Op::Const;
                instruction.operands.clear();
                instruction.immediate = foldedValue;
                function.constantValues[instruction.result] = foldedValue;
                ++report.constantFolds;
                report.changed = true;

                const ExprKey constantKey = makeConstantKey(foldedValue);
                const uint32_t leader = table.findLeader(constantKey);
                if (leader != kInvalidId) {
                    instruction.dead = true;
                    alias[static_cast<size_t>(instruction.result)] = leader;
                    ++report.replacements;
                } else {
                    table.insert(constantKey, instruction.result);
                }
                continue;
            }

            const ExprKey key =
                makeKey(instruction.op, instruction.operands);
            const uint32_t leader = table.findLeader(key);
            if (leader != kInvalidId) {
                instruction.dead = true;
                alias[static_cast<size_t>(instruction.result)] = leader;
                ++report.replacements;
                report.changed = true;
            } else {
                table.insert(key, instruction.result);
            }
        }

        report.availOut[static_cast<size_t>(event.block)] =
            table.snapshot();

        traversal.push_back(TraversalEvent{event.block, true});
        const auto& children =
            report.dominators.children[static_cast<size_t>(event.block)];
        for (auto iterator = children.rbegin(); iterator != children.rend();
             ++iterator) {
            traversal.push_back(TraversalEvent{*iterator, false});
        }
    }

    for (Block& block : function.blocks) {
        for (Phi& phi : block.phis) {
            for (PhiIncoming& incoming : phi.incoming) {
                incoming.value = resolveAlias(alias, incoming.value);
            }
        }
        for (Instruction& instruction : block.instructions) {
            for (uint32_t& operand : instruction.operands) {
                operand = resolveAlias(alias, operand);
            }
        }
        block.terminator.value = resolveAlias(alias, block.terminator.value);
    }

    for (Block& block : function.blocks) {
        block.phis.erase(
            std::remove_if(block.phis.begin(), block.phis.end(),
                           [](const Phi& phi) { return phi.dead; }),
            block.phis.end());
        block.instructions.erase(
            std::remove_if(
                block.instructions.begin(), block.instructions.end(),
                [](const Instruction& instruction) {
                    return instruction.dead;
                }),
            block.instructions.end());
    }

    function.computeCfg();
    return report;
}

AnticipationReport computeAnticipation(const Function& function) {
    AnticipationReport report;
    const uint32_t blockCount = static_cast<uint32_t>(function.blocks.size());
    report.anticIn.resize(static_cast<size_t>(blockCount));
    report.anticOut.resize(static_cast<size_t>(blockCount));
    report.localExpressions.resize(static_cast<size_t>(blockCount));

    for (uint32_t blockId = 0; blockId < blockCount; ++blockId) {
        const Block& block = function.block(blockId);
        ExpressionSet localSet;
        for (const Instruction& instruction : block.instructions) {
            if (instruction.dead || !isExpressionOp(instruction.op)) {
                continue;
            }
            ExprKey key = canonicalizeKey(
                ExprKey{instruction.op, instruction.operands, 0});
            report.localExpressions[static_cast<size_t>(blockId)].push_back(key);
            localSet.insert(std::move(key));
        }
        report.anticIn[static_cast<size_t>(blockId)] = std::move(localSet);
    }

    const std::vector<uint32_t> reversePostorder =
        computeReversePostorder(function);
    bool changed = true;
    while (changed) {
        changed = false;
        for (auto iterator = reversePostorder.rbegin();
             iterator != reversePostorder.rend(); ++iterator) {
            const uint32_t blockId = *iterator;
            ExpressionSet outgoing;
            bool firstSuccessor = true;

            for (uint32_t successor : function.successors(blockId)) {
                ExpressionSet translated;
                const Block& successorBlock = function.block(successor);
                for (const ExprKey& key :
                     report.anticIn[static_cast<size_t>(successor)]) {
                    translated.insert(translateKeyToPredecessor(
                        key, successorBlock, blockId));
                }

                if (firstSuccessor) {
                    outgoing = std::move(translated);
                    firstSuccessor = false;
                } else {
                    intersectExpressionSet(outgoing, translated);
                }
            }

            if (outgoing != report.anticOut[static_cast<size_t>(blockId)]) {
                report.anticOut[static_cast<size_t>(blockId)] =
                    std::move(outgoing);
                changed = true;
            }

            ExpressionSet incoming =
                report.anticIn[static_cast<size_t>(blockId)];
            for (const ExprKey& key :
                 report.anticOut[static_cast<size_t>(blockId)]) {
                incoming.insert(key);
            }
            if (incoming != report.anticIn[static_cast<size_t>(blockId)]) {
                report.anticIn[static_cast<size_t>(blockId)] =
                    std::move(incoming);
                changed = true;
            }
        }
    }

    return report;
}

OptimizeStats optimizeFunction(Function& function) {
    OptimizeStats stats;
    function.computeCfg();

    for (uint64_t iteration = 0; iteration < 100000ULL; ++iteration) {
        GvnReport gvn = runScopedGvn(function);
        stats.gvnReplacements += gvn.replacements;
        stats.constantFolds += gvn.constantFolds;
        stats.identityPhis += gvn.identityPhis;
        stats.changed = stats.changed || gvn.changed;

        AnticipationReport anticipation = computeAnticipation(function);
        PreRewriteReport pre =
            applyNextPreRewrite(function, gvn, anticipation);

        stats.preRewrites += pre.rewrites;
        stats.insertedExpressions += pre.insertedExpressions;
        stats.newPhis += pre.newPhis;
        stats.splitEdges += pre.splitEdges;
        stats.unsafeDivisionSkips += pre.unsafeDivisionSkips;
        stats.loopInsertions += pre.loopInsertions;
        stats.iterations = iteration + 1;
        stats.changed = stats.changed || pre.changed;

        if (!pre.changed) {
            stats.availOut = std::move(gvn.availOut);
            stats.anticIn = std::move(anticipation.anticIn);
            stats.anticOut = std::move(anticipation.anticOut);
            return stats;
        }
    }

    throw std::runtime_error("GVN-PRE reached its iteration limit");
}

} // namespace gvnpre
