#include "mptcp/sender.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace mptcp {
namespace {

constexpr std::uint32_t kMaxDataLevelLength = 65535U;
constexpr std::uint32_t kMaxDataPayload = 65534U;

[[nodiscard]] std::size_t cwnd_room(const std::size_t cwnd,
                                    const std::size_t inflight) noexcept {
    return inflight >= cwnd ? 0U : cwnd - inflight;
}

}  // namespace

Sender::Sender(std::uint64_t initial_dsn, SenderConfig config)
    : config_(config),
      next_dsn_(initial_dsn),
      data_ack_(initial_dsn),
      stream_base_dsn_(initial_dsn) {}

bool Sender::add_subflow(const SubflowConfig& config) {
    SubflowState state{};
    state.config = config;
    state.active = config.active;
    state.isolated = false;
    state.next_ssn_unwrapped = config.initial_ssn;
    state.inflight = 0;
    return subflows_.emplace(config.id, std::move(state)).second;
}

bool Sender::remove_subflow(std::uint32_t id) {
    return subflows_.erase(id) != 0U;
}

bool Sender::set_subflow_backup(std::uint32_t id, bool backup) {
    SubflowState* subflow = find_subflow(id);
    if (subflow == nullptr) {
        return false;
    }
    subflow->config.backup = backup;
    return true;
}

bool Sender::set_subflow_active(std::uint32_t id, bool active) {
    SubflowState* subflow = find_subflow(id);
    if (subflow == nullptr) {
        return false;
    }
    subflow->active = active;
    return true;
}

bool Sender::isolate_subflow(std::uint32_t id) {
    SubflowState* subflow = find_subflow(id);
    if (subflow == nullptr) {
        return false;
    }
    subflow->isolated = true;
    return true;
}

bool Sender::has_subflow(std::uint32_t id) const {
    return subflows_.find(id) != subflows_.end();
}

bool Sender::is_subflow_isolated(std::uint32_t id) const {
    const SubflowState* subflow = find_subflow(id);
    return subflow != nullptr && subflow->isolated;
}

bool Sender::is_subflow_backup(std::uint32_t id) const {
    const SubflowState* subflow = find_subflow(id);
    return subflow != nullptr && subflow->config.backup;
}

std::size_t Sender::subflow_inflight(std::uint32_t id) const {
    const SubflowState* subflow = find_subflow(id);
    return subflow == nullptr ? 0U : subflow->inflight;
}

Sender::SubflowState* Sender::find_subflow(std::uint32_t id) {
    auto it = subflows_.find(id);
    return it == subflows_.end() ? nullptr : &it->second;
}

const Sender::SubflowState* Sender::find_subflow(std::uint32_t id) const {
    auto it = subflows_.find(id);
    return it == subflows_.end() ? nullptr : &it->second;
}

std::size_t Sender::send(ByteView data) {
    if (fin_requested_) {
        return 0U;
    }

    const std::uint64_t outstanding =
        (next_dsn_ - data_ack_) +
        static_cast<std::uint64_t>(pending_.size());
    if (outstanding >= config_.send_window) {
        return 0U;
    }

    const std::uint64_t capacity = config_.send_window - outstanding;
    std::size_t accepted = data.size_bytes;
    if (static_cast<std::uint64_t>(accepted) > capacity) {
        accepted = static_cast<std::size_t>(capacity);
    }
    if (accepted == 0U) {
        return 0U;
    }

    pending_.insert(pending_.end(), data.data_ptr, data.data_ptr + accepted);
    return accepted;
}

std::size_t Sender::send(const std::vector<std::uint8_t>& data) {
    return send(ByteView(data));
}

std::size_t Sender::available_window() const noexcept {
    const std::uint64_t outstanding =
        (next_dsn_ - data_ack_) +
        static_cast<std::uint64_t>(pending_.size());
    if (outstanding >= config_.send_window) {
        return 0U;
    }
    const std::uint64_t capacity = config_.send_window - outstanding;
    const std::uint64_t size_max =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    return static_cast<std::size_t>(std::min(capacity, size_max));
}

void Sender::finish() {
    fin_requested_ = true;
}

bool Sender::eligible(const SubflowState& state) const {
    return state.active && !state.isolated &&
           state.inflight < state.config.cwnd;
}

Sender::SubflowState* Sender::select_subflow(
    std::optional<std::uint32_t> exclude) {
    std::vector<std::uint32_t> primary;
    std::vector<std::uint32_t> backup;
    for (const auto& entry : subflows_) {
        if (exclude.has_value() && entry.first == *exclude) {
            continue;
        }
        if (!eligible(entry.second)) {
            continue;
        }
        if (entry.second.config.backup) {
            backup.push_back(entry.first);
        } else {
            primary.push_back(entry.first);
        }
    }

    const std::vector<std::uint32_t>& pool =
        primary.empty() ? backup : primary;
    if (pool.empty()) {
        return nullptr;
    }

    const auto last = static_cast<std::uint32_t>(last_scheduled_subflow_);
    auto it = std::upper_bound(pool.begin(), pool.end(), last);
    if (it == pool.end()) {
        it = pool.begin();
    }
    last_scheduled_subflow_ = *it;
    return find_subflow(*it);
}

void Sender::add_mapping(SubflowState& subflow,
                         std::uint64_t dsn,
                         ByteView data,
                         bool data_fin) {
    const std::uint32_t wire_ssn =
        static_cast<std::uint32_t>(subflow.next_ssn_unwrapped);
    const std::uint64_t length64 =
        static_cast<std::uint64_t>(data.size_bytes) +
        (data_fin ? 1U : 0U);
    if (length64 > kMaxDataLevelLength) {
        throw std::invalid_argument("mapping exceeds 16-bit Data-Level Length");
    }

    SentMapping mapping{};
    mapping.subflow_id = subflow.config.id;
    mapping.ssn = wire_ssn;
    mapping.ssn_unwrapped = subflow.next_ssn_unwrapped;
    mapping.dsn = dsn;
    mapping.data_level_length = static_cast<std::uint32_t>(length64);
    mapping.data_fin = data_fin;
    mapping.acked_length = 0;

    const MappingKey key{subflow.config.id, subflow.next_ssn_unwrapped};
    mappings_.emplace(key, mapping);
    subflow.wire_to_unwrapped[wire_ssn] = subflow.next_ssn_unwrapped;
    subflow.next_ssn_unwrapped += length64;
    subflow.inflight += static_cast<std::size_t>(length64);
}

std::vector<SentSegment> Sender::schedule() {
    std::vector<SentSegment> segments;

    while (true) {
        const bool has_pending = !pending_.empty();
        const bool needs_fin = fin_requested_ && !fin_sent_;
        if (!has_pending && !needs_fin) {
            break;
        }

        SubflowState* subflow = select_subflow(std::nullopt);
        if (subflow == nullptr) {
            break;
        }

        const std::size_t room =
            cwnd_room(subflow->config.cwnd, subflow->inflight);
        if (room == 0U) {
            break;
        }

        if (has_pending) {
            const std::size_t configured_segment =
                config_.max_segment_size == 0U
                    ? 1U
                    : config_.max_segment_size;
            const std::size_t max_payload = std::min(
                configured_segment,
                static_cast<std::size_t>(kMaxDataPayload));
            const std::size_t chunk = std::min(
                pending_.size(), std::min(max_payload, room));
            if (chunk == 0U) {
                break;
            }

            const std::uint64_t outstanding =
                (next_dsn_ - data_ack_) +
                static_cast<std::uint64_t>(pending_.size());
            const bool attach_fin =
                needs_fin && chunk == pending_.size() &&
                room > chunk &&
                outstanding + 1U <= config_.send_window;

            SentSegment segment{};
            segment.subflow_id = subflow->config.id;
            segment.ssn = static_cast<std::uint32_t>(
                subflow->next_ssn_unwrapped);
            segment.dsn = next_dsn_;
            segment.data.assign(pending_.begin(),
                               pending_.begin() +
                                   static_cast<std::ptrdiff_t>(chunk));
            segment.data_fin = attach_fin;
            segment.data_level_length =
                static_cast<std::uint32_t>(chunk) + (attach_fin ? 1U : 0U);

            pending_.erase(pending_.begin(),
                           pending_.begin() +
                               static_cast<std::ptrdiff_t>(chunk));
            stream_data_.insert(stream_data_.end(),
                                segment.data.begin(),
                                segment.data.end());
            add_mapping(*subflow,
                        segment.dsn,
                        ByteView(segment.data),
                        attach_fin);

            next_dsn_ += segment.data_level_length;
            if (attach_fin) {
                fin_dsn_ = segment.dsn +
                           static_cast<std::uint64_t>(segment.data.size());
                fin_sent_ = true;
            }
            segments.push_back(std::move(segment));
        } else {
            const std::uint64_t outstanding = next_dsn_ - data_ack_;
            if (outstanding + 1U > config_.send_window) {
                break;
            }

            SentSegment segment{};
            segment.subflow_id = subflow->config.id;
            segment.ssn = static_cast<std::uint32_t>(
                subflow->next_ssn_unwrapped);
            segment.dsn = next_dsn_;
            segment.data_fin = true;
            segment.data_level_length = 1U;

            add_mapping(*subflow, segment.dsn, ByteView{}, true);
            fin_dsn_ = segment.dsn;
            fin_sent_ = true;
            next_dsn_ += 1U;
            segments.push_back(std::move(segment));
        }
    }

    return segments;
}

bool Sender::range_was_sent_on(std::uint32_t subflow_id,
                               std::uint64_t dsn,
                               std::uint64_t end_dsn) const {
    std::uint64_t cursor = dsn;
    while (cursor < end_dsn) {
        bool progressed = false;
        for (const auto& entry : mappings_) {
            const SentMapping& mapping = entry.second;
            if (mapping.subflow_id != subflow_id) {
                continue;
            }
            const std::uint64_t data_length =
                static_cast<std::uint64_t>(mapping.data_level_length) -
                (mapping.data_fin ? 1U : 0U);
            const std::uint64_t mapping_end =
                mapping.dsn + data_length;
            if (mapping.dsn <= cursor && mapping_end > cursor) {
                cursor = std::min(end_dsn, mapping_end);
                progressed = true;
                break;
            }
        }
        if (!progressed) {
            return false;
        }
    }
    return true;
}

std::vector<std::uint8_t> Sender::copy_stream_data(
    std::uint64_t dsn,
    std::size_t length) const {
    if (dsn < stream_base_dsn_) {
        return {};
    }
    const std::uint64_t offset64 = dsn - stream_base_dsn_;
    if (offset64 > static_cast<std::uint64_t>(
                       std::numeric_limits<std::size_t>::max())) {
        return {};
    }
    const auto offset = static_cast<std::size_t>(offset64);
    if (offset > stream_data_.size() ||
        length > stream_data_.size() - offset) {
        return {};
    }
    return std::vector<std::uint8_t>(
        stream_data_.begin() + static_cast<std::ptrdiff_t>(offset),
        stream_data_.begin() +
            static_cast<std::ptrdiff_t>(offset + length));
}

ReinjectResult Sender::reinject(std::uint32_t slow_subflow,
                                std::uint64_t dsn,
                                std::size_t length,
                                std::uint32_t target_subflow) {
    ReinjectResult result{};
    if (find_subflow(slow_subflow) == nullptr ||
        find_subflow(target_subflow) == nullptr) {
        result.status = SendStatus::UnknownSubflow;
        return result;
    }
    if (slow_subflow == target_subflow) {
        result.status = SendStatus::IneligibleSubflow;
        return result;
    }
    if (length == 0U) {
        result.status = SendStatus::InvalidRange;
        return result;
    }

    const std::uint64_t length64 = static_cast<std::uint64_t>(length);
    if (length64 >
        std::numeric_limits<std::uint64_t>::max() - dsn) {
        result.status = SendStatus::InvalidRange;
        return result;
    }
    const std::uint64_t end_dsn = dsn + length64;
    const std::uint64_t data_end =
        fin_sent_ ? fin_dsn_ : next_dsn_;
    if (end_dsn > data_end) {
        result.status = SendStatus::InvalidRange;
        return result;
    }
    if (!range_was_sent_on(slow_subflow, dsn, end_dsn)) {
        result.status = SendStatus::InvalidRange;
        return result;
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> unacked;
    std::uint64_t cursor = std::max(dsn, data_ack_);
    for (const auto& entry : acked_ranges_) {
        if (entry.second <= cursor) {
            continue;
        }
        if (entry.first >= end_dsn) {
            break;
        }
        if (entry.first > cursor) {
            unacked.emplace_back(cursor, std::min(entry.first, end_dsn));
        }
        cursor = std::max(cursor, entry.second);
        if (cursor >= end_dsn) {
            break;
        }
    }
    if (cursor < end_dsn) {
        unacked.emplace_back(cursor, end_dsn);
    }
    if (unacked.empty()) {
        result.status = SendStatus::AlreadyAcked;
        return result;
    }

    std::uint64_t unacked_bytes = 0;
    for (const auto& interval : unacked) {
        unacked_bytes += interval.second - interval.first;
    }

    SubflowState* target = find_subflow(target_subflow);
    if (target == nullptr || !target->active || target->isolated) {
        result.status = SendStatus::IneligibleSubflow;
        return result;
    }
    if (static_cast<std::uint64_t>(
            cwnd_room(target->config.cwnd, target->inflight)) <
        unacked_bytes) {
        result.status = SendStatus::NoCapacity;
        return result;
    }

    const std::size_t configured_segment =
        config_.max_segment_size == 0U ? 1U : config_.max_segment_size;
    for (const auto& interval : unacked) {
        const std::size_t interval_length = static_cast<std::size_t>(
            interval.second - interval.first);
        const std::vector<std::uint8_t> data =
            copy_stream_data(interval.first, interval_length);
        if (data.size() != interval_length) {
            result.status = SendStatus::InvalidRange;
            result.segments.clear();
            return result;
        }

        std::size_t consumed = 0;
        std::uint64_t current_dsn = interval.first;
        while (consumed < data.size()) {
            const std::size_t remaining = data.size() - consumed;
            const std::size_t chunk = std::min(
                remaining,
                std::min(configured_segment,
                         static_cast<std::size_t>(kMaxDataPayload)));

            SentSegment segment{};
            segment.subflow_id = target->config.id;
            segment.ssn = static_cast<std::uint32_t>(
                target->next_ssn_unwrapped);
            segment.dsn = current_dsn;
            segment.data.assign(
                data.begin() + static_cast<std::ptrdiff_t>(consumed),
                data.begin() +
                    static_cast<std::ptrdiff_t>(consumed + chunk));
            segment.data_fin = false;
            segment.data_level_length = static_cast<std::uint32_t>(chunk);

            add_mapping(*target, segment.dsn, ByteView(segment.data), false);
            result.segments.push_back(std::move(segment));
            consumed += chunk;
            current_dsn += static_cast<std::uint64_t>(chunk);
        }
    }

    result.status = SendStatus::Ok;
    return result;
}

ReinjectResult Sender::reinject_auto(std::uint32_t slow_subflow,
                                     std::uint64_t dsn,
                                     std::size_t length) {
    if (find_subflow(slow_subflow) == nullptr) {
        ReinjectResult result{};
        result.status = SendStatus::UnknownSubflow;
        return result;
    }
    SubflowState* target = select_subflow(slow_subflow);
    if (target == nullptr) {
        ReinjectResult result{};
        result.status = SendStatus::IneligibleSubflow;
        return result;
    }
    return reinject(slow_subflow, dsn, length, target->config.id);
}

void Sender::mark_acked(std::uint64_t begin, std::uint64_t end) {
    if (begin >= end) {
        return;
    }

    auto it = acked_ranges_.upper_bound(begin);
    if (it != acked_ranges_.begin()) {
        auto previous = std::prev(it);
        if (previous->second >= begin) {
            begin = previous->first;
            end = std::max(end, previous->second);
            acked_ranges_.erase(previous);
        }
    }
    while (it != acked_ranges_.end() && it->first <= end) {
        end = std::max(end, it->second);
        it = acked_ranges_.erase(it);
    }
    acked_ranges_[begin] = end;
}

void Sender::apply_data_ack_to_mappings(std::uint64_t ack) {
    for (auto& entry : mappings_) {
        SentMapping& mapping = entry.second;
        if (ack <= mapping.dsn) {
            continue;
        }
        const std::uint64_t mapping_end =
            mapping.dsn +
            static_cast<std::uint64_t>(mapping.data_level_length);
        const std::uint64_t covered64 =
            std::min(ack, mapping_end) - mapping.dsn;
        if (covered64 <= mapping.acked_length) {
            continue;
        }

        const std::uint32_t previous = mapping.acked_length;
        mapping.acked_length = static_cast<std::uint32_t>(covered64);
        SubflowState* subflow = find_subflow(mapping.subflow_id);
        if (subflow == nullptr) {
            continue;
        }
        const std::size_t decrement = static_cast<std::size_t>(
            mapping.acked_length - previous);
        if (decrement >= subflow->inflight) {
            subflow->inflight = 0;
        } else {
            subflow->inflight -= decrement;
        }
    }
}

void Sender::advance_data_ack() {
    std::uint64_t candidate = data_ack_;
    while (true) {
        auto it = acked_ranges_.upper_bound(candidate);
        if (it == acked_ranges_.begin()) {
            break;
        }
        --it;
        if (it->second <= candidate) {
            break;
        }
        candidate = it->second;
    }
    candidate = std::min(candidate, highest_sent_dsn());
    if (candidate > data_ack_) {
        data_ack_ = candidate;
        erase_acked_stream_prefix();
    }
}

void Sender::erase_acked_stream_prefix() {
    const std::uint64_t data_end = fin_sent_ ? fin_dsn_ : next_dsn_;
    if (data_ack_ <= stream_base_dsn_ || stream_base_dsn_ >= data_end) {
        return;
    }
    const std::uint64_t erase_upto = std::min(data_ack_, data_end);
    const std::uint64_t count64 = erase_upto - stream_base_dsn_;
    std::size_t count = static_cast<std::size_t>(count64);
    if (count > stream_data_.size()) {
        count = stream_data_.size();
    }
    stream_data_.erase(
        stream_data_.begin(),
        stream_data_.begin() + static_cast<std::ptrdiff_t>(count));
    stream_base_dsn_ += static_cast<std::uint64_t>(count);
}

AckResult Sender::on_tcp_ack(std::uint32_t subflow_id,
                             std::uint32_t ack_ssn) {
    AckResult result{};
    result.data_ack = data_ack_;
    SubflowState* subflow = find_subflow(subflow_id);
    if (subflow == nullptr) {
        result.status = SendStatus::UnknownSubflow;
        return result;
    }

    const std::uint32_t next_wire =
        static_cast<std::uint32_t>(subflow->next_ssn_unwrapped);
    const auto delta = static_cast<std::int32_t>(ack_ssn - next_wire);
    const std::int64_t ack_candidate =
        static_cast<std::int64_t>(subflow->next_ssn_unwrapped) + delta;
    if (ack_candidate < 0) {
        result.status = SendStatus::InvalidRange;
        return result;
    }
    const std::uint64_t ack_unwrapped =
        static_cast<std::uint64_t>(ack_candidate);
    if (ack_unwrapped > subflow->next_ssn_unwrapped) {
        result.status = SendStatus::InvalidRange;
        return result;
    }

    for (auto& entry : mappings_) {
        SentMapping& mapping = entry.second;
        if (mapping.subflow_id != subflow_id) {
            continue;
        }
        const std::uint64_t mapping_end =
            mapping.ssn_unwrapped +
            static_cast<std::uint64_t>(mapping.data_level_length);
        if (ack_unwrapped <= mapping.ssn_unwrapped) {
            continue;
        }
        const std::uint64_t covered64 =
            std::min(ack_unwrapped, mapping_end) -
            mapping.ssn_unwrapped;
        if (covered64 <= mapping.acked_length) {
            continue;
        }

        const std::uint32_t previous = mapping.acked_length;
        mapping.acked_length = static_cast<std::uint32_t>(covered64);
        mark_acked(mapping.dsn + static_cast<std::uint64_t>(previous),
                   mapping.dsn + static_cast<std::uint64_t>(covered64));

        const std::size_t decrement = static_cast<std::size_t>(
            mapping.acked_length - previous);
        if (decrement >= subflow->inflight) {
            subflow->inflight = 0;
        } else {
            subflow->inflight -= decrement;
        }
    }

    const std::uint64_t old_ack = data_ack_;
    advance_data_ack();
    result.data_ack = data_ack_;
    result.newly_acked = data_ack_ - old_ack;
    result.fin_acked = fin_acked();
    return result;
}

AckResult Sender::on_data_ack(std::uint64_t data_ack) {
    AckResult result{};
    result.data_ack = data_ack_;
    if (data_ack > highest_sent_dsn()) {
        result.status = SendStatus::InvalidRange;
        return result;
    }
    if (data_ack <= data_ack_) {
        result.fin_acked = fin_acked();
        return result;
    }

    const std::uint64_t old_ack = data_ack_;
    apply_data_ack_to_mappings(data_ack);
    mark_acked(data_ack_, data_ack);
    advance_data_ack();
    result.data_ack = data_ack_;
    result.newly_acked = data_ack_ - old_ack;
    result.fin_acked = fin_acked();
    return result;
}

bool Sender::fin_acked() const noexcept {
    return fin_sent_ && data_ack_ > fin_dsn_;
}

bool Sender::all_acked() const noexcept {
    if (fin_requested_ && !fin_sent_) {
        return false;
    }
    return data_ack_ >= next_dsn_ && pending_.empty();
}

const SentMapping* Sender::find_mapping(std::uint32_t subflow_id,
                                        std::uint32_t ssn) const {
    const SubflowState* subflow = find_subflow(subflow_id);
    if (subflow == nullptr) {
        return nullptr;
    }
    auto wire = subflow->wire_to_unwrapped.find(ssn);
    if (wire == subflow->wire_to_unwrapped.end()) {
        return nullptr;
    }
    auto mapping = mappings_.find(MappingKey{subflow_id, wire->second});
    return mapping == mappings_.end() ? nullptr : &mapping->second;
}

DssOption dss_option_for_segment(const SentSegment& segment,
                                 bool include_data_ack,
                                 std::uint64_t data_ack,
                                 bool checksum) {
    if (segment.data_level_length > kMaxDataLevelLength) {
        throw std::invalid_argument("segment Data-Level Length exceeds 65535");
    }

    DssMapping mapping{};
    mapping.dsn = segment.dsn;
    mapping.ssn = segment.ssn;
    mapping.data_level_length =
        static_cast<std::uint16_t>(segment.data_level_length);
    mapping.data_fin = segment.data_fin;

    DssOption option = make_dss_mapping(
        mapping, include_data_ack, data_ack, false);
    if (checksum) {
        option.has_checksum = true;
        option.checksum = 0;
        option.checksum =
            compute_dss_checksum(option, ByteView(segment.data));
    }
    return option;
}

}  // namespace mptcp
