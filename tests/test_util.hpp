#pragma once

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cstdint>
#include <random>
#include <memory>
#include <string>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"

namespace ddp_test {

// Channel decorator that counts globally in-flight messages (sent but not yet
// received) and records the peak, used to prove chunk pipeline overlap.
class ConcurrencyChannel : public ddp::IChannel {
public:
    explicit ConcurrencyChannel(std::shared_ptr<ddp::BoundedSimChannel> inner)
        : inner_(std::move(inner)) {}

    void send(int src, int dst, const ddp::Float* data, std::size_t count, int tag) override {
        inner_->send(src, dst, data, count, tag);
        const int current = inFlight_.fetch_add(1, std::memory_order_acq_rel) + 1;
        updatePeak(current);
    }

    void recv(int src, int dst, ddp::Float* out, std::size_t count, int tag) override {
        inner_->recv(src, dst, out, count, tag);
        inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    void abort(const std::string& reason) override { inner_->abort(reason); }
    ddp::ChannelStats stats() const override { return inner_->stats(); }
    int peakInFlight() const { return peak_.load(std::memory_order_acquire); }

private:
    void updatePeak(int current) {
        int peak = peak_.load(std::memory_order_acquire);
        while (current > peak &&
               !peak_.compare_exchange_weak(peak, current, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
        }
    }

    std::shared_ptr<ddp::BoundedSimChannel> inner_;
    std::atomic<int> inFlight_{0};
    std::atomic<int> peak_{0};
};

inline ddp::TensorSet randomInputs(int ranks, std::size_t length, std::uint32_t seed,
                                   float low = -1.0F, float high = 1.0F) {
    ddp::TensorSet inputs(static_cast<std::size_t>(ranks));
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> distribution(low, high);
    for (int rank = 0; rank < ranks; ++rank) {
        inputs[static_cast<std::size_t>(rank)].resize(length);
        for (std::size_t i = 0; i < length; ++i) {
            inputs[static_cast<std::size_t>(rank)][i] = distribution(rng);
        }
    }
    return inputs;
}

inline ddp::TensorSet integerInputs(int ranks, std::size_t length, std::uint32_t seed,
                                     int low = -64, int high = 64) {
    ddp::TensorSet inputs(static_cast<std::size_t>(ranks));
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> distribution(low, high);
    for (int rank = 0; rank < ranks; ++rank) {
        inputs[static_cast<std::size_t>(rank)].resize(length);
        for (std::size_t i = 0; i < length; ++i) {
            inputs[static_cast<std::size_t>(rank)][i] = static_cast<float>(distribution(rng));
        }
    }
    return inputs;
}

inline std::size_t maxBlockBytes(const ddp::Schedule& schedule) {
    std::size_t largest = 0;
    for (const ddp::Block& block : schedule.partition.blocks) {
        largest = std::max(largest, block.byteSize());
    }
    return largest;
}

// Validate a schedule against the global reference in every execution mode:
// deterministic interpreter (twice, bitwise), real-thread channel, and the
// tightest bounded + half-duplex buffer configuration in both backends.
inline void expectCollectiveCorrect(const ddp::Schedule& schedule,
                                    const ddp::TensorSet& inputs,
                                    ddp::ReduceOp op,
                                    float tolerance = 1.0e-4F,
                                    bool tightBuffers = true) {
    using namespace ddp;

    CHECK(validateSchedulePairing(schedule));
    const std::vector<Float> reference = referenceAllReduce(inputs, op);

    DeterministicConfig deterministicConfig;
    const DeterministicResult deterministic = runDeterministic(schedule, inputs, deterministicConfig);
    CHECK_EQ(deterministic.outputs.size(), inputs.size());
    for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
        CHECK_MSG(tensorsNear(deterministic.outputs[rank], reference, tolerance),
                  "deterministic result diverges from reference at rank " + std::to_string(rank));
    }

    const DeterministicResult deterministicRepeat =
        runDeterministic(schedule, inputs, deterministicConfig);
    for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
        CHECK(bitwiseEqual(deterministic.outputs[rank],
                           deterministicRepeat.outputs[rank]));
    }

    const ThreadedRunResult threaded = runThreadedSim(schedule, inputs, ChannelConfig{});
    CHECK_MSG(threaded.ok,
              threaded.rankErrors.empty() ? "threaded run failed"
                                          : threaded.rankErrors[0]);
    for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
        CHECK_MSG(tensorsNear(threaded.outputs[rank], reference, tolerance),
                  "threaded result diverges from reference at rank " + std::to_string(rank));
        CHECK_MSG(bitwiseEqual(deterministic.outputs[rank], threaded.outputs[rank]),
                  "deterministic and threaded outputs are not bitwise identical");
    }

    if (tightBuffers) {
        const std::size_t capacity = std::max<std::size_t>(maxBlockBytes(schedule), 16U);

        DeterministicConfig tightDeterministic;
        tightDeterministic.capacityBytes = capacity;
        tightDeterministic.maxMessages = 1;
        tightDeterministic.halfDuplex = true;
        const DeterministicResult tightDet =
            runDeterministic(schedule, inputs, tightDeterministic);
        for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
            CHECK(bitwiseEqual(deterministic.outputs[rank], tightDet.outputs[rank]));
        }

        ChannelConfig tightChannel;
        tightChannel.capacityBytes = capacity;
        tightChannel.maxMessages = 1;
        tightChannel.halfDuplex = true;
        tightChannel.opTimeout = std::chrono::milliseconds(10000);
        const ThreadedRunResult tightThreaded =
            runThreadedSim(schedule, inputs, tightChannel);
        CHECK_MSG(tightThreaded.ok,
                  tightThreaded.rankErrors.empty() ? "tight threaded run failed"
                                                   : tightThreaded.rankErrors[0]);
        for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
            CHECK(tensorsNear(tightThreaded.outputs[rank], reference, tolerance));
            CHECK(bitwiseEqual(deterministic.outputs[rank], tightThreaded.outputs[rank]));
        }
    }
}

}  // namespace ddp_test
