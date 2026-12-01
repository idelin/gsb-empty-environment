#include "ddp_comm/runner.hpp"

#include "ddp_comm/reduction.hpp"

#include <exception>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ddp {

void validateInputs(const Schedule& schedule, const TensorSet& inputs) {
    if (static_cast<int>(inputs.size()) != schedule.worldSize) {
        throw DdpError("run: expected " + std::to_string(schedule.worldSize) +
                       " rank tensors, got " + std::to_string(inputs.size()));
    }
    for (int rank = 0; rank < schedule.worldSize; ++rank) {
        if (inputs[static_cast<std::size_t>(rank)].size() != schedule.partition.length) {
            throw DdpError("run: rank " + std::to_string(rank) +
                           " tensor length does not match partition length");
        }
    }
}

namespace {

struct RankMemory {
    std::vector<std::vector<Float>> accumulator;
    std::vector<std::vector<Float>> scratch;
};

std::string describeException(const std::exception_ptr& error) {
    if (!error) {
        return {};
    }
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& ex) {
        return ex.what();
    } catch (...) {
        return "unknown exception";
    }
}

void executeRank(const Schedule& schedule, int rank, const TensorSet& inputs,
                const std::shared_ptr<IChannel>& channel, RankMemory& memory) {
    const int blocks = schedule.partition.blockCount();
    memory.accumulator = splitTensor(schedule.partition, inputs[static_cast<std::size_t>(rank)]);
    memory.scratch.resize(static_cast<std::size_t>(blocks));
    for (int block = 0; block < blocks; ++block) {
        memory.scratch[static_cast<std::size_t>(block)]
            .assign(schedule.partition.blocks[static_cast<std::size_t>(block)].length(),
                    Float{0});
    }

    const RankProgram& program = schedule.programs[static_cast<std::size_t>(rank)];
    for (const Instr& instr : program.instrs) {
        const Block& block = schedule.partition.blocks[static_cast<std::size_t>(instr.block)];
        const std::size_t count = block.length();
        std::vector<Float>& accumulator =
            memory.accumulator[static_cast<std::size_t>(instr.block)];
        std::vector<Float>& scratch =
            memory.scratch[static_cast<std::size_t>(instr.block)];

        switch (instr.kind) {
            case InstrKind::Send:
                channel->send(rank, instr.peer, accumulator.data(), count, instr.tag);
                break;
            case InstrKind::Recv: {
                std::vector<Float>& destination =
                    instr.target == RecvTarget::Accumulator ? accumulator : scratch;
                channel->recv(instr.peer, rank, destination.data(), count, instr.tag);
                break;
            }
            case InstrKind::Reduce:
                reduceElementwise(instr.op, accumulator.data(), scratch.data(), count);
                break;
            case InstrKind::Scale:
                scaleElementwise(accumulator.data(), count, instr.factor);
                break;
        }
    }
}

}  // namespace

ThreadedRunResult runThreaded(const Schedule& schedule, const TensorSet& inputs,
                             const std::shared_ptr<IChannel>& channel,
                             const ThreadedRunnerConfig& config) {
    (void)config;
    validateInputs(schedule, inputs);
    if (!channel) {
        throw DdpError("runThreaded: null channel");
    }

    const int world = schedule.worldSize;
    std::vector<RankMemory> memory(static_cast<std::size_t>(world));
    std::vector<std::exception_ptr> errors(static_cast<std::size_t>(world));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(world));

    for (int rank = 0; rank < world; ++rank) {
        workers.emplace_back([&, rank]() {
            try {
                executeRank(schedule, rank, inputs, channel,
                            memory[static_cast<std::size_t>(rank)]);
            } catch (...) {
                errors[static_cast<std::size_t>(rank)] = std::current_exception();
                try {
                    std::ostringstream message;
                    message << "rank " << rank << " failed: ";
                    try {
                        std::rethrow_exception(std::current_exception());
                    } catch (const std::exception& ex) {
                        message << ex.what();
                    } catch (...) {
                        message << "unknown error";
                    }
                    channel->abort(message.str());
                } catch (...) {
                    // Abort must never mask the original worker error.
                }
            }
        });
    }

    for (std::thread& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }

    ThreadedRunResult result;
    result.stats = channel->stats();
    result.rankErrors.resize(static_cast<std::size_t>(world));
    bool failed = false;
    for (int rank = 0; rank < world; ++rank) {
        result.rankErrors[static_cast<std::size_t>(rank)] =
            describeException(errors[static_cast<std::size_t>(rank)]);
        if (errors[static_cast<std::size_t>(rank)]) {
            failed = true;
        }
    }

    if (!failed) {
        result.ok = true;
        result.outputs.resize(static_cast<std::size_t>(world));
        for (int rank = 0; rank < world; ++rank) {
            result.outputs[static_cast<std::size_t>(rank)] =
                assembleTensor(schedule.partition,
                               memory[static_cast<std::size_t>(rank)].accumulator);
        }
    }
    return result;
}

ThreadedRunResult runThreadedSim(const Schedule& schedule, const TensorSet& inputs,
                               const ChannelConfig& channelConfig,
                               const ThreadedRunnerConfig& runnerConfig) {
    auto channel = std::make_shared<BoundedSimChannel>(schedule.worldSize, channelConfig);
    return runThreaded(schedule, inputs, channel, runnerConfig);
}

}  // namespace ddp
