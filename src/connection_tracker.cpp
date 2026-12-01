#include "maglev/connection_tracker.h"

#include <iterator>
#include <stdexcept>
#include <utility>

namespace maglev {
namespace {

int compare_address(const IpAddress& lhs, const IpAddress& rhs) noexcept {
    const auto lhs_family = static_cast<unsigned int>(lhs.family);
    const auto rhs_family = static_cast<unsigned int>(rhs.family);
    if (lhs_family != rhs_family) {
        return lhs_family < rhs_family ? -1 : 1;
    }
    const std::size_t byte_count = lhs.is_ipv4() ? 4U : 16U;
    for (std::size_t index = 0; index < byte_count; ++index) {
        if (lhs.bytes[index] != rhs.bytes[index]) {
            return lhs.bytes[index] < rhs.bytes[index] ? -1 : 1;
        }
    }
    return 0;
}

bool endpoint_less(const IpAddress& lhs_address,
                   std::uint16_t lhs_port,
                   const IpAddress& rhs_address,
                   std::uint16_t rhs_port) noexcept {
    const int address_order = compare_address(lhs_address, rhs_address);
    if (address_order != 0) {
        return address_order < 0;
    }
    return lhs_port < rhs_port;
}

FlowKey canonical_flow(const FlowKey& flow) noexcept {
    if (!endpoint_less(flow.destination, flow.destination_port,
                       flow.source, flow.source_port)) {
        return flow;
    }
    FlowKey canonical = flow;
    std::swap(canonical.source, canonical.destination);
    std::swap(canonical.source_port, canonical.destination_port);
    return canonical;
}

}  // namespace

ConnectionTracker::ConnectionTracker(ConnectionTrackerOptions options)
    : options_(options) {
    if (options_.capacity == 0U) {
        throw std::invalid_argument("connection tracker capacity must be positive");
    }
    if (options_.idle_timeout <= std::chrono::milliseconds::zero()) {
        throw std::invalid_argument("connection idle timeout must be positive");
    }
    if (options_.fin_timeout < std::chrono::milliseconds::zero()) {
        throw std::invalid_argument("FIN timeout must not be negative");
    }
    if (options_.rst_timeout < std::chrono::milliseconds::zero()) {
        throw std::invalid_argument("RST timeout must not be negative");
    }
}

std::optional<TrackDecision> ConnectionTracker::process(
    const FlowKey& flow,
    const TcpFlags& flags,
    TimePoint now,
    const SelectBackend& select_backend,
    const BackendUsable& backend_usable) {
    const FlowKey connection_key = canonical_flow(flow);
    std::lock_guard<std::mutex> lock(mutex_);
    evict_expired_front(now);

    auto entry_iterator = entries_.find(connection_key);
    if (entry_iterator != entries_.end() &&
        expired(entry_iterator->second, now)) {
        erase_entry(entry_iterator);
        entry_iterator = entries_.end();
    }

    if (entry_iterator != entries_.end()) {
        Entry& entry = entry_iterator->second;
        RouteKind kind = RouteKind::Existing;

        // A closed entry may be reused by a fresh handshake, but ordinary
        // packets keep their short RST grace period and stay pinned.
        if (entry.state == ConnectionState::Closed && flags.syn) {
            erase_entry(entry_iterator);
            entry_iterator = entries_.end();
        } else {
            if (!backend_usable(entry.backend_id)) {
                std::optional<std::string> replacement = select_backend(flow);
                if (!replacement.has_value()) {
                    erase_entry(entry_iterator);
                    return std::nullopt;
                }
                entry.backend_id = std::move(*replacement);
                kind = RouteKind::Failover;
            }

            apply_packet(entry, flags, now);
            touch(entry);
            return TrackDecision{entry.backend_id, kind, entry.state};
        }
    }

    if (!flags.syn) {
        return std::nullopt;
    }

    std::optional<std::string> backend = select_backend(flow);
    if (!backend.has_value()) {
        return std::nullopt;
    }

    evict_expired_front(now);
    while (entries_.size() >= options_.capacity && !lru_.empty()) {
        evict_front();
    }

    const std::string backend_id = std::move(*backend);
    insert(connection_key, backend_id, ConnectionState::SynReceived, now);
    return TrackDecision{
        backend_id,
        RouteKind::New,
        ConnectionState::SynReceived,
    };
}

std::optional<ConnectionInfo> ConnectionTracker::inspect(
    const FlowKey& flow,
    TimePoint now) {
    const FlowKey connection_key = canonical_flow(flow);
    std::lock_guard<std::mutex> lock(mutex_);
    evict_expired_front(now);

    auto iterator = entries_.find(connection_key);
    if (iterator == entries_.end()) {
        return std::nullopt;
    }
    if (expired(iterator->second, now)) {
        erase_entry(iterator);
        return std::nullopt;
    }

    const Entry& entry = iterator->second;
    return ConnectionInfo{entry.flow, entry.backend_id, entry.state,
                          entry.last_activity};
}

bool ConnectionTracker::erase(const FlowKey& flow) {
    const FlowKey connection_key = canonical_flow(flow);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = entries_.find(connection_key);
    if (iterator == entries_.end()) {
        return false;
    }
    erase_entry(iterator);
    return true;
}

void ConnectionTracker::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    lru_.clear();
}

std::size_t ConnectionTracker::purge_expired(TimePoint now) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t removed = 0;
    for (auto iterator = lru_.begin(); iterator != lru_.end();) {
        const auto entry_iterator = entries_.find(*iterator);
        if (entry_iterator == entries_.end()) {
            iterator = lru_.erase(iterator);
            continue;
        }
        if (!expired(entry_iterator->second, now)) {
            ++iterator;
            continue;
        }
        entries_.erase(entry_iterator);
        iterator = lru_.erase(iterator);
        ++removed;
    }
    return removed;
}

std::size_t ConnectionTracker::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

bool ConnectionTracker::expired(const Entry& entry,
                                TimePoint now) const noexcept {
    if (entry.has_grace_deadline && now >= entry.grace_deadline) {
        return true;
    }
    if (now <= entry.last_activity) {
        return false;
    }
    return (now - entry.last_activity) >= options_.idle_timeout;
}

void ConnectionTracker::touch(Entry& entry) {
    lru_.splice(lru_.end(), lru_, entry.lru_iterator);
}

void ConnectionTracker::erase_entry(Map::iterator iterator) {
    lru_.erase(iterator->second.lru_iterator);
    entries_.erase(iterator);
}

void ConnectionTracker::evict_front() {
    if (lru_.empty()) {
        return;
    }
    const FlowKey flow = lru_.front();
    const auto iterator = entries_.find(flow);
    if (iterator != entries_.end()) {
        entries_.erase(iterator);
    }
    lru_.pop_front();
}

void ConnectionTracker::evict_expired_front(TimePoint now) {
    while (!lru_.empty()) {
        const auto iterator = entries_.find(lru_.front());
        if (iterator == entries_.end()) {
            lru_.pop_front();
            continue;
        }
        if (!expired(iterator->second, now)) {
            break;
        }
        evict_front();
    }
}

void ConnectionTracker::insert(const FlowKey& flow,
                               std::string backend_id,
                               ConnectionState state,
                               TimePoint now) {
    lru_.push_back(flow);
    Entry entry;
    entry.flow = flow;
    entry.backend_id = std::move(backend_id);
    entry.state = state;
    entry.last_activity = now;
    entry.lru_iterator = std::prev(lru_.end());
    entries_.emplace(flow, std::move(entry));
}

void ConnectionTracker::apply_packet(Entry& entry,
                                     const TcpFlags& flags,
                                     TimePoint now) {
    if (flags.rst) {
        entry.state = ConnectionState::Closed;
        entry.grace_deadline = now + options_.rst_timeout;
        entry.has_grace_deadline = true;
    } else if (flags.fin) {
        switch (entry.state) {
            case ConnectionState::SynReceived:
                entry.state = ConnectionState::Closing;
                break;
            case ConnectionState::Established:
                entry.state = ConnectionState::FinWait;
                break;
            case ConnectionState::FinWait:
                entry.state = ConnectionState::TimeWait;
                break;
            case ConnectionState::TimeWait:
            case ConnectionState::Closing:
            case ConnectionState::Closed:
                break;
        }
        entry.grace_deadline = now + options_.fin_timeout;
        entry.has_grace_deadline = true;
    } else if (flags.syn) {
        if (entry.state == ConnectionState::Closed) {
            entry.state = ConnectionState::SynReceived;
            entry.has_grace_deadline = false;
        }
    } else if (flags.ack && entry.state == ConnectionState::SynReceived) {
        entry.state = ConnectionState::Established;
    }

    if (entry.state != ConnectionState::Closed) {
        entry.last_activity = now;
    }
}

}  // namespace maglev
