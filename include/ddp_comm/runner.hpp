#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ddp_comm/channel.hpp"
#include "ddp_comm/schedule.hpp"
#include "ddp_comm/types.hpp"

namespace ddp {

struct ThreadedRunResult {
    bool ok = false;
    TensorSet outputs;          // valid when ok
    std::vector<std::string> rankErrors;  // one entry per rank (empty = success)
    ChannelStats stats;
};

struct ThreadedRunnerConfig {
    // When true, a failure on any rank aborts the shared channel and all
    // peer workers are unwound cleanly.
    bool propagateAndAbort = true;
};

// Execute a schedule with one OS thread per rank over an injectable channel.
// The channel is typically a BoundedSimChannel; test decorators may wrap it
// to inject stalls or faults.  Every worker exception is captured per rank;
// the channel is aborted so blocked peers wake with CollectiveAborted.
ThreadedRunResult runThreaded(const Schedule& schedule,
                              const TensorSet& inputs,
                              const std::shared_ptr<IChannel>& channel,
                              const ThreadedRunnerConfig& config = {});

// Convenience: build a BoundedSimChannel and run the schedule.
ThreadedRunResult runThreadedSim(const Schedule& schedule,
                                 const TensorSet& inputs,
                                 const ChannelConfig& channelConfig = {},
                                 const ThreadedRunnerConfig& runnerConfig = {});

// Build N rank input tensors from per-rank generator callbacks is left to
// callers; this helper validates the input set shape.
void validateInputs(const Schedule& schedule, const TensorSet& inputs);

}  // namespace ddp
