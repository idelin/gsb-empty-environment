#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include "types.hpp"

namespace rdma_sim {

// Shared Receive Queue: a WQE pool consumed by any number of QPs. The
// srq_limit watermark is one-shot, matching IB verbs behavior.
class Srq {
public:
    struct Config {
        std::uint32_t max_wr{0};
        std::uint32_t srq_limit{0};
    };

    Srq(std::uint32_t srq_num, Config config)
        : srq_num_(srq_num),
          max_wr_(config.max_wr),
          srq_limit_(config.srq_limit) {}

    std::uint32_t srq_num() const noexcept { return srq_num_; }

    SimStatus post_recv(const Wqe& wqe) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (wqes_.size() >= max_wr_) {
            return SimStatus::kNoResources;
        }
        wqes_.push_back(wqe);
        return SimStatus::kSuccess;
    }

    SimStatus post_recv_batch(const std::vector<Wqe>& wqes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (static_cast<std::uint32_t>(wqes_.size() + wqes.size()) >
            max_wr_) {
            return SimStatus::kNoResources;
        }
        for (const Wqe& wqe : wqes) {
            wqes_.push_back(wqe);
        }
        return SimStatus::kSuccess;
    }

    Result<Wqe> consume() {
        std::lock_guard<std::mutex> lock(mutex_);
        Result<Wqe> result;
        if (wqes_.empty()) {
            result.status = SimStatus::kNoResources;
            return result;
        }
        std::uint32_t before =
            static_cast<std::uint32_t>(wqes_.size());
        result.value = wqes_.front();
        wqes_.pop_front();
        std::uint32_t after =
            static_cast<std::uint32_t>(wqes_.size());
        result.status = SimStatus::kSuccess;
        maybe_emit_limit_event_locked(before, after);
        return result;
    }

    // Rearms the watermark with a new threshold. If the pool is already below
    // the new threshold the event fires immediately, again only once.
    SimStatus modify_srq(std::uint32_t new_limit) {
        std::lock_guard<std::mutex> lock(mutex_);
        srq_limit_ = (new_limit > max_wr_) ? max_wr_ : new_limit;
        std::uint32_t available =
            static_cast<std::uint32_t>(wqes_.size());
        if (srq_limit_ > 0U && available < srq_limit_) {
            emit_event_locked();
        }
        return SimStatus::kSuccess;
    }

    std::uint32_t srq_limit() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return srq_limit_;
    }

    std::uint32_t available() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<std::uint32_t>(wqes_.size());
    }

    bool poll_event(EventMsg& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (events_.empty()) {
            return false;
        }
        out = events_.front();
        events_.erase(events_.begin());
        return true;
    }

    std::size_t pending_events() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return events_.size();
    }

private:
    void maybe_emit_limit_event_locked(std::uint32_t before,
                                       std::uint32_t after) {
        if (srq_limit_ == 0U) {
            return;
        }
        if (before >= srq_limit_ && after < srq_limit_) {
            emit_event_locked();
        }
    }

    void emit_event_locked() {
        EventMsg msg;
        msg.type = SimEvent::kSrqLimitReached;
        msg.srq_num = srq_num_;
        events_.push_back(msg);
        srq_limit_ = 0U;
    }

    mutable std::mutex mutex_;
    std::deque<Wqe> wqes_;
    std::vector<EventMsg> events_;
    std::uint32_t srq_num_{0};
    std::uint32_t max_wr_{0};
    std::uint32_t srq_limit_{0};
};

// Minimal QP model: every QP simply points at the SRQ it shares.
class Qp {
public:
    Qp(std::uint32_t qp_num, Srq* srq) : qp_num_(qp_num), srq_(srq) {}

    std::uint32_t qp_num() const noexcept { return qp_num_; }

    Result<Wqe> recv_consume() {
        if (srq_ == nullptr) {
            Result<Wqe> result;
            result.status = SimStatus::kInvalidArgument;
            return result;
        }
        return srq_->consume();
    }

private:
    std::uint32_t qp_num_{0};
    Srq* srq_{nullptr};
};

}  // namespace rdma_sim
