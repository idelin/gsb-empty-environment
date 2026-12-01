#pragma once

#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace tspec {

// One node of a candidate draft-token tree.
//
// parent: index into the node vector. The root uses parent == -1.
// q:      draft-model conditional distribution over the vocabulary,
//         conditioned on the path from the root to this node's parent.
// p:      target-model conditional distribution for the same conditioning
//         prefix, produced by the parallel target forward pass.
// Both distributions must be non-empty and share the same vocabulary size;
// probabilities are validated when the sampler runs, not at construction.
struct Node {
    int token_id = 0;
    int parent = -1;
    std::vector<double> q;
    std::vector<double> p;
};

// Flattened representation ready for a batched attention kernel.
struct FlatTree {
    int num_nodes = 0;
    int vocab_size = 0;

    // Topological order: every parent precedes its children. Stored as
    // indices into the original node vector. A pre-order traversal is used,
    // so each node's complete ancestor chain appears earlier in the order.
    std::vector<int> order;

    // position[i] = depth of node order[i]: root is position 0, its children
    // position 1, and so on. Used directly as position-code offsets.
    std::vector<int> position;

    // Parent of order[i], as an index into `order`, or -1 for the root.
    std::vector<int> parent_in_order;

    // Tree-causal attention mask in row-major [num_nodes][num_nodes],
    // indexed by *flat* positions: causal_mask[i * num_nodes + j] == 1 iff
    // flat node j is an ancestor of (or equal to) flat node i.
    std::vector<unsigned char> causal_mask;

    bool attends(int flatQuery, int flatKey) const {
        return causal_mask[static_cast<std::size_t>(flatQuery) *
                               static_cast<std::size_t>(num_nodes) +
                           static_cast<std::size_t>(flatKey)] != 0;
    }
};

namespace detail {

inline int asInt(std::size_t value) {
    if (value > static_cast<std::size_t>(
                    std::numeric_limits<int>::max())) {
        throw std::length_error("tspec: tree too large for int indexing");
    }
    return static_cast<int>(value);
}

}  // namespace detail

// Validate topology, topologically sort the tree, compute position offsets
// and the exact tree-causal attention mask.
inline FlatTree flattenTree(const std::vector<Node>& nodes) {
    if (nodes.empty()) {
        throw std::invalid_argument("tspec: cannot flatten an empty tree");
    }
    const int n = detail::asInt(nodes.size());

    int rootCount = 0;
    int root = -1;
    for (int i = 0; i < n; ++i) {
        if (nodes[static_cast<std::size_t>(i)].parent < -1 ||
            nodes[static_cast<std::size_t>(i)].parent >= n) {
            throw std::invalid_argument(
                "tspec: node " + std::to_string(i) +
                " has out-of-range parent index");
        }
        if (nodes[static_cast<std::size_t>(i)].parent == -1) {
            ++rootCount;
            root = i;
        }
    }
    if (rootCount != 1) {
        throw std::invalid_argument(
            "tspec: expected exactly one root, found " +
            std::to_string(rootCount));
    }

    // Build child adjacency lists in original child order.
    std::vector<std::vector<int>> children(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const int parent = nodes[static_cast<std::size_t>(i)].parent;
        if (parent != -1) {
            children[static_cast<std::size_t>(parent)].push_back(i);
        }
    }

    // Iterative pre-order DFS from the root preserves child order and yields
    // a topological ordering. The final count rejects cycles and forests.
    FlatTree flat;
    flat.num_nodes = n;
    flat.order.reserve(static_cast<std::size_t>(n));
    flat.position.reserve(static_cast<std::size_t>(n));
    flat.parent_in_order.reserve(static_cast<std::size_t>(n));

    std::vector<int> nodeToFlat(static_cast<std::size_t>(n), -1);
    std::vector<int> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        const int node = stack.back();
        stack.pop_back();
        if (nodeToFlat[static_cast<std::size_t>(node)] != -1) {
            throw std::invalid_argument("tspec: cycle detected in tree");
        }
        const int flatIndex = detail::asInt(flat.order.size());
        nodeToFlat[static_cast<std::size_t>(node)] = flatIndex;
        flat.order.push_back(node);

        const int parent = nodes[static_cast<std::size_t>(node)].parent;
        if (parent == -1) {
            flat.position.push_back(0);
            flat.parent_in_order.push_back(-1);
        } else {
            const int parentFlat =
                nodeToFlat[static_cast<std::size_t>(parent)];
            if (parentFlat == -1) {
                throw std::invalid_argument(
                    "tspec: node " + std::to_string(node) +
                    " references parent not reachable before it");
            }
            flat.position.push_back(
                flat.position[static_cast<std::size_t>(parentFlat)] + 1);
            flat.parent_in_order.push_back(parentFlat);
        }

        // Push in reverse so the original child order is popped first.
        const auto& kids = children[static_cast<std::size_t>(node)];
        for (int k = detail::asInt(kids.size()); k-- > 0;) {
            stack.push_back(kids[static_cast<std::size_t>(k)]);
        }
    }

    if (detail::asInt(flat.order.size()) != n) {
        throw std::invalid_argument(
            "tspec: forest or cycle detected; not every node is reachable "
            "from the unique root");
    }

    // Every node must carry distributions of a common vocabulary size.
    int vocab = -1;
    for (const Node& node : nodes) {
        if (node.q.empty() || node.p.empty()) {
            throw std::invalid_argument(
                "tspec: every node requires non-empty q and p");
        }
        if (node.q.size() != node.p.size()) {
            throw std::invalid_argument(
                "tspec: q and p must share one vocabulary size");
        }
        const int nodeVocab = detail::asInt(node.q.size());
        if (vocab == -1) {
            vocab = nodeVocab;
        } else if (vocab != nodeVocab) {
            throw std::invalid_argument(
                "tspec: inconsistent vocabulary sizes across nodes");
        }
    }
    flat.vocab_size = vocab;

    // Build the exact tree-causal mask: node i attends to itself plus the
    // full ancestor chain, and to nothing else.
    const std::size_t nSize = static_cast<std::size_t>(n);
    flat.causal_mask.assign(nSize * nSize, 0);
    for (int i = 0; i < n; ++i) {
        int cursor = i;
        while (cursor != -1) {
            flat.causal_mask[static_cast<std::size_t>(i) * nSize +
                             static_cast<std::size_t>(cursor)] = 1;
            cursor = flat.parent_in_order[static_cast<std::size_t>(cursor)];
        }
    }
    return flat;
}

}  // namespace tspec
