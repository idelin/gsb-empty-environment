// ddp_comm end-to-end demonstration: Ring / Double Binary Tree /
// Hierarchical AllReduce on non-divisible float tensors, with deterministic
// and multithreaded channel simulation plus a fault-abort showcase.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"

using namespace ddp;

namespace {

TensorSet makeInputs(int ranks, std::size_t length, std::uint32_t seed) {
    TensorSet inputs(static_cast<std::size_t>(ranks));
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> distribution(-1.0F, 1.0F);
    for (int rank = 0; rank < ranks; ++rank) {
        inputs[static_cast<std::size_t>(rank)].resize(length);
        for (std::size_t i = 0; i < length; ++i) {
            inputs[static_cast<std::size_t>(rank)][i] = distribution(rng);
        }
    }
    return inputs;
}

float maximumError(const TensorSet& outputs, const std::vector<Float>& reference,
                   int ranks, std::size_t length) {
    float error = 0.0F;
    for (int rank = 0; rank < ranks; ++rank) {
        for (std::size_t i = 0; i < length; ++i) {
            error = std::max(error, std::fabs(outputs[static_cast<std::size_t>(rank)][i] -
                                               reference[i]));
        }
    }
    return error;
}

void reportAlgorithm(const std::string& name, const Schedule& schedule,
                     const TensorSet& inputs, ReduceOp op) {
    const int ranks = schedule.worldSize;
    const std::size_t length = schedule.partition.length;
    const std::vector<Float> reference = referenceAllReduce(inputs, op);

    const DeterministicResult deterministic = runDeterministic(schedule, inputs);
    const ThreadedRunResult threaded = runThreadedSim(schedule, inputs);

    const float detError = maximumError(deterministic.outputs, reference, ranks, length);
    const float thrError = threaded.ok
                               ? maximumError(threaded.outputs, reference, ranks, length)
                               : 0.0F;
    bool bitwise = threaded.ok;
    if (threaded.ok) {
        for (int rank = 0; rank < ranks; ++rank) {
            if (!bitwiseEqual(deterministic.outputs[static_cast<std::size_t>(rank)],
                              threaded.outputs[static_cast<std::size_t>(rank)])) {
                bitwise = false;
            }
        }
    }

    std::printf("  %-26s op=%-3s transfers=%4d detMaxErr=%.2e thrMaxErr=%.2e "
                "bitwiseDetVsThr=%s thrOK=%s\n",
                name.c_str(), reduceOpName(op), schedule.transferCount(), detError,
                thrError, bitwise ? "yes" : "NO", threaded.ok ? "yes" : "no");
    if (!threaded.ok) {
        std::printf("    error: %s\n", threaded.rankErrors[0].c_str());
    }
}

}  // namespace

int main() {
    const int ranks = 4;
    const std::size_t length = 1003;  // not divisible by 4
    const std::size_t chunkSize = 64;

    std::printf("ddp_comm demo: ranks=%d length=%zu chunk=%zu\n", ranks, length, chunkSize);

    const Partition partition = makePartition(length, ranks, chunkSize);
    std::printf("  shard sizes:");
    for (int shard = 0; shard < ranks; ++shard) {
        std::printf(" %zu", partition.shardBegin[static_cast<std::size_t>(shard + 1)] -
                                partition.shardBegin[static_cast<std::size_t>(shard)]);
    }
    std::printf(" | micro-blocks=%d\n", partition.blockCount());

    const TensorSet inputs = makeInputs(ranks, length, 20261202U);
    const NodeTopology topology = NodeTopology::makeUniform(ranks, 2);

    std::printf("\n[1] Correctness vs global reference (deterministic + multithreaded)\n");
    for (ReduceOp op : {ReduceOp::Sum, ReduceOp::Max, ReduceOp::Min, ReduceOp::Avg}) {
        reportAlgorithm("ring-allreduce", buildRingAllReduce(partition, ranks, op), inputs, op);
        reportAlgorithm("double-binary-tree",
                        buildDoubleTreeAllReduce(partition, ranks, op), inputs, op);
        reportAlgorithm("hierarchical-2nodes",
                        buildHierarchicalAllReduce(partition, topology, op), inputs, op);
    }

    std::printf("\n[2] Tight bounded + half-duplex channel simulation\n");
    {
        const Schedule schedule =
            buildHierarchicalAllReduce(partition, topology, ReduceOp::Sum);
        std::size_t largestBlock = 0;
        for (const Block& block : schedule.partition.blocks) {
            largestBlock = std::max(largestBlock, block.byteSize());
        }
        ChannelConfig config;
        config.capacityBytes = std::max(largestBlock, std::size_t{16});
        config.maxMessages = 1;
        config.halfDuplex = true;
        config.opTimeout = std::chrono::milliseconds(5000);
        const ThreadedRunResult result = runThreadedSim(schedule, inputs, config);
        const std::vector<Float> reference = referenceAllReduce(inputs, ReduceOp::Sum);
        const float error = result.ok ? maximumError(result.outputs, reference, ranks, length) : 1.0F;
        std::printf("  tight channel: ok=%s maxErr=%.2e queuedPeak=%zu bytes=%llu/%llu\n",
                    result.ok ? "yes" : "no", error, result.stats.maxQueuedBytes,
                    static_cast<unsigned long long>(result.stats.bytesSent),
                    static_cast<unsigned long long>(result.stats.bytesRecv));
    }

    std::printf("\n[3] Bitwise reproducibility across repeated deterministic runs\n");
    {
        const Schedule schedule =
            buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Avg);
        const DeterministicResult first = runDeterministic(schedule, inputs);
        const DeterministicResult second = runDeterministic(schedule, inputs);
        bool identical = true;
        for (int rank = 0; rank < ranks; ++rank) {
            identical = identical && bitwiseEqual(first.outputs[rank], second.outputs[rank]);
        }
        std::printf("  repeated runs bitwise identical: %s (trace events=%zu)\n",
                    identical ? "yes" : "NO", first.trace.size());
    }

    std::printf("\n[4] Fault injection: watchdog aborts the channel\n");
    {
        const Partition largePartition = makePartition(4096, ranks, 16);
        const TensorSet largeInputs = makeInputs(ranks, 4096, 7U);
        const Schedule schedule = buildRingAllReduce(largePartition, ranks, ReduceOp::Sum);
        ChannelConfig config;
        config.transferDelay = std::chrono::microseconds(400);
        auto channel = std::make_shared<BoundedSimChannel>(ranks, config);
        std::thread watchdog([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            channel->abort("demo watchdog interrupt");
        });
        const ThreadedRunResult result = runThreaded(schedule, largeInputs, channel);
        watchdog.join();
        int failedRanks = 0;
        for (const std::string& error : result.rankErrors) {
            if (!error.empty()) {
                ++failedRanks;
            }
        }
        std::printf("  result ok=%s; ranks cleanly aborted with errors: %d/%d\n",
                    result.ok ? "yes" : "no", failedRanks, ranks);
    }

    std::printf("\ndemo finished.\n");
    return 0;
}
