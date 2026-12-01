#include <cstddef>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;
using namespace ddp_test;

TEST_CASE(facade_runs_all_algorithms_and_backends) {
    const int ranks = 6;
    const std::size_t length = 1001;
    const TensorSet inputs = randomInputs(ranks, length, 2026U);
    const std::vector<Float> reference = referenceAllReduce(inputs, ReduceOp::Avg);

    const Algorithm algorithms[] = {
        Algorithm::Ring, Algorithm::DoubleBinaryTree, Algorithm::Hierarchical};
    for (Algorithm algorithm : algorithms) {
        CollectiveOptions options;
        options.algorithm = algorithm;
        options.op = ReduceOp::Avg;
        options.chunkSize = 37;
        options.ranksPerNode = 2;
        options.channel.halfDuplex = true;
        options.channel.capacityBytes = 512;
        options.channel.maxMessages = 2;

        const CollectiveResult threaded = runCollective(inputs, options);
        CHECK_MSG(threaded.ok,
                  threaded.rankErrors.empty() ? "facade threaded failed"
                                              : threaded.rankErrors[0]);
        CHECK_EQ(threaded.outputs.size(), inputs.size());
        for (int rank = 0; rank < ranks; ++rank) {
            CHECK(tensorsNear(threaded.outputs[static_cast<std::size_t>(rank)],
                              reference, 1.0e-4F));
        }

        CollectiveOptions deterministicOptions = options;
        deterministicOptions.deterministicSimulation = true;
        const CollectiveResult deterministic = runCollective(inputs, deterministicOptions);
        CHECK(deterministic.ok);
        for (int rank = 0; rank < ranks; ++rank) {
            CHECK(bitwiseEqual(threaded.outputs[static_cast<std::size_t>(rank)],
                               deterministic.outputs[static_cast<std::size_t>(rank)]));
        }
        CHECK(threaded.transfers > 0);
        CHECK_EQ(std::string(threaded.algorithm), std::string(algorithmName(algorithm)));
    }
}

TEST_CASE(facade_uses_explicit_topology) {
    const int ranks = 4;
    const TensorSet inputs = integerInputs(ranks, 64, 5U, -10, 10);
    CollectiveOptions options;
    options.algorithm = Algorithm::Hierarchical;
    options.op = ReduceOp::Sum;
    options.chunkSize = 8;
    options.topology = NodeTopology::makeExplicit(ranks, {{0, 3}, {1, 2}});
    const CollectiveResult result = runCollective(inputs, options);
    CHECK_MSG(result.ok, result.rankErrors.empty() ? "failed" : result.rankErrors[0]);
    const std::vector<Float> reference = referenceAllReduce(inputs, ReduceOp::Sum);
    for (int rank = 0; rank < ranks; ++rank) {
        CHECK(bitwiseEqual(result.outputs[static_cast<std::size_t>(rank)], reference));
    }
}

TEST_CASE(facade_rejects_mismatched_input_lengths) {
    TensorSet inputs = randomInputs(3, 10, 1U);
    inputs[1].pop_back();
    CollectiveOptions options;
    CHECK_THROWS(runCollective(inputs, options), DdpError);
}
