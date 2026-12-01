#include <random>
#include <utility>
#include <vector>

#include "tspec/tspec.hpp"
#include "test_framework.hpp"

using tspec::Node;
using tspec::SplitMix64Rng;

namespace {

Node node(int token, int parent, std::vector<double> q,
          std::vector<double> p) {
    Node n;
    n.token_id = token;
    n.parent = parent;
    n.q = std::move(q);
    n.p = std::move(p);
    return n;
}

}  // namespace

TEST_CASE("p equals q: single chain always fully accepted with bonus") {
    SplitMix64Rng rng(5ULL);
    std::vector<Node> chain;
    chain.push_back(node(1, -1, {0.4, 0.6}, {0.4, 0.6}));
    chain.push_back(node(0, 0, {0.7, 0.3}, {0.7, 0.3}));
    chain.push_back(node(1, 1, {0.2, 0.8}, {0.2, 0.8}));

    const auto sample = tspec::verifyChain(chain, rng);
    CHECK(sample.fully_accepted);
    CHECK(sample.rejected_depth == -1);
    CHECK(sample.tokens.size() == 4);  // 3 accepted + 1 bonus
    CHECK(sample.tokens[0] == 1);
    CHECK(sample.tokens[1] == 0);
    CHECK(sample.tokens[2] == 1);
    CHECK(sample.accepted_nodes.size() == 3);
}

TEST_CASE("q zero on candidate: always rejected with residual correction") {
    SplitMix64Rng rng(11ULL);
    std::vector<Node> chain;
    // Draft assigns zero mass to its own proposed token 0.
    chain.push_back(node(0, -1, {0.0, 1.0}, {0.6, 0.4}));
    for (int i = 0; i < 50; ++i) {
        SplitMix64Rng local(100 + static_cast<std::uint64_t>(i));
        const auto sample = tspec::verifyChain(chain, local);
        CHECK(!sample.fully_accepted);
        CHECK(sample.rejected_depth == 0);
        CHECK(sample.tokens.size() == 1);
        // Residual = p (since q on token 0 is 0), token 0 keeps mass 0.6.
        CHECK(sample.tokens[0] == 0 || sample.tokens[0] == 1);
    }
}

TEST_CASE("p zero on candidate: rejected and correction never the dead token") {
    SplitMix64Rng rng(13ULL);
    std::vector<Node> chain;
    chain.push_back(node(0, -1, {0.5, 0.5}, {0.0, 1.0}));
    for (int i = 0; i < 100; ++i) {
        SplitMix64Rng local(200 + static_cast<std::uint64_t>(i));
        const auto sample = tspec::verifyChain(chain, local);
        CHECK(!sample.fully_accepted);
        // Residual max(0,p-q): token 0 -> 0, token 1 -> 0.5 => always 1.
        CHECK(sample.tokens[0] == 1);
    }
}

TEST_CASE("p one on candidate: always accepted even if q is tiny") {
    SplitMix64Rng rng(17ULL);
    std::vector<Node> chain;
    chain.push_back(node(0, -1, {1e-12, 1.0 - 1e-12}, {1.0, 0.0}));
    const auto sample = tspec::verifyChain(chain, rng);
    CHECK(sample.fully_accepted);
    CHECK(sample.tokens.size() == 2);
    CHECK(sample.tokens[0] == 0);
    // Bonus drawn from deterministic p => token 0.
    CHECK(sample.tokens[1] == 0);
}

TEST_CASE("rejection stops descent and emits one correction token") {
    SplitMix64Rng rng(23ULL);
    std::vector<Node> chain;
    chain.push_back(node(0, -1, {0.9, 0.1}, {0.1, 0.9}));
    chain.push_back(node(0, 0, {0.5, 0.5}, {0.5, 0.5}));
    chain.push_back(node(1, 1, {0.5, 0.5}, {0.5, 0.5}));

    bool sawReject = false;
    for (int i = 0; i < 200; ++i) {
        SplitMix64Rng local(300 + static_cast<std::uint64_t>(i));
        const auto sample = tspec::verifyChain(chain, local);
        if (!sample.fully_accepted) {
            sawReject = true;
            CHECK(sample.rejected_depth == 0);
            CHECK(sample.tokens.size() == 1);
            // Residual: {0, 0.8} normalized => token 1 deterministically.
            CHECK(sample.tokens[0] == 1);
        }
    }
    CHECK(sawReject);
}

TEST_CASE("multi-branch tree verifies one sample per leaf in child order") {
    SplitMix64Rng rng(31ULL);
    std::vector<Node> nodes;
    //            node0 (root, depth 0)
    //           /                   \.
    //       node1 (d1)            node2 (d1, leaf)
    //       /         \.
    //  node3 (d2)   node4 (d2)
    nodes.push_back(node(0, -1, {0.5, 0.5}, {0.5, 0.5}));
    nodes.push_back(node(0, 0, {0.5, 0.5}, {0.5, 0.5}));
    nodes.push_back(node(1, 0, {0.5, 0.5}, {0.5, 0.5}));
    nodes.push_back(node(1, 1, {0.5, 0.5}, {0.5, 0.5}));
    nodes.push_back(node(0, 1, {0.5, 0.5}, {0.5, 0.5}));
    // Candidate depths: node 2 sits at depth 1, nodes 3 and 4 at depth 2
    // (the root itself is depth 0). A path whose deepest candidate has
    // depth d emits d+1 tokens when fully accepted (d+1 accepted tokens
    // including the bonus), or fewer after a rejection.
    const auto result = tspec::verifyTree(nodes, rng);
    CHECK(result.paths.size() == 3);
    // DFS child order yields leaf paths: 0-1-3 (depth 2), 0-1-4
    // (depth 2), then 0-2 (depth 1). Maximum output size is depth + 1.
    const std::size_t expectedMax[3] = {4, 4, 3};
    for (const auto& path : result.paths) {
        CHECK(!path.tokens.empty());
        CHECK(path.tokens.size() >= 1);
    }
    for (std::size_t i = 0; i < result.paths.size(); ++i) {
        CHECK(result.paths[i].tokens.size() <= expectedMax[i]);
    }
    CHECK(result.longest().tokens.size() == 4);
}

TEST_CASE("same seed yields identical outputs") {
    auto build = [] {
        std::vector<Node> chain;
        chain.push_back(node(0, -1, {0.4, 0.6}, {0.55, 0.45}));
        chain.push_back(node(1, 0, {0.8, 0.2}, {0.3, 0.7}));
        chain.push_back(node(0, 1, {0.1, 0.9}, {0.65, 0.35}));
        return chain;
    };
    SplitMix64Rng a(0xdeadbeefULL);
    SplitMix64Rng b(0xdeadbeefULL);
    const auto sa = tspec::verifyChain(build(), a);
    const auto sb = tspec::verifyChain(build(), b);
    CHECK(sa.tokens == sb.tokens);
    CHECK(sa.fully_accepted == sb.fully_accepted);
    CHECK(sa.rejected_depth == sb.rejected_depth);
}

TEST_CASE("degenerate single-chain tree behaves like classic spec decoding") {
    SplitMix64Rng rng(0xabcdefULL);
    // A tree where every node has exactly one child: one root, one leaf.
    constexpr int chainLength = 5;
    std::vector<Node> chain;
    for (int depth = 0; depth < chainLength; ++depth) {
        const int token =
            static_cast<int>(rng.uniform01() * 4.0);  // vocab size 4
        Node n;
        n.token_id = token;
        n.parent = depth == 0 ? -1 : depth - 1;
        n.q = {0.4, 0.3, 0.2, 0.1};
        n.p = {0.25, 0.35, 0.25, 0.15};
        chain.push_back(n);
    }
    const auto treeResult = tspec::verifyTree(chain, rng);
    CHECK(treeResult.paths.size() == 1);
    const auto chainResult = tspec::verifyChain(chain, rng);

    // Either rejected at some depth (one correction token) or fully
    // accepted with one bonus token appended.
    for (const auto* sample : {&treeResult.paths[0], &chainResult}) {
        CHECK(!sample->tokens.empty());
        if (sample->fully_accepted) {
            CHECK(sample->tokens.size() ==
                  static_cast<std::size_t>(chainLength) + 1);
            CHECK(sample->rejected_depth == -1);
            CHECK(sample->accepted_nodes.size() ==
                  static_cast<std::size_t>(chainLength));
        } else {
            CHECK(sample->rejected_depth >= 0);
            CHECK(sample->rejected_depth < chainLength);
            CHECK(sample->tokens.size() ==
                  static_cast<std::size_t>(sample->rejected_depth) + 1);
        }
    }
}

TEST_CASE("std engine adapter is accepted as injected PRNG") {
    std::mt19937 engine(2024);
    tspec::StdEngineRng<std::mt19937> rng(std::move(engine));
    std::vector<Node> chain;
    chain.push_back(node(0, -1, {0.3, 0.7}, {0.6, 0.4}));
    const auto sample = tspec::verifyChain(chain, rng);
    CHECK(sample.tokens.size() >= 1 && sample.tokens.size() <= 2);
}

TEST_CASE("rejection validates malformed distributions") {
    SplitMix64Rng rng(1ULL);
    std::vector<Node> chain;
    chain.push_back(node(0, -1, {0.4, 0.4}, {0.5, 0.5}));  // q sums 0.8
    CHECK_THROWS(tspec::verifyChain(chain, rng),
                 std::invalid_argument);

    std::vector<Node> badToken;
    badToken.push_back(node(7, -1, {0.5, 0.5}, {0.5, 0.5}));
    CHECK_THROWS(tspec::verifyChain(badToken, rng),
                 std::invalid_argument);
}
