#include "tls13_guard/tls13_guard.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace tls13_guard {

void TicketRegistry::upsert(TicketInfo ticket) {
    std::lock_guard<std::mutex> lock(mutex_);
    tickets_[ticket.ticket_id] = std::move(ticket);
}

bool TicketRegistry::find(const Bytes& ticket_id, TicketInfo& result) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = tickets_.find(ticket_id);
    if (iterator == tickets_.end()) {
        return false;
    }
    result = iterator->second;
    return true;
}

void TicketRegistry::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    tickets_.clear();
}

std::size_t TicketRegistry::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tickets_.size();
}

ReplayWindow::ReplayWindow(ReplayPolicy policy) : policy_(std::move(policy)) {}

void ReplayWindow::prune(std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);

    while (!order_.empty()) {
        const std::uint64_t seen_at = order_.front().second;
        if (now_ms < seen_at || now_ms - seen_at <= policy_.window_ms) {
            break;
        }
        seen_.erase(order_.front().first);
        order_.pop_front();
    }

    while (seen_.size() > policy_.max_entries && !order_.empty()) {
        seen_.erase(order_.front().first);
        order_.pop_front();
    }
}

bool ReplayWindow::check_and_remember(const Bytes& ticket_id,
                                      const Bytes& binder,
                                      std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);

    while (!order_.empty()) {
        const std::uint64_t seen_at = order_.front().second;
        if (now_ms < seen_at || now_ms - seen_at <= policy_.window_ms) {
            break;
        }
        seen_.erase(order_.front().first);
        order_.pop_front();
    }

    const ReplayKey key = std::make_pair(ticket_id, binder);
    if (seen_.find(key) != seen_.end()) {
        return true;
    }

    seen_.emplace(key, now_ms);
    order_.emplace_back(key, now_ms);

    while (seen_.size() > policy_.max_entries && !order_.empty()) {
        seen_.erase(order_.front().first);
        order_.pop_front();
    }
    return false;
}

void ReplayWindow::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    seen_.clear();
    order_.clear();
}

std::size_t ReplayWindow::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return seen_.size();
}

Status validate_ticket_age(const TicketInfo& ticket,
                           std::uint32_t obfuscated_ticket_age,
                           std::uint64_t now_ms,
                           const AgePolicy& policy,
                           TicketAgeAssessment& assessment) {
    if (ticket.ticket_id.empty()) {
        return Status::failure(ErrorCode::MalformedPskExtension,
                               "ticket identity is empty");
    }

    const std::uint32_t deobfuscated_age = obfuscated_ticket_age - ticket.age_add;
    const std::int64_t client_age = static_cast<std::int64_t>(deobfuscated_age);
    const std::int64_t server_age =
        static_cast<std::int64_t>(now_ms) - static_cast<std::int64_t>(ticket.issued_at_ms);
    const std::int64_t delta = client_age - server_age;
    const std::int64_t skew_limit = static_cast<std::int64_t>(policy.clock_skew_ms);

    const std::uint64_t server_age_unsigned =
        server_age >= 0 ? static_cast<std::uint64_t>(server_age) : 0U;
    const bool within_skew = delta >= -skew_limit && delta <= skew_limit;
    const bool within_lifetime =
        static_cast<std::uint64_t>(client_age) <= ticket.lifetime_ms &&
        server_age_unsigned <= ticket.lifetime_ms;

    assessment.obfuscated_age_ms = obfuscated_ticket_age;
    assessment.deobfuscated_age_ms = deobfuscated_age;
    assessment.server_age_ms = server_age;
    assessment.age_delta_ms = delta;
    assessment.within_window = within_skew && within_lifetime;

    if (!assessment.within_window) {
        return Status::failure(ErrorCode::TicketAgeOutOfWindow,
                                "deobfuscated ticket age is outside the allowed time window");
    }
    return Status::success();
}

Status evaluate_request_method(std::string_view method,
                               bool in_early_data,
                               const EarlyDataPolicy& policy) {
    if (method.empty()) {
        return Status::failure(ErrorCode::InvalidRequestMethod, "request method is empty");
    }

    std::string normalized;
    normalized.reserve(method.size());
    for (char character : method) {
        normalized.push_back(
            static_cast<char>(std::toupper(static_cast<unsigned char>(character))));
    }

    for (const std::string& blocked_method : policy.blocked_methods) {
        if (normalized == blocked_method && in_early_data) {
            return Status::failure(ErrorCode::NonIdempotentEarlyData,
                                    "method " + normalized +
                                        " is forbidden in TLS 1.3 0-RTT early data");
        }
    }
    return Status::success();
}

}  // namespace tls13_guard
