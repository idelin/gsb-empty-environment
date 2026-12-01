#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

#include "tspec/numerics.hpp"
#include "tspec/rng.hpp"
#include "tspec/tree.hpp"

namespace tspec {

// Outcome of verifying one root-to-leaf candidate path.
struct PathSample {
    // Emitted token ids, excluding any shared prefix that was already
    // committed before the tree was proposed.
    std::vector<int> tokens;

    // Original node indices of the candidate nodes that were accepted, in
    // root-to-leaf order. Empty when the root candidate is rejected.
    std::vector<int> accepted_nodes;

    // True when every candidate on the path was accepted; in that case the
    // final entry of `tokens` is the bonus token drawn from the leaf's p.
    bool fully_accepted = false;

    // Depth of the rejected candidate, or -1 when the path was fully
    // accepted. Depth 0 means the root candidate was rejected.
    int rejected_depth = -1;
};

// All root-to-leaf verification outcomes for a tree.
struct TreeSampleResult {
    std::vector<PathSample> paths;

    const PathSample& longest() const {
        std::size_t best = 0;
        for (std::size_t i = 1; i < paths.size(); ++i) {
            if (paths[i].tokens.size() > paths[best].tokens.size()) {
                best = i;
            }
        }
        return paths[best];
    }
};

namespace detail {

struct PreparedTree {
    std::vector<std::vector<double>> log_q;
    std::vector<std::vector<double>> log_p;
    std::vector<std::vector<int>> children;
    std::vector<int> leaves;
    int root = -1;
};

inline PreparedTree prepareTree(const std::vector<Node>& nodes) {
    const int n = asInt(nodes.size());
    PreparedTree prepared;
    prepared.log_q.resize(nodes.size());
    prepared.log_p.resize(nodes.size());
    prepared.children.resize(nodes.size());

    int rootCount = 0;
    for (int i = 0; i < n; ++i) {
        const Node& node = nodes[static_cast<std::size_t>(i)];
        if (node.parent < -1 || node.parent >= n) {
            throw std::invalid_argument(
                "tspec: node " + std::to_string(i) +
                " has out-of-range parent index");
        }
        if (node.parent == -1) {
            prepared.root = i;
            ++rootCount;
        } else {
            prepared.children[static_cast<std::size_t>(node.parent)]
                .push_back(i);
        }
        // Full validation/normalization of both distributions up front keeps
        // every later arithmetic step in a clean numerical state.
        const std::vector<double> q = normalizeProbs(node.q);
        const std::vector<double> p = normalizeProbs(node.p);
        prepared.log_q[static_cast<std::size_t>(i)] = probsToLog(q);
        prepared.log_p[static_cast<std::size_t>(i)] = probsToLog(p);
    }
    if (rootCount != 1) {
        throw std::invalid_argument(
            "tspec: expected exactly one root, found " +
            std::to_string(rootCount));
    }

    for (int i = 0; i < n; ++i) {
        if (prepared.children[static_cast<std::size_t>(i)].empty()) {
            prepared.leaves.push_back(i);
        }
    }
    return prepared;
}

// Verify one complete root-to-leaf path. Children are explored in stored
// (original) order by the DFS driver that builds each path.
template <typename Rng>
PathSample verifyPath(const std::vector<Node>& nodes,
                      const PreparedTree& prepared,
                      const std::vector<int>& path,
                      Rng& rng) {
    PathSample result;
    for (int depth = 0; depth < asInt(path.size()); ++depth) {
        const int node = path[static_cast<std::size_t>(depth)];
        const Node& candidate = nodes[static_cast<std::size_t>(node)];
        const std::vector<double>& logP =
            prepared.log_p[static_cast<std::size_t>(node)];
        const std::vector<double>& logQ =
            prepared.log_q[static_cast<std::size_t>(node)];

        if (candidate.token_id < 0 ||
            candidate.token_id >= asInt(logP.size())) {
            throw std::invalid_argument(
                "tspec: node " + std::to_string(node) +
                " carries a token id outside the vocabulary");
        }
        const std::size_t token =
            static_cast<std::size_t>(candidate.token_id);

        if (acceptTestLog(logP[token], logQ[token], rng)) {
            result.tokens.push_back(candidate.token_id);
            result.accepted_nodes.push_back(node);
            continue;
        }

        // Rejection: draw a correction token from the normalized residual
        // norm(max(0, p - q)) and stop descending this branch.
        std::vector<double> logResidual = residualLogDist(logP, logQ);
        std::size_t correction;
        if (logSumExp(logResidual) == kLogZero) {
            // Degenerate case: q dominates p pointwise (e.g. p == q), so the
            // residual is zero. Sampling p directly preserves the target
            // distribution and can only occur alongside a zero-probability
            // rejection event in exact arithmetic.
            correction = sampleCategoricalLog(logP, rng);
        } else {
            correction = sampleCategoricalLog(logResidual, rng);
        }
        result.tokens.push_back(static_cast<int>(correction));
        result.rejected_depth = depth;
        result.fully_accepted = false;
        return result;
    }

    // Every candidate on the leaf path was accepted: emit one bonus token
    // drawn from the leaf node's target distribution p.
    const int leaf = path.back();
    const std::size_t bonus =
        sampleCategoricalLog(prepared.log_p[static_cast<std::size_t>(leaf)],
                             rng);
    result.tokens.push_back(static_cast<int>(bonus));
    result.fully_accepted = true;
    return result;
}

}  // namespace detail

// Run tree-based speculative verification.
//
// Every root-to-leaf path is treated as an independent speculative-decoding
// chain drawn from the same target model p: candidates are tested in child
// order, a rejection ends the branch with a residual correction token, and a
// fully accepted leaf path earns a bonus token from the leaf's p. Each
// returned path marginal is exactly distributed as target autoregression.
template <typename Rng>
TreeSampleResult verifyTree(const std::vector<Node>& nodes, Rng& rng) {
    if (nodes.empty()) {
        throw std::invalid_argument("tspec: cannot verify an empty tree");
    }
    const detail::PreparedTree prepared = detail::prepareTree(nodes);

    // Iterative pre-order DFS, keeping the current root-to-node path.
    // Each frame caches its own child list so the leaf test stays valid
    // while the frame is being unwound.
    struct Frame {
        int node;
        const std::vector<int>* kids;
        int next_child;
    };
    std::vector<Frame> stack;
    std::vector<int> currentPath;
    TreeSampleResult output;

    stack.push_back(
        {prepared.root,
         &prepared.children[static_cast<std::size_t>(prepared.root)], 0});
    currentPath.push_back(prepared.root);
    while (!stack.empty()) {
        Frame& frame = stack.back();
        if (frame.next_child < detail::asInt(frame.kids->size())) {
            const int child =
                (*frame.kids)[static_cast<std::size_t>(frame.next_child)];
            ++frame.next_child;
            stack.push_back(
                {child,
                 &prepared.children[static_cast<std::size_t>(child)], 0});
            currentPath.push_back(child);
            continue;
        }

        if (frame.kids->empty()) {
            output.paths.push_back(
                detail::verifyPath(nodes, prepared, currentPath, rng));
        }
        stack.pop_back();
        currentPath.pop_back();
    }
    return output;
}

// Convenience entry point for a degenerate single-chain tree (a Medusa head
// chain or a classic speculative-decoding draft sequence).
template <typename Rng>
PathSample verifyChain(const std::vector<Node>& nodes, Rng& rng) {
    const TreeSampleResult result = verifyTree(nodes, rng);
    if (result.paths.size() != 1) {
        throw std::invalid_argument(
            "tspec: verifyChain expects a single-chain tree with one leaf");
    }
    return result.paths.front();
}

}  // namespace tspec
