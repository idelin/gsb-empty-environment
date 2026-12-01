#include <cstddef>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;
using namespace ddp_test;

TEST_CASE(node_topology_uniform_and_explicit) {
    const NodeTopology uniform = NodeTopology::makeUniform(8, 4);
    CHECK_EQ(uniform.nodes.size(), 2U);
    CHECK_EQ(uniform.nodes[0], (std::vector<int>{0, 1, 2, 3}));
    CHECK_EQ(uniform.nodes[1], (std::vector<int>{4, 5, 6, 7}));
    CHECK_EQ(uniform.leaders, (std::vector<int>{0, 4}));

    // Last node is allowed to be smaller than ranksPerNode.
    const NodeTopology ragged = NodeTopology::makeUniform(7, 3);
    CHECK_EQ(ragged.nodes.size(), 3U);
    CHECK_EQ(ragged.nodes[0].size(), 3U);
    CHECK_EQ(ragged.nodes[1].size(), 3U);
    CHECK_EQ(ragged.nodes[2], (std::vector<int>{6}));
    CHECK_EQ(ragged.leaders, (std::vector<int>{0, 3, 6}));

    const NodeTopology explicitTopology =
        NodeTopology::makeExplicit(6, {{0, 2, 4}, {1, 3, 5}});
    CHECK_EQ(explicitTopology.nodeOfRank[0], 0);
    CHECK_EQ(explicitTopology.nodeOfRank[1], 1);
    CHECK_EQ(explicitTopology.nodeOfRank[4], 0);
    CHECK_EQ(explicitTopology.leaders, (std::vector<int>{0, 1}));

    CHECK_THROWS(NodeTopology::makeUniform(0, 2), DdpError);
    CHECK_THROWS(NodeTopology::makeUniform(4, 0), DdpError);
    CHECK_THROWS(NodeTopology::makeExplicit(4, {{0, 1}, {0, 2, 3}}), DdpError);
    CHECK_THROWS(NodeTopology::makeExplicit(4, {{0, 1}}), DdpError);
}

TEST_CASE(hierarchical_matrix_multinode) {
    struct Config {
        int ranks;
        int perNode;
        std::size_t length;
        std::size_t chunk;
    } configs[] = {
        {8, 4, 1000, 64},   // 2 nodes x 4, non-divisible length
        {6, 3, 1003, 37},   // 2 nodes x 3, remainder-heavy
        {4, 2, 100, 7},     // 2 nodes x 2
        {7, 3, 123, 5},     // 3 nodes with a singleton last node
        {9, 3, 257, 1},     // 3 nodes x 3, chunk = 1
        {12, 4, 999, 128},  // 3 nodes x 4
        {3, 1, 50, 4},      // every rank is its own node leader
        {5, 2, 17, 3},      // nodes [0,1],[2,3],[4]
    };
    const ReduceOp ops[] = {ReduceOp::Sum, ReduceOp::Max, ReduceOp::Min, ReduceOp::Avg};

    int cases = 0;
    for (const Config& config : configs) {
        const NodeTopology topology = NodeTopology::makeUniform(config.ranks, config.perNode);
        const Partition partition = makePartition(config.length, config.ranks, config.chunk);
        const TensorSet inputs = ddp_test::randomInputs(
            config.ranks, config.length,
            5000U + static_cast<std::uint32_t>(config.ranks) * 131U +
                static_cast<std::uint32_t>(config.length));
        for (ReduceOp op : ops) {
            const Schedule schedule = buildHierarchicalAllReduce(partition, topology, op);
            expectCollectiveCorrect(schedule, inputs, op, 1.0e-4F);
            ++cases;
        }
    }
    CHECK(cases == static_cast<int>(sizeof(configs) / sizeof(configs[0])) * 4);
}

TEST_CASE(hierarchical_cross_node_edges_only_between_leaders) {
    const int ranks = 8;
    const NodeTopology topology = NodeTopology::makeUniform(ranks, 4);
    const Partition partition = makePartition(256, ranks, 8);
    const Schedule schedule = buildHierarchicalAllReduce(partition, topology, ReduceOp::Sum);

    auto isLeader = [&](int rank) {
        for (int leader : topology.leaders) {
            if (leader == rank) {
                return true;
            }
        }
        return false;
    };

    int crossNodeTransfers = 0;
    for (const RankProgram& program : schedule.programs) {
        for (const Instr& instr : program.instrs) {
            if (instr.kind != InstrKind::Send) {
                continue;
            }
            const int senderNode = topology.nodeOfRank[static_cast<std::size_t>(program.rank)];
            const int receiverNode = topology.nodeOfRank[static_cast<std::size_t>(instr.peer)];
            if (senderNode != receiverNode) {
                ++crossNodeTransfers;
                CHECK(isLeader(program.rank));
                CHECK(isLeader(instr.peer));
            }
        }
    }
    // Inter-node ring among two leaders must carry real traffic.
    CHECK(crossNodeTransfers > 0);
}

TEST_CASE(hierarchical_explicit_nodes_match_reference) {
    const int ranks = 6;
    const NodeTopology topology = NodeTopology::makeExplicit(ranks, {{0, 2, 4}, {1, 3, 5}});
    const Partition partition = makePartition(333, ranks, 11);
    const TensorSet inputs = ddp_test::integerInputs(ranks, 333, 909U, -12, 12);
    const std::vector<Float> reference = referenceAllReduce(inputs, ReduceOp::Sum);
    const Schedule schedule = buildHierarchicalAllReduce(partition, topology, ReduceOp::Sum);

    const DeterministicResult deterministic = runDeterministic(schedule, inputs);
    const ThreadedRunResult threaded = runThreadedSim(
        schedule, inputs, ChannelConfig{64, 1, true, std::chrono::milliseconds(10000)});
    CHECK(threaded.ok);
    for (int rank = 0; rank < ranks; ++rank) {
        CHECK(bitwiseEqual(deterministic.outputs[static_cast<std::size_t>(rank)], reference));
        CHECK(bitwiseEqual(threaded.outputs[static_cast<std::size_t>(rank)], reference));
    }
}

TEST_CASE(hierarchical_zero_length) {
    const int ranks = 6;
    const NodeTopology topology = NodeTopology::makeUniform(ranks, 3);
    const Partition partition = makePartition(0, ranks, 8);
    const TensorSet inputs(ranks, std::vector<Float>{});
    const Schedule schedule = buildHierarchicalAllReduce(partition, topology, ReduceOp::Avg);
    const DeterministicResult result = runDeterministic(schedule, inputs);
    for (int rank = 0; rank < ranks; ++rank) {
        CHECK_EQ(result.outputs[static_cast<std::size_t>(rank)].size(), 0U);
    }
    const ThreadedRunResult threaded = runThreadedSim(schedule, inputs);
    CHECK(threaded.ok);
}
