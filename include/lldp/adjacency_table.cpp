#include "lldp/adjacency_table.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace lldp {

namespace {

NeighborKey MakeKey(const LldpFrame& frame) {
    NeighborKey key;
    key.chassis_id = frame.chassis_id;
    key.port_id = frame.port_id;
    return key;
}

std::string ToHex(const std::vector<std::uint8_t>& bytes) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (std::uint8_t byte : bytes) {
        text.push_back(kDigits[byte >> 4]);
        text.push_back(kDigits[byte & 0x0F]);
    }
    return text;
}

std::string CapabilitiesText(const SystemCapabilities& caps) {
    std::ostringstream stream;
    stream << "supported=0x" << std::hex << std::setw(4)
           << std::setfill('0') << caps.supported << ";enabled=0x"
           << std::setw(4) << std::setfill('0') << caps.enabled;
    return stream.str();
}

std::string ManagementText(const LldpFrame& frame) {
    std::ostringstream stream;
    for (std::size_t index = 0; index < frame.management_addresses.size();
         ++index) {
        const ManagementAddress& address = frame.management_addresses[index];
        if (index > 0) stream << ",";
        stream << static_cast<unsigned>(address.management_address_subtype)
               << ":" << ToHex(address.management_address);
    }
    return stream.str();
}

std::string OrgText(const LldpFrame& frame) {
    std::ostringstream stream;
    for (std::size_t index = 0;
         index < frame.organization_specific.size(); ++index) {
        const OrganizationSpecificTlv& org =
            frame.organization_specific[index];
        if (index > 0) stream << ",";
        stream << ToHex({org.oui[0], org.oui[1], org.oui[2]}) << "."
               << static_cast<unsigned>(org.subtype) << ":"
               << ToHex(org.payload);
    }
    return stream.str();
}

void AddDiff(std::vector<AttributeDiff>& diffs,
             const std::string& field,
             const std::string& old_value,
             const std::string& new_value) {
    if (old_value != new_value) {
        diffs.push_back(
            AttributeDiff{field, old_value, new_value});
    }
}

std::vector<AttributeDiff> DiffFrames(const LldpFrame& old_frame,
                                      const LldpFrame& new_frame) {
    std::vector<AttributeDiff> diffs;
    AddDiff(diffs, "ttlSeconds",
            std::to_string(old_frame.ttl_seconds),
            std::to_string(new_frame.ttl_seconds));
    AddDiff(diffs, "portDescription",
            old_frame.has_port_description ? old_frame.port_description : "",
            new_frame.has_port_description ? new_frame.port_description : "");
    AddDiff(diffs, "systemName",
            old_frame.has_system_name ? old_frame.system_name : "",
            new_frame.has_system_name ? new_frame.system_name : "");
    AddDiff(diffs, "systemDescription",
            old_frame.has_system_description
                ? old_frame.system_description
                : "",
            new_frame.has_system_description
                ? new_frame.system_description
                : "");
    AddDiff(diffs, "systemCapabilities",
            old_frame.has_system_capabilities
                ? CapabilitiesText(old_frame.system_capabilities)
                : "",
            new_frame.has_system_capabilities
                ? CapabilitiesText(new_frame.system_capabilities)
                : "");
    AddDiff(diffs, "managementAddresses",
            ManagementText(old_frame), ManagementText(new_frame));
    AddDiff(diffs, "organizationSpecific",
            OrgText(old_frame), OrgText(new_frame));
    return diffs;
}

TimeMillis ExpiryInstant(TimeMillis now, std::uint16_t ttl_seconds) {
    return now + static_cast<TimeMillis>(ttl_seconds) * 1000ULL;
}

} // namespace

const char* NeighborChangeName(NeighborChangeType type) noexcept {
    switch (type) {
    case NeighborChangeType::kAdded: return "added";
    case NeighborChangeType::kUpdated: return "updated";
    case NeighborChangeType::kRemovedShutdown: return "removedShutdown";
    case NeighborChangeType::kRemovedAged: return "removedAged";
    case NeighborChangeType::kRemovedEvicted: return "removedEvicted";
    case NeighborChangeType::kRejectedOverflow: return "rejectedOverflow";
    }
    return "unknown";
}

AdjacencyTable::AdjacencyTable(const IClock& clock,
                               std::size_t default_max_neighbors,
                               OverflowPolicy default_policy)
    : clock_(clock) {
    default_config_.max_neighbors = default_max_neighbors;
    default_config_.overflow_policy = default_policy;
}

void AdjacencyTable::configure_port(const std::string& local_port,
                                    const PortConfig& config) {
    PortState& state = port_state(local_port);
    state.config = config;
}

AdjacencyTable::PortState& AdjacencyTable::port_state(
    const std::string& local_port) {
    auto found = ports_.find(local_port);
    if (found != ports_.end()) {
        return found->second;
    }
    PortState state;
    state.config = default_config_;
    auto inserted = ports_.emplace(local_port, std::move(state));
    return inserted.first->second;
}

void AdjacencyTable::emit(NeighborChangeType type,
                          const std::string& local_port,
                          const NeighborKey& key,
                          std::vector<AttributeDiff> diffs) {
    NeighborEvent event;
    event.type = type;
    event.local_port = local_port;
    event.key = key;
    event.diffs = std::move(diffs);
    event.at = clock_.now_millis();
    events_.push_back(std::move(event));
}

std::vector<NeighborEvent> AdjacencyTable::take_events() {
    std::vector<NeighborEvent> drained;
    drained.swap(events_);
    return drained;
}

ReceiveResult AdjacencyTable::receive(const std::string& local_port,
                                      const std::uint8_t* data,
                                      std::size_t size) {
    ReceiveResult result;
    PortState& state = port_state(local_port);
    ++state.stats.frames_received;

    LldpFrame frame;
    DecodeResult decoded = DecodeFrame(data, size, frame);
    if (!decoded) {
        result.accepted = false;
        result.decode_error = decoded.error;
        result.decode_offset = decoded.offset;
        ++state.stats.frames_rejected_malformed;
        return result;
    }

    ReceiveResult applied = receive_frame(local_port, frame);
    applied.decode_error = DecodeError::kNone;
    return applied;
}

ReceiveResult AdjacencyTable::receive(
    const std::string& local_port,
    const std::vector<std::uint8_t>& data) {
    return receive(local_port, data.data(), data.size());
}

ReceiveResult AdjacencyTable::receive_frame(const std::string& local_port,
                                            const LldpFrame& frame) {
    ReceiveResult result;
    result.accepted = true;
    PortState& state = port_state(local_port);
    ++state.stats.frames_accepted;

    const NeighborKey key = MakeKey(frame);
    const TimeMillis now = clock_.now_millis();
    auto existing = state.table.find(key);

    // TTL = 0: immediate eviction, even if the neighbor is unknown.
    if (frame.ttl_seconds == 0) {
        result.shutdown = true;
        ++state.stats.shutdown_frames;
        if (existing != state.table.end()) {
            state.table.erase(existing);
            --state.stats.current_neighbors;
            emit(NeighborChangeType::kRemovedShutdown, local_port, key);
        }
        return result;
    }

    if (existing != state.table.end()) {
        std::vector<AttributeDiff> diffs =
            DiffFrames(existing->second.frame, frame);
        existing->second.frame = frame;
        existing->second.last_seen = now;
        existing->second.expires_at = ExpiryInstant(now, frame.ttl_seconds);
        ++state.stats.neighbors_updated;
        result.updated = true;
        emit(NeighborChangeType::kUpdated, local_port, key, std::move(diffs));
        return result;
    }

    if (state.table.size() >= state.config.max_neighbors) {
        result.overflow = true;
        ++state.stats.too_many_neighbors;
        if (state.config.overflow_policy == OverflowPolicy::kRejectNew) {
            emit(NeighborChangeType::kRejectedOverflow, local_port, key);
            result.accepted = false;
            return result;
        }

        // EvictOldest: the oldest last_seen record leaves first. Ties are
        // broken by key ordering, keeping the behavior deterministic.
        auto stalest = state.table.begin();
        for (auto iterator = state.table.begin();
             iterator != state.table.end(); ++iterator) {
            if (iterator->second.last_seen < stalest->second.last_seen) {
                stalest = iterator;
            }
        }
        const NeighborKey evicted_key = stalest->first;
        state.table.erase(stalest);
        ++state.stats.neighbors_evicted;
        emit(NeighborChangeType::kRemovedEvicted, local_port, evicted_key);
    }

    NeighborRecord record;
    record.key = key;
    record.frame = frame;
    record.last_seen = now;
    record.expires_at = ExpiryInstant(now, frame.ttl_seconds);
    state.table.emplace(key, std::move(record));
    ++state.stats.neighbors_added;
    ++state.stats.current_neighbors;
    result.created = true;
    emit(NeighborChangeType::kAdded, local_port, key);
    return result;
}

std::size_t AdjacencyTable::age_expired() {
    const TimeMillis now = clock_.now_millis();
    std::size_t removed = 0;
    for (auto& port_entry : ports_) {
        PortState& state = port_entry.second;
        for (auto iterator = state.table.begin();
             iterator != state.table.end();) {
            if (iterator->second.expires_at <= now) {
                const NeighborKey key = iterator->first;
                iterator = state.table.erase(iterator);
                ++removed;
                --state.stats.current_neighbors;
                ++state.stats.neighbors_aged;
                emit(NeighborChangeType::kRemovedAged, port_entry.first, key);
            } else {
                ++iterator;
            }
        }
    }
    return removed;
}

std::size_t AdjacencyTable::neighbor_count(
    const std::string& local_port) const {
    auto found = ports_.find(local_port);
    return found == ports_.end() ? 0 : found->second.table.size();
}

std::vector<Neighbor> AdjacencyTable::snapshot(
    const std::string& local_port) const {
    std::vector<Neighbor> neighbors;
    auto found = ports_.find(local_port);
    if (found == ports_.end()) {
        return neighbors;
    }
    for (const auto& entry : found->second.table) {
        Neighbor neighbor;
        neighbor.key = entry.second.key;
        neighbor.frame = entry.second.frame;
        neighbor.last_seen = entry.second.last_seen;
        neighbor.expires_at = entry.second.expires_at;
        neighbors.push_back(std::move(neighbor));
    }
    return neighbors;
}

bool AdjacencyTable::lookup(const std::string& local_port,
                            const NeighborKey& key,
                            Neighbor& out) const {
    auto found_port = ports_.find(local_port);
    if (found_port == ports_.end()) {
        return false;
    }
    auto found = found_port->second.table.find(key);
    if (found == found_port->second.table.end()) {
        return false;
    }
    out.key = found->second.key;
    out.frame = found->second.frame;
    out.last_seen = found->second.last_seen;
    out.expires_at = found->second.expires_at;
    return true;
}

PortStats AdjacencyTable::stats(const std::string& local_port) const {
    auto found = ports_.find(local_port);
    if (found == ports_.end()) {
        return PortStats{};
    }
    PortStats copy = found->second.stats;
    copy.current_neighbors = found->second.table.size();
    return copy;
}

std::vector<std::string> AdjacencyTable::ports() const {
    std::vector<std::string> names;
    names.reserve(ports_.size());
    for (const auto& entry : ports_) {
        names.push_back(entry.first);
    }
    return names;
}

} // namespace lldp
