#include "ddp_comm/deterministic.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ddp_comm/runner.hpp"
#include "ddp_comm/reduction.hpp"

namespace ddp {

namespace {

struct DetMessage {
    int tag = -1;
    int block = -1;
    std::vector<Float> payload;
};

struct DetEdge {
    std::deque<DetMessage> queue;
    std::size_t usedBytes = 0;
};

struct RankMemory {
    std::vector<std::vector<Float>> accumulator;
    std::vector<std::vector<Float>> scratch;
};

std::string deadlockDiagnostic(const Schedule& schedule,
                               const std::vector<std::size_t>& pc,
                               const std::vector<std::unique_ptr<DetEdge>>& edges,
                               int world) {
    std::ostringstream out;
    out << "deterministic scheduler detected deadlock after fixed-order scan;";
    for (int rank = 0; rank < world; ++rank) {
        const RankProgram& program = schedule.programs[static_cast<std::size_t>(rank)];
        const std::size_t index = pc[static_cast<std::size_t>(rank)];
        if (index < program.instrs.size()) {
            const Instr& instr = program.instrs[index];
            out << " rank " << rank << " blocked at "
                << (instr.kind == InstrKind::Send ? "Send" :
                    instr.kind == InstrKind::Recv ? "Recv" : "local")
                << "(peer=" << instr.peer << ",tag=" << instr.tag
                << ",block=" << instr.block << ");";
        }
    }
    out << " edge occupancy:";
    for (int u = 0; u < world; ++u) {
        for (int v = 0; v < world; ++v) {
            const DetEdge& edge = *edges[static_cast<std::size_t>(u) *
                                         static_cast<std::size_t>(world) +
                                         static_cast<std::size_t>(v)];
            if (!edge.queue.empty()) {
                out << " [" << u << "->" << v << " msgs=" << edge.queue.size()
                    << ",bytes=" << edge.usedBytes << "]";
            }
        }
    }
    return out.str();
}

}  // namespace

DeterministicResult runDeterministic(const Schedule& schedule,
                                    const TensorSet& inputs,
                                    const DeterministicConfig& config) {
    validateInputs(schedule, inputs);
    if (config.capacityBytes == 0 || config.maxMessages == 0) {
        throw DdpError("runDeterministic: buffer capacity must be positive");
    }

    const int world = schedule.worldSize;
    const int blocks = schedule.partition.blockCount();

    std::size_t maxBlockBytes = 0;
    for (const Block& block : schedule.partition.blocks) {
        maxBlockBytes = std::max(maxBlockBytes, block.byteSize());
    }
    if (maxBlockBytes > config.capacityBytes) {
        throw DdpError("runDeterministic: capacityBytes smaller than largest micro-block");
    }

    std::vector<RankMemory> memory(static_cast<std::size_t>(world));
    for (int rank = 0; rank < world; ++rank) {
        memory[static_cast<std::size_t>(rank)].accumulator =
            splitTensor(schedule.partition, inputs[static_cast<std::size_t>(rank)]);
        memory[static_cast<std::size_t>(rank)].scratch.resize(static_cast<std::size_t>(blocks));
        for (int block = 0; block < blocks; ++block) {
            memory[static_cast<std::size_t>(rank)]
                .scratch[static_cast<std::size_t>(block)]
                .assign(schedule.partition.blocks[static_cast<std::size_t>(block)].length(),
                        Float{0});
        }
    }

    std::vector<std::unique_ptr<DetEdge>> edges(
        static_cast<std::size_t>(world) * static_cast<std::size_t>(world));
    for (auto& edge : edges) {
        edge = std::make_unique<DetEdge>();
    }

    std::vector<std::size_t> pc(static_cast<std::size_t>(world), 0);
    DeterministicResult result;
    result.outputs.resize(static_cast<std::size_t>(world));
    result.trace.reserve(static_cast<std::size_t>(schedule.instructionCount()));

    std::uint64_t messagesSent = 0;
    std::uint64_t messagesRecv = 0;
    std::uint64_t bytesSent = 0;
    std::uint64_t bytesRecv = 0;
    std::size_t peakQueuedBytes = 0;
    std::uint64_t contention = 0;
    std::uint64_t round = 0;

    auto edgeAt = [&](int u, int v) -> DetEdge& {
        return *edges[static_cast<std::size_t>(u) * static_cast<std::size_t>(world) +
                      static_cast<std::size_t>(v)];
    };

    while (true) {
        bool anyProgress = false;
        bool allDone = true;

        for (int rank = 0; rank < world; ++rank) {
            const RankProgram& program =
                schedule.programs[static_cast<std::size_t>(rank)];
            RankMemory& rankMemory = memory[static_cast<std::size_t>(rank)];

            while (pc[static_cast<std::size_t>(rank)] < program.instrs.size()) {
                const Instr& instr =
                    program.instrs[pc[static_cast<std::size_t>(rank)]];
                const Block& block =
                    schedule.partition.blocks[static_cast<std::size_t>(instr.block)];
                const std::size_t count = block.length();
                const std::size_t payloadBytes = block.byteSize();
                bool advanced = true;

                if (instr.kind == InstrKind::Reduce) {
                    reduceElementwise(
                        instr.op,
                        rankMemory.accumulator[static_cast<std::size_t>(instr.block)].data(),
                        rankMemory.scratch[static_cast<std::size_t>(instr.block)].data(),
                        count);
                } else if (instr.kind == InstrKind::Scale) {
                    scaleElementwise(
                        rankMemory.accumulator[static_cast<std::size_t>(instr.block)].data(),
                        count, instr.factor);
                } else if (instr.kind == InstrKind::Send) {
                    DetEdge& edge = edgeAt(rank, instr.peer);
                    if (edge.usedBytes + payloadBytes > config.capacityBytes ||
                        edge.queue.size() >= config.maxMessages) {
                        advanced = false;
                    } else {
                        DetMessage message;
                        message.tag = instr.tag;
                        message.block = instr.block;
                        const auto& source =
                            rankMemory.accumulator[static_cast<std::size_t>(instr.block)];
                        message.payload.assign(source.begin(), source.end());
                        edge.queue.push_back(std::move(message));
                        edge.usedBytes += payloadBytes;
                        peakQueuedBytes = std::max(peakQueuedBytes, edge.usedBytes);
                        ++messagesSent;
                        bytesSent += payloadBytes;

                        if (config.halfDuplex) {
                            DetEdge& reverse = edgeAt(instr.peer, rank);
                            if (!reverse.queue.empty()) {
                                ++contention;
                            }
                        }

                        if (config.keepTrace) {
                            TraceEvent event;
                            event.round = round;
                            event.rank = rank;
                            event.kind = InstrKind::Send;
                            event.peer = instr.peer;
                            event.tag = instr.tag;
                            event.block = instr.block;
                            event.bytes = payloadBytes;
                            event.edgeQueuedMessages = edge.queue.size();
                            event.edgeQueuedBytes = edge.usedBytes;
                            result.trace.push_back(event);
                        }
                    }
                } else {  // Recv
                    DetEdge& edge = edgeAt(instr.peer, rank);
                    if (edge.queue.empty()) {
                        advanced = false;
                    } else {
                        const DetMessage& front = edge.queue.front();
                        if (front.tag != instr.tag) {
                            throw ScheduleError(
                                "deterministic scheduler: FIFO tag mismatch for recv tag " +
                                std::to_string(instr.tag) + " (front tag " +
                                std::to_string(front.tag) + ")");
                        }
                        if (front.payload.size() != count) {
                            throw ScheduleError(
                                "deterministic scheduler: block length mismatch for tag " +
                                std::to_string(instr.tag));
                        }
                        std::vector<Float>& destination =
                            instr.target == RecvTarget::Accumulator
                                ? rankMemory.accumulator[static_cast<std::size_t>(instr.block)]
                                : rankMemory.scratch[static_cast<std::size_t>(instr.block)];
                        std::copy(front.payload.begin(), front.payload.end(),
                                  destination.begin());
                        edge.queue.pop_front();
                        edge.usedBytes -= payloadBytes;
                        ++messagesRecv;
                        bytesRecv += payloadBytes;

                        if (config.keepTrace) {
                            TraceEvent event;
                            event.round = round;
                            event.rank = rank;
                            event.kind = InstrKind::Recv;
                            event.peer = instr.peer;
                            event.tag = instr.tag;
                            event.block = instr.block;
                            event.bytes = payloadBytes;
                            event.edgeQueuedMessages = edge.queue.size();
                            event.edgeQueuedBytes = edge.usedBytes;
                            result.trace.push_back(event);
                        }
                    }
                }

                if (!advanced) {
                    break;
                }
                pc[static_cast<std::size_t>(rank)] += 1;
                anyProgress = true;
            }

            if (pc[static_cast<std::size_t>(rank)] < program.instrs.size()) {
                allDone = false;
            }
        }

        if (allDone) {
            break;
        }
        if (!anyProgress) {
            throw DeadlockError(deadlockDiagnostic(schedule, pc, edges, world));
        }
        ++round;
        if (round > config.maxRounds) {
            throw DeadlockError("deterministic scheduler exceeded maxRounds");
        }
    }

    for (int rank = 0; rank < world; ++rank) {
        result.outputs[static_cast<std::size_t>(rank)] =
            assembleTensor(schedule.partition,
                           memory[static_cast<std::size_t>(rank)].accumulator);
    }
    result.rounds = round + 1;
    result.halfDuplexContention = contention;
    result.stats.messagesSent = messagesSent;
    result.stats.messagesRecv = messagesRecv;
    result.stats.bytesSent = bytesSent;
    result.stats.bytesRecv = bytesRecv;
    result.stats.maxQueuedBytes = peakQueuedBytes;
    return result;
}

}  // namespace ddp
