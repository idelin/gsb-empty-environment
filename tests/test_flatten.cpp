#include <set>
#include <vector>

#include "tspec/tspec.hpp"
#include "test_framework.hpp"

using tspec::FlatTree;
using tspec::Node;

namespace {

Node makeNode(int token, int parent) {
    Node node;
    node.token_id = token;
    node.parent = parent;
    node.q = {0.5, 0.5};
    node.p = {0.5, 0.5};
    return node;
}

// Tree used across the tests:
//            0
//          /   \.
//         1     2
//        / \     \.
//       3   4     5
//      /
//     6
std::vector<Node> sampleTree() {
    std::vector<Node> nodes(7);
    nodes[0] = makeNode(10, -1);
    nodes[1] = makeNode(11, 0);
    nodes[2] = makeNode(12, 0);
    nodes[3] = makeNode(13, 1);
    nodes[4] = makeNode(14, 1);
    nodes[5] = makeNode(15, 2);
    nodes[6] = makeNode(16, 3);
    return nodes;
}

}  // namespace

TEST_CASE("flatten produces topological order with child order kept") {
    const auto flat = tspec::flattenTree(sampleTree());
    CHECK(flat.num_nodes == 7);
    CHECK(flat.vocab_size == 2);
    // Pre-order DFS with children in increasing index order.
    const std::vector<int> expected = {0, 1, 3, 6, 4, 2, 5};
    CHECK(flat.order == expected);

    for (std::size_t i = 0; i < flat.order.size(); ++i) {
        if (i == 0) {
            CHECK(flat.parent_in_order[i] == -1);
        } else {
            CHECK(flat.parent_in_order[i] >= 0);
            CHECK(flat.parent_in_order[i] <
                  static_cast<int>(i));
        }
    }
}

TEST_CASE("position offsets equal node depth") {
    const auto flat = tspec::flattenTree(sampleTree());
    const std::vector<int> expectedDepth = {0, 1, 2, 3, 2, 1, 2};
    CHECK(flat.position == expectedDepth);
}

TEST_CASE("causal mask exposes exactly the ancestor chain plus self") {
    const auto flat = tspec::flattenTree(sampleTree());
    const std::vector<int> expected = {0, 1, 3, 6, 4, 2, 5};

    // Explicit expected ancestor sets keyed by original node id.
    const std::vector<std::set<int>> ancestors = {
        {0},          // 0
        {0, 1},       // 1
        {0, 2},       // 2
        {0, 1, 3},    // 3
        {0, 1, 4},    // 4
        {0, 2, 5},    // 5
        {0, 1, 3, 6}  // 6
    };

    for (int flatI = 0; flatI < flat.num_nodes; ++flatI) {
        const int originalI = flat.order[static_cast<std::size_t>(flatI)];
        for (int flatJ = 0; flatJ < flat.num_nodes; ++flatJ) {
            const int originalJ =
                flat.order[static_cast<std::size_t>(flatJ)];
            const bool expectedAttends =
                ancestors[static_cast<std::size_t>(originalI)].count(
                    originalJ) == 1;
            CHECK(flat.attends(flatI, flatJ) == expectedAttends);
        }
    }
    (void)expected;
}

TEST_CASE("single chain degenerates to ordinary causal mask") {
    std::vector<Node> chain(4);
    for (int i = 0; i < 4; ++i) {
        chain[static_cast<std::size_t>(i)] = makeNode(i, i - 1);
    }
    const auto flat = tspec::flattenTree(chain);
    for (int i = 0; i < 4; ++i) {
        CHECK(flat.position[static_cast<std::size_t>(i)] == i);
        for (int j = 0; j < 4; ++j) {
            CHECK(flat.attends(i, j) == (j <= i));
        }
    }
}

TEST_CASE("wide shallow tree mask is exact") {
    std::vector<Node> nodes;
    nodes.push_back(makeNode(0, -1));
    for (int i = 1; i <= 5; ++i) {
        nodes.push_back(makeNode(i, 0));
    }
    const auto flat = tspec::flattenTree(nodes);
    for (int i = 1; i <= 5; ++i) {
        CHECK(flat.attends(i, 0));
        CHECK(flat.attends(i, i));
        for (int j = 1; j <= 5; ++j) {
            if (j != i) {
                CHECK(!flat.attends(i, j));
            }
        }
    }
}

TEST_CASE("flatten rejects malformed topology") {
    // Two roots
    {
        std::vector<Node> nodes = {makeNode(0, -1), makeNode(1, -1)};
        CHECK_THROWS(tspec::flattenTree(nodes), std::invalid_argument);
    }
    // No root
    {
        std::vector<Node> nodes(2);
        nodes[0] = makeNode(0, 1);
        nodes[1] = makeNode(1, 0);
        CHECK_THROWS(tspec::flattenTree(nodes), std::invalid_argument);
    }
    // Orphan subtree (forest)
    {
        std::vector<Node> nodes(3);
        nodes[0] = makeNode(0, -1);
        nodes[1] = makeNode(1, 0);
        nodes[2] = makeNode(2, 2);
        CHECK_THROWS(tspec::flattenTree(nodes), std::invalid_argument);
    }
    // Out-of-range parent
    {
        std::vector<Node> nodes(2);
        nodes[0] = makeNode(0, -1);
        nodes[1] = makeNode(1, 7);
        CHECK_THROWS(tspec::flattenTree(nodes), std::invalid_argument);
    }
    // Empty
    {
        std::vector<Node> nodes;
        CHECK_THROWS(tspec::flattenTree(nodes), std::invalid_argument);
    }
}

TEST_CASE("flatten rejects distribution problems") {
    std::vector<Node> nodes = sampleTree();
    nodes[3].p = {0.5};  // vocabulary mismatch
    CHECK_THROWS(tspec::flattenTree(nodes), std::invalid_argument);

    std::vector<Node> nodes2 = sampleTree();
    nodes2[3].q = {};
    CHECK_THROWS(tspec::flattenTree(nodes2), std::invalid_argument);
}
