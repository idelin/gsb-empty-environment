#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;

namespace {

// Wraps a real bounded channel and stalls the first send issued by one rank,
// simulating a stalled/unresponsive rank.  Peer receives still enforce the
// channel operation timeout.
class StallChannel : public IChannel {
public:
    StallChannel(std::shared_ptr<BoundedSimChannel> inner, int stallRank,
                  std::chrono::milliseconds stallFor)
        : inner_(std::move(inner)), stallRank_(stallRank), stallFor_(stallFor) {}

    void send(int src, int dst, const Float* data, std::size_t count, int tag) override {
        if (src == stallRank_ && !stalled_.exchange(true, std::memory_order_acq_rel)) {
            std::this_thread::sleep_for(stallFor_);
        }
        inner_->send(src, dst, data, count, tag);
    }

    void recv(int src, int dst, Float* out, std::size_t count, int tag) override {
        inner_->recv(src, dst, out, count, tag);
    }

    void abort(const std::string& reason) override { inner_->abort(reason); }
    ChannelStats stats() const override { return inner_->stats(); }

private:
    std::shared_ptr<BoundedSimChannel> inner_;
    int stallRank_;
    std::chrono::milliseconds stallFor_;
    std::atomic<bool> stalled_{false};
};

}  // namespace

TEST_CASE(fault_timeout_on_one_rank_aborts_all_peers) {
    const int ranks = 4;
    const Partition partition = makePartition(16, ranks, 4);
    const TensorSet inputs = ddp_test::randomInputs(ranks, 16, 123U);
    const Schedule schedule = buildRingAllReduce(partition, ranks, ReduceOp::Sum);

    ChannelConfig channelConfig;
    channelConfig.opTimeout = std::chrono::milliseconds(150);
    auto inner = std::make_shared<BoundedSimChannel>(ranks, channelConfig);
    auto channel = std::make_shared<StallChannel>(
        inner, 0, std::chrono::milliseconds(700));

    const ThreadedRunResult result = runThreaded(schedule, inputs, channel);

    CHECK(!result.ok);
    int nonEmptyErrors = 0;
    int timeoutErrors = 0;
    int abortErrors = 0;
    for (const std::string& error : result.rankErrors) {
        if (!error.empty()) {
            ++nonEmptyErrors;
        }
        if (error.find("timed out") != std::string::npos) {
            ++timeoutErrors;
        }
        if (error.find("aborted") != std::string::npos ||
            error.find("failed") != std::string::npos) {
            ++abortErrors;
        }
    }
    // Every rank worker was joined and reported a failure: clean global abort.
    CHECK_EQ(nonEmptyErrors, ranks);
    CHECK(timeoutErrors >= 1);
    CHECK(abortErrors >= 1);

    // The stalled root never injected its first message, so the channel
    // counters stay coherent (the decorator delegates stats to the channel).
    const ChannelStats stats = channel->stats();
    CHECK_EQ(stats.messagesSent, std::uint64_t{0});
    CHECK_EQ(stats.messagesRecv, std::uint64_t{0});
}

TEST_CASE(fault_external_interrupt_propagates_to_all_ranks) {
    const int ranks = 4;
    const Partition partition = makePartition(4096, ranks, 16);
    const TensorSet inputs = ddp_test::randomInputs(ranks, 4096, 321U);
    const Schedule schedule = buildRingAllReduce(partition, ranks, ReduceOp::Sum);

    ChannelConfig channelConfig;
    channelConfig.transferDelay = std::chrono::microseconds(400);
    auto channel = std::make_shared<BoundedSimChannel>(ranks, channelConfig);

    std::atomic<bool> watchdogFired{false};
    std::thread watchdog([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        channel->abort("watchdog injected interrupt");
        watchdogFired.store(true, std::memory_order_release);
    });

    const ThreadedRunResult result = runThreaded(schedule, inputs, channel);
    watchdog.join();

    CHECK(watchdogFired.load());
    CHECK(!result.ok);
    int propagatedReason = 0;
    for (const std::string& error : result.rankErrors) {
        CHECK(!error.empty());
        if (error.find("watchdog injected interrupt") != std::string::npos) {
            ++propagatedReason;
        }
    }
    // At least the ranks blocked in channel waits observe the abort reason.
    CHECK(propagatedReason >= 1);
}

TEST_CASE(fault_decorator_channel_can_be_injected) {
    // The runner depends only on IChannel; a trivial delegating wrapper proves
    // the abstraction is injectable and stats flow through.
    const int ranks = 3;
    const Partition partition = makePartition(24, ranks, 8);
    const TensorSet inputs = ddp_test::randomInputs(ranks, 24, 77U);
    const Schedule schedule = buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Max);

    auto inner = std::make_shared<BoundedSimChannel>(ranks, ChannelConfig{});
    auto wrapper = std::make_shared<StallChannel>(inner, -1, std::chrono::milliseconds(0));
    // stallRank=-1 never matches, so this is a pure pass-through decorator.
    const ThreadedRunResult result = runThreaded(schedule, inputs, wrapper);
    CHECK_MSG(result.ok, result.rankErrors.empty() ? "failed" : result.rankErrors[0]);
    const std::vector<Float> reference = referenceAllReduce(inputs, ReduceOp::Max);
    for (int rank = 0; rank < ranks; ++rank) {
        CHECK(bitwiseEqual(result.outputs[static_cast<std::size_t>(rank)], reference));
    }
    const ChannelStats stats = wrapper->stats();
    CHECK(stats.messagesSent > 0);
    CHECK(stats.messagesRecv > 0);
    CHECK_EQ(stats.messagesSent, stats.messagesRecv);
}
