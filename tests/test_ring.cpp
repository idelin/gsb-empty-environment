#include <cstddef>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;
using namespace ddp_test;

TEST_CASE(ring_all_reduce_matrix) {
    const int ranksList[] = {1, 2, 3, 4, 5, 6, 8};
    const std::size_t lengths[] = {0, 1, 2, 3, 7, 8, 9, 10, 33, 100};
    const std::size_t chunks[] = {1, 2, 3, 7, 64, 100000};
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
                const TensorSet inputs =
                    ddp_test::randomInputs(ranks, length, 1000U + static_cast<std::uint32_t>(ranks) * 31U +
                                                      static_cast<std::uint32_t>(length));
                for (ReduceOp op : ops) {
                    const Schedule schedule = buildRingAllReduce(partition, ranks, op);
                    expectCollectiveCorrect(schedule, inputs, op);
                    ++cases;
                }
            }
        }
    }
    CHECK(cases > 100);
}

TEST_CASE(ring_remainder_shards_are_correct) {
    // Length deliberately not divisible by rank count for several ranks.
    const struct Config {
        int ranks;
        std::size_t length;
        std::size_t chunk;
    } configs[] = {
        {3, 10, 3}, {4, 1003, 64}, {5, 7, 2}, {6, 13, 1}, {7, 20, 3}, {8, 100, 7}};

    for (const Config& config : configs) {
        const Partition partition = makePartition(config.length, config.ranks, config.chunk);
        // Remainder distribution must give the first `length % ranks` shards
        // one extra element.
        const std::size_t base = config.length / static_cast<std::size_t>(config.ranks);
        const std::size_t remainder = config.length % static_cast<std::size_t>(config.ranks);
        for (int shard = 0; shard < config.ranks; ++shard) {
            const std::size_t size =
                partition.shardBegin[static_cast<std::size_t>(shard + 1)] -
                partition.shardBegin[static_cast<std::size_t>(shard)];
            CHECK_EQ(size, base + (static_cast<std::size_t>(shard) < remainder ? 1U : 0U));
        }

        const TensorSet inputs = ddp_test::randomInputs(
            config.ranks, config.length, 4242U + static_cast<std::uint32_t>(config.ranks));
        for (ReduceOp op : {ReduceOp::Sum, ReduceOp::Avg}) {
            const Schedule schedule = buildRingAllReduce(partition, config.ranks, op);
            expectCollectiveCorrect(schedule, inputs, op, 1.0e-4F);
        }
    }
}

TEST_CASE(ring_zero_length_is_noop) {
    for (int ranks : {1, 2, 4, 8}) {
        const Partition partition = makePartition(0, ranks, 16);
        const TensorSet inputs(ranks, std::vector<Float>{});
        const Schedule schedule = buildRingAllReduce(partition, ranks, ReduceOp::Sum);
        CHECK_EQ(schedule.transferCount(), 0);
        const DeterministicResult result = runDeterministic(schedule, inputs);
        for (int rank = 0; rank < ranks; ++rank) {
            CHECK_EQ(result.outputs[static_cast<std::size_t>(rank)].size(), 0U);
        }
        const ThreadedRunResult threaded = runThreadedSim(schedule, inputs);
        CHECK(threaded.ok);
        for (int rank = 0; rank < ranks; ++rank) {
            CHECK_EQ(threaded.outputs[static_cast<std::size_t>(rank)].size(), 0U);
        }
    }
}

TEST_CASE(ring_single_rank_passes_through) {
    const std::size_t length = 37;
    const Partition partition = makePartition(length, 1, 8);
    const TensorSet inputs = ddp_test::randomInputs(1, length, 99U);
    for (ReduceOp op : {ReduceOp::Sum, ReduceOp::Max, ReduceOp::Min, ReduceOp::Avg}) {
        const Schedule schedule = buildRingAllReduce(partition, 1, op);
        const DeterministicResult result = runDeterministic(schedule, inputs);
        if (op == ReduceOp::Avg) {
            // AVG over one rank divides by 1.
            CHECK(bitwiseEqual(result.outputs[0], inputs[0]));
        } else {
            CHECK(bitwiseEqual(result.outputs[0], inputs[0]));
        }
    }
}

TEST_CASE(ring_chunk_pipeline_has_many_transfers) {
    const int ranks = 4;
    const std::size_t length = 4096;
    const Partition coarse = makePartition(length, ranks, 4096);  // one block/shard
    const Partition fine = makePartition(length, ranks, 16);     // 64 blocks/shard
    const Schedule coarseSchedule = buildRingAllReduce(coarse, ranks, ReduceOp::Sum);
    const Schedule fineSchedule = buildRingAllReduce(fine, ranks, ReduceOp::Sum);
    // Transfer count scales linearly with micro-block count and the ring hops.
    CHECK_EQ(coarseSchedule.transferCount(), 2 * (ranks - 1) * coarse.blockCount());
    CHECK_EQ(fineSchedule.transferCount(), 2 * (ranks - 1) * fine.blockCount());
    CHECK(fineSchedule.transferCount() > coarseSchedule.transferCount() * 4);

    const TensorSet inputs = ddp_test::randomInputs(ranks, length, 7U);
    expectCollectiveCorrect(fineSchedule, inputs, ReduceOp::Sum, 1.0e-4F);

    // The fine chunk stream must keep multiple messages in flight across the
    // ring at once (pipeline overlap of transfer and reduction).
    auto innerChannel = std::make_shared<BoundedSimChannel>(ranks, ChannelConfig{});
    auto concurrencyChannel = std::make_shared<ddp_test::ConcurrencyChannel>(innerChannel);
    const ThreadedRunResult pipelined = runThreaded(fineSchedule, inputs, concurrencyChannel);
    CHECK_MSG(pipelined.ok,
              pipelined.rankErrors.empty() ? "pipeline run failed"
                                            : pipelined.rankErrors[0]);
    CHECK(concurrencyChannel->peakInFlight() > 1);
    const std::vector<Float> reference = referenceAllReduce(inputs, ReduceOp::Sum);
    for (int rank = 0; rank < ranks; ++rank) {
        CHECK(tensorsNear(pipelined.outputs[static_cast<std::size_t>(rank)], reference,
                          1.0e-4F));
    }
}
