#include "mptcp/receiver.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <vector>

namespace mptcp {
namespace {

[[nodiscard]] ReceiveStatus reassembly_status_to_receive(
    ReassemblyStatus status) noexcept {
    switch (status) {
        case ReassemblyStatus::Ok:
            return ReceiveStatus::Ok;
        case ReassemblyStatus::InconsistentOverlap:
            return ReceiveStatus::ReassemblyInconsistentOverlap;
        case ReassemblyStatus::DataOverlapsFin:
            return ReceiveStatus::DataOverlapsFin;
        case ReassemblyStatus::DataAfterFin:
            return ReceiveStatus::ConnectionClosed;
        case ReassemblyStatus::ConflictingFin:
        case ReassemblyStatus::OutOfRange:
            return ReceiveStatus::InvalidOption;
    }
    return ReceiveStatus::InvalidOption;
}

}  // namespace

Receiver::Receiver(std::uint64_t initial_dsn, ReceiverConfig config)
    : config_(config),
      reassembler_(initial_dsn) {}

bool Receiver::add_subflow(std::uint32_t id) {
    return subflows_.emplace(id, SubflowState{id, false, false, false, 0, 0, {}})
        .second;
}

bool Receiver::has_subflow(std::uint32_t id) const {
    return subflows_.find(id) != subflows_.end();
}

bool Receiver::isolate_subflow(std::uint32_t id) {
    SubflowState* subflow = find_subflow(id);
    if (subflow == nullptr) {
        return false;
    }
    subflow->isolated = true;
    return true;
}

bool Receiver::is_isolated(std::uint32_t id) const {
    const SubflowState* subflow = find_subflow(id);
    return subflow != nullptr && subflow->isolated;
}

bool Receiver::set_backup(std::uint32_t id, bool backup) {
    SubflowState* subflow = find_subflow(id);
    if (subflow == nullptr) {
        return false;
    }
    subflow->backup = backup;
    return true;
}

bool Receiver::is_backup(std::uint32_t id) const {
    const SubflowState* subflow = find_subflow(id);
    return subflow != nullptr && subflow->backup;
}

Receiver::SubflowState* Receiver::find_subflow(std::uint32_t id) {
    auto it = subflows_.find(id);
    return it == subflows_.end() ? nullptr : &it->second;
}

const Receiver::SubflowState* Receiver::find_subflow(std::uint32_t id) const {
    auto it = subflows_.find(id);
    return it == subflows_.end() ? nullptr : &it->second;
}

std::uint64_t Receiver::unwrap_ssn(SubflowState& state,
                                   std::uint32_t wire_ssn) const {
    if (!state.ssn_initialized) {
        state.ssn_initialized = true;
        state.ssn_last_wire = wire_ssn;
        state.ssn_last_unwrapped = wire_ssn;
        return state.ssn_last_unwrapped;
    }

    const auto delta = static_cast<std::int32_t>(wire_ssn - state.ssn_last_wire);
    const std::uint64_t unwrapped =
        state.ssn_last_unwrapped +
        static_cast<std::uint64_t>(static_cast<std::int64_t>(delta));
    if (delta > 0) {
        state.ssn_last_wire = wire_ssn;
        state.ssn_last_unwrapped = unwrapped;
    }
    return unwrapped;
}

const Receiver::MappingState* Receiver::mapping_at(
    const SubflowState& state,
    std::uint64_t ssn_unwrapped) const {
    auto it = state.mappings.upper_bound(ssn_unwrapped);
    while (it != state.mappings.begin()) {
        --it;
        const std::uint64_t end =
            it->first +
            static_cast<std::uint64_t>(it->second.data_level_length);
        if (ssn_unwrapped < end) {
            return &it->second;
        }
    }
    return nullptr;
}

std::uint64_t Receiver::data_ack() const noexcept {
    return reassembler_.next_dsn();
}

std::uint64_t Receiver::next_dsn() const noexcept {
    return reassembler_.next_dsn();
}

bool Receiver::connection_closed() const noexcept {
    return reassembler_.closed();
}

bool Receiver::fin_delivered() const noexcept {
    return reassembler_.fin_delivered();
}

std::vector<Receiver::MappingState> Receiver::subflow_mappings(
    std::uint32_t subflow_id) const {
    std::vector<MappingState> result;
    const SubflowState* subflow = find_subflow(subflow_id);
    if (subflow == nullptr) {
        return result;
    }
    result.reserve(subflow->mappings.size());
    for (const auto& entry : subflow->mappings) {
        result.push_back(entry.second);
    }
    return result;
}

ReceiveResult Receiver::isolate_for_checksum_failure(SubflowState& state) {
    if (config_.isolate_on_checksum_failure) {
        state.isolated = true;
    }
    ReceiveResult result{};
    result.status = ReceiveStatus::ChecksumFailure;
    result.mp_fail = true;
    result.subflow_isolated = state.isolated;
    result.fallback_to_tcp =
        config_.checksum_failure_policy ==
        ChecksumFailurePolicy::FallbackToRegularTcp;
    result.mp_fail_dsn = reassembler_.next_dsn();
    result.data_ack = reassembler_.next_dsn();
    result.connection_closed = reassembler_.closed();
    return result;
}

ReceiveStatus Receiver::register_mapping(SubflowState& state,
                                         const DssOption& option,
                                         ReceiveResult& result) {
    if (!option.has_dsn) {
        return ReceiveStatus::Ok;
    }
    if (option.data_level_length == 0U) {
        return ReceiveStatus::Ok;
    }

    const std::uint64_t ssn = unwrap_ssn(state, option.ssn);
    const std::uint64_t length = option.data_level_length;
    const std::uint64_t end = ssn + length;
    const std::uint64_t new_fin_position =
        option.data_fin ? end - 1U : 0U;

    auto it = state.mappings.lower_bound(ssn);
    if (it != state.mappings.begin()) {
        auto previous = std::prev(it);
        const std::uint64_t previous_end =
            previous->first +
            static_cast<std::uint64_t>(previous->second.data_level_length);
        if (previous_end > ssn) {
            it = previous;
        }
    }

    bool fully_covered = false;
    std::vector<std::uint64_t> contained_mappings;
    while (it != state.mappings.end() && it->first < end) {
        const MappingState& existing = it->second;
        const std::uint64_t existing_begin = it->first;
        const std::uint64_t existing_end =
            existing_begin +
            static_cast<std::uint64_t>(existing.data_level_length);
        const std::uint64_t overlap_begin = std::max(ssn, existing_begin);
        const std::uint64_t overlap_end = std::min(end, existing_end);

        if (overlap_begin < overlap_end) {
            const std::uint64_t existing_dsn_at_overlap =
                existing.dsn + (overlap_begin - existing_begin);
            const std::uint64_t new_dsn_at_overlap =
                option.dsn + (overlap_begin - ssn);
            if (existing_dsn_at_overlap != new_dsn_at_overlap) {
                return ReceiveStatus::ConflictingMapping;
            }

            const std::uint64_t existing_fin_position =
                existing.data_fin ? existing_end - 1U : 0U;
            const bool new_fin_in_overlap =
                option.data_fin && new_fin_position >= overlap_begin &&
                new_fin_position < overlap_end;
            const bool existing_fin_in_overlap =
                existing.data_fin &&
                existing_fin_position >= overlap_begin &&
                existing_fin_position < overlap_end;
            if (new_fin_in_overlap || existing_fin_in_overlap) {
                if (!(new_fin_in_overlap && existing_fin_in_overlap &&
                      new_fin_position == existing_fin_position)) {
                    return ReceiveStatus::ConflictingMapping;
                }
            }

            if (existing_begin <= ssn && existing_end >= end) {
                fully_covered = true;
            }
            if (ssn <= existing_begin && end >= existing_end) {
                contained_mappings.push_back(existing_begin);
            }
        }
        ++it;
    }

    MappingState mapping{};
    mapping.ssn_unwrapped = ssn;
    mapping.ssn_wire = option.ssn;
    mapping.dsn = option.dsn;
    mapping.data_level_length = option.data_level_length;
    mapping.data_fin = option.data_fin;

    if (option.data_fin) {
        const std::uint64_t fin_dsn =
            option.dsn + static_cast<std::uint64_t>(option.data_level_length) -
            1U;
        const ReassemblyResult fin_result =
            reassembler_.insert_fin(fin_dsn);
        if (!fin_result.ok()) {
            return reassembly_status_to_receive(fin_result.status);
        }
        if (fin_result.data_fin) {
            result.data_fin = true;
        }
        if (fin_result.connection_closed) {
            result.connection_closed = true;
        }
    }
    if (!fully_covered) {
        for (const std::uint64_t key : contained_mappings) {
            state.mappings.erase(key);
        }
        state.mappings[ssn] = mapping;
    }
    return ReceiveStatus::Ok;
}

ReceiveStatus Receiver::map_and_insert(SubflowState& state,
                                       std::uint32_t packet_ssn,
                                       ByteView payload,
                                       ReceiveResult& result) {
    const std::uint64_t payload_length =
        static_cast<std::uint64_t>(payload.size_bytes);
    const std::uint64_t begin = unwrap_ssn(state, packet_ssn);
    const std::uint64_t end = begin + payload_length;

    std::uint64_t position = begin;
    std::size_t consumed = 0;
    bool inserted_new = false;

    while (position < end) {
        const MappingState* mapping = mapping_at(state, position);
        if (mapping == nullptr) {
            return ReceiveStatus::UnmappedData;
        }

        const std::uint64_t mapping_begin = mapping->ssn_unwrapped;
        const std::uint64_t mapping_total =
            static_cast<std::uint64_t>(mapping->data_level_length);
        const std::uint64_t mapping_end = mapping_begin + mapping_total;
        const std::uint64_t data_end =
            mapping_end - (mapping->data_fin ? 1U : 0U);

        if (position >= data_end) {
            return ReceiveStatus::DataOverlapsFin;
        }

        const std::uint64_t segment_end = std::min(end, data_end);
        const std::uint64_t dsn =
            mapping->dsn + (position - mapping_begin);
        const auto count = static_cast<std::size_t>(
            segment_end - position);

        const ReassemblyResult inserted = reassembler_.insert(
            dsn,
            ByteView(payload.data_ptr + consumed, count),
            false);
        if (!inserted.ok()) {
            result.data.insert(result.data.end(),
                               inserted.data.begin(),
                               inserted.data.end());
            return reassembly_status_to_receive(inserted.status);
        }

        result.data.insert(result.data.end(),
                           inserted.data.begin(),
                           inserted.data.end());
        if (inserted.data_fin) {
            result.data_fin = true;
        }
        if (inserted.connection_closed) {
            result.connection_closed = true;
        }
        inserted_new = inserted_new || inserted.inserted_new;

        consumed += count;
        position = segment_end;
    }

    if (payload_length > 0U && !inserted_new && result.data.empty() &&
        !result.data_fin) {
        return ReceiveStatus::Duplicate;
    }
    return ReceiveStatus::Ok;
}

ReceiveResult Receiver::on_packet(const SubflowPacket& packet) {
    ReceiveResult result{};
    result.data_ack = reassembler_.next_dsn();
    result.connection_closed = reassembler_.closed();
    result.connection_closed = reassembler_.closed();

    SubflowState* state = find_subflow(packet.subflow_id);
    if (state == nullptr) {
        result.status = ReceiveStatus::UnknownSubflow;
        return result;
    }
    if (state->isolated) {
        result.status = ReceiveStatus::SubflowIsolated;
        result.subflow_isolated = true;
        return result;
    }

    for (const DssOption& option : packet.options) {
        if (!option.valid()) {
            result.status = ReceiveStatus::InvalidOption;
            return result;
        }
        if (option.has_checksum &&
            !verify_dss_checksum(option, packet.payload)) {
            return isolate_for_checksum_failure(*state);
        }
    }

    for (const DssOption& option : packet.options) {
        if (option.has_data_ack) {
            peer_data_ack_ = option.data_ack;
        }
        if (!option.has_dsn) {
            continue;
        }
        const ReceiveStatus status = register_mapping(*state, option, result);
        if (status != ReceiveStatus::Ok) {
            result.status = status;
            result.data_ack = reassembler_.next_dsn();
            result.connection_closed = reassembler_.closed();
            return result;
        }
    }

    if (packet.payload.empty()) {
        result.status = ReceiveStatus::Ok;
        result.data_ack = reassembler_.next_dsn();
        result.connection_closed = reassembler_.closed();
        return result;
    }

    result.status =
        map_and_insert(*state, packet.ssn, packet.payload, result);
    result.data_ack = reassembler_.next_dsn();
    result.connection_closed = reassembler_.closed();
    return result;
}

ReceiveResult Receiver::on_packet(std::uint32_t subflow_id,
                                  std::uint32_t ssn,
                                  ByteView payload,
                                  const std::vector<DssOption>& options) {
    SubflowPacket packet{};
    packet.subflow_id = subflow_id;
    packet.ssn = ssn;
    packet.payload = payload;
    packet.options = options;
    return on_packet(packet);
}

ReceiveResult Receiver::on_raw_packet(
    std::uint32_t subflow_id,
    std::uint32_t ssn,
    ByteView payload,
    const std::vector<ByteView>& encoded_options) {
    ReceiveResult result{};
    result.data_ack = reassembler_.next_dsn();

    SubflowPacket packet{};
    packet.subflow_id = subflow_id;
    packet.ssn = ssn;
    packet.payload = payload;
    packet.options.reserve(encoded_options.size());
    for (const ByteView encoded : encoded_options) {
        const DssDecodeResult decoded = decode_dss(encoded);
        if (!decoded.ok()) {
            result.status = ReceiveStatus::InvalidOption;
            return result;
        }
        packet.options.push_back(decoded.option);
    }
    return on_packet(packet);
}

}  // namespace mptcp
