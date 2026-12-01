#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ddp_comm/types.hpp"

namespace ddp {

struct ChannelConfig {
    // Maximum payload bytes queued on a single directed (src -> dst) edge.
    std::size_t capacityBytes = 1u << 20;
    // Maximum number of queued messages on a single directed edge.
    std::size_t maxMessages = 1024;
    // Serialize payload movement per undirected link (half-duplex model).
    bool halfDuplex = false;
    // Per blocking operation timeout; zero means wait indefinitely.
    std::chrono::milliseconds opTimeout{0};
    // Optional simulated per-transfer delay (memory/link transfer model).
    std::chrono::microseconds transferDelay{0};
};

// Cooperative abort signal shared between the channel and external watchdogs.
class AbortToken {
public:
    void abort(std::string reason);
    bool aborted() const noexcept { return aborted_.load(std::memory_order_acquire); }
    std::string reason() const;

private:
    std::atomic<bool> aborted_{false};
    mutable std::mutex reasonMutex_;
    std::string reason_;
};

// Injectable point-to-point channel abstraction.  Implementations must match
// send/recv pairs by (src, dst, tag) and copy the payload (simulated memory
// transfer).  All methods are allowed to block and must honor abort.
class IChannel {
public:
    virtual ~IChannel() = default;

    virtual void send(int src, int dst, const Float* data, std::size_t count, int tag) = 0;
    virtual void recv(int src, int dst, Float* out, std::size_t count, int tag) = 0;
    virtual void abort(const std::string& reason) = 0;
    virtual ChannelStats stats() const = 0;
};

// In-memory multithreaded simulation channel: one bounded FIFO mailbox per
// directed edge, condition-variable blocking with timeout and global abort,
// optional per-undirected-link half-duplex serialization.
class BoundedSimChannel : public IChannel {
public:
    BoundedSimChannel(int worldSize, ChannelConfig config,
                     std::shared_ptr<AbortToken> token = nullptr);
    ~BoundedSimChannel() override;

    void send(int src, int dst, const Float* data, std::size_t count, int tag) override;
    void recv(int src, int dst, Float* out, std::size_t count, int tag) override;
    void abort(const std::string& reason) override;
    ChannelStats stats() const override;

    const ChannelConfig& config() const noexcept { return config_; }
    int worldSize() const noexcept { return world_; }
    std::shared_ptr<AbortToken> token() const { return token_; }

private:
    struct Message {
        int tag = -1;
        std::size_t bytes = 0;
        std::vector<Float> payload;
    };

    struct Edge {
        mutable std::mutex mutex;
        std::condition_variable cv;
        std::deque<Message> queue;
        std::size_t usedBytes = 0;
    };

    void notifyAllEdges();
    void checkAborted() const;
    bool waitForSpace(std::unique_lock<std::mutex>& lock, Edge& edge,
                      std::size_t neededBytes, int src, int dst, int tag);
    bool waitForMessage(std::unique_lock<std::mutex>& lock, Edge& edge,
                        int expectedTag, int src, int dst);

    int world_;
    ChannelConfig config_;
    std::shared_ptr<AbortToken> token_;
    std::vector<std::unique_ptr<Edge>> edges_;
    std::vector<std::mutex> linkMutexes_;  // indexed by min*world+max
    std::atomic<std::uint64_t> messagesSent_{0};
    std::atomic<std::uint64_t> messagesRecv_{0};
    std::atomic<std::uint64_t> bytesSent_{0};
    std::atomic<std::uint64_t> bytesRecv_{0};
    std::atomic<std::size_t> peakQueuedBytes_{0};
};

}  // namespace ddp
