#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace zns {

using Lba = std::uint64_t;

const char* library_version() noexcept;

enum class ZoneState : std::uint8_t {
    EMPTY,
    IMPLICITLY_OPEN,
    EXPLICITLY_OPEN,
    CLOSED,
    FULL,
    READ_ONLY,
    OFFLINE
};

inline const char* to_string(ZoneState state) noexcept {
    switch (state) {
    case ZoneState::EMPTY:
        return "EMPTY";
    case ZoneState::IMPLICITLY_OPEN:
        return "IMPLICITLY_OPEN";
    case ZoneState::EXPLICITLY_OPEN:
        return "EXPLICITLY_OPEN";
    case ZoneState::CLOSED:
        return "CLOSED";
    case ZoneState::FULL:
        return "FULL";
    case ZoneState::READ_ONLY:
        return "READ_ONLY";
    case ZoneState::OFFLINE:
        return "OFFLINE";
    }
    return "UNKNOWN";
}

inline bool is_open_state(ZoneState state) noexcept {
    return state == ZoneState::IMPLICITLY_OPEN ||
           state == ZoneState::EXPLICITLY_OPEN;
}

inline bool is_active_state(ZoneState state) noexcept {
    return is_open_state(state) || state == ZoneState::CLOSED;
}

enum class ErrorCode : std::uint8_t {
    OK,
    INVALID_ARGUMENT,
    INVALID_GEOMETRY,
    ZONE_NOT_FOUND,
    ZONE_INVALID_STATE,
    ZONE_INVALID_WRITE,
    ZONE_CAPACITY_EXCEEDED,
    ZONE_TOO_MANY_OPEN,
    ZONE_TOO_MANY_ACTIVE,
    ZONE_APPEND_LIMIT_EXCEEDED,
    ZONE_READ_ONLY,
    ZONE_OFFLINE,
    MAPPING_NOT_FOUND,
    RECOVERY_INCONSISTENT,
    INTERNAL_ERROR
};

inline const char* to_string(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::OK:
        return "OK";
    case ErrorCode::INVALID_ARGUMENT:
        return "INVALID_ARGUMENT";
    case ErrorCode::INVALID_GEOMETRY:
        return "INVALID_GEOMETRY";
    case ErrorCode::ZONE_NOT_FOUND:
        return "ZONE_NOT_FOUND";
    case ErrorCode::ZONE_INVALID_STATE:
        return "ZONE_INVALID_STATE";
    case ErrorCode::ZONE_INVALID_WRITE:
        return "ZONE_INVALID_WRITE";
    case ErrorCode::ZONE_CAPACITY_EXCEEDED:
        return "ZONE_CAPACITY_EXCEEDED";
    case ErrorCode::ZONE_TOO_MANY_OPEN:
        return "ZONE_TOO_MANY_OPEN";
    case ErrorCode::ZONE_TOO_MANY_ACTIVE:
        return "ZONE_TOO_MANY_ACTIVE";
    case ErrorCode::ZONE_APPEND_LIMIT_EXCEEDED:
        return "ZONE_APPEND_LIMIT_EXCEEDED";
    case ErrorCode::ZONE_READ_ONLY:
        return "ZONE_READ_ONLY";
    case ErrorCode::ZONE_OFFLINE:
        return "ZONE_OFFLINE";
    case ErrorCode::MAPPING_NOT_FOUND:
        return "MAPPING_NOT_FOUND";
    case ErrorCode::RECOVERY_INCONSISTENT:
        return "RECOVERY_INCONSISTENT";
    case ErrorCode::INTERNAL_ERROR:
        return "INTERNAL_ERROR";
    }
    return "UNKNOWN";
}

inline constexpr ErrorCode OK = ErrorCode::OK;
inline constexpr ErrorCode TOO_MANY_OPEN = ErrorCode::ZONE_TOO_MANY_OPEN;
inline constexpr ErrorCode TOO_MANY_ACTIVE = ErrorCode::ZONE_TOO_MANY_ACTIVE;
inline constexpr ErrorCode APPEND_EXCEEDS_ZASL =
    ErrorCode::ZONE_APPEND_LIMIT_EXCEEDED;
inline constexpr ErrorCode ZONE_APPEND_EXCEEDS_ZASL =
    ErrorCode::ZONE_APPEND_LIMIT_EXCEEDED;
inline constexpr ErrorCode CAPACITY_EXCEEDED =
    ErrorCode::ZONE_CAPACITY_EXCEEDED;
inline constexpr ErrorCode INVALID_WRITE = ErrorCode::ZONE_INVALID_WRITE;

using Error = ErrorCode;
using State = ZoneState;

struct Status {
    ErrorCode code{ErrorCode::OK};
    std::string message{};

    Status() = default;

    Status(ErrorCode value, std::string text = {})
        : code(value), message(std::move(text)) {}

    [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::OK; }

    explicit operator bool() const noexcept { return ok(); }

    [[nodiscard]] ErrorCode error() const noexcept { return code; }

    [[nodiscard]] static Status success() { return Status{}; }

    [[nodiscard]] static Status failure(ErrorCode value, std::string text = {}) {
        return Status{value, std::move(text)};
    }
};

inline bool operator==(const Status& status, ErrorCode code) noexcept {
    return status.code == code;
}

inline bool operator!=(const Status& status, ErrorCode code) noexcept {
    return !(status == code);
}

struct ZoneGeometry {
    Lba zslba{0};
    std::uint64_t zsze{0};
    std::uint64_t zcap{0};
    ZoneState initial_state{ZoneState::EMPTY};
};

struct NamespaceGeometry {
    std::uint32_t mar{0};
    std::uint32_t mor{0};
    std::uint32_t zasl{0};
    std::vector<ZoneGeometry> zones{};
};

using ZoneConfig = ZoneGeometry;
using Config = NamespaceGeometry;
using NamespaceConfig = NamespaceGeometry;
using Result = Status;

struct ZoneInfo {
    Lba zslba{0};
    std::uint64_t zsze{0};
    std::uint64_t zcap{0};
    ZoneState state{ZoneState::EMPTY};
    Lba wp{0};
    bool wp_available{true};
    std::uint64_t write_pointer_offset{0};
    std::uint64_t remaining_capacity{0};
    Lba durable_wp{0};
    bool open{false};
    bool active{false};
};

enum class MappingKind : std::uint8_t {
    WRITE,
    APPEND
};

struct ZoneRecord {
    Lba zslba{0};
    std::uint64_t zsze{0};
    std::uint64_t zcap{0};
    ZoneState state{ZoneState::EMPTY};
    Lba wp{0};
    bool wp_available{true};
    Lba durable_wp{0};
};

struct MappingRecord {
    Lba zone_start_lba{0};
    Lba lba{0};
    std::uint64_t length{0};
    MappingKind kind{MappingKind::WRITE};
    bool durable{false};
    std::uint64_t sequence{0};
};

struct NamespaceSnapshot {
    NamespaceGeometry geometry{};
    std::vector<ZoneRecord> zones{};
    std::vector<MappingRecord> mappings{};
};

using RecoveryImage = NamespaceSnapshot;
using Snapshot = NamespaceSnapshot;

struct LbaRange {
    Lba lba{0};
    std::uint64_t length{0};
};

struct DiscardedRange {
    Lba zone_start_lba{0};
    Lba lba{0};
    std::uint64_t length{0};
};

struct RecoveryReport {
    std::vector<LbaRange> persisted_ranges{};
    std::vector<DiscardedRange> discarded_ranges{};
    std::vector<LbaRange> unpersisted_append_ranges{};
};

struct AppendAllocation {
    Status status{};
    Lba zone_start_lba{0};
    Lba lba{0};
    std::uint64_t length{0};

    [[nodiscard]] bool ok() const noexcept { return status.ok(); }

    explicit operator bool() const noexcept { return ok(); }
};

using AppendResult = AppendAllocation;

class ZnsNamespace;

struct RecoveryOutcome;

class ZnsNamespace {
public:
    explicit ZnsNamespace(const NamespaceGeometry& geometry);

    ZnsNamespace(const ZnsNamespace&) = delete;
    ZnsNamespace& operator=(const ZnsNamespace&) = delete;
    ZnsNamespace(ZnsNamespace&&) = delete;
    ZnsNamespace& operator=(ZnsNamespace&&) = delete;

    [[nodiscard]] static std::unique_ptr<ZnsNamespace>
    create(const NamespaceGeometry& geometry, Status* status = nullptr) noexcept;

    [[nodiscard]] Status write(Lba lba, std::uint64_t length);

    [[nodiscard]] AppendAllocation append(Lba zone_start_lba,
                                          std::uint64_t length);

    [[nodiscard]] Status append(Lba zone_start_lba, std::uint64_t length,
                                Lba& allocated_lba);

    [[nodiscard]] Status open_zone(Lba zone_start_lba);
    [[nodiscard]] Status close_zone(Lba zone_start_lba);
    [[nodiscard]] Status finish_zone(Lba zone_start_lba);
    [[nodiscard]] Status reset_zone(Lba zone_start_lba);

    [[nodiscard]] Status commit(Lba lba, std::uint64_t length);
    [[nodiscard]] Status mark_durable(Lba lba, std::uint64_t length);
    [[nodiscard]] Status commit_zone(Lba zone_start_lba);
    [[nodiscard]] Status flush();
    [[nodiscard]] Status commit_all() { return flush(); }

    [[nodiscard]] std::uint32_t mar() const;
    [[nodiscard]] std::uint32_t mor() const;
    [[nodiscard]] std::uint32_t zasl() const;
    [[nodiscard]] std::uint32_t open_count() const;
    [[nodiscard]] std::uint32_t active_count() const;

    [[nodiscard]] NamespaceGeometry geometry() const;
    [[nodiscard]] std::optional<ZoneInfo> zone_info(Lba zone_start_lba) const;
    [[nodiscard]] std::optional<ZoneInfo> zone_for_lba(Lba lba) const;
    [[nodiscard]] std::vector<ZoneInfo> zones() const;

    [[nodiscard]] NamespaceSnapshot snapshot() const;
    [[nodiscard]] Status validate_invariants() const;

    [[nodiscard]] static RecoveryOutcome recover(const NamespaceSnapshot& snapshot);
    [[nodiscard]] static RecoveryOutcome
    recover(const NamespaceGeometry& geometry,
            const std::vector<ZoneRecord>& zones,
            const std::vector<MappingRecord>& mappings);

private:
    struct Mapping {
        Lba lba{0};
        std::uint64_t length{0};
        MappingKind kind{MappingKind::WRITE};
        bool durable{false};
        std::uint64_t sequence{0};
    };

    struct Zone {
        ZoneGeometry geometry{};
        ZoneState state{ZoneState::EMPTY};
        Lba wp{0};
        bool wp_available{true};
        Lba durable_wp{0};
        std::uint64_t last_lru{0};
        std::map<Lba, Mapping> mappings{};
    };

    void initialize_zones();
    [[nodiscard]] static std::size_t not_found() noexcept;
    [[nodiscard]] std::size_t find_zone_index_unlocked(Lba lba) const noexcept;
    [[nodiscard]] std::size_t
    find_exact_zone_index_unlocked(Lba zone_start_lba) const noexcept;
    void touch_unlocked(Zone& zone) noexcept;
    void increment_open_unlocked() noexcept;
    void decrement_open_unlocked() noexcept;
    void increment_active_unlocked() noexcept;
    void decrement_active_unlocked() noexcept;
    [[nodiscard]] Status evict_lru_implicit_unlocked();
    [[nodiscard]] Status admit_write_unlocked(std::size_t zone_index);
    [[nodiscard]] Status admit_open_unlocked(std::size_t zone_index);
    void mark_full_unlocked(Zone& zone) noexcept;
    void insert_mapping_unlocked(Zone& zone, Lba lba, std::uint64_t length,
                                 MappingKind kind);
    void recompute_durable_wp_unlocked(Zone& zone) const noexcept;
    [[nodiscard]] ZoneInfo make_zone_info_unlocked(const Zone& zone) const noexcept;
    [[nodiscard]] Status validate_invariants_unlocked() const;
    [[nodiscard]] Status check_write_state_unlocked(const Zone& zone) const noexcept;
    [[nodiscard]] Status check_append_state_unlocked(const Zone& zone) const noexcept;

    NamespaceGeometry geometry_;
    std::vector<Zone> zones_;
    std::vector<Lba> zone_starts_;
    std::uint32_t open_count_{0};
    std::uint32_t active_count_{0};
    std::uint64_t next_lru_{1};
    std::uint64_t next_sequence_{1};
    mutable std::mutex mutex_;
};

struct RecoveryOutcome {
    Status status{};
    std::unique_ptr<ZnsNamespace> instance{};
    RecoveryReport report{};

    [[nodiscard]] bool ok() const noexcept {
        return status.ok() && instance != nullptr;
    }

    explicit operator bool() const noexcept { return ok(); }
};

using ZonedNamespace = ZnsNamespace;
using ZoneManager = ZnsNamespace;

inline bool add_overflows(std::uint64_t left, std::uint64_t right) noexcept {
    return right > std::numeric_limits<std::uint64_t>::max() - left;
}

inline Status validate_geometry(const NamespaceGeometry& geometry) {
    if (geometry.zones.empty()) {
        return Status::failure(ErrorCode::INVALID_GEOMETRY,
                               "namespace must contain at least one zone");
    }
    if (geometry.zones.size() >
        static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        return Status::failure(ErrorCode::INVALID_GEOMETRY,
                               "zone count exceeds uint32_t capacity");
    }
    if (geometry.zasl == 0U) {
        return Status::failure(ErrorCode::INVALID_GEOMETRY,
                               "ZASL must be greater than zero");
    }

    std::vector<ZoneGeometry> sorted = geometry.zones;
    std::sort(sorted.begin(), sorted.end(),
              [](const ZoneGeometry& left, const ZoneGeometry& right) {
                  return left.zslba < right.zslba;
              });

    for (std::size_t index = 0; index < sorted.size(); ++index) {
        const ZoneGeometry& zone = sorted[index];
        if (zone.zsze == 0U) {
            return Status::failure(ErrorCode::INVALID_GEOMETRY,
                                   "zone size must be greater than zero");
        }
        if (zone.zcap == 0U || zone.zcap > zone.zsze) {
            return Status::failure(
                ErrorCode::INVALID_GEOMETRY,
                "zone capacity must be in the range [1, zone size]");
        }
        if (add_overflows(zone.zslba, zone.zsze)) {
            return Status::failure(ErrorCode::INVALID_GEOMETRY,
                                   "zone address range overflows uint64_t");
        }
        if (zone.initial_state != ZoneState::EMPTY &&
            zone.initial_state != ZoneState::READ_ONLY &&
            zone.initial_state != ZoneState::OFFLINE) {
            return Status::failure(
                ErrorCode::INVALID_GEOMETRY,
                "initial state must be EMPTY, READ_ONLY, or OFFLINE");
        }
        if (index != 0U) {
            const ZoneGeometry& previous = sorted[index - 1U];
            const Lba previous_end = previous.zslba + previous.zsze;
            if (zone.zslba < previous_end) {
                return Status::failure(ErrorCode::INVALID_GEOMETRY,
                                       "zone address ranges overlap");
            }
        }
    }
    return Status::success();
}

inline NamespaceGeometry checked_geometry(const NamespaceGeometry& geometry) {
    const Status status = validate_geometry(geometry);
    if (!status) {
        throw std::invalid_argument(status.message);
    }
    NamespaceGeometry normalized = geometry;
    std::sort(normalized.zones.begin(), normalized.zones.end(),
              [](const ZoneGeometry& left, const ZoneGeometry& right) {
                  return left.zslba < right.zslba;
              });
    return normalized;
}

inline ZnsNamespace::ZnsNamespace(const NamespaceGeometry& geometry)
    : geometry_(checked_geometry(geometry)) {
    initialize_zones();
}

inline std::unique_ptr<ZnsNamespace>
ZnsNamespace::create(const NamespaceGeometry& geometry, Status* status) noexcept {
    try {
        std::unique_ptr<ZnsNamespace> result(new ZnsNamespace(geometry));
        if (status != nullptr) {
            *status = Status::success();
        }
        return result;
    } catch (const std::exception& exception) {
        if (status != nullptr) {
            *status = Status::failure(ErrorCode::INVALID_GEOMETRY,
                                      exception.what());
        }
    } catch (...) {
        if (status != nullptr) {
            *status = Status::failure(ErrorCode::INTERNAL_ERROR,
                                      "failed to create namespace");
        }
    }
    return nullptr;
}

inline void ZnsNamespace::initialize_zones() {
    zones_.reserve(geometry_.zones.size());
    zone_starts_.reserve(geometry_.zones.size());
    for (const ZoneGeometry& geometry : geometry_.zones) {
        Zone zone;
        zone.geometry = geometry;
        zone.state = geometry.initial_state;
        zone.wp = geometry.zslba;
        zone.wp_available = true;
        zone.durable_wp = geometry.zslba;
        zones_.push_back(std::move(zone));
        zone_starts_.push_back(geometry.zslba);
    }
}

inline std::size_t ZnsNamespace::not_found() noexcept {
    return std::numeric_limits<std::size_t>::max();
}

inline std::size_t
ZnsNamespace::find_zone_index_unlocked(Lba lba) const noexcept {
    const auto iterator =
        std::upper_bound(zone_starts_.begin(), zone_starts_.end(), lba);
    if (iterator == zone_starts_.begin()) {
        return not_found();
    }
    const auto position =
        static_cast<std::size_t>(std::distance(zone_starts_.begin(), iterator) -
                                 1);
    const Zone& zone = zones_[position];
    if (lba >= zone.geometry.zslba + zone.geometry.zsze) {
        return not_found();
    }
    return position;
}

inline std::size_t
ZnsNamespace::find_exact_zone_index_unlocked(Lba zone_start_lba) const noexcept {
    const auto iterator = std::lower_bound(zone_starts_.begin(),
                                           zone_starts_.end(), zone_start_lba);
    if (iterator == zone_starts_.end() || *iterator != zone_start_lba) {
        return not_found();
    }
    return static_cast<std::size_t>(
        std::distance(zone_starts_.begin(), iterator));
}

inline void ZnsNamespace::touch_unlocked(Zone& zone) noexcept {
    zone.last_lru = next_lru_;
    ++next_lru_;
}

inline void ZnsNamespace::increment_open_unlocked() noexcept {
    if (open_count_ != std::numeric_limits<std::uint32_t>::max()) {
        ++open_count_;
    }
}

inline void ZnsNamespace::decrement_open_unlocked() noexcept {
    if (open_count_ != 0U) {
        --open_count_;
    }
}

inline void ZnsNamespace::increment_active_unlocked() noexcept {
    if (active_count_ != std::numeric_limits<std::uint32_t>::max()) {
        ++active_count_;
    }
}

inline void ZnsNamespace::decrement_active_unlocked() noexcept {
    if (active_count_ != 0U) {
        --active_count_;
    }
}

inline Status ZnsNamespace::evict_lru_implicit_unlocked() {
    if (open_count_ < geometry_.mor) {
        return Status::success();
    }

    std::size_t victim = not_found();
    std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
    for (std::size_t index = 0; index < zones_.size(); ++index) {
        const Zone& zone = zones_[index];
        if (zone.state != ZoneState::IMPLICITLY_OPEN) {
            continue;
        }
        if (victim == not_found() || zone.last_lru < oldest) {
            victim = index;
            oldest = zone.last_lru;
        }
    }

    if (victim == not_found()) {
        return Status::failure(
            ErrorCode::ZONE_TOO_MANY_OPEN,
            "MOR exhausted and no implicitly open zone can be evicted");
    }

    zones_[victim].state = ZoneState::CLOSED;
    decrement_open_unlocked();
    return Status::success();
}

inline Status
ZnsNamespace::admit_write_unlocked(std::size_t zone_index) {
    Zone& zone = zones_[zone_index];

    if (zone.state == ZoneState::EMPTY) {
        if (active_count_ >= geometry_.mar) {
            return Status::failure(ErrorCode::ZONE_TOO_MANY_ACTIVE,
                                   "MAR exhausted for an empty zone");
        }
        Status status = evict_lru_implicit_unlocked();
        if (!status) {
            return status;
        }
        increment_active_unlocked();
        increment_open_unlocked();
        zone.state = ZoneState::IMPLICITLY_OPEN;
        touch_unlocked(zone);
        return Status::success();
    }

    if (zone.state == ZoneState::CLOSED) {
        Status status = evict_lru_implicit_unlocked();
        if (!status) {
            return status;
        }
        increment_open_unlocked();
        zone.state = ZoneState::IMPLICITLY_OPEN;
        touch_unlocked(zone);
        return Status::success();
    }

    if (is_open_state(zone.state)) {
        touch_unlocked(zone);
        return Status::success();
    }

    return Status::failure(ErrorCode::ZONE_INVALID_STATE,
                           "zone cannot accept an implicit write");
}

inline Status
ZnsNamespace::admit_open_unlocked(std::size_t zone_index) {
    Zone& zone = zones_[zone_index];

    if (zone.state == ZoneState::EMPTY) {
        if (active_count_ >= geometry_.mar) {
            return Status::failure(ErrorCode::ZONE_TOO_MANY_ACTIVE,
                                   "MAR exhausted for an empty zone");
        }
        Status status = evict_lru_implicit_unlocked();
        if (!status) {
            return status;
        }
        increment_active_unlocked();
        increment_open_unlocked();
        zone.state = ZoneState::EXPLICITLY_OPEN;
        touch_unlocked(zone);
        return Status::success();
    }

    if (zone.state == ZoneState::CLOSED) {
        Status status = evict_lru_implicit_unlocked();
        if (!status) {
            return status;
        }
        increment_open_unlocked();
        zone.state = ZoneState::EXPLICITLY_OPEN;
        touch_unlocked(zone);
        return Status::success();
    }

    if (zone.state == ZoneState::IMPLICITLY_OPEN) {
        zone.state = ZoneState::EXPLICITLY_OPEN;
        touch_unlocked(zone);
        return Status::success();
    }

    if (zone.state == ZoneState::EXPLICITLY_OPEN) {
        touch_unlocked(zone);
        return Status::success();
    }

    return Status::failure(ErrorCode::ZONE_INVALID_STATE,
                           "zone cannot be explicitly opened");
}

inline void ZnsNamespace::mark_full_unlocked(Zone& zone) noexcept {
    if (is_open_state(zone.state)) {
        decrement_open_unlocked();
    }
    if (is_active_state(zone.state)) {
        decrement_active_unlocked();
    }
    zone.state = ZoneState::FULL;
    zone.wp = zone.geometry.zslba + zone.geometry.zcap;
    zone.wp_available = false;
}

inline void ZnsNamespace::insert_mapping_unlocked(Zone& zone, Lba lba,
                                                  std::uint64_t length,
                                                  MappingKind kind) {
    Mapping mapping;
    mapping.lba = lba;
    mapping.length = length;
    mapping.kind = kind;
    mapping.durable = false;
    mapping.sequence = next_sequence_;
    ++next_sequence_;
    zone.mappings.emplace(lba, std::move(mapping));
}

inline void ZnsNamespace::recompute_durable_wp_unlocked(Zone& zone) const noexcept {
    Lba cursor = zone.geometry.zslba;
    for (const auto& entry : zone.mappings) {
        const Mapping& mapping = entry.second;
        if (mapping.lba != cursor || !mapping.durable) {
            break;
        }
        cursor = mapping.lba + mapping.length;
    }
    zone.durable_wp = cursor;
}

inline ZoneInfo
ZnsNamespace::make_zone_info_unlocked(const Zone& zone) const noexcept {
    ZoneInfo info;
    info.zslba = zone.geometry.zslba;
    info.zsze = zone.geometry.zsze;
    info.zcap = zone.geometry.zcap;
    info.state = zone.state;
    info.wp = zone.wp;
    info.wp_available = zone.wp_available;
    info.write_pointer_offset = zone.wp - zone.geometry.zslba;
    info.durable_wp = zone.durable_wp;
    info.open = is_open_state(zone.state);
    info.active = is_active_state(zone.state);
    if (info.write_pointer_offset <= zone.geometry.zcap) {
        info.remaining_capacity =
            zone.geometry.zcap - info.write_pointer_offset;
    } else {
        info.remaining_capacity = 0;
    }
    return info;
}

inline Status
ZnsNamespace::check_write_state_unlocked(const Zone& zone) const noexcept {
    if (zone.state == ZoneState::READ_ONLY) {
        return Status::failure(ErrorCode::ZONE_READ_ONLY,
                               "zone is read-only");
    }
    if (zone.state == ZoneState::OFFLINE) {
        return Status::failure(ErrorCode::ZONE_OFFLINE, "zone is offline");
    }
    if (zone.state == ZoneState::FULL || !zone.wp_available) {
        return Status::failure(ErrorCode::ZONE_INVALID_WRITE,
                               "zone has no write pointer");
    }
    if (zone.state == ZoneState::EMPTY || is_open_state(zone.state) ||
        zone.state == ZoneState::CLOSED) {
        return Status::success();
    }
    return Status::failure(ErrorCode::ZONE_INVALID_STATE,
                           "zone state does not accept writes");
}

inline Status
ZnsNamespace::check_append_state_unlocked(const Zone& zone) const noexcept {
    return check_write_state_unlocked(zone);
}

inline Status ZnsNamespace::write(Lba lba, std::uint64_t length) {
    if (length == 0U) {
        return Status::failure(ErrorCode::INVALID_ARGUMENT,
                               "write length must be greater than zero");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index = find_zone_index_unlocked(lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "write LBA is outside the namespace");
    }

    Zone& zone = zones_[zone_index];
    const Status state_status = check_write_state_unlocked(zone);
    if (!state_status) {
        return state_status;
    }
    if (lba != zone.wp) {
        return Status::failure(ErrorCode::ZONE_INVALID_WRITE,
                               "write must start exactly at the write pointer");
    }
    if (lba < zone.geometry.zslba) {
        return Status::failure(ErrorCode::ZONE_INVALID_WRITE,
                               "write is before the zone");
    }

    const std::uint64_t offset = lba - zone.geometry.zslba;
    if (offset > zone.geometry.zcap) {
        return Status::failure(ErrorCode::ZONE_INVALID_WRITE,
                               "write pointer is outside zone capacity");
    }
    const std::uint64_t remaining = zone.geometry.zcap - offset;
    if (length > remaining) {
        return Status::failure(
            ErrorCode::ZONE_CAPACITY_EXCEEDED,
            "write exceeds zone capacity even if zone size is larger");
    }
    if (add_overflows(lba, length) ||
        lba + length > zone.geometry.zslba + zone.geometry.zsze) {
        return Status::failure(ErrorCode::ZONE_INVALID_WRITE,
                               "write extends beyond the zone");
    }

    const Status admission = admit_write_unlocked(zone_index);
    if (!admission) {
        return admission;
    }

    insert_mapping_unlocked(zone, lba, length, MappingKind::WRITE);
    zone.wp = lba + length;
    if (zone.wp == zone.geometry.zslba + zone.geometry.zcap) {
        mark_full_unlocked(zone);
    }
    return Status::success();
}

inline AppendAllocation
ZnsNamespace::append(Lba zone_start_lba, std::uint64_t length) {
    AppendAllocation result;
    result.zone_start_lba = zone_start_lba;
    result.length = length;

    if (length == 0U) {
        result.status =
            Status::failure(ErrorCode::INVALID_ARGUMENT,
                            "append length must be greater than zero");
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (zone_index == not_found()) {
        result.status = Status::failure(
            ErrorCode::ZONE_NOT_FOUND,
            "append target is not the start LBA of a zone");
        return result;
    }

    if (length > static_cast<std::uint64_t>(geometry_.zasl)) {
        result.status = Status::failure(
            ErrorCode::ZONE_APPEND_LIMIT_EXCEEDED,
            "append length exceeds ZASL");
        return result;
    }

    Zone& zone = zones_[zone_index];
    const Status state_status = check_append_state_unlocked(zone);
    if (!state_status) {
        result.status = state_status;
        return result;
    }

    const std::uint64_t offset = zone.wp - zone.geometry.zslba;
    if (offset > zone.geometry.zcap || length > zone.geometry.zcap - offset) {
        result.status = Status::failure(
            ErrorCode::ZONE_CAPACITY_EXCEEDED,
            "append exceeds remaining zone capacity");
        return result;
    }

    const Status admission = admit_write_unlocked(zone_index);
    if (!admission) {
        result.status = admission;
        return result;
    }

    result.lba = zone.wp;
    insert_mapping_unlocked(zone, result.lba, length, MappingKind::APPEND);
    zone.wp = result.lba + length;
    if (zone.wp == zone.geometry.zslba + zone.geometry.zcap) {
        mark_full_unlocked(zone);
    }
    result.status = Status::success();
    return result;
}

inline Status ZnsNamespace::append(Lba zone_start_lba, std::uint64_t length,
                                   Lba& allocated_lba) {
    const AppendAllocation result = append(zone_start_lba, length);
    if (result) {
        allocated_lba = result.lba;
    }
    return result.status;
}

inline Status ZnsNamespace::open_zone(Lba zone_start_lba) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "open target is not a zone start LBA");
    }
    Zone& zone = zones_[zone_index];
    if (zone.state == ZoneState::READ_ONLY) {
        return Status::failure(ErrorCode::ZONE_READ_ONLY,
                               "zone is read-only");
    }
    if (zone.state == ZoneState::OFFLINE) {
        return Status::failure(ErrorCode::ZONE_OFFLINE, "zone is offline");
    }
    if (zone.state == ZoneState::FULL) {
        return Status::failure(ErrorCode::ZONE_INVALID_STATE,
                               "full zone cannot be opened");
    }
    return admit_open_unlocked(zone_index);
}

inline Status ZnsNamespace::close_zone(Lba zone_start_lba) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "close target is not a zone start LBA");
    }
    Zone& zone = zones_[zone_index];
    if (zone.state == ZoneState::READ_ONLY) {
        return Status::failure(ErrorCode::ZONE_READ_ONLY,
                               "zone is read-only");
    }
    if (zone.state == ZoneState::OFFLINE) {
        return Status::failure(ErrorCode::ZONE_OFFLINE, "zone is offline");
    }
    if (zone.state == ZoneState::FULL) {
        return Status::failure(ErrorCode::ZONE_INVALID_STATE,
                               "full zone cannot be closed");
    }
    if (zone.state == ZoneState::EMPTY || zone.state == ZoneState::CLOSED) {
        return Status::success();
    }

    decrement_open_unlocked();
    if (zone.wp == zone.geometry.zslba) {
        zone.state = ZoneState::EMPTY;
        decrement_active_unlocked();
    } else {
        zone.state = ZoneState::CLOSED;
    }
    return Status::success();
}

inline Status ZnsNamespace::finish_zone(Lba zone_start_lba) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "finish target is not a zone start LBA");
    }
    Zone& zone = zones_[zone_index];
    if (zone.state == ZoneState::READ_ONLY) {
        return Status::failure(ErrorCode::ZONE_READ_ONLY,
                               "zone is read-only");
    }
    if (zone.state == ZoneState::OFFLINE) {
        return Status::failure(ErrorCode::ZONE_OFFLINE, "zone is offline");
    }
    if (zone.state == ZoneState::FULL) {
        return Status::success();
    }
    mark_full_unlocked(zone);
    return Status::success();
}

inline Status ZnsNamespace::reset_zone(Lba zone_start_lba) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "reset target is not a zone start LBA");
    }
    Zone& zone = zones_[zone_index];
    if (zone.state == ZoneState::READ_ONLY) {
        return Status::failure(ErrorCode::ZONE_READ_ONLY,
                               "zone is read-only");
    }
    if (zone.state == ZoneState::OFFLINE) {
        return Status::failure(ErrorCode::ZONE_OFFLINE, "zone is offline");
    }

    if (is_open_state(zone.state)) {
        decrement_open_unlocked();
    }
    if (is_active_state(zone.state)) {
        decrement_active_unlocked();
    }
    zone.state = ZoneState::EMPTY;
    zone.wp = zone.geometry.zslba;
    zone.wp_available = true;
    zone.durable_wp = zone.geometry.zslba;
    zone.mappings.clear();
    return Status::success();
}

inline Status ZnsNamespace::commit(Lba lba, std::uint64_t length) {
    if (length == 0U) {
        return Status::failure(ErrorCode::INVALID_ARGUMENT,
                               "commit length must be greater than zero");
    }
    if (add_overflows(lba, length)) {
        return Status::failure(ErrorCode::INVALID_ARGUMENT,
                               "commit range overflows uint64_t");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index = find_zone_index_unlocked(lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "commit LBA is outside the namespace");
    }
    Zone& zone = zones_[zone_index];
    const Lba range_end = lba + length;

    const auto locate = [&zone](Lba key) {
        auto iterator = zone.mappings.upper_bound(key);
        if (iterator == zone.mappings.begin()) {
            return zone.mappings.end();
        }
        --iterator;
        const Lba mapping_end = iterator->first + iterator->second.length;
        if (key >= mapping_end) {
            return zone.mappings.end();
        }
        return iterator;
    };

    auto iterator = locate(lba);
    if (iterator == zone.mappings.end()) {
        return Status::failure(ErrorCode::MAPPING_NOT_FOUND,
                               "no mapping contains the commit range");
    }

    Lba cursor = lba;
    auto cursor_iterator = iterator;
    while (cursor < range_end) {
        const Lba mapping_end =
            cursor_iterator->first + cursor_iterator->second.length;
        cursor = std::min(mapping_end, range_end);
        if (cursor < range_end) {
            ++cursor_iterator;
            if (cursor_iterator == zone.mappings.end() ||
                cursor_iterator->first != cursor) {
                return Status::failure(
                    ErrorCode::MAPPING_NOT_FOUND,
                    "commit range is not fully mapped");
            }
        }
    }

    const auto split_at = [&zone](std::map<Lba, Mapping>::iterator position,
                                  Lba key) {
        const Lba original_end =
            position->first + position->second.length;
        Mapping suffix = position->second;
        suffix.lba = key;
        suffix.length = original_end - key;
        position->second.length = key - position->first;
        return zone.mappings.emplace_hint(std::next(position), key,
                                          std::move(suffix));
    };

    if (lba > iterator->first) {
        iterator = split_at(iterator, lba);
    }

    auto after_range = zone.mappings.upper_bound(range_end);
    if (after_range != zone.mappings.begin()) {
        --after_range;
        const Lba mapping_end =
            after_range->first + after_range->second.length;
        if (range_end > after_range->first && range_end < mapping_end) {
            split_at(after_range, range_end);
        }
    }

    cursor = lba;
    cursor_iterator = locate(lba);
    while (cursor < range_end) {
        cursor_iterator->second.durable = true;
        cursor = std::min(
            cursor_iterator->first + cursor_iterator->second.length,
            range_end);
        if (cursor < range_end) {
            ++cursor_iterator;
        }
    }
    recompute_durable_wp_unlocked(zone);
    return Status::success();
}

inline Status ZnsNamespace::mark_durable(Lba lba, std::uint64_t length) {
    return commit(lba, length);
}

inline Status ZnsNamespace::commit_zone(Lba zone_start_lba) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t zone_index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (zone_index == not_found()) {
        return Status::failure(ErrorCode::ZONE_NOT_FOUND,
                               "commit target is not a zone start LBA");
    }
    Zone& zone = zones_[zone_index];
    for (auto& entry : zone.mappings) {
        entry.second.durable = true;
    }
    recompute_durable_wp_unlocked(zone);
    return Status::success();
}

inline Status ZnsNamespace::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Zone& zone : zones_) {
        for (auto& entry : zone.mappings) {
            entry.second.durable = true;
        }
        recompute_durable_wp_unlocked(zone);
    }
    return Status::success();
}

inline std::uint32_t ZnsNamespace::mar() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return geometry_.mar;
}

inline std::uint32_t ZnsNamespace::mor() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return geometry_.mor;
}

inline std::uint32_t ZnsNamespace::zasl() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return geometry_.zasl;
}

inline std::uint32_t ZnsNamespace::open_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return open_count_;
}

inline std::uint32_t ZnsNamespace::active_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_count_;
}

inline NamespaceGeometry ZnsNamespace::geometry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return geometry_;
}

inline std::optional<ZoneInfo>
ZnsNamespace::zone_info(Lba zone_start_lba) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t index =
        find_exact_zone_index_unlocked(zone_start_lba);
    if (index == not_found()) {
        return std::nullopt;
    }
    return make_zone_info_unlocked(zones_[index]);
}

inline std::optional<ZoneInfo> ZnsNamespace::zone_for_lba(Lba lba) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t index = find_zone_index_unlocked(lba);
    if (index == not_found()) {
        return std::nullopt;
    }
    return make_zone_info_unlocked(zones_[index]);
}

inline std::vector<ZoneInfo> ZnsNamespace::zones() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ZoneInfo> result;
    result.reserve(zones_.size());
    for (const Zone& zone : zones_) {
        result.push_back(make_zone_info_unlocked(zone));
    }
    return result;
}

inline NamespaceSnapshot ZnsNamespace::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    NamespaceSnapshot result;
    result.geometry = geometry_;
    result.zones.reserve(zones_.size());

    for (const Zone& zone : zones_) {
        ZoneRecord record;
        record.zslba = zone.geometry.zslba;
        record.zsze = zone.geometry.zsze;
        record.zcap = zone.geometry.zcap;
        record.state = zone.state;
        record.wp = zone.wp;
        record.wp_available = zone.wp_available;
        record.durable_wp = zone.durable_wp;
        result.zones.push_back(record);

        for (const auto& entry : zone.mappings) {
            const Mapping& mapping = entry.second;
            MappingRecord mapping_record;
            mapping_record.zone_start_lba = zone.geometry.zslba;
            mapping_record.lba = mapping.lba;
            mapping_record.length = mapping.length;
            mapping_record.kind = mapping.kind;
            mapping_record.durable = mapping.durable;
            mapping_record.sequence = mapping.sequence;
            result.mappings.push_back(mapping_record);
        }
    }
    return result;
}

inline Status ZnsNamespace::validate_invariants_unlocked() const {
    std::uint32_t open_count = 0;
    std::uint32_t active_count = 0;

    for (const Zone& zone : zones_) {
        const Lba zone_end = zone.geometry.zslba + zone.geometry.zcap;
        if (zone.wp < zone.geometry.zslba || zone.wp > zone_end) {
            return Status::failure(ErrorCode::INTERNAL_ERROR,
                                   "write pointer is outside zone capacity");
        }
        if (is_open_state(zone.state)) {
            ++open_count;
        }
        if (is_active_state(zone.state)) {
            ++active_count;
        }
        if (zone.state == ZoneState::EMPTY &&
            zone.wp != zone.geometry.zslba) {
            return Status::failure(ErrorCode::INTERNAL_ERROR,
                                   "empty zone has a non-zero write pointer");
        }
        if (zone.state == ZoneState::FULL && zone.wp_available) {
            return Status::failure(ErrorCode::INTERNAL_ERROR,
                                   "full zone still exposes a write pointer");
        }
        if (zone.state == ZoneState::FULL && zone.wp != zone_end) {
            return Status::failure(ErrorCode::INTERNAL_ERROR,
                                   "full zone write pointer is not at capacity");
        }
        if (zone.state != ZoneState::FULL && !zone.wp_available) {
            return Status::failure(
                ErrorCode::INTERNAL_ERROR,
                "non-full zone has an unavailable write pointer");
        }

        Lba mapping_cursor = zone.geometry.zslba;
        for (const auto& entry : zone.mappings) {
            const Mapping& mapping = entry.second;
            if (mapping.length == 0U || mapping.lba != mapping_cursor) {
                return Status::failure(
                    ErrorCode::INTERNAL_ERROR,
                    "zone mappings are not contiguous");
            }
            if (add_overflows(mapping.lba, mapping.length) ||
                mapping.lba + mapping.length > zone_end) {
                return Status::failure(ErrorCode::INTERNAL_ERROR,
                                       "mapping exceeds zone capacity");
            }
            mapping_cursor = mapping.lba + mapping.length;
        }
        if (zone.state != ZoneState::FULL &&
            zone.state != ZoneState::READ_ONLY &&
            zone.state != ZoneState::OFFLINE &&
            mapping_cursor != zone.wp) {
            return Status::failure(
                ErrorCode::INTERNAL_ERROR,
                "mapping end does not match the write pointer");
        }
        if (zone.state == ZoneState::FULL && mapping_cursor > zone.wp) {
            return Status::failure(ErrorCode::INTERNAL_ERROR,
                                   "mappings extend beyond a full zone");
        }
    }

    if (open_count != open_count_) {
        return Status::failure(ErrorCode::INTERNAL_ERROR,
                               "MOR accounting does not match zone states");
    }
    if (active_count != active_count_) {
        return Status::failure(ErrorCode::INTERNAL_ERROR,
                               "MAR accounting does not match zone states");
    }
    if (open_count_ > geometry_.mor) {
        return Status::failure(ErrorCode::INTERNAL_ERROR,
                               "open count exceeds MOR");
    }
    if (active_count_ > geometry_.mar) {
        return Status::failure(ErrorCode::INTERNAL_ERROR,
                               "active count exceeds MAR");
    }
    return Status::success();
}

inline Status ZnsNamespace::validate_invariants() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return validate_invariants_unlocked();
}

inline RecoveryOutcome
ZnsNamespace::recover(const NamespaceSnapshot& snapshot) {
    RecoveryOutcome outcome;

    const Status geometry_status = validate_geometry(snapshot.geometry);
    if (!geometry_status) {
        outcome.status = Status::failure(
            ErrorCode::RECOVERY_INCONSISTENT,
            std::string("invalid recovery geometry: ") +
                geometry_status.message);
        return outcome;
    }
    if (snapshot.zones.size() != snapshot.geometry.zones.size()) {
        outcome.status = Status::failure(
            ErrorCode::RECOVERY_INCONSISTENT,
            "zone record count does not match geometry");
        return outcome;
    }

    std::unique_ptr<ZnsNamespace> instance;
    try {
        instance = std::make_unique<ZnsNamespace>(snapshot.geometry);
    } catch (const std::exception& exception) {
        outcome.status = Status::failure(ErrorCode::RECOVERY_INCONSISTENT,
                                         exception.what());
        return outcome;
    }

    std::map<Lba, const ZoneRecord*> records_by_zone;
    for (const ZoneRecord& record : snapshot.zones) {
        if (!records_by_zone.emplace(record.zslba, &record).second) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "duplicate zone record");
            return outcome;
        }
    }

    std::map<Lba, std::vector<const MappingRecord*>> mappings_by_zone;
    for (const MappingRecord& mapping : snapshot.mappings) {
        if (mapping.length == 0U) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "zero-length mapping record");
            return outcome;
        }
        if (records_by_zone.find(mapping.zone_start_lba) ==
            records_by_zone.end()) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "mapping references an unknown zone");
            return outcome;
        }
        mappings_by_zone[mapping.zone_start_lba].push_back(&mapping);
    }

    for (auto& entry : mappings_by_zone) {
        auto& mappings = entry.second;
        std::sort(mappings.begin(), mappings.end(),
                  [](const MappingRecord* left, const MappingRecord* right) {
                      return left->lba < right->lba;
                  });
    }

    std::uint32_t recovered_open_count = 0;
    std::uint32_t recovered_active_count = 0;
    Lba previous_sequence = 0;

    for (Zone& zone : instance->zones_) {
        const ZoneGeometry& geometry = zone.geometry;
        const auto record_iterator = records_by_zone.find(geometry.zslba);
        if (record_iterator == records_by_zone.end()) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "missing zone record");
            return outcome;
        }
        const ZoneRecord& record = *record_iterator->second;
        if (record.zsze != geometry.zsze || record.zcap != geometry.zcap) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "zone geometry differs from namespace geometry");
            return outcome;
        }

        const Lba zone_end = geometry.zslba + geometry.zcap;
        if (record.wp < geometry.zslba || record.wp > zone_end) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "recovered write pointer is outside zone capacity");
            return outcome;
        }
        if (record.state == ZoneState::FULL && record.wp != zone_end) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "full zone record does not have its write pointer at capacity");
            return outcome;
        }

        Lba expected = geometry.zslba;
        Lba durable_end = geometry.zslba;
        const auto mapping_iterator = mappings_by_zone.find(geometry.zslba);
        if (mapping_iterator != mappings_by_zone.end()) {
            for (const MappingRecord* mapping : mapping_iterator->second) {
                if (mapping->lba != expected) {
                    outcome.status = Status::failure(
                        ErrorCode::RECOVERY_INCONSISTENT,
                        "mapping records contain a gap or overlap");
                    return outcome;
                }
                if (add_overflows(mapping->lba, mapping->length) ||
                    mapping->lba + mapping->length > zone_end) {
                    outcome.status = Status::failure(
                        ErrorCode::RECOVERY_INCONSISTENT,
                        "mapping extends beyond zone capacity");
                    return outcome;
                }
                expected = mapping->lba + mapping->length;

                if (mapping->durable && mapping->lba == durable_end) {
                    Mapping recovered_mapping;
                    recovered_mapping.lba = mapping->lba;
                    recovered_mapping.length = mapping->length;
                    recovered_mapping.kind = mapping->kind;
                    recovered_mapping.durable = true;
                    recovered_mapping.sequence = mapping->sequence;
                    zone.mappings.emplace(mapping->lba,
                                          std::move(recovered_mapping));
                    durable_end = expected;
                    if (mapping->sequence > previous_sequence) {
                        previous_sequence = mapping->sequence;
                    }

                    if (!outcome.report.persisted_ranges.empty()) {
                        LbaRange& last =
                            outcome.report.persisted_ranges.back();
                        if (last.lba + last.length == mapping->lba) {
                            last.length += mapping->length;
                        } else {
                            outcome.report.persisted_ranges.push_back(
                                LbaRange{mapping->lba, mapping->length});
                        }
                    } else {
                        outcome.report.persisted_ranges.push_back(
                            LbaRange{mapping->lba, mapping->length});
                    }
                }

                if (mapping->kind == MappingKind::APPEND &&
                    durable_end < mapping->lba + mapping->length &&
                    mapping->lba < record.wp) {
                    const Lba lost_start =
                        std::max(durable_end, mapping->lba);
                    const Lba lost_end =
                        std::min(mapping->lba + mapping->length, record.wp);
                    if (lost_start < lost_end) {
                        outcome.report.unpersisted_append_ranges.push_back(
                            LbaRange{lost_start, lost_end - lost_start});
                    }
                }
            }
        }

        if (record.wp < expected) {
            outcome.status = Status::failure(
                ErrorCode::RECOVERY_INCONSISTENT,
                "durable mappings extend beyond the recorded write pointer");
            return outcome;
        }
        if (record.wp > durable_end) {
            outcome.report.discarded_ranges.push_back(
                DiscardedRange{geometry.zslba, durable_end,
                               record.wp - durable_end});
        }

        Lba recovered_wp = durable_end;
        ZoneState recovered_state = ZoneState::CLOSED;
        if (record.state == ZoneState::READ_ONLY) {
            recovered_state = ZoneState::READ_ONLY;
        } else if (record.state == ZoneState::OFFLINE) {
            recovered_state = ZoneState::OFFLINE;
        } else if (record.state == ZoneState::FULL) {
            recovered_state = ZoneState::FULL;
            recovered_wp = zone_end;
        } else if (recovered_wp == geometry.zslba) {
            recovered_state = ZoneState::EMPTY;
        } else if (recovered_wp == zone_end) {
            recovered_state = ZoneState::FULL;
        }

        zone.state = recovered_state;
        zone.wp = recovered_wp;
        zone.wp_available = recovered_state != ZoneState::FULL;
        zone.durable_wp = durable_end;
        if (is_open_state(zone.state)) {
            ++recovered_open_count;
        }
        if (is_active_state(zone.state)) {
            ++recovered_active_count;
        }
    }

    if (recovered_active_count > snapshot.geometry.mar) {
        outcome.status = Status::failure(
            ErrorCode::RECOVERY_INCONSISTENT,
            "recovered active zones exceed MAR");
        return outcome;
    }
    if (recovered_open_count > snapshot.geometry.mor) {
        outcome.status = Status::failure(
            ErrorCode::RECOVERY_INCONSISTENT,
            "recovered open zones exceed MOR");
        return outcome;
    }

    instance->open_count_ = recovered_open_count;
    instance->active_count_ = recovered_active_count;
    instance->next_sequence_ = previous_sequence + 1U;
    instance->next_lru_ = 1U;
    outcome.status = instance->validate_invariants();
    if (!outcome.status) {
        return outcome;
    }
    outcome.instance = std::move(instance);
    return outcome;
}

inline RecoveryOutcome
ZnsNamespace::recover(const NamespaceGeometry& geometry,
                      const std::vector<ZoneRecord>& zones,
                      const std::vector<MappingRecord>& mappings) {
    NamespaceSnapshot snapshot;
    snapshot.geometry = geometry;
    snapshot.zones = zones;
    snapshot.mappings = mappings;
    return recover(snapshot);
}

inline RecoveryOutcome recover_namespace(const NamespaceSnapshot& snapshot) {
    return ZnsNamespace::recover(snapshot);
}

inline RecoveryOutcome recover(const NamespaceSnapshot& snapshot) {
    return ZnsNamespace::recover(snapshot);
}

} // namespace zns
