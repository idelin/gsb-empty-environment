#include <random>

#include "cgl/cgl.h"
#include "test_framework.h"

using namespace cgl;

namespace {

// Generates a random DAG by only adding edges i -> j with i < j.
Graph RandomDag(std::mt19937_64& rng, std::size_t n, double density) {
    Graph g;
    for (std::size_t i = 0; i < n; ++i) {
        Node node;
        node.type = NodeType::Kernel;
        g.AddNode(std::move(node));
    }
    std::uniform_real_distribution<double> coin(0.0, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if (coin(rng) < density) {
                g.AddEdge(static_cast<NodeId>(i), static_cast<NodeId>(j));
            }
        }
    }
    return g;
}

}  // namespace

CGL_TEST(reduction_preserves_reachability_on_many_random_dags) {
    std::mt19937_64 rng(0x5EED1234ull);
    for (int trial = 0; trial < 200; ++trial) {
        const std::size_t n = 2 + (rng() % 14);
        const double density =
            0.08 + static_cast<double>(rng() % 40) / 100.0;
        Graph g = RandomDag(rng, n, density);
        auto reduced = TransitiveReduction(g);
        CGL_CHECK(ReachabilityEquivalent(g, *reduced));
        CGL_CHECK(IsEdgeMinimal(*reduced));
        CGL_CHECK(reduced->EdgeCount() <= g.EdgeCount());
        // Reduction is idempotent.
        auto again = TransitiveReduction(*reduced);
        CGL_CHECK_EQ(again->EdgeCount(), reduced->EdgeCount());
        // Min-chain-cover stream count must not exceed node count and every
        // node must be assigned exactly once.
        CompiledPlan plan;
        CGL_CHECK(!CompilePlan(g, plan));
        CGL_CHECK(plan.streamCount >= 1u);
        CGL_CHECK(plan.streamCount <= g.nodes.size());
        CGL_CHECK_EQ(plan.nodeStream.size(), g.nodes.size());
        for (uint32_t s : plan.nodeStream) CGL_CHECK(s < plan.streamCount);
    }
}

CGL_TEST(chain_cover_is_minimum_on_known_widths) {
    // Pure chain of N nodes -> width 1.
    Graph chain;
    for (int i = 0; i < 6; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        chain.AddNode(std::move(n));
    }
    for (NodeId i = 0; i + 1 < 6; ++i) chain.AddEdge(i, i + 1);
    CompiledPlan plan;
    CGL_CHECK(!CompilePlan(chain, plan));
    CGL_CHECK_EQ(plan.streamCount, 1u);
    CGL_CHECK_EQ(plan.eventCount, 0u);

    // Independent antichain of 4 nodes -> width 4.
    Graph wide;
    for (int i = 0; i < 4; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        wide.AddNode(std::move(n));
    }
    CompiledPlan planWide;
    CGL_CHECK(!CompilePlan(wide, planWide));
    CGL_CHECK_EQ(planWide.streamCount, 4u);
}
