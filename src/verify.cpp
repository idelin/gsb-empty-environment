#include "scion_epic/scion_epic.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace scion_epic {
namespace {

bool path_timestamp_in_future(const InfoField& info, std::uint32_t now_unix,
                              double tolerance_seconds) {
    const double delta =
        static_cast<double>(info.timestamp) - static_cast<double>(now_unix);
    return delta > tolerance_seconds;
}

bool hop_expired(const InfoField& info, const HopField& hop,
                 std::uint32_t now_unix) {
    const std::uint64_t expiration_units =
        static_cast<std::uint64_t>(info.timestamp) * 256U +
        (static_cast<std::uint64_t>(hop.exp_time) + 1U) * 86400U;
    const std::uint64_t now_units =
        static_cast<std::uint64_t>(now_unix) * 256U;
    return expiration_units < now_units;
}

Result<bool> check_path_timestamps(const Packet& packet,
                                   std::uint32_t now_unix,
                                   double tolerance_seconds,
                                   bool check_expiry) {
    for (const InfoField& info : packet.info_fields) {
        if (path_timestamp_in_future(info, now_unix, tolerance_seconds)) {
            return Result<bool>::failure(
                ErrorCode::PathTimestampInFuture,
                "path-segment timestamp lies in the future");
        }
    }
    if (!check_expiry) {
        return Result<bool>::success(true);
    }
    for (std::size_t i = 0; i < packet.hop_fields.size(); ++i) {
        const std::size_t segment = packet.segment_for_hop(i);
        if (segment >= packet.info_fields.size()) {
            return Result<bool>::failure(ErrorCode::InvalidPathLayout,
                                         "hop field has no segment");
        }
        if (hop_expired(packet.info_fields[segment], packet.hop_fields[i],
                        now_unix)) {
            return Result<bool>::failure(ErrorCode::HopExpired,
                                         "hop field is expired");
        }
    }
    return Result<bool>::success(true);
}

Result<bool> check_epic_timestamp(const Packet& packet,
                                  const EpicHeader& epic,
                                  const RouterConfig& config) {
    if (packet.info_fields.empty()) {
        return Result<bool>::failure(ErrorCode::InvalidPathLayout,
                                     "EPIC requires an info field");
    }
    constexpr std::uint64_t kEpicTimestampUnitMicros = 21;
    const std::uint64_t packet_micros =
        static_cast<std::uint64_t>(packet.info_fields.front().timestamp) *
            1000000ULL +
        (static_cast<std::uint64_t>(epic.epic_ts) + 1ULL) *
            kEpicTimestampUnitMicros;
    const std::uint64_t now_micros =
        static_cast<std::uint64_t>(config.now_unix) * 1000000ULL;
    const std::uint64_t future_limit =
        now_micros +
        static_cast<std::uint64_t>(config.epic_clock_skew_seconds) * 1000000ULL;
    const std::uint64_t lifetime =
        static_cast<std::uint64_t>(config.epic_max_lifetime_seconds) * 1000000ULL;

    if (packet_micros > future_limit) {
        return Result<bool>::failure(ErrorCode::EpicTimestampInFuture,
                                     "EPIC packet timestamp lies in the future");
    }
    if (packet_micros + lifetime < now_micros) {
        return Result<bool>::failure(ErrorCode::EpicTimestampExpired,
                                     "EPIC packet timestamp is too old");
    }
    return Result<bool>::success(true);
}

}  // namespace

bool ReplayKey::operator==(const ReplayKey& other) const {
    return src_isd == other.src_isd && src_as == other.src_as &&
           src_host == other.src_host && epic_ts == other.epic_ts &&
           counter == other.counter;
}

std::size_t ReplayKeyHash::operator()(const ReplayKey& key) const {
    std::size_t hash = 1469598103934665603ULL;
    auto mix = [&hash](std::uint8_t byte) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    };
    mix(static_cast<std::uint8_t>(key.src_isd >> 8U));
    mix(static_cast<std::uint8_t>(key.src_isd));
    for (int shift = 56; shift >= 0; shift -= 8) {
        mix(static_cast<std::uint8_t>(key.src_as >> shift));
    }
    for (std::uint8_t byte : key.src_host) {
        mix(byte);
    }
    for (int shift = 24; shift >= 0; shift -= 8) {
        mix(static_cast<std::uint8_t>(key.epic_ts >> shift));
    }
    for (int shift = 24; shift >= 0; shift -= 8) {
        mix(static_cast<std::uint8_t>(key.counter >> shift));
    }
    return hash;
}

ReplayKey make_replay_key(const Packet& packet, const EpicHeader& epic) {
    ReplayKey key;
    key.src_isd = packet.address.src_isd;
    key.src_as = packet.address.src_as;
    key.src_host = packet.address.src_host;
    key.epic_ts = epic.epic_ts;
    key.counter = epic.counter;
    return key;
}

ReplayFilter::ReplayFilter(std::size_t capacity,
                           std::uint32_t retention_seconds)
    : capacity_(capacity), retention_seconds_(retention_seconds) {}

ReplayStatus ReplayFilter::check_and_insert(const ReplayKey& key,
                                            std::uint32_t now_unix) {
    std::lock_guard<std::mutex> lock(mutex_);
    prune(now_unix);

    if (entries_.find(key) != entries_.end()) {
        return ReplayStatus::Duplicate;
    }
    if (entries_.size() >= capacity_) {
        return ReplayStatus::Full;
    }
    entries_.emplace(key, Entry{now_unix + retention_seconds_});
    return ReplayStatus::Inserted;
}

void ReplayFilter::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

std::size_t ReplayFilter::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

void ReplayFilter::prune(std::uint32_t now_unix) {
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.expiry <= now_unix) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

Result<ValidationReport> validate_at_router(const Packet& packet,
                                            const RouterConfig& config,
                                            ReplayFilter* replay_filter) {
    if (packet.path.curr_inf >= packet.info_fields.size()) {
        return Result<ValidationReport>::failure(
            ErrorCode::InvalidCurrentInfo, "CurrINF is outside the path");
    }
    if (packet.path.curr_hf >= packet.hop_fields.size()) {
        return Result<ValidationReport>::failure(
            ErrorCode::InvalidCurrentHop, "CurrHF is outside the path");
    }
    if (config.require_epic && !packet.is_epic()) {
        return Result<ValidationReport>::failure(
            ErrorCode::MissingEpicHeader, "EPIC is required for this router");
    }
    if (config.verify_hop_mac && !config.has_forwarding_key) {
        return Result<ValidationReport>::failure(
            ErrorCode::MissingForwardingKey,
            "no AS forwarding key was supplied");
    }

    if (config.verify_path_timestamp) {
        auto timestamps = check_path_timestamps(
            packet, config.now_unix, config.path_future_tolerance_seconds,
            config.verify_hop_expiry);
        if (!timestamps.ok()) {
            return Result<ValidationReport>::failure(
                timestamps.error().code, timestamps.error().message,
                timestamps.error().offset);
        }
    }

    const InfoField& info = packet.info_fields[packet.path.curr_inf];
    const HopField& hop = packet.hop_fields[packet.path.curr_hf];
    const bool construction = info.construction_direction();
    const std::uint16_t ingress =
        construction ? hop.cons_ingress : hop.cons_egress;
    const std::uint16_t egress =
        construction ? hop.cons_egress : hop.cons_ingress;

    if (config.reject_zero_interface &&
        (ingress == 0 || egress == 0)) {
        return Result<ValidationReport>::failure(
            ErrorCode::InterfaceMismatch,
            "the current hop uses the reserved unspecified interface");
    }
    if (config.verify_ingress_interface &&
        config.expected_ingress_interface != 0 &&
        ingress != config.expected_ingress_interface) {
        return Result<ValidationReport>::failure(
            ErrorCode::InterfaceMismatch,
            "packet arrived on an interface not authorized by the hop field");
    }

    const std::uint16_t seg_id_before = info.seg_id;
    const Mac6 expected = calculate_hop_mac_using(
        config.hop_mac_algorithm, config.forwarding_key, info, hop,
        seg_id_before);
    if (config.verify_hop_mac &&
        !constant_time_equal(expected.data(), hop.mac.data(), expected.size())) {
        return Result<ValidationReport>::failure(
            ErrorCode::HopMacMismatch,
            "current hop-field MAC does not match the SegID chain");
    }
    const std::uint16_t seg_id_after = advance_seg_id(seg_id_before, hop.mac);

    ValidationReport report;
    report.hop_index = packet.path.curr_hf;
    report.info_index = packet.path.curr_inf;
    report.ingress_interface = ingress;
    report.egress_interface = egress;
    report.seg_id_before = seg_id_before;
    report.seg_id_after = seg_id_after;

    if (packet.is_epic() && config.verify_epic) {
        const EpicHeader& epic = *packet.epic;
        auto epic_fresh = check_epic_timestamp(packet, epic, config);
        if (!epic_fresh.ok()) {
            return Result<ValidationReport>::failure(
                epic_fresh.error().code, epic_fresh.error().message,
                epic_fresh.error().offset);
        }

        const bool is_last =
            packet.path.curr_hf + 1U == packet.hop_fields.size();
        const bool is_penultimate =
            packet.path.curr_hf + 2U == packet.hop_fields.size();
        if (is_penultimate) {
            if (!config.epic_hop_key.has_value()) {
                return Result<ValidationReport>::failure(
                    ErrorCode::MissingEpicKey,
                    "no EPIC key for the penultimate hop");
            }
            const Mac4 expected_phvf =
                calculate_phvf(*config.epic_hop_key, packet, epic);
            if (!constant_time_equal(expected_phvf.data(), epic.phvf.data(),
                                     expected_phvf.size())) {
                return Result<ValidationReport>::failure(
                    ErrorCode::HvfMismatch,
                    "penultimate-hop EPIC validation factor was tampered");
            }
            report.phvf_checked = true;
        }
        if (is_last) {
            if (!config.epic_destination_key.has_value()) {
                return Result<ValidationReport>::failure(
                    ErrorCode::MissingEpicKey,
                    "no EPIC key for the destination hop");
            }
            const Mac4 expected_lhvf =
                calculate_lhvf(*config.epic_destination_key, packet, epic);
            if (!constant_time_equal(expected_lhvf.data(), epic.lhvf.data(),
                                     expected_lhvf.size())) {
                return Result<ValidationReport>::failure(
                    ErrorCode::LhvfMismatch,
                    "last-hop EPIC validation factor was tampered");
            }
            report.lhvf_checked = true;
        }

        if (replay_filter != nullptr) {
            const ReplayStatus status = replay_filter->check_and_insert(
                make_replay_key(packet, epic), config.now_unix);
            if (status == ReplayStatus::Duplicate) {
                return Result<ValidationReport>::failure(
                    ErrorCode::ReplayDetected,
                    "duplicate (source address, PktID) tuple");
            }
            if (status == ReplayStatus::Full) {
                return Result<ValidationReport>::failure(
                    ErrorCode::ReplayFilterFull,
                    "replay filter has no capacity for this packet");
            }
        }
    }

    return Result<ValidationReport>::success(report);
}

Result<bool> advance_to_next_hop(Packet& packet) {
    if (packet.path.curr_inf >= packet.info_fields.size() ||
        packet.path.curr_hf >= packet.hop_fields.size()) {
        return Result<bool>::failure(ErrorCode::InvalidCurrentHop,
                                     "current path position is out of range");
    }

    InfoField& info = packet.info_fields[packet.path.curr_inf];
    const HopField& hop = packet.hop_fields[packet.path.curr_hf];
    info.seg_id = advance_seg_id(info.seg_id, hop.mac);

    if (packet.path.curr_hf + 1U >= packet.hop_fields.size()) {
        return Result<bool>::success(false);
    }

    ++packet.path.curr_hf;
    const std::size_t segment_start =
        packet.segment_start(packet.path.curr_inf);
    const std::size_t segment_end =
        segment_start + packet.path.seg_len[packet.path.curr_inf];
    if (packet.path.curr_hf >= segment_end) {
        ++packet.path.curr_inf;
    }
    if (packet.path.curr_inf >= packet.info_fields.size()) {
        return Result<bool>::failure(
            ErrorCode::InvalidCurrentInfo,
            "advanced path position has no matching InfoField");
    }
    return Result<bool>::success(true);
}

Result<PathChainReport> verify_path_chain(
    const Packet& packet, const std::vector<Key>& forwarding_keys,
    std::uint32_t now_unix, bool verify_expiry,
    HopMacAlgorithm mac_algorithm) {
    if (packet.path.curr_inf >= packet.info_fields.size() ||
        packet.path.curr_hf >= packet.hop_fields.size()) {
        return Result<PathChainReport>::failure(
            ErrorCode::InvalidCurrentHop,
            "current path position is out of range");
    }
    if (forwarding_keys.size() != packet.hop_fields.size()) {
        return Result<PathChainReport>::failure(
            ErrorCode::MissingForwardingKey,
            "one forwarding key is required per hop field");
    }
    if (packet.segment_for_hop(packet.path.curr_hf) != packet.path.curr_inf) {
        return Result<PathChainReport>::failure(
            ErrorCode::InvalidCurrentHop,
            "CurrHF does not belong to CurrINF");
    }
    auto timestamps =
        check_path_timestamps(packet, now_unix, 337.5, verify_expiry);
    if (!timestamps.ok()) {
        return Result<PathChainReport>::failure(
            timestamps.error().code, timestamps.error().message,
            timestamps.error().offset);
    }

    const std::size_t current_start = packet.segment_start(packet.path.curr_inf);
    const std::size_t current_prefix =
        packet.path.curr_hf - current_start;

    auto attempt = [&](std::size_t candidate_prefix,
                       PathChainReport& report) -> std::optional<Error> {
        report.entries.clear();
        report.entries.reserve(packet.hop_fields.size());
        std::size_t global_hop = 0;
        for (std::size_t segment = 0; segment < packet.info_fields.size();
             ++segment) {
            const InfoField& info = packet.info_fields[segment];
            const std::size_t segment_length = packet.path.seg_len[segment];
            std::size_t traversed_prefix = 0;
            if (segment < packet.path.curr_inf) {
                traversed_prefix = segment_length;
            } else if (segment == packet.path.curr_inf) {
                traversed_prefix = candidate_prefix;
            }

            std::uint16_t seg_id = info.seg_id;
            for (std::size_t i = 0; i < traversed_prefix; ++i) {
                seg_id =
                    advance_seg_id(seg_id, packet.hop_fields[global_hop + i].mac);
            }

            for (std::size_t i = 0; i < segment_length; ++i) {
                const HopField& hop = packet.hop_fields[global_hop + i];
                const std::uint16_t before = seg_id;
                const Mac6 expected = calculate_hop_mac_using(
                    mac_algorithm, forwarding_keys[global_hop + i], info, hop,
                    before);
                if (!constant_time_equal(expected.data(), hop.mac.data(),
                                         expected.size())) {
                    return Error{ErrorCode::HopMacMismatch,
                                 "path chain verification failed at a hop field",
                                 global_hop + i};
                }
                seg_id = advance_seg_id(before, hop.mac);
                report.entries.push_back(ChainEntry{
                    global_hop + i, static_cast<std::uint8_t>(segment), before,
                    seg_id});
            }

            if (segment < packet.path.curr_inf && seg_id != info.seg_id) {
                return Error{
                    ErrorCode::InvalidPathLayout,
                    "completed segment has an inconsistent accumulated SegID",
                    global_hop};
            }
            global_hop += segment_length;
        }
        return std::nullopt;
    };

    PathChainReport report;
    auto error = attempt(current_prefix, report);
    if (!error.has_value()) {
        return Result<PathChainReport>::success(std::move(report));
    }

    const std::size_t segment_length = packet.path.seg_len[packet.path.curr_inf];
    const std::size_t after_current_prefix =
        std::min(current_prefix + 1U, segment_length);
    if (after_current_prefix != current_prefix) {
        PathChainReport after_egress_report;
        auto after_egress_error =
            attempt(after_current_prefix, after_egress_report);
        if (!after_egress_error.has_value()) {
            return Result<PathChainReport>::success(
                std::move(after_egress_report));
        }
        error = after_egress_error;
    }
    return Result<PathChainReport>::failure(error->code, error->message,
                                            error->offset);
}

}  // namespace scion_epic
