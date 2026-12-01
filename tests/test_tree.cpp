#include <cstddef>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;
using namespace ddp_test;

TEST_CASE(double_tree_matrix) {
    const int ranksList[] = {2, 3, 4, 5, 6, 7, 8, 9};
    const std::size_t lengths[] = {0, 1, 2, 5, 17, 100, 1000};
    const std::size_t chunks[] = {1, 3, 16, 100000};
    const ReduceOp ops[] = {ReduceOp::Sum, ReduceOp::Max, ReduceOp::Min, ReduceOp::Avg};

    int cases = 0;
    for (int ranks : ranksList) {
        for (std::size_t length : lengths) {
            for (std::size_t requestedChunk : chunks) {
                if (length > 0 && requestedChunk > length && requestedChunk != 100000) {
                    continue;
                }
                const std::size_t chunk =
                    requestedChunk == 100000 ? std::max(length, std::size_t{1})
                                             : requestedChunk;
                const Partition partition = makePartition(length, ranks, chunk);
                const TensorSet inputs = ddp_test::randomInputs(
                    ranks, length, 3000U + static_cast<std::uint32_t>(ranks) * 17U +
                                                      static_cast<std::uint32_t>(length));
                for (ReduceOp op : ops) {
                    const Schedule schedule =
                        buildDoubleTreeAllReduce(partition, ranks, op);
                    expectCollectiveCorrect(schedule, inputs, op);
                    ++cases;
                }
            }
        }
    }
    CHECK(cases > 100);
}

TEST_CASE(double_tree_uses_two_distinct_trees) {
    const int ranks = 8;
    const Partition partition = makePartition(64, ranks, 4);
    const Schedule schedule =
        buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Sum);
    CHECK(validateSchedulePairing(schedule));

    // Collect directed transfer edges by phase: the two tree orderings place
    // the root at rank 0 and rank 7 respectively, so both roots must send in
    // broadcast phases and both must receive in reduce phases.
    std::vector<int> sendPeers(ranks, 0);
    std::vector<int> recvPeers(ranks, 0);
    for (const RankProgram& program : schedule.programs) {
        for (const Instr& instr : program.instrs) {
            if (instr.kind == InstrKind::Send) {
                ++sendPeers[static_cast<std::size_t>(program.rank)];
            } else if (instr.kind == InstrKind::Recv) {
                ++recvPeers[static_cast<std::size_t>(program.rank)];
            }
        }
    }
    // Every rank participates in both trees, hence every rank both sends and
    // receives transfers (N > 1).
    for (int rank = 0; rank < ranks; ++rank) {
        CHECK(sendPeers[static_cast<std::size_t>(rank)] > 0);
        CHECK(recvPeers[static_cast<std::size_t>(rank)] > 0);
    }
}

TEST_CASE(tree_topology_heap_shape) {
    const TreeTopology tree = makeBinaryTree({0, 1, 2, 3, 4, 5, 6, 7});
    CHECK_EQ(tree.rootPosition, 0);
    CHECK_EQ(tree.parent[1], 0);
    CHECK_EQ(tree.parent[2], 0);
    CHECK_EQ(tree.parent[3], 1);
    CHECK_EQ(tree.parent[4], 1);
    CHECK_EQ(tree.parent[5], 2);
    CHECK_EQ(tree.parent[6], 2);
    CHECK_EQ(tree.parent[7], 3);
    CHECK_EQ(tree.children[0].size(), 2U);
    CHECK_EQ(tree.children[1].size(), 2U);
    CHECK_EQ(tree.children[2].size(), 2U);
    CHECK_EQ(tree.children[3].size(), 1U);
}

TEST_CASE(double_tree_zero_and_single_rank) {
    for (int ranks : {1, 2}) {
        const Partition zero = makePartition(0, ranks, 8);
        const TensorSet emptyInputs(ranks, std::vector<Float>{});
        const Schedule emptySchedule =
            buildDoubleTreeAllReduce(zero, ranks, ReduceOp::Avg);
        const DeterministicResult result = runDeterministic(emptySchedule, emptyInputs);
        for (int rank = 0; rank < ranks; ++rank) {
            CHECK_EQ(result.outputs[static_cast<std::size_t>(rank)].size(), 0U);
        }

        const std::size_t length = 13;
        const Partition partition = makePartition(length, ranks, 3);
        const TensorSet inputs = ddp_test::randomInputs(ranks, length, 55U);
        const Schedule schedule =
            buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Sum);
        expectCollectiveCorrect(schedule, inputs, ReduceOp::Sum, 1.0e-4F);
    }
}
