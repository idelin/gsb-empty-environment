// SPDX-License-Identifier: MIT
// Per-port bounded LLDP adjacency state table, C++17, zero dependencies.
//
// Neighbors are keyed by (Chassis ID, Port ID) so several neighbors behind
// the same local switch port stay isolated. Every state transition emits a
// NeighborEvent; attribute changes additionally carry field-level diffs.
// Time is injected through an IClock implementation, which makes aging and
// TTL handling fully deterministic in tests (VirtualClock) and lets a daemon
// plug in a steady wall clock (SteadyClock).
#ifndef LLDP_ADJACENCY_TABLE_HPP
#define LLDP_ADJACENCY_TABLE_HPP

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "lldp/tlv_codec.hpp"

namespace lldp {

using TimeMillis = std::uint64_t;

class IClock {
public:
    virtual ~IClock() = default;
    virtual TimeMillis now_millis() const = 0;
};

// Production clock: monotonic steady time since construction, in milliseconds.
class SteadyClock final : public IClock {
public:
    SteadyClock() : start_(std::chrono::steady_clock::now()) {}

    TimeMillis now_millis() const override {
        const auto elapsed = std::chrono::steady_clock::now() - start_;
        return static_cast<TimeMillis>(
            std::chrono::duration_cast<std::chrono::milliseconds>(elapsed)
                .count());
    }

private:
    std::chrono::steady_clock::time_point start_;
};

// Deterministic clock for unit tests and virtual-time daemons.
class VirtualClock final : public IClock {
public:
    explicit VirtualClock(TimeMillis start = 0) : now_(start) {}

    TimeMillis now_millis() const override { return now_; }
    void set(TimeMillis value) { now_ = value; }
    void advance(TimeMillis delta_millis) { now_ += delta_millis; }

private:
    TimeMillis now_;
};

// Identity of a remote neighbor. Chassis ID and Port ID keep their wire
// subtypes and raw values; comparison is bytewise and deterministic.
struct NeighborKey {
    ChassisId chassis_id;
    PortId port_id;
};

struct NeighborKeyLess {
    bool operator()(const NeighborKey& left,
                    const NeighborKey& right) const noexcept {
        if (left.chassis_id.subtype != right.chassis_id.subtype) {
            return left.chassis_id.subtype < right.chassis_id.subtype;
        }
        if (left.chassis_id.value != right.chassis_id.value) {
            return left.chassis_id.value < right.chassis_id.value;
        }
        if (left.port_id.subtype != right.port_id.subtype) {
            return left.port_id.subtype < right.port_id.subtype;
        }
        return left.port_id.value < right.port_id.value;
    }
};

struct NeighborKeyHash {
    std::size_t operator()(const NeighborKey& key) const noexcept {
        std::size_t hash = 1469598103934665603ULL;
        auto mix_byte = [&hash](std::uint8_t byte) {
            hash ^= byte;
            hash *= 1099511628211ULL;
        };
        mix_byte(key.chassis_id.subtype);
        for (std::uint8_t byte : key.chassis_id.value) mix_byte(byte);
        mix_byte(0);
        mix_byte(key.port_id.subtype);
        for (std::uint8_t byte : key.port_id.value) mix_byte(byte);
        return hash;
    }
};

inline bool operator==(const NeighborKey& left, const NeighborKey& right) {
    return left.chassis_id.subtype == right.chassis_id.subtype &&
           left.chassis_id.value == right.chassis_id.value &&
           left.port_id.subtype == right.port_id.subtype &&
           left.port_id.value == right.port_id.value;
}

enum class NeighborChangeType {
    kAdded,
    kUpdated,
    kRemovedShutdown, // TTL = 0 close frame
    kRemovedAged,     // TTL expired without a refresh
    kRemovedEvicted,  // EvictOldest overflow policy
    kRejectedOverflow // RejectNew overflow policy
};

const char* NeighborChangeName(NeighborChangeType type) noexcept;

struct AttributeDiff {
    std::string field;
    std::string old_value;
    std::string new_value;
};

struct NeighborEvent {
    NeighborChangeType type = NeighborChangeType::kAdded;
    std::string local_port;
    NeighborKey key;
    std::vector<AttributeDiff> diffs;
    TimeMillis at = 0;
};

enum class OverflowPolicy {
    kRejectNew,   // Drop the newcomer, bump tooManyNeighbors.
    kEvictOldest  // Remove the stalest record, then admit the newcomer.
};

struct PortConfig {
    std::size_t max_neighbors = 4;
    OverflowPolicy overflow_policy = OverflowPolicy::kRejectNew;
};

struct PortStats {
    std::uint64_t frames_received = 0;
    std::uint64_t frames_accepted = 0;
    std::uint64_t frames_rejected_malformed = 0;
    std::uint64_t too_many_neighbors = 0;
    std::uint64_t shutdown_frames = 0;
    std::uint64_t neighbors_added = 0;
    std::uint64_t neighbors_updated = 0;
    std::uint64_t neighbors_evicted = 0;
    std::uint64_t neighbors_aged = 0;
    std::size_t current_neighbors = 0;
};

struct Neighbor {
    NeighborKey key;
    LldpFrame frame;
    TimeMillis last_seen = 0;
    TimeMillis expires_at = 0;
};

struct ReceiveResult {
    bool accepted = false;
    DecodeError decode_error = DecodeError::kNone;
    std::size_t decode_offset = 0;
    bool overflow = false;
    bool shutdown = false;
    bool created = false;
    bool updated = false;
};

class AdjacencyTable {
public:
    explicit AdjacencyTable(const IClock& clock,
                            std::size_t default_max_neighbors = 4,
                            OverflowPolicy default_policy =
                                OverflowPolicy::kRejectNew);

    // Overrides the bounded capacity / policy of one local switch port.
    // Shrinking an active port does not remove entries immediately; the new
    // limit applies on the next admission decision.
    void configure_port(const std::string& local_port,
                        const PortConfig& config);

    // Parses a raw LLDP frame. Malformed frames never touch the table and
    // only increment frames_rejected_malformed.
    ReceiveResult receive(const std::string& local_port,
                          const std::uint8_t* data,
                          std::size_t size);
    ReceiveResult receive(const std::string& local_port,
                          const std::vector<std::uint8_t>& data);

    // Applies an already validated frame (TTL zero semantics included).
    ReceiveResult receive_frame(const std::string& local_port,
                                const LldpFrame& frame);

    // Evicts every record whose expiry instant has passed. Returns the
    // number of removed neighbors and emits kRemovedAged events.
    std::size_t age_expired();

    const std::vector<NeighborEvent>& events() const { return events_; }
    std::vector<NeighborEvent> take_events();
    void clear_events() { events_.clear(); }

    std::size_t neighbor_count(const std::string& local_port) const;
    std::vector<Neighbor> snapshot(const std::string& local_port) const;
    bool lookup(const std::string& local_port,
                const NeighborKey& key,
                Neighbor& out) const;
    PortStats stats(const std::string& local_port) const;
    std::vector<std::string> ports() const;

private:
    struct NeighborRecord {
        NeighborKey key;
        LldpFrame frame;
        TimeMillis last_seen = 0;
        TimeMillis expires_at = 0;
    };

    using PortTable =
        std::map<NeighborKey, NeighborRecord, NeighborKeyLess>;

    struct PortState {
        PortConfig config;
        PortTable table;
        PortStats stats;
    };

    PortState& port_state(const std::string& local_port);
    void emit(NeighborChangeType type,
              const std::string& local_port,
              const NeighborKey& key,
              std::vector<AttributeDiff> diffs = {});

    const IClock& clock_;
    PortConfig default_config_;
    std::map<std::string, PortState> ports_;
    std::vector<NeighborEvent> events_;
};

} // namespace lldp

#endif // LLDP_ADJACENCY_TABLE_HPP
