#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "ddp_comm/deterministic.hpp"
#include "ddp_comm/partition.hpp"
#include "ddp_comm/runner.hpp"
#include "ddp_comm/schedule.hpp"
#include "ddp_comm/types.hpp"

namespace ddp {

enum class Algorithm {
    Ring = 0,
    DoubleBinaryTree = 1,
    Hierarchical = 2,
};

inline const char* algorithmName(Algorithm algorithm) {
    switch (algorithm) {
        case Algorithm::Ring:
            return "ring-allreduce";
        case Algorithm::DoubleBinaryTree:
            return "double-binary-tree-allreduce";
        case Algorithm::Hierarchical:
            return "hierarchical-allreduce";
    }
    return "unknown";
}

struct CollectiveOptions {
    Algorithm algorithm = Algorithm::Ring;
    ReduceOp op = ReduceOp::Sum;
    // Fixed micro-block size for pipelined chunk transfers (elements).
    std::size_t chunkSize = 1024;

    // Hierarchical topology selection.  When `topology.worldSize > 0` it is
    // used directly; otherwise a uniform topology with `ranksPerNode` ranks
    // per node is synthesized (the final node may be smaller).
    int ranksPerNode = 0;
    NodeTopology topology;

    // Multithreaded bounded channel configuration (used by default).
    ChannelConfig channel;

    // When true, execute the schedule on the single-threaded deterministic
    // interpreter instead of OS threads.
    bool deterministicSimulation = false;
    DeterministicConfig deterministicConfig;
};

struct CollectiveResult {
    bool ok = false;
    TensorSet outputs;
    std::vector<std::string> rankErrors;
    ChannelStats stats;
    std::string algorithm;
    int transfers = 0;
};

// Build the schedule for the requested algorithm and input shape.
inline Schedule buildCollectiveSchedule(const TensorSet& inputs,
                                       const CollectiveOptions& options) {
    if (inputs.empty()) {
        throw DdpError("buildCollectiveSchedule: at least one rank tensor is required");
    }
    const int ranks = static_cast<int>(inputs.size());
    const std::size_t length = inputs[0].size();
    for (const auto& tensor : inputs) {
        if (tensor.size() != length) {
            throw DdpError("buildCollectiveSchedule: rank tensors must share one length");
        }
    }
    const std::size_t chunk = options.chunkSize == 0 ? std::size_t{1024} : options.chunkSize;
    const Partition partition = makePartition(length, ranks, chunk);

    switch (options.algorithm) {
        case Algorithm::Ring:
            return buildRingAllReduce(partition, ranks, options.op);
        case Algorithm::DoubleBinaryTree:
            return buildDoubleTreeAllReduce(partition, ranks, options.op);
        case Algorithm::Hierarchical: {
            NodeTopology topology = options.topology.worldSize > 0
                                        ? options.topology
                                        : NodeTopology::makeUniform(
                                              ranks, options.ranksPerNode > 0
                                                          ? options.ranksPerNode
                                                          : ranks);
            return buildHierarchicalAllReduce(partition, topology, options.op);
        }
    }
    throw DdpError("buildCollectiveSchedule: unknown algorithm");
}

// One-shot AllReduce over N rank tensors using the selected protocol and
// execution backend.  Failures are captured per rank in `rankErrors`.
inline CollectiveResult runCollective(const TensorSet& inputs,
                                      const CollectiveOptions& options) {
    Schedule schedule = buildCollectiveSchedule(inputs, options);
    CollectiveResult result;
    result.algorithm = schedule.algorithm;
    result.transfers = schedule.transferCount();

    if (options.deterministicSimulation) {
        try {
            DeterministicResult deterministic =
                runDeterministic(schedule, inputs, options.deterministicConfig);
            result.ok = true;
            result.outputs = std::move(deterministic.outputs);
            result.stats = deterministic.stats;
        } catch (const std::exception& error) {
            result.rankErrors.assign(inputs.size(), error.what());
        }
        return result;
    }

    ThreadedRunResult threaded = runThreadedSim(schedule, inputs, options.channel);
    result.ok = threaded.ok;
    result.outputs = std::move(threaded.outputs);
    result.rankErrors = std::move(threaded.rankErrors);
    result.stats = threaded.stats;
    return result;
}

}  // namespace ddp
