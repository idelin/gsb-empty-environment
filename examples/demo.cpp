// Minimal end-to-end demonstration of the tspec library.
#include <cstdio>
#include <vector>

#include "tspec/tspec.hpp"

int main() {
    using tspec::Node;
    using tspec::SplitMix64Rng;

    // A 3-node draft tree over a vocabulary of 3 tokens:
    //   root(0) -> child(2)
    //           \-> child(1) -> grandchild(0)
    std::vector<Node> nodes(4);
    nodes[0].token_id = 0;
    nodes[0].parent = -1;
    nodes[0].q = {0.50, 0.30, 0.20};
    nodes[0].p = {0.40, 0.35, 0.25};

    nodes[1].token_id = 2;
    nodes[1].parent = 0;
    nodes[1].q = {0.20, 0.30, 0.50};
    nodes[1].p = {0.30, 0.30, 0.40};

    nodes[2].token_id = 1;
    nodes[2].parent = 0;
    nodes[2].q = {0.40, 0.40, 0.20};
    nodes[2].p = {0.25, 0.55, 0.20};

    nodes[3].token_id = 0;
    nodes[3].parent = 2;
    nodes[3].q = {0.60, 0.20, 0.20};
    nodes[3].p = {0.45, 0.45, 0.10};

    const tspec::FlatTree flat = tspec::flattenTree(nodes);
    std::printf("topological order:");
    for (int node : flat.order) {
        std::printf(" %d", node);
    }
    std::printf("\nposition offsets:");
    for (int pos : flat.position) {
        std::printf(" %d", pos);
    }
    std::printf("\ntree-causal mask (rows = query nodes in flat order):\n");
    for (int i = 0; i < flat.num_nodes; ++i) {
        for (int j = 0; j < flat.num_nodes; ++j) {
            std::printf("%d ", flat.attends(i, j) ? 1 : 0);
        }
        std::printf("\n");
    }

    SplitMix64Rng rng(0xC0FFEEULL);
    const tspec::TreeSampleResult result = tspec::verifyTree(nodes, rng);
    std::printf("\nverified %zu leaf path(s)\n", result.paths.size());
    for (std::size_t i = 0; i < result.paths.size(); ++i) {
        const auto& path = result.paths[i];
        std::printf("path %zu tokens:", i);
        for (int token : path.tokens) {
            std::printf(" %d", token);
        }
        std::printf(path.fully_accepted ? "  [fully accepted + bonus]\n"
                                        : "  [residual correction]\n");
    }
    return 0;
}
