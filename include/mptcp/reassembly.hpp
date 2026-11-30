#ifndef MPTCP_REASSEMBLY_HPP
#define MPTCP_REASSEMBLY_HPP

#include "mptcp/rfc8684.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace mptcp {

struct ReassemblyConfig {
    bool checksum_required = false;
    std::size_t max_buffered_bytes = 8U * 1024U * 1024U;
    std::size_t delivered_history_bytes = 1U * 1024U * 1024U;
    std::size_t mapping_history_bytes = 1U * 1024U * 1024U;
};

enum class ConnectionState {
    open,
    close_wait
};

enum class SubflowState {
    active,
    failed,
    closed
};

enum class ReceiveError {
    none = 0,
    unknown_subflow,
    inactive_subflow,
    invalid_mapping,
    payload_length_mismatch,
    checksum_missing,
    checksum_failure,
    mapping_conflict,
    data_conflict,
    data_fin_conflict,
    buffer_limit,
    sequence_overflow,
    not_in_infinite_mapping,
    out_of_order_infinite_data
};

struct ReceiveResult {
    ReceiveError error = ReceiveError::none;
    std::vector<std::uint8_t> delivered;
    std::uint64_t data_ack = 0U;
    ConnectionState connection_state = ConnectionState::open;

    bool checksum_mismatch = false;
    bool mp_fail = false;
    rfc8684::MpFailOption mp_fail_option;
    std::vector<std::uint8_t> mp_fail_bytes;
    bool subflow_reset = false;
    bool subflow_closed = false;
    bool entered_infinite_mapping = false;
    std::uint64_t extended_subflow_sequence = 0U;

    bool ok() const noexcept
    {
        return error == ReceiveError::none;
    }
};

struct SubflowSnapshot {
    std::uint32_t id = 0U;
    SubflowState state = SubflowState::active;
    bool has_data_fin = false;
    std::uint64_t data_fin_dsn = 0U;
    std::size_t mapping_intervals = 0U;
};

class ConnectionReassembler {
public:
    explicit ConnectionReassembler(ReassemblyConfig config = {},
                                   std::uint64_t initial_data_ack = 0U)
        : config_(config), data_ack_(initial_data_ack)
    {
    }

    bool add_subflow(std::uint32_t id)
    {
        if (subflows_.find(id) != subflows_.end()) {
            return false;
        }
        Subflow subflow;
        subflow.id = id;
        subflows_.emplace(id, std::move(subflow));
        return true;
    }

    bool remove_subflow(std::uint32_t id)
    {
        const auto it = subflows_.find(id);
        if (it == subflows_.end()) {
            return false;
        }
        subflows_.erase(it);
        if (infinite_mapping_ && infinite_subflow_ == id) {
            infinite_mapping_ = false;
        }
        return true;
    }

    bool has_subflow(std::uint32_t id) const
    {
        return subflows_.find(id) != subflows_.end();
    }

    bool subflow_active(std::uint32_t id) const
    {
        const auto it = subflows_.find(id);
        return it != subflows_.end() && it->second.state == SubflowState::active;
    }

    std::size_t active_subflow_count() const
    {
        std::size_t count = 0U;
        for (const auto& entry : subflows_) {
            if (entry.second.state == SubflowState::active) {
                ++count;
            }
        }
        return count;
    }

    SubflowSnapshot subflow(std::uint32_t id) const
    {
        SubflowSnapshot snapshot;
        const auto it = subflows_.find(id);
        if (it == subflows_.end()) {
            snapshot.state = SubflowState::closed;
            return snapshot;
        }
        snapshot.id = id;
        snapshot.state = it->second.state;
        snapshot.has_data_fin = it->second.has_data_fin;
        snapshot.data_fin_dsn = it->second.data_fin_dsn;
        snapshot.mapping_intervals = it->second.mappings.size();
        return snapshot;
    }

    std::uint64_t data_ack() const noexcept
    {
        return data_ack_;
    }

    ConnectionState connection_state() const noexcept
    {
        return connection_state_;
    }

    bool infinite_mapping() const noexcept
    {
        return infinite_mapping_;
    }

    std::uint32_t infinite_subflow() const noexcept
    {
        return infinite_subflow_;
    }

    std::size_t buffered_bytes() const noexcept
    {
        return buffered_bytes_;
    }

    const ReassemblyConfig& config() const noexcept
    {
        return config_;
    }

    rfc8684::AddressRegistry& addresses() noexcept
    {
        return addresses_;
    }

    const rfc8684::AddressRegistry& addresses() const noexcept
    {
        return addresses_;
    }

    ReceiveResult receive(std::uint32_t subflow_id,
                          const rfc8684::DssOption& option,
                          const std::uint8_t* payload,
                          std::size_t payload_size)
    {
        ReceiveResult result;
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;

        const auto subflow_it = subflows_.find(subflow_id);
        if (subflow_it == subflows_.end()) {
            result.error = ReceiveError::unknown_subflow;
            return result;
        }
        Subflow& subflow = subflow_it->second;
        if (subflow.state != SubflowState::active) {
            result.error = ReceiveError::inactive_subflow;
            return result;
        }

        if (infinite_mapping_ && infinite_subflow_ == subflow_id &&
            option.has_mapping() && !option.infinite_mapping()) {
            if (!option.data_sequence_present) {
                result.error = ReceiveError::invalid_mapping;
                return result;
            }
            return receive_infinite_locked(subflow, option.subflow_sequence_number,
                                           payload, payload_size,
                                           option.data_fin);
        }

        if (option.infinite_mapping()) {
            const rfc8684::CodecError validation =
                rfc8684::validate_dss(option);
            if (validation != rfc8684::CodecError::none) {
                result.error = ReceiveError::invalid_mapping;
                return result;
            }
            return enter_infinite_mapping(subflow, option, payload, payload_size);
        }

        if (!option.has_mapping()) {
            if (payload_size != 0U) {
                result.error = ReceiveError::invalid_mapping;
                return result;
            }
            result.extended_subflow_sequence = subflow.max_extended_ssn;
            return result;
        }

        const rfc8684::CodecError validation =
            rfc8684::validate_dss(option);
        if (validation != rfc8684::CodecError::none) {
            result.error = ReceiveError::invalid_mapping;
            return result;
        }

        const std::size_t expected_payload = option.mapped_payload_length();
        if (expected_payload != payload_size) {
            result.error = ReceiveError::payload_length_mismatch;
            return result;
        }

        const std::uint64_t dsn = option.data_sequence_number;
        if (payload_size > 0U &&
            dsn > UINT64_MAX - static_cast<std::uint64_t>(payload_size)) {
            result.error = ReceiveError::sequence_overflow;
            return result;
        }
        const std::uint64_t dsn_end =
            dsn + static_cast<std::uint64_t>(payload_size);
        std::optional<std::uint64_t> new_fin;
        if (option.data_fin) {
            new_fin = dsn_end;
        }

        if (config_.checksum_required && !option.checksum_present &&
            payload_size != 0U) {
            result.error = ReceiveError::checksum_missing;
            result.checksum_mismatch = true;
            handle_checksum_failure(subflow, option, payload, payload_size,
                                    result);
            return result;
        }
        if (option.checksum_present &&
            !rfc8684::dss_checksum_matches(option, payload, payload_size)) {
            result.checksum_mismatch = true;
            handle_checksum_failure(subflow, option, payload, payload_size,
                                    result);
            return result;
        }

        const std::uint64_t extended_ssn =
            subflow.extend_ssn(option.subflow_sequence_number);
        result.extended_subflow_sequence = extended_ssn;

        if (!add_mapping(subflow, extended_ssn, dsn, payload_size, new_fin)) {
            reset_subflow(subflow);
            result.error = ReceiveError::mapping_conflict;
            result.subflow_reset = true;
            result.subflow_closed = true;
            return result;
        }

        if (new_fin.has_value()) {
            if (!validate_data_fin(*new_fin, dsn, dsn_end)) {
                reset_subflow(subflow);
                result.error = ReceiveError::data_fin_conflict;
                result.subflow_reset = true;
                result.subflow_closed = true;
                return result;
            }
        }

        if (payload_size != 0U) {
            const InsertOutcome inserted =
                insert_data(dsn, payload, payload_size);
            if (inserted != InsertOutcome::inserted) {
                result.error = insert_error(inserted);
                return result;
            }
        }
        if (new_fin.has_value() && !commit_data_fin(*new_fin)) {
            result.error = ReceiveError::data_fin_conflict;
            return result;
        }

        result.delivered = advance_delivery();
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;
        prune_buffered_history();
        prune_mappings(subflow);
        return result;
    }

    ReceiveResult receive_infinite(std::uint32_t subflow_id,
                                   std::uint32_t subflow_sequence_number,
                                   const std::uint8_t* payload,
                                   std::size_t payload_size,
                                   bool data_fin = false)
    {
        ReceiveResult result;
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;

        const auto subflow_it = subflows_.find(subflow_id);
        if (subflow_it == subflows_.end()) {
            result.error = ReceiveError::unknown_subflow;
            return result;
        }
        Subflow& subflow = subflow_it->second;
        if (subflow.state != SubflowState::active) {
            result.error = ReceiveError::inactive_subflow;
            return result;
        }
        if (!infinite_mapping_ || infinite_subflow_ != subflow_id) {
            result.error = ReceiveError::not_in_infinite_mapping;
            return result;
        }
        return receive_infinite_locked(subflow, subflow_sequence_number,
                                       payload, payload_size, data_fin);
    }

private:
    struct Mapping {
        std::uint64_t ssn_start = 0U;
        std::uint64_t dsn_start = 0U;
        std::size_t length = 0U;
    };

    struct Subflow {
        std::uint32_t id = 0U;
        SubflowState state = SubflowState::active;
        bool ssn_anchor_set = false;
        std::uint64_t max_extended_ssn = 0U;
        std::map<std::uint64_t, Mapping> mappings;
        bool has_data_fin = false;
        std::uint64_t data_fin_dsn = 0U;

        std::uint64_t extend_ssn(std::uint32_t raw_ssn)
        {
            if (!ssn_anchor_set) {
                ssn_anchor_set = true;
                max_extended_ssn =
                    (UINT64_C(1) << 32U) | static_cast<std::uint64_t>(raw_ssn);
                return max_extended_ssn;
            }

            const std::uint64_t base =
                max_extended_ssn & UINT64_C(0xFFFFFFFF00000000);
            std::uint64_t candidate = base | static_cast<std::uint64_t>(raw_ssn);
            const std::uint64_t half = UINT64_C(1) << 31U;
            const std::uint64_t full = UINT64_C(1) << 32U;
            if (max_extended_ssn > half &&
                candidate > max_extended_ssn + half) {
                candidate -= full;
            } else if (candidate < max_extended_ssn &&
                       max_extended_ssn - candidate > half &&
                       candidate <= UINT64_MAX - full) {
                candidate += full;
            }
            if (candidate > max_extended_ssn) {
                max_extended_ssn = candidate;
            }
            return candidate;
        }
    };

    struct BufferChunk {
        std::uint64_t start = 0U;
        std::vector<std::uint8_t> bytes;

        std::uint64_t end() const noexcept
        {
            return start + static_cast<std::uint64_t>(bytes.size());
        }
    };

    enum class InsertOutcome {
        inserted,
        data_conflict,
        buffer_limit,
        sequence_overflow,
        invalid_argument
    };

    static ReceiveError insert_error(InsertOutcome outcome) noexcept
    {
        switch (outcome) {
        case InsertOutcome::data_conflict:
            return ReceiveError::data_conflict;
        case InsertOutcome::buffer_limit:
            return ReceiveError::buffer_limit;
        case InsertOutcome::sequence_overflow:
            return ReceiveError::sequence_overflow;
        case InsertOutcome::invalid_argument:
            return ReceiveError::invalid_mapping;
        case InsertOutcome::inserted:
            return ReceiveError::none;
        }
        return ReceiveError::invalid_mapping;
    }

    bool add_mapping(Subflow& subflow,
                     std::uint64_t ssn_start,
                     std::uint64_t dsn_start,
                     std::size_t length,
                     const std::optional<std::uint64_t>& new_fin)
    {
        if (new_fin.has_value() && subflow.has_data_fin &&
            subflow.data_fin_dsn != *new_fin) {
            return false;
        }
        if (length == 0U) {
            if (new_fin.has_value()) {
                subflow.has_data_fin = true;
                subflow.data_fin_dsn = *new_fin;
            }
            return true;
        }
        if (ssn_start > UINT64_MAX - static_cast<std::uint64_t>(length) ||
            dsn_start > UINT64_MAX - static_cast<std::uint64_t>(length)) {
            return false;
        }

        const std::uint64_t ssn_end =
            ssn_start + static_cast<std::uint64_t>(length);
        auto it = subflow.mappings.lower_bound(ssn_start);
        if (it != subflow.mappings.begin()) {
            const auto previous = std::prev(it);
            if (previous->second.ssn_start +
                    static_cast<std::uint64_t>(previous->second.length) >
                ssn_start) {
                it = previous;
            }
        }
        while (it != subflow.mappings.end() &&
               it->second.ssn_start < ssn_end) {
            const Mapping& existing = it->second;
            const std::uint64_t existing_end =
                existing.ssn_start + static_cast<std::uint64_t>(existing.length);
            const std::uint64_t overlap_start =
                std::max(ssn_start, existing.ssn_start);
            const std::uint64_t overlap_end = std::min(ssn_end, existing_end);
            if (overlap_start < overlap_end) {
                const std::uint64_t existing_dsn =
                    existing.dsn_start + (overlap_start - existing.ssn_start);
                const std::uint64_t incoming_dsn =
                    dsn_start + (overlap_start - ssn_start);
                if (existing_dsn != incoming_dsn) {
                    return false;
                }
            }
            ++it;
        }

        const auto same_start = subflow.mappings.find(ssn_start);
        if (same_start != subflow.mappings.end()) {
            same_start->second.length =
                std::max(same_start->second.length, length);
        } else {
            Mapping mapping;
            mapping.ssn_start = ssn_start;
            mapping.dsn_start = dsn_start;
            mapping.length = length;
            subflow.mappings.emplace(ssn_start, mapping);
        }
        if (new_fin.has_value()) {
            subflow.has_data_fin = true;
            subflow.data_fin_dsn = *new_fin;
        }
        return true;
    }

    bool validate_data_fin(std::uint64_t fin_dsn,
                           std::uint64_t dsn,
                           std::uint64_t dsn_end) const
    {
        if (data_fin_dsn_.has_value()) {
            return *data_fin_dsn_ == fin_dsn;
        }
        if (fin_dsn < data_ack_ || fin_dsn < dsn || fin_dsn > dsn_end) {
            return false;
        }
        return true;
    }

    bool commit_data_fin(std::uint64_t fin_dsn)
    {
        if (data_fin_dsn_.has_value()) {
            return *data_fin_dsn_ == fin_dsn;
        }
        data_fin_dsn_ = fin_dsn;
        return true;
    }

    InsertOutcome insert_data(std::uint64_t start,
                              const std::uint8_t* payload,
                              std::size_t payload_size)
    {
        if (payload == nullptr && payload_size != 0U) {
            return InsertOutcome::invalid_argument;
        }
        if (payload_size > 0U &&
            start > UINT64_MAX - static_cast<std::uint64_t>(payload_size)) {
            return InsertOutcome::sequence_overflow;
        }
        const std::uint64_t end =
            start + static_cast<std::uint64_t>(payload_size);
        if (data_fin_dsn_.has_value()) {
            if (start >= *data_fin_dsn_ ||
                (*data_fin_dsn_ >= start && *data_fin_dsn_ < end)) {
                return InsertOutcome::data_conflict;
            }
        }

        prune_buffered_history();

        auto first = chunks_.lower_bound(start);
        if (first != chunks_.begin()) {
            const auto previous = std::prev(first);
            if (previous->second.end() > start) {
                first = previous;
            }
        }

        std::size_t removed_bytes = 0U;
        std::uint64_t union_start = start;
        std::uint64_t union_end = end;
        auto scan = first;
        while (scan != chunks_.end() && scan->second.start < end) {
            const BufferChunk& chunk = scan->second;
            const std::uint64_t chunk_end = chunk.end();
            if (chunk_end <= start) {
                ++scan;
                continue;
            }
            const std::uint64_t overlap_start = std::max(start, chunk.start);
            const std::uint64_t overlap_end = std::min(end, chunk_end);
            if (overlap_start < overlap_end) {
                const std::size_t incoming_offset =
                    static_cast<std::size_t>(overlap_start - start);
                const std::size_t existing_offset =
                    static_cast<std::size_t>(overlap_start - chunk.start);
                const std::size_t overlap_size =
                    static_cast<std::size_t>(overlap_end - overlap_start);
                for (std::size_t index = 0U; index < overlap_size; ++index) {
                    if (payload[incoming_offset + index] !=
                        chunk.bytes[existing_offset + index]) {
                        return InsertOutcome::data_conflict;
                    }
                }
            }
            if (chunk.start < union_start) {
                union_start = chunk.start;
            }
            if (chunk_end > union_end) {
                union_end = chunk_end;
            }
            removed_bytes += chunk.bytes.size();
            ++scan;
        }

        const std::size_t union_size =
            static_cast<std::size_t>(union_end - union_start);
        if (config_.max_buffered_bytes != 0U) {
            const std::size_t projected =
                buffered_bytes_ - removed_bytes + union_size;
            if (projected > config_.max_buffered_bytes) {
                return InsertOutcome::buffer_limit;
            }
        }

        BufferChunk merged;
        merged.start = union_start;
        merged.bytes.resize(union_size, 0U);
        scan = first;
        while (scan != chunks_.end() && scan->second.start < end) {
            const BufferChunk& chunk = scan->second;
            if (chunk.end() > start) {
                const std::size_t destination =
                    static_cast<std::size_t>(chunk.start - union_start);
                std::copy(chunk.bytes.begin(), chunk.bytes.end(),
                          merged.bytes.begin() +
                              static_cast<std::ptrdiff_t>(destination));
            }
            scan = chunks_.erase(scan);
        }
        const std::size_t incoming_offset =
            static_cast<std::size_t>(start - union_start);
        if (payload_size != 0U) {
            std::copy(payload, payload + payload_size,
                      merged.bytes.begin() +
                          static_cast<std::ptrdiff_t>(incoming_offset));
        }
        buffered_bytes_ = buffered_bytes_ - removed_bytes + union_size;

        const auto inserted =
            chunks_.emplace(union_start, std::move(merged));
        merge_adjacent(inserted.first);
        return InsertOutcome::inserted;
    }

    void merge_adjacent(std::map<std::uint64_t, BufferChunk>::iterator it)
    {
        if (it != chunks_.begin()) {
            auto previous = std::prev(it);
            if (previous->second.end() == it->second.start) {
                previous->second.bytes.insert(
                    previous->second.bytes.end(), it->second.bytes.begin(),
                    it->second.bytes.end());
                chunks_.erase(it);
                it = previous;
            }
        }
        auto next = std::next(it);
        while (next != chunks_.end() && it->second.end() == next->second.start) {
            it->second.bytes.insert(it->second.bytes.end(),
                                    next->second.bytes.begin(),
                                    next->second.bytes.end());
            next = chunks_.erase(next);
        }
    }

    std::vector<std::uint8_t> advance_delivery()
    {
        std::vector<std::uint8_t> delivered;
        for (;;) {
            if (chunks_.empty()) {
                break;
            }
            auto it = chunks_.upper_bound(data_ack_);
            if (it == chunks_.begin()) {
                break;
            }
            --it;
            if (it->second.start > data_ack_) {
                break;
            }
            const std::uint64_t chunk_end = it->second.end();
            if (chunk_end <= data_ack_) {
                break;
            }
            const std::size_t offset =
                static_cast<std::size_t>(data_ack_ - it->second.start);
            delivered.insert(delivered.end(),
                             it->second.bytes.begin() +
                                 static_cast<std::ptrdiff_t>(offset),
                             it->second.bytes.end());
            data_ack_ = chunk_end;
        }

        if (data_fin_dsn_.has_value() && data_ack_ == *data_fin_dsn_) {
            data_ack_ = *data_fin_dsn_ + 1U;
            connection_state_ = ConnectionState::close_wait;
        }
        return delivered;
    }

    void prune_buffered_history()
    {
        const std::uint64_t cutoff =
            data_ack_ > static_cast<std::uint64_t>(
                           config_.delivered_history_bytes)
                ? data_ack_ - static_cast<std::uint64_t>(
                                   config_.delivered_history_bytes)
                : 0U;
        auto it = chunks_.begin();
        while (it != chunks_.end()) {
            BufferChunk& chunk = it->second;
            const std::uint64_t chunk_end = chunk.end();
            if (chunk_end <= cutoff) {
                buffered_bytes_ -= chunk.bytes.size();
                it = chunks_.erase(it);
                continue;
            }
            if (chunk.start < cutoff) {
                const std::size_t removed =
                    static_cast<std::size_t>(cutoff - chunk.start);
                chunk.bytes.erase(
                    chunk.bytes.begin(),
                    chunk.bytes.begin() +
                        static_cast<std::ptrdiff_t>(removed));
                chunk.start = cutoff;
                buffered_bytes_ -= removed;
            }
            break;
        }
    }

    void prune_mappings(Subflow& subflow)
    {
        const std::uint64_t history = static_cast<std::uint64_t>(
            config_.mapping_history_bytes);
        const std::uint64_t cutoff =
            subflow.max_extended_ssn > history
                ? subflow.max_extended_ssn - history
                : 0U;
        auto it = subflow.mappings.begin();
        while (it != subflow.mappings.end()) {
            const Mapping& mapping = it->second;
            const std::uint64_t mapping_end =
                mapping.ssn_start + static_cast<std::uint64_t>(mapping.length);
            if (mapping_end <= cutoff) {
                it = subflow.mappings.erase(it);
            } else {
                ++it;
            }
        }
    }

    void reset_subflow(Subflow& subflow)
    {
        subflow.state = SubflowState::failed;
        subflow.mappings.clear();
        subflow.has_data_fin = false;
    }

    void handle_checksum_failure(Subflow& subflow,
                                 const rfc8684::DssOption& option,
                                 const std::uint8_t* payload,
                                 std::size_t payload_size,
                                 ReceiveResult& result)
    {
        const std::size_t other_active = count_other_active(subflow.id);
        if (other_active != 0U) {
            result.error = ReceiveError::checksum_failure;
            result.mp_fail = true;
            result.mp_fail_option.data_sequence_number =
                option.data_sequence_number;
            const auto encoded_fail =
                rfc8684::encode_mp_fail(result.mp_fail_option);
            if (encoded_fail.ok()) {
                result.mp_fail_bytes = encoded_fail.bytes;
            }
            reset_subflow(subflow);
            result.subflow_reset = true;
            result.subflow_closed = true;
            return;
        }

        if (option.data_sequence_number == data_ack_ &&
            payload_size == option.mapped_payload_length()) {
            const std::uint64_t extended_ssn =
                subflow.extend_ssn(option.subflow_sequence_number);
            infinite_mapping_ = true;
            infinite_subflow_ = subflow.id;
            infinite_dsn_origin_ = option.data_sequence_number;
            infinite_ssn_origin_ = extended_ssn;
            subflow.mappings.clear();

            if (payload_size != 0U) {
                const InsertOutcome inserted =
                    insert_data(option.data_sequence_number, payload,
                                payload_size);
                if (inserted != InsertOutcome::inserted) {
                    if (inserted == InsertOutcome::data_conflict) {
                        reset_subflow(subflow);
                        result.subflow_reset = true;
                        result.subflow_closed = true;
                    }
                    result.error = insert_error(inserted);
                    return;
                }
            }
            if (option.data_fin) {
                const std::uint64_t fin_dsn =
                    option.data_sequence_number +
                    static_cast<std::uint64_t>(payload_size);
                if (!validate_data_fin(fin_dsn, option.data_sequence_number,
                                       fin_dsn) ||
                    !commit_data_fin(fin_dsn)) {
                    reset_subflow(subflow);
                    result.error = ReceiveError::data_fin_conflict;
                    result.subflow_reset = true;
                    result.subflow_closed = true;
                    return;
                }
            }
            result.entered_infinite_mapping = true;
            result.extended_subflow_sequence = extended_ssn;
            result.delivered = advance_delivery();
            result.data_ack = data_ack_;
            result.connection_state = connection_state_;
            prune_buffered_history();
            return;
        }

        result.error = ReceiveError::checksum_failure;
        reset_subflow(subflow);
        result.subflow_reset = true;
        result.subflow_closed = true;
    }

    ReceiveResult enter_infinite_mapping(Subflow& subflow,
                                         const rfc8684::DssOption& option,
                                         const std::uint8_t* payload,
                                         std::size_t payload_size)
    {
        ReceiveResult result;
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;
        const std::uint64_t extended_ssn =
            subflow.extend_ssn(option.subflow_sequence_number);
        result.extended_subflow_sequence = extended_ssn;

        if (option.data_level_length == 0U) {
            infinite_mapping_ = true;
            infinite_subflow_ = subflow.id;
            infinite_dsn_origin_ = option.data_sequence_number;
            infinite_ssn_origin_ = extended_ssn;
            subflow.mappings.clear();
            result.entered_infinite_mapping = true;
        }

        if (payload_size != 0U) {
            const InsertOutcome inserted =
                insert_data(option.data_sequence_number, payload, payload_size);
            if (inserted != InsertOutcome::inserted) {
                result.error = insert_error(inserted);
                return result;
            }
        }
        if (option.data_fin) {
            const std::uint64_t fin_dsn =
                option.data_sequence_number +
                static_cast<std::uint64_t>(payload_size);
            if (!validate_data_fin(fin_dsn, option.data_sequence_number,
                                   fin_dsn) ||
                !commit_data_fin(fin_dsn)) {
                result.error = ReceiveError::data_fin_conflict;
                return result;
            }
        }
        result.delivered = advance_delivery();
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;
        prune_buffered_history();
        return result;
    }

    ReceiveResult receive_infinite_locked(Subflow& subflow,
                                          std::uint32_t raw_ssn,
                                          const std::uint8_t* payload,
                                          std::size_t payload_size,
                                          bool data_fin)
    {
        ReceiveResult result;
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;
        const std::uint64_t extended_ssn = subflow.extend_ssn(raw_ssn);
        result.extended_subflow_sequence = extended_ssn;
        if (extended_ssn < infinite_ssn_origin_) {
            result.error = ReceiveError::out_of_order_infinite_data;
            return result;
        }
        const std::uint64_t offset = extended_ssn - infinite_ssn_origin_;
        if (infinite_dsn_origin_ >
            UINT64_MAX - offset) {
            result.error = ReceiveError::sequence_overflow;
            return result;
        }
        const std::uint64_t dsn = infinite_dsn_origin_ + offset;

        if (payload_size != 0U) {
            const InsertOutcome inserted =
                insert_data(dsn, payload, payload_size);
            if (inserted != InsertOutcome::inserted) {
                result.error = insert_error(inserted);
                return result;
            }
        }
        if (data_fin) {
            const std::uint64_t fin_dsn =
                dsn + static_cast<std::uint64_t>(payload_size);
            if (!validate_data_fin(fin_dsn, dsn, fin_dsn) ||
                !commit_data_fin(fin_dsn)) {
                result.error = ReceiveError::data_fin_conflict;
                return result;
            }
        }
        result.delivered = advance_delivery();
        result.data_ack = data_ack_;
        result.connection_state = connection_state_;
        prune_buffered_history();
        return result;
    }

    std::size_t count_other_active(std::uint32_t id) const
    {
        std::size_t count = 0U;
        for (const auto& entry : subflows_) {
            if (entry.first != id &&
                entry.second.state == SubflowState::active) {
                ++count;
            }
        }
        return count;
    }

    ReassemblyConfig config_;
    std::map<std::uint32_t, Subflow> subflows_;
    std::map<std::uint64_t, BufferChunk> chunks_;
    std::size_t buffered_bytes_ = 0U;
    std::uint64_t data_ack_ = 0U;
    std::optional<std::uint64_t> data_fin_dsn_;
    ConnectionState connection_state_ = ConnectionState::open;
    bool infinite_mapping_ = false;
    std::uint32_t infinite_subflow_ = 0U;
    std::uint64_t infinite_dsn_origin_ = 0U;
    std::uint64_t infinite_ssn_origin_ = 0U;
    rfc8684::AddressRegistry addresses_;
};

} // namespace mptcp

#endif
