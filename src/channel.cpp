#include "ddp_comm/channel.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace ddp {

void AbortToken::abort(std::string reason) {
    {
        std::lock_guard<std::mutex> lock(reasonMutex_);
        reason_ = std::move(reason);
    }
    aborted_.store(true, std::memory_order_release);
}

std::string AbortToken::reason() const {
    std::lock_guard<std::mutex> lock(reasonMutex_);
    return reason_;
}

BoundedSimChannel::BoundedSimChannel(int worldSize, ChannelConfig config,
                                     std::shared_ptr<AbortToken> token)
    : world_(worldSize),
      config_(std::move(config)),
      token_(token != nullptr ? std::move(token) : std::make_shared<AbortToken>()),
      linkMutexes_(static_cast<std::size_t>(worldSize) * static_cast<std::size_t>(worldSize)) {
    if (world_ <= 0) {
        throw ChannelError("BoundedSimChannel: worldSize must be positive");
    }
    if (config_.capacityBytes == 0 || config_.maxMessages == 0) {
        throw ChannelError("BoundedSimChannel: buffer capacity must be positive");
    }
    edges_.reserve(static_cast<std::size_t>(world_) * static_cast<std::size_t>(world_));
    for (int u = 0; u < world_; ++u) {
        for (int v = 0; v < world_; ++v) {
            edges_.push_back(std::make_unique<Edge>());
        }
    }
}

BoundedSimChannel::~BoundedSimChannel() = default;

void BoundedSimChannel::notifyAllEdges() {
    for (const std::unique_ptr<Edge>& edge : edges_) {
        edge->cv.notify_all();
    }
}

void BoundedSimChannel::checkAborted() const {
    if (token_->aborted()) {
        throw CollectiveAborted(token_->reason());
    }
}

void BoundedSimChannel::abort(const std::string& reason) {
    token_->abort(reason);
    notifyAllEdges();
}

ChannelStats BoundedSimChannel::stats() const {
    ChannelStats snapshot;
    snapshot.messagesSent = messagesSent_.load(std::memory_order_relaxed);
    snapshot.messagesRecv = messagesRecv_.load(std::memory_order_relaxed);
    snapshot.bytesSent = bytesSent_.load(std::memory_order_relaxed);
    snapshot.bytesRecv = bytesRecv_.load(std::memory_order_relaxed);
    snapshot.maxQueuedBytes = peakQueuedBytes_.load(std::memory_order_relaxed);
    return snapshot;
}

void BoundedSimChannel::send(int src, int dst, const Float* data, std::size_t count, int tag) {
    if (src < 0 || src >= world_ || dst < 0 || dst >= world_ || src == dst) {
        throw ChannelError("send: invalid rank endpoint");
    }
    if (data == nullptr && count > 0) {
        throw ChannelError("send: null payload");
    }
    checkAborted();

    if (config_.transferDelay.count() > 0) {
        std::this_thread::sleep_for(config_.transferDelay);
        checkAborted();
    }

    const std::size_t payloadBytes = count * sizeof(Float);
    if (payloadBytes > config_.capacityBytes) {
        throw ChannelError("send: message larger than edge byte capacity");
    }

    Edge& edge = *edges_[static_cast<std::size_t>(src) * static_cast<std::size_t>(world_) +
                        static_cast<std::size_t>(dst)];
    const auto timeout = config_.opTimeout;
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    {
        std::unique_lock<std::mutex> lock(edge.mutex);
        while (edge.usedBytes + payloadBytes > config_.capacityBytes ||
               edge.queue.size() >= config_.maxMessages) {
            checkAborted();
            if (timeout.count() > 0) {
                const auto remaining = deadline - std::chrono::steady_clock::now();
                if (remaining <= std::chrono::steady_clock::duration::zero()) {
                    throw TimeoutError(src, dst, tag,
                                       "send timed out waiting for bounded buffer space");
                }
                edge.cv.wait_for(lock, remaining);
                if (std::chrono::steady_clock::now() >= deadline) {
                    checkAborted();
                    throw TimeoutError(src, dst, tag,
                                       "send timed out waiting for bounded buffer space");
                }
            } else {
                edge.cv.wait(lock);
            }
        }

        std::unique_lock<std::mutex> linkLock;
        if (config_.halfDuplex) {
            const int lo = std::min(src, dst);
            const int hi = std::max(src, dst);
            linkLock = std::unique_lock<std::mutex>(
                linkMutexes_[static_cast<std::size_t>(lo) * static_cast<std::size_t>(world_) +
                             static_cast<std::size_t>(hi)]);
        }

        Message message;
        message.tag = tag;
        message.bytes = payloadBytes;
        message.payload.assign(data, data + count);
        edge.queue.push_back(std::move(message));
        edge.usedBytes += payloadBytes;

        std::size_t peak = peakQueuedBytes_.load(std::memory_order_relaxed);
        while (edge.usedBytes > peak &&
               !peakQueuedBytes_.compare_exchange_weak(peak, edge.usedBytes,
                                                       std::memory_order_relaxed)) {
        }

        messagesSent_.fetch_add(1, std::memory_order_relaxed);
        bytesSent_.fetch_add(payloadBytes, std::memory_order_relaxed);
        edge.cv.notify_all();
    }
}

void BoundedSimChannel::recv(int src, int dst, Float* out, std::size_t count, int tag) {
    if (src < 0 || src >= world_ || dst < 0 || dst >= world_ || src == dst) {
        throw ChannelError("recv: invalid rank endpoint");
    }
    if (out == nullptr && count > 0) {
        throw ChannelError("recv: null destination");
    }
    checkAborted();

    Edge& edge = *edges_[static_cast<std::size_t>(src) * static_cast<std::size_t>(world_) +
                        static_cast<std::size_t>(dst)];
    const auto timeout = config_.opTimeout;
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    {
        std::unique_lock<std::mutex> lock(edge.mutex);
        while (edge.queue.empty()) {
            checkAborted();
            if (timeout.count() > 0) {
                const auto remaining = deadline - std::chrono::steady_clock::now();
                if (remaining <= std::chrono::steady_clock::duration::zero()) {
                    throw TimeoutError(src, dst, tag,
                                       "recv timed out waiting for message");
                }
                edge.cv.wait_for(lock, remaining);
                if (std::chrono::steady_clock::now() >= deadline) {
                    checkAborted();
                    throw TimeoutError(src, dst, tag, "recv timed out waiting for message");
                }
            } else {
                edge.cv.wait(lock);
            }
        }

        const Message& front = edge.queue.front();
        if (front.tag != tag) {
            throw ScheduleError("recv: FIFO tag mismatch (expected " +
                                std::to_string(tag) + ", got " + std::to_string(front.tag) + ")");
        }
        if (front.payload.size() != count) {
            throw ChannelError("recv: payload length mismatch for tag " + std::to_string(tag));
        }

        std::unique_lock<std::mutex> linkLock;
        if (config_.halfDuplex) {
            const int lo = std::min(src, dst);
            const int hi = std::max(src, dst);
            linkLock = std::unique_lock<std::mutex>(
                linkMutexes_[static_cast<std::size_t>(lo) * static_cast<std::size_t>(world_) +
                             static_cast<std::size_t>(hi)]);
        }

        std::copy(front.payload.begin(), front.payload.end(), out);
        const std::size_t payloadBytes = front.bytes;
        edge.queue.pop_front();
        edge.usedBytes -= payloadBytes;

        messagesRecv_.fetch_add(1, std::memory_order_relaxed);
        bytesRecv_.fetch_add(payloadBytes, std::memory_order_relaxed);
        edge.cv.notify_all();
    }
}

}  // namespace ddp
