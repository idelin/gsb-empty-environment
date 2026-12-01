#pragma once

#include "h2guard/types.hpp"

#include <cstdint>
#include <deque>

namespace h2guard {

struct RstMetrics {
    std::size_t rst_count = 0;
    std::size_t zero_response_rst_count = 0;
    std::size_t request_count = 0;
    double zero_response_ratio = 0.0;
};

class RapidResetDetector {
private:
    struct ResetEvent {
        std::uint64_t timestamp_ms = 0;
        std::uint32_t stream_id = 0;
        bool response_started = false;
    };

    RstPolicy policy_;
    std::deque<ResetEvent> reset_events_;
    std::deque<std::uint64_t> request_times_;

    void prune(std::uint64_t now_ms) {
        while (!reset_events_.empty() &&
               now_ms >= reset_events_.front().timestamp_ms &&
               now_ms - reset_events_.front().timestamp_ms >= policy_.window_ms) {
            reset_events_.pop_front();
        }
        while (!request_times_.empty() &&
               now_ms >= request_times_.front() &&
               now_ms - request_times_.front() >= policy_.window_ms) {
            request_times_.pop_front();
        }
    }

public:
    explicit RapidResetDetector(RstPolicy policy = RstPolicy{}) : policy_(policy) {}

    void note_request(std::uint64_t now_ms) {
        request_times_.push_back(now_ms);
        if (request_times_.size() > policy_.max_tracked_events) {
            request_times_.pop_front();
        }
        prune(now_ms);
    }

    Result observe_reset(std::uint64_t now_ms,
                         std::uint32_t stream_id,
                         bool response_started) {
        prune(now_ms);
        reset_events_.push_back(ResetEvent{now_ms, stream_id, response_started});
        if (reset_events_.size() > policy_.max_tracked_events) {
            reset_events_.pop_front();
        }
        prune(now_ms);

        std::size_t zero_response = 0;
        for (const ResetEvent& event : reset_events_) {
            if (!event.response_started) {
                ++zero_response;
            }
        }

        if (reset_events_.size() >= policy_.max_rst_in_window) {
            return Result(ErrorCode::RstRateExceeded,
                          "RST_STREAM rate exceeds sliding-window limit");
        }

        if (reset_events_.size() >= policy_.min_rst_for_ratio) {
            const double ratio =
                static_cast<double>(zero_response) /
                static_cast<double>(reset_events_.size());
            if (ratio >= policy_.max_zero_response_ratio) {
                return Result(ErrorCode::ZeroResponseResetRatio,
                              "zero-response RST_STREAM ratio exceeds limit");
            }
        }
        return Result::success();
    }

    RstMetrics metrics(std::uint64_t now_ms) {
        prune(now_ms);
        RstMetrics result;
        result.rst_count = reset_events_.size();
        result.request_count = request_times_.size();
        for (const ResetEvent& event : reset_events_) {
            if (!event.response_started) ++result.zero_response_rst_count;
        }
        if (result.rst_count != 0) {
            result.zero_response_ratio =
                static_cast<double>(result.zero_response_rst_count) /
                static_cast<double>(result.rst_count);
        }
        return result;
    }

    void reset() {
        reset_events_.clear();
        request_times_.clear();
    }
};

} // namespace h2guard
