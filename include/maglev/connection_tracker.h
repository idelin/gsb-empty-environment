#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "maglev/flow.h"

namespace maglev {

enum class ConnectionState : std::uint8_t {
    SynReceived = 0,
    Established = 1,
    FinWait = 2,
    Closing = 3,
    TimeWait = 4,
    Closed = 5,
};

enum class RouteKind : std::uint8_t {
    New = 0,
    Existing = 1,
    Failover = 2,
};

struct ConnectionInfo {
    FlowKey flow;
    std::string backend_id;
    ConnectionState state{ConnectionState::SynReceived};
    std::chrono::steady_clock::time_point last_activity{};
};

struct TrackDecision {
    std::string backend_id;
    RouteKind kind{RouteKind::New};
    ConnectionState state{ConnectionState::SynReceived};
};

struct ConnectionTrackerOptions {
    std::size_t capacity{65536};
    std::chrono::milliseconds idle_timeout{300000};
    std::chrono::milliseconds fin_timeout{30000};
    std::chrono::milliseconds rst_timeout{1000};
};

class ConnectionTracker {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using SelectBackend =
        std::function<std::optional<std::string>(const FlowKey&)>;
    using BackendUsable = std::function<bool(const std::string&)>;

    explicit ConnectionTracker(ConnectionTrackerOptions options = {});

    // The five-tuple is canonicalized by endpoint, so both TCP directions map
    // to one record. A packet for an existing flow is pinned to its original
    // backend while that backend remains reusable. Unknown non-SYN packets are
    // dropped. A successful new SYN is inserted into the fixed-capacity LRU
    // table.
    [[nodiscard]] std::optional<TrackDecision> process(
        const FlowKey& flow,
        const TcpFlags& flags,
        TimePoint now,
        const SelectBackend& select_backend,
        const BackendUsable& backend_usable);

    [[nodiscard]] std::optional<ConnectionInfo> inspect(
        const FlowKey& flow,
        TimePoint now);

    bool erase(const FlowKey& flow);
    void clear();

    // Removes every entry whose idle or FIN/RST grace deadline has elapsed.
    std::size_t purge_expired(TimePoint now);

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t capacity() const noexcept {
        return options_.capacity;
    }

private:
    using LruList = std::list<FlowKey>;
    using LruIterator = LruList::iterator;

    struct Entry {
        FlowKey flow;
        std::string backend_id;
        ConnectionState state{ConnectionState::SynReceived};
        TimePoint last_activity{};
        TimePoint grace_deadline{};
        bool has_grace_deadline{false};
        LruIterator lru_iterator;
    };

    using Map = std::unordered_map<FlowKey, Entry, FlowKeyHash>;

    [[nodiscard]] bool expired(const Entry& entry, TimePoint now) const noexcept;
    void touch(Entry& entry);
    void erase_entry(Map::iterator iterator);
    void evict_front();
    void evict_expired_front(TimePoint now);
    void insert(const FlowKey& flow,
                std::string backend_id,
                ConnectionState state,
                TimePoint now);
    void apply_packet(Entry& entry, const TcpFlags& flags, TimePoint now);

    ConnectionTrackerOptions options_;
    mutable std::mutex mutex_;
    Map entries_;
    LruList lru_;
};

}  // namespace maglev
