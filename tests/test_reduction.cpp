#include <cmath>
#include <cstdint>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;

TEST_CASE(reference_all_reduce_hand_computed) {
    const TensorSet inputs = {
        {1.0F, 2.0F, -3.0F},
        {3.0F, 4.0F, 1.0F},
        {5.0F, 6.0F, 2.0F},
    };
    CHECK(bitwiseEqual(referenceAllReduce(inputs, ReduceOp::Sum),
                       std::vector<Float>{9.0F, 12.0F, 0.0F}));
    CHECK(bitwiseEqual(referenceAllReduce(inputs, ReduceOp::Max),
                       std::vector<Float>{5.0F, 6.0F, 2.0F}));
    CHECK(bitwiseEqual(referenceAllReduce(inputs, ReduceOp::Min),
                       std::vector<Float>{1.0F, 2.0F, -3.0F}));
    CHECK(bitwiseEqual(referenceAllReduce(inputs, ReduceOp::Avg),
                       std::vector<Float>{3.0F, 4.0F, 0.0F}));
}

TEST_CASE(reduction_kernel_elementwise) {
    std::vector<Float> acc = {1.0F, 2.0F, 3.0F};
    const std::vector<Float> src = {4.0F, 5.0F, 6.0F};
    reduceElementwise(ReduceOp::Sum, acc.data(), src.data(), acc.size());
    CHECK(bitwiseEqual(acc, std::vector<Float>{5.0F, 7.0F, 9.0F}));

    std::vector<Float> maximum = {1.0F, 9.0F};
    reduceElementwise(ReduceOp::Max, maximum.data(), src.data(), maximum.size());
    CHECK_EQ(maximum[0], 4.0F);
    CHECK_EQ(maximum[1], 9.0F);

    scaleElementwise(acc.data(), acc.size(), 0.5F);
    CHECK(bitwiseEqual(acc, std::vector<Float>{2.5F, 3.5F, 4.5F}));
}

TEST_CASE(op_name_and_parse_roundtrip) {
    CHECK_EQ(std::string(reduceOpName(ReduceOp::Sum)), std::string("SUM"));
    CHECK_EQ(std::string(reduceOpName(ReduceOp::Max)), std::string("MAX"));
    CHECK_EQ(std::string(reduceOpName(ReduceOp::Min)), std::string("MIN"));
    CHECK_EQ(std::string(reduceOpName(ReduceOp::Avg)), std::string("AVG"));
    CHECK_EQ(parseReduceOp("avg"), ReduceOp::Avg);
    CHECK_THROWS(parseReduceOp("PROD"), DdpError);
}

// Mirror of emitTreeReduce's exact float association for a heap-ordered tree:
// edges are folded in descending child-position order.
static std::vector<Float> exactHeapTreeFold(const TensorSet& inputs,
                                            const std::vector<int>& order) {
    const int positions = static_cast<int>(order.size());
    const std::size_t length = inputs[0].size();
    std::vector<Float> result(length);
    for (std::size_t element = 0; element < length; ++element) {
        std::vector<Float> partial(static_cast<std::size_t>(positions));
        for (int position = 0; position < positions; ++position) {
            partial[static_cast<std::size_t>(position)] =
                inputs[static_cast<std::size_t>(order[position])][element];
        }
        for (int position = positions - 1; position >= 1; --position) {
            const int parent = (position - 1) / 2;
            partial[static_cast<std::size_t>(parent)] =
                partial[static_cast<std::size_t>(parent)] +
                partial[static_cast<std::size_t>(position)];
        }
        result[element] = partial[0];
    }
    return result;
}

TEST_CASE(fixed_tree_order_is_bitwise_deterministic) {
    const int ranks = 4;
    const std::size_t length = 8;
    // Values chosen so different summation associations round differently.
    TensorSet inputs(ranks, std::vector<Float>(length, 0.0F));
    inputs[0] = {1.0F, 1.0e7F, 0.1F, 2.0F, 100.0F, 1.0e-6F, 7.0F, 3.0F};
    inputs[1] = {2.0F, 1.0F, 0.2F, 3.0F, 200.0F, 1.0e-6F, 11.0F, 5.0F};
    inputs[2] = {3.0F, 1.0e7F, 0.3F, 4.0F, 300.0F, 1.0e-6F, 13.0F, 7.0F};
    inputs[3] = {4.0F, 1.0F, 0.4F, 5.0F, 400.0F, 1.0e-6F, 17.0F, 9.0F};

    const std::vector<int> order = {0, 1, 2, 3};
    const Partition partition = makePartition(length, ranks, 1);
    const Schedule schedule = buildBinaryTreeAllReduce(partition, order, ReduceOp::Sum);
    CHECK(validateSchedulePairing(schedule));

    const std::vector<Float> expected = exactHeapTreeFold(inputs, order);
    const DeterministicResult first = runDeterministic(schedule, inputs);
    const DeterministicResult second = runDeterministic(schedule, inputs);
    const ThreadedRunResult threaded = runThreadedSim(schedule, inputs);
    CHECK_MSG(threaded.ok, threaded.rankErrors.empty() ? "threaded failed"
                                                        : threaded.rankErrors[0]);

    for (int rank = 0; rank < ranks; ++rank) {
        // Every rank receives the root broadcast, so all outputs equal the
        // exact fixed tree fold bit-for-bit.
        CHECK(bitwiseEqual(first.outputs[static_cast<std::size_t>(rank)], expected));
        CHECK(bitwiseEqual(second.outputs[static_cast<std::size_t>(rank)], expected));
        CHECK(bitwiseEqual(threaded.outputs[static_cast<std::size_t>(rank)], expected));
    }
}

TEST_CASE(integer_inputs_match_reference_exactly) {
    const int ranks = 5;
    const std::size_t length = 200;
    const TensorSet inputs = ddp_test::integerInputs(ranks, length, 20240101U, -40, 40);
    const Partition partition = makePartition(length, ranks, 17);
    const std::vector<ReduceOp> ops = {ReduceOp::Sum, ReduceOp::Max, ReduceOp::Min};
    for (ReduceOp op : ops) {
        const std::vector<Float> reference = referenceAllReduce(inputs, op);
        for (const Schedule& schedule : {
                     buildRingAllReduce(partition, ranks, op),
                     buildDoubleTreeAllReduce(partition, ranks, op),
                     buildHierarchicalAllReduce(
                         partition, NodeTopology::makeUniform(ranks, 2), op)}) {
            const DeterministicResult result = runDeterministic(schedule, inputs);
            for (int rank = 0; rank < ranks; ++rank) {
                CHECK(bitwiseEqual(result.outputs[static_cast<std::size_t>(rank)],
                                   reference));
            }
        }
    }
}
