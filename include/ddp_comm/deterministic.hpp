#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ddp_comm/schedule.hpp"
#include "ddp_comm/types.hpp"

namespace ddp {

struct DeterministicConfig {
    std::size_t capacityBytes = 1u << 20;  // per directed edge
    std::size_t maxMessages = 1024;       // per directed edge
    bool halfDuplex = false;               // record link contention
    bool keepTrace = true;
    std::uint64_t maxRounds = 4'000'000;
};

struct TraceEvent {
    std::uint64_t round = 0;
    int rank = -1;
    InstrKind kind = InstrKind::Send;
    int peer = -1;
    int tag = -1;
    int block = -1;
    std::size_t bytes = 0;
    std::size_t edgeQueuedMessages = 0;
    std::size_t edgeQueuedBytes = 0;
};

struct DeterministicResult {
    TensorSet outputs;
    std::vector<TraceEvent> trace;
    ChannelStats stats;
    std::uint64_t rounds = 0;
    std::uint64_t halfDuplexContention = 0;
};

// Single-threaded cooperative interpreter of a Schedule.  Ranks are advanced
// in fixed rank order; bounded FIFO edge buffers are simulated exactly and a
// full non-progressing round is reported as a deadlock.  Execution order is
// independent of the host scheduler, so repeated runs are bitwise identical.
DeterministicResult runDeterministic(const Schedule& schedule,
                                     const TensorSet& inputs,
                                     const DeterministicConfig& config = {});

}  // namespace ddp
