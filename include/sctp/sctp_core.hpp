#ifndef SCTP_SCTP_CORE_HPP
#define SCTP_SCTP_CORE_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sctp {

using Tsn = std::uint32_t;
using Ssn = std::uint16_t;

constexpr bool tsn_lt(Tsn a, Tsn b) noexcept {
    const Tsn distance = b - a;
    return distance != 0U && distance < 0x80000000U;
}

constexpr bool tsn_le(Tsn a, Tsn b) noexcept {
    return !tsn_lt(b, a);
}

constexpr bool tsn_gt(Tsn a, Tsn b) noexcept {
    return tsn_lt(b, a);
}

constexpr bool tsn_ge(Tsn a, Tsn b) noexcept {
    return !tsn_lt(a, b);
}

constexpr Tsn tsn_distance(Tsn from, Tsn to) noexcept {
    return to - from;
}

constexpr bool ssn_lt(Ssn a, Ssn b) noexcept {
    const Ssn distance = static_cast<Ssn>(b - a);
    return distance != 0U && static_cast<std::uint32_t>(distance) < 0x8000U;
}

constexpr bool ssn_le(Ssn a, Ssn b) noexcept {
    return !ssn_lt(b, a);
}

constexpr bool ssn_gt(Ssn a, Ssn b) noexcept {
    return ssn_lt(b, a);
}

constexpr bool ssn_ge(Ssn a, Ssn b) noexcept {
    return !ssn_lt(a, b);
}

constexpr Ssn ssn_distance(Ssn from, Ssn to) noexcept {
    return static_cast<Ssn>(to - from);
}

struct GapAckBlock {
    std::uint16_t start_offset{};
    std::uint16_t end_offset{};

    friend bool operator==(const GapAckBlock& lhs, const GapAckBlock& rhs) noexcept {
        return lhs.start_offset == rhs.start_offset && lhs.end_offset == rhs.end_offset;
    }

    friend bool operator!=(const GapAckBlock& lhs, const GapAckBlock& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct SackChunk {
    Tsn cumulative_tsn_ack{};
    std::uint32_t a_rwnd{};
    std::vector<GapAckBlock> gap_ack_blocks;
    std::vector<Tsn> duplicate_tsns;

    Tsn cum_tsn_ack() const noexcept {
        return cumulative_tsn_ack;
    }

    std::uint32_t advertised_receiver_window() const noexcept {
        return a_rwnd;
    }
};

struct SkippedStream {
    std::uint16_t stream_id{};
    Ssn ssn{};

    friend bool operator==(const SkippedStream& lhs, const SkippedStream& rhs) noexcept {
        return lhs.stream_id == rhs.stream_id && lhs.ssn == rhs.ssn;
    }

    friend bool operator!=(const SkippedStream& lhs, const SkippedStream& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct ForwardTsnChunk {
    Tsn new_cumulative_tsn{};
    std::vector<SkippedStream> skipped_streams;
};

using ForwardTsn = ForwardTsnChunk;

struct DataChunk {
    Tsn tsn{};
    std::uint16_t stream_id{};
    Ssn ssn{};
    std::uint32_t ppid{};
    bool unordered{};
    bool begin{};
    bool end{};
    std::vector<std::uint8_t> payload;

    bool complete_message() const noexcept {
        return begin && end;
    }
};

struct Message {
    std::uint16_t stream_id{};
    Ssn ssn{};
    std::uint32_t ppid{};
    bool unordered{};
    std::vector<std::uint8_t> payload;
};

using DeliveredMessage = Message;

struct ReceiverConfig {
    Tsn initial_tsn{};
    std::size_t receive_window_bytes{1024U * 1024U};
    std::uint32_t max_out_of_order_tsns{4096U};
    std::uint32_t max_message_fragments{65535U};
};

struct ReceiveResult {
    bool accepted{};
    bool duplicate{};
    bool rejected{};
    std::vector<Message> delivered;
};

class Receiver {
public:
    explicit Receiver(ReceiverConfig config = ReceiverConfig{})
        : config_(config), next_expected_tsn_(config.initial_tsn) {}

    explicit Receiver(Tsn initial_tsn,
                      std::size_t receive_window_bytes = 1024U * 1024U)
        : Receiver(make_config(initial_tsn, receive_window_bytes)) {}

    Tsn next_tsn() const noexcept {
        return next_expected_tsn_;
    }

    Tsn cumulative_tsn_ack() const noexcept {
        return static_cast<Tsn>(next_expected_tsn_ - 1U);
    }

    std::uint32_t a_rwnd() const noexcept {
        if (buffered_bytes_ >= config_.receive_window_bytes) {
            return 0U;
        }
        const std::size_t free_bytes =
            config_.receive_window_bytes - buffered_bytes_;
        const std::size_t limit =
            static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
        if (free_bytes > limit) {
            return std::numeric_limits<std::uint32_t>::max();
        }
        return static_cast<std::uint32_t>(free_bytes);
    }

    std::size_t buffered_bytes() const noexcept {
        return buffered_bytes_;
    }

    std::size_t out_of_order_chunks() const noexcept {
        return received_.size();
    }

    Ssn next_ssn(std::uint16_t stream_id) const noexcept {
        const auto it = next_ssn_.find(stream_id);
        return it == next_ssn_.end() ? static_cast<Ssn>(0U) : it->second;
    }

    void set_next_ssn(std::uint16_t stream_id, Ssn ssn) {
        next_ssn_[stream_id] = ssn;
    }

    ReceiveResult receive(const DataChunk& chunk) {
        return receive_data(chunk);
    }

    ReceiveResult receive_data(const DataChunk& chunk) {
        ReceiveResult result;

        if (tsn_lt(chunk.tsn, next_expected_tsn_) ||
            received_.find(chunk.tsn) != received_.end()) {
            duplicates_.push_back(chunk.tsn);
            result.duplicate = true;
            return result;
        }

        const Tsn distance = tsn_distance(next_expected_tsn_, chunk.tsn);
        if (distance > config_.max_out_of_order_tsns) {
            result.rejected = true;
            return result;
        }

        if (chunk.payload.size() > config_.receive_window_bytes - buffered_bytes_) {
            result.rejected = true;
            return result;
        }

        received_.emplace(
            chunk.tsn,
            TsnRecord{chunk.stream_id, chunk.ssn, chunk.unordered});
        buffered_bytes_ += chunk.payload.size();
        result.accepted = true;

        process_fragment(chunk, result.delivered);
        advance_cumulative_tsn();
        return result;
    }

    ReceiveResult receive_forward_tsn(const ForwardTsnChunk& chunk) {
        ReceiveResult result;

        if (tsn_ge(chunk.new_cumulative_tsn, cumulative_tsn_ack())) {
            discard_tsns_through(chunk.new_cumulative_tsn);
            result.accepted = true;
        }

        for (const SkippedStream& skipped : chunk.skipped_streams) {
            advance_skipped_stream(skipped.stream_id, skipped.ssn,
                                   result.delivered);
            result.accepted = true;
        }

        return result;
    }

    ReceiveResult receive_forward_tsn(Tsn new_cumulative_tsn,
                                      std::vector<SkippedStream> skipped_streams) {
        ForwardTsnChunk chunk;
        chunk.new_cumulative_tsn = new_cumulative_tsn;
        chunk.skipped_streams = std::move(skipped_streams);
        return receive_forward_tsn(chunk);
    }

    SackChunk make_sack() const {
        SackChunk sack;
        sack.cumulative_tsn_ack = cumulative_tsn_ack();
        sack.a_rwnd = a_rwnd();
        sack.duplicate_tsns = duplicates_;

        std::vector<Tsn> offsets;
        offsets.reserve(received_.size());
        for (const auto& entry : received_) {
            const Tsn offset =
                tsn_distance(sack.cumulative_tsn_ack, entry.first);
            if (offset != 0U && offset <= 0xFFFFU) {
                offsets.push_back(offset);
            }
        }
        std::sort(offsets.begin(), offsets.end());

        std::size_t index = 0U;
        while (index < offsets.size()) {
            const Tsn first = offsets[index];
            Tsn last = first;
            ++index;
            while (index < offsets.size() && offsets[index] == last + 1U) {
                last = offsets[index];
                ++index;
            }
            sack.gap_ack_blocks.push_back(
                GapAckBlock{static_cast<std::uint16_t>(first),
                            static_cast<std::uint16_t>(last)});
        }
        return sack;
    }

    SackChunk generate_sack() {
        SackChunk sack = make_sack();
        duplicates_.clear();
        return sack;
    }

    const std::vector<Tsn>& pending_duplicate_tsns() const noexcept {
        return duplicates_;
    }

    void clear_duplicate_tsns() noexcept {
        duplicates_.clear();
    }

private:
    struct TsnRecord {
        std::uint16_t stream_id{};
        Ssn ssn{};
        bool unordered{};
    };

    struct FragmentRecord {
        Tsn tsn{};
        bool begin{};
        bool end{};
        std::vector<std::uint8_t> payload;
    };

    struct AssemblyRecord {
        std::uint16_t stream_id{};
        Ssn ssn{};
        bool unordered{};
        bool have_begin{};
        Tsn begin_tsn{};
        bool have_end{};
        Tsn end_tsn{};
        std::size_t bytes{};
        std::unordered_map<Tsn, FragmentRecord> fragments;
    };

    static ReceiverConfig make_config(Tsn initial_tsn,
                                      std::size_t receive_window_bytes) {
        ReceiverConfig config;
        config.initial_tsn = initial_tsn;
        config.receive_window_bytes = receive_window_bytes;
        return config;
    }

    static std::uint64_t assembly_key(std::uint16_t stream_id, Ssn ssn,
                                      bool unordered) noexcept {
        return (static_cast<std::uint64_t>(stream_id) << 32U) |
               (static_cast<std::uint64_t>(ssn) << 1U) |
               (unordered ? 1U : 0U);
    }

    static bool ssn_in_range(Ssn value, Ssn first, Ssn last) noexcept {
        return !ssn_lt(value, first) && !ssn_gt(value, last);
    }

    Ssn next_ssn_for_update(std::uint16_t stream_id) {
        const auto it = next_ssn_.find(stream_id);
        if (it == next_ssn_.end()) {
            next_ssn_.emplace(stream_id, static_cast<Ssn>(0U));
            return static_cast<Ssn>(0U);
        }
        return it->second;
    }

    void advance_cumulative_tsn() {
        for (;;) {
            const auto it = received_.find(next_expected_tsn_);
            if (it == received_.end()) {
                return;
            }
            received_.erase(it);
            next_expected_tsn_ += 1U;
        }
    }

    void discard_tsns_through(Tsn new_cumulative_tsn) {
        for (auto it = received_.begin(); it != received_.end();) {
            if (tsn_le(it->first, new_cumulative_tsn)) {
                it = received_.erase(it);
            } else {
                ++it;
            }
        }

        for (auto it = assemblies_.begin(); it != assemblies_.end();) {
            AssemblyRecord& assembly = it->second;
            for (auto fragment_it = assembly.fragments.begin();
                 fragment_it != assembly.fragments.end();) {
                if (tsn_le(fragment_it->first, new_cumulative_tsn)) {
                    assembly.bytes -= fragment_it->second.payload.size();
                    buffered_bytes_ -= fragment_it->second.payload.size();
                    fragment_it = assembly.fragments.erase(fragment_it);
                } else {
                    ++fragment_it;
                }
            }

            if (assembly.fragments.empty()) {
                it = assemblies_.erase(it);
            } else {
                reconstruct_assembly_edges(assembly);
                ++it;
            }
        }

        next_expected_tsn_ = static_cast<Tsn>(new_cumulative_tsn + 1U);
        advance_cumulative_tsn();
    }

    static void reconstruct_assembly_edges(AssemblyRecord& assembly) {
        assembly.have_begin = false;
        assembly.have_end = false;
        assembly.bytes = 0U;
        for (const auto& entry : assembly.fragments) {
            const FragmentRecord& fragment = entry.second;
            assembly.bytes += fragment.payload.size();
            if (fragment.begin) {
                assembly.have_begin = true;
                assembly.begin_tsn = fragment.tsn;
            }
            if (fragment.end) {
                assembly.have_end = true;
                assembly.end_tsn = fragment.tsn;
            }
        }
    }

    void reset_assembly(AssemblyRecord& assembly) {
        buffered_bytes_ -= assembly.bytes;
        assembly.fragments.clear();
        assembly.bytes = 0U;
        assembly.have_begin = false;
        assembly.have_end = false;
    }

    void process_fragment(const DataChunk& chunk,
                          std::vector<Message>& delivered) {
        const std::uint64_t key =
            assembly_key(chunk.stream_id, chunk.ssn, chunk.unordered);
        auto existing = assemblies_.find(key);
        if (existing == assemblies_.end()) {
            AssemblyRecord assembly;
            assembly.stream_id = chunk.stream_id;
            assembly.ssn = chunk.ssn;
            assembly.unordered = chunk.unordered;
            existing = assemblies_.emplace(key, std::move(assembly)).first;
        }

        AssemblyRecord& assembly = existing->second;
        if ((chunk.begin && assembly.have_begin &&
             assembly.begin_tsn != chunk.tsn) ||
            (chunk.end && assembly.have_end &&
             assembly.end_tsn != chunk.tsn)) {
            reset_assembly(assembly);
        }

        if (assembly.fragments.find(chunk.tsn) != assembly.fragments.end()) {
            return;
        }

        FragmentRecord fragment;
        fragment.tsn = chunk.tsn;
        fragment.begin = chunk.begin;
        fragment.end = chunk.end;
        fragment.payload = chunk.payload;
        assembly.bytes += fragment.payload.size();
        assembly.fragments.emplace(chunk.tsn, std::move(fragment));

        if (chunk.begin) {
            assembly.have_begin = true;
            assembly.begin_tsn = chunk.tsn;
        }
        if (chunk.end) {
            assembly.have_end = true;
            assembly.end_tsn = chunk.tsn;
        }

        if (!assembly.have_begin || !assembly.have_end) {
            return;
        }

        const Tsn span =
            tsn_distance(assembly.begin_tsn, assembly.end_tsn);
        if (span >= config_.max_message_fragments ||
            assembly.fragments.size() !=
                static_cast<std::size_t>(span) + 1U) {
            return;
        }

        std::vector<const FragmentRecord*> ordered(
            static_cast<std::size_t>(span) + 1U, nullptr);
        for (const auto& entry : assembly.fragments) {
            const Tsn offset =
                tsn_distance(assembly.begin_tsn, entry.first);
            if (offset > span) {
                return;
            }
            ordered[static_cast<std::size_t>(offset)] = &entry.second;
        }

        std::size_t total = 0U;
        for (const FragmentRecord* fragment : ordered) {
            if (fragment == nullptr) {
                return;
            }
            total += fragment->payload.size();
        }

        Message message;
        message.stream_id = assembly.stream_id;
        message.ssn = assembly.ssn;
        message.unordered = assembly.unordered;
        message.ppid = chunk.ppid;
        message.payload.reserve(total);
        for (const FragmentRecord* fragment : ordered) {
            message.payload.insert(message.payload.end(),
                                   fragment->payload.begin(),
                                   fragment->payload.end());
        }

        assembly.bytes = 0U;
        buffered_bytes_ -= total;
        assemblies_.erase(existing);
        deliver_message(std::move(message), delivered);
    }

    void deliver_message(Message message, std::vector<Message>& delivered) {
        if (message.unordered) {
            delivered.push_back(std::move(message));
            return;
        }

        Ssn expected = next_ssn_for_update(message.stream_id);
        if (message.ssn == expected) {
            delivered.push_back(std::move(message));
            next_ssn_[message.stream_id] = static_cast<Ssn>(expected + 1U);
            drain_ordered(message.stream_id, delivered);
            return;
        }

        if (ssn_gt(message.ssn, expected) &&
            ssn_distance(expected, message.ssn) < 0x8000U) {
            auto& queue = ordered_complete_[message.stream_id];
            if (queue.find(message.ssn) != queue.end()) {
                return;
            }
            buffered_bytes_ += message.payload.size();
            queue.emplace(message.ssn, std::move(message));
        }
    }

    void drain_ordered(std::uint16_t stream_id,
                       std::vector<Message>& delivered) {
        const auto queue_it = ordered_complete_.find(stream_id);
        if (queue_it == ordered_complete_.end()) {
            return;
        }

        auto& queue = queue_it->second;
        for (;;) {
            Ssn expected = next_ssn_for_update(stream_id);
            auto message_it = queue.find(expected);
            if (message_it == queue.end()) {
                return;
            }

            Message message = std::move(message_it->second);
            queue.erase(message_it);
            buffered_bytes_ -= message.payload.size();
            delivered.push_back(std::move(message));
            next_ssn_[stream_id] = static_cast<Ssn>(expected + 1U);
        }
    }

    void advance_skipped_stream(std::uint16_t stream_id, Ssn skipped_ssn,
                                std::vector<Message>& delivered) {
        const Ssn expected = next_ssn_for_update(stream_id);
        if (ssn_distance(expected, skipped_ssn) >= 0x8000U) {
            return;
        }

        const Ssn new_expected = static_cast<Ssn>(skipped_ssn + 1U);

        auto queue_it = ordered_complete_.find(stream_id);
        if (queue_it != ordered_complete_.end()) {
            auto& queue = queue_it->second;
            for (auto it = queue.begin(); it != queue.end();) {
                if (ssn_in_range(it->first, expected, skipped_ssn)) {
                    buffered_bytes_ -= it->second.payload.size();
                    it = queue.erase(it);
                } else {
                    ++it;
                }
            }
        }

        for (auto it = assemblies_.begin(); it != assemblies_.end();) {
            AssemblyRecord& assembly = it->second;
            if (!assembly.unordered &&
                assembly.stream_id == stream_id &&
                ssn_in_range(assembly.ssn, expected, skipped_ssn)) {
                buffered_bytes_ -= assembly.bytes;
                it = assemblies_.erase(it);
            } else {
                ++it;
            }
        }

        next_ssn_[stream_id] = new_expected;
        drain_ordered(stream_id, delivered);
    }

    ReceiverConfig config_;
    Tsn next_expected_tsn_{};
    std::size_t buffered_bytes_{};
    std::unordered_map<Tsn, TsnRecord> received_;
    std::unordered_map<std::uint64_t, AssemblyRecord> assemblies_;
    std::unordered_map<std::uint16_t,
                       std::unordered_map<Ssn, Message>>
        ordered_complete_;
    std::unordered_map<std::uint16_t, Ssn> next_ssn_;
    std::vector<Tsn> duplicates_;
};

struct SendOptions {
    std::uint16_t stream_id{};
    bool unordered{};
    std::uint32_t ppid{};
    std::uint64_t lifetime_ms{};
};

struct SendResult {
    std::uint64_t message_id{};
    std::vector<DataChunk> chunks;
};

struct SackProcessResult {
    std::size_t newly_acked_chunks{};
    std::size_t newly_acked_bytes{};
    bool cumulative_advanced{};
    bool ignored{};
    std::vector<DataChunk> retransmissions;
    std::vector<ForwardTsnChunk> forward_tsns;
};

struct ExpireResult {
    std::vector<std::uint64_t> abandoned_message_ids;
    std::vector<ForwardTsnChunk> forward_tsns;
};

struct SenderConfig {
    Tsn initial_tsn{};
    std::size_t max_payload_per_chunk{1200U};
    std::uint32_t fast_retransmit_threshold{3U};
};

class Sender {
public:
    explicit Sender(SenderConfig config = SenderConfig{})
        : config_(config) {
        if (config_.max_payload_per_chunk == 0U) {
            config_.max_payload_per_chunk = 1U;
        }
        if (config_.fast_retransmit_threshold == 0U) {
            config_.fast_retransmit_threshold = 1U;
        }
    }

    explicit Sender(Tsn initial_tsn,
                    std::size_t max_payload_per_chunk = 1200U)
        : Sender(make_config(initial_tsn, max_payload_per_chunk)) {}

    SendResult send_message(std::vector<std::uint8_t> payload,
                            SendOptions options = SendOptions{},
                            std::uint64_t now_ms = 0U) {
        SendResult result;
        result.message_id = next_message_id_++;

        OutMessage message;
        message.id = result.message_id;
        message.stream_id = options.stream_id;
        message.unordered = options.unordered;
        message.ppid = options.ppid;
        message.lifetime_ms = options.lifetime_ms;
        message.first_sent_ms = now_ms;
        message.payload_bytes = payload.size();
        message.first_seq = next_seq_;

        if (message.unordered) {
            message.ssn = next_unordered_ssn_[options.stream_id]++;
        } else {
            message.ssn = next_ordered_ssn_[options.stream_id]++;
        }

        const std::size_t chunk_count =
            payload.empty()
                ? 1U
                : (payload.size() + config_.max_payload_per_chunk - 1U) /
                      config_.max_payload_per_chunk;
        message.outstanding_chunks = chunk_count;

        result.chunks.reserve(chunk_count);
        for (std::size_t index = 0U; index < chunk_count; ++index) {
            const std::size_t offset = index * config_.max_payload_per_chunk;
            const std::size_t remaining = payload.size() - offset;
            const std::size_t length =
                remaining < config_.max_payload_per_chunk
                    ? remaining
                    : config_.max_payload_per_chunk;

            DataChunk chunk;
            chunk.tsn = static_cast<Tsn>(
                config_.initial_tsn +
                static_cast<Tsn>(next_seq_));
            chunk.stream_id = options.stream_id;
            chunk.ssn = message.ssn;
            chunk.ppid = options.ppid;
            chunk.unordered = options.unordered;
            chunk.begin = index == 0U;
            chunk.end = index + 1U == chunk_count;
            chunk.payload.assign(payload.begin() +
                                     static_cast<std::ptrdiff_t>(offset),
                                 payload.begin() +
                                     static_cast<std::ptrdiff_t>(offset +
                                                                 length));

            OutChunk record;
            record.message_id = message.id;
            record.seq = next_seq_;
            record.tsn = chunk.tsn;
            record.stream_id = chunk.stream_id;
            record.ssn = chunk.ssn;
            record.ppid = chunk.ppid;
            record.unordered = chunk.unordered;
            record.begin = chunk.begin;
            record.end = chunk.end;
            record.payload = chunk.payload;
            chunks_.emplace(next_seq_, std::move(record));

            in_flight_bytes_ += chunk.payload.size();
            message.outstanding_bytes += chunk.payload.size();
            result.chunks.push_back(std::move(chunk));
            ++next_seq_;
        }

        message.last_seq = next_seq_ == 0U ? 0U : next_seq_ - 1U;
        messages_.emplace(message.id, std::move(message));
        return result;
    }

    SendResult send(std::uint16_t stream_id,
                    std::vector<std::uint8_t> payload,
                    bool unordered = false,
                    std::uint64_t lifetime_ms = 0U,
                    std::uint32_t ppid = 0U,
                    std::uint64_t now_ms = 0U) {
        SendOptions options;
        options.stream_id = stream_id;
        options.unordered = unordered;
        options.ppid = ppid;
        options.lifetime_ms = lifetime_ms;
        return send_message(std::move(payload), options, now_ms);
    }

    SackProcessResult on_sack(const SackChunk& sack) {
        SackProcessResult result;
        if (next_seq_ == 0U) {
            result.ignored = true;
            return result;
        }

        peer_a_rwnd_ = sack.a_rwnd;

        if (tsn_gt(sack.cumulative_tsn_ack, last_sent_tsn())) {
            result.ignored = true;
            return result;
        }

        const Tsn cumulative_offset =
            tsn_distance(config_.initial_tsn, sack.cumulative_tsn_ack);
        const std::uint64_t old_cumulative = cumulative_seq_;
        const bool cumulative_valid =
            static_cast<std::uint64_t>(cumulative_offset) < next_seq_;
        bool have_highest_acked = false;
        std::uint64_t highest_acked_seq = 0U;

        if (cumulative_valid) {
            highest_acked_seq =
                static_cast<std::uint64_t>(cumulative_offset);
            have_highest_acked = true;
            for (auto it = chunks_.begin();
                 it != chunks_.end() &&
                 it->first <=
                     static_cast<std::uint64_t>(cumulative_offset);
                 ++it) {
                mark_acked(it->second, result);
            }
        }

        for (const GapAckBlock& gap : sack.gap_ack_blocks) {
            if (gap.start_offset == 0U ||
                gap.end_offset < gap.start_offset) {
                continue;
            }

            const Tsn first_tsn = static_cast<Tsn>(
                sack.cumulative_tsn_ack + gap.start_offset);
            const Tsn last_tsn = static_cast<Tsn>(
                sack.cumulative_tsn_ack + gap.end_offset);
            const std::uint64_t first_seq =
                static_cast<std::uint64_t>(
                    tsn_distance(config_.initial_tsn, first_tsn));
            std::uint64_t last_seq =
                static_cast<std::uint64_t>(
                    tsn_distance(config_.initial_tsn, last_tsn));
            if (first_seq >= next_seq_) {
                continue;
            }
            if (last_seq >= next_seq_) {
                last_seq = next_seq_ - 1U;
            }
            if (last_seq < first_seq) {
                continue;
            }

            auto it = chunks_.lower_bound(first_seq);
            while (it != chunks_.end() && it->first <= last_seq) {
                mark_acked(it->second, result);
                ++it;
            }
            if (!have_highest_acked || last_seq > highest_acked_seq) {
                highest_acked_seq = last_seq;
                have_highest_acked = true;
            }
        }

        advance_cumulative_seq();
        result.cumulative_advanced = cumulative_seq_ > old_cumulative;

        if (have_highest_acked) {
            for (auto& entry : chunks_) {
                if (entry.first >= highest_acked_seq) {
                    break;
                }
                OutChunk& chunk = entry.second;
                if (chunk.acked || chunk.abandoned) {
                    continue;
                }

                ++chunk.missing_reports;
                if (chunk.missing_reports >=
                    config_.fast_retransmit_threshold) {
                    chunk.missing_reports = 0U;
                    ++chunk.retransmissions;
                    result.retransmissions.push_back(
                        make_data_chunk(chunk));
                }
            }
        }

        result.forward_tsns = build_forward_tsns();
        return result;
    }

    SackProcessResult handle_sack(const SackChunk& sack) {
        return on_sack(sack);
    }

    ExpireResult expire(std::uint64_t now_ms) {
        ExpireResult result;

        for (auto& entry : messages_) {
            OutMessage& message = entry.second;
            if (message.lifetime_ms == 0U ||
                message.outstanding_chunks == 0U) {
                continue;
            }
            if (now_ms < message.first_sent_ms ||
                now_ms - message.first_sent_ms < message.lifetime_ms) {
                continue;
            }
            if (abandon_message(message)) {
                result.abandoned_message_ids.push_back(message.id);
            }
        }

        advance_cumulative_seq();
        result.forward_tsns = build_forward_tsns();
        return result;
    }

    std::vector<ForwardTsnChunk> take_forward_tsns() {
        return build_forward_tsns();
    }

    Tsn next_tsn() const noexcept {
        return last_sent_tsn() + 1U;
    }

    Tsn last_sent_tsn() const noexcept {
        if (next_seq_ == 0U) {
            return static_cast<Tsn>(config_.initial_tsn - 1U);
        }
        return static_cast<Tsn>(
            config_.initial_tsn +
            static_cast<Tsn>(next_seq_ - 1U));
    }

    Tsn cumulative_tsn_ack() const noexcept {
        return tsn_for_cumulative_seq(cumulative_seq_);
    }

    std::size_t in_flight_bytes() const noexcept {
        return in_flight_bytes_;
    }

    std::size_t message_count() const noexcept {
        return messages_.size();
    }

    std::uint32_t peer_a_rwnd() const noexcept {
        return peer_a_rwnd_;
    }

private:
    struct OutChunk {
        std::uint64_t message_id{};
        std::uint64_t seq{};
        Tsn tsn{};
        std::uint16_t stream_id{};
        Ssn ssn{};
        std::uint32_t ppid{};
        bool unordered{};
        bool begin{};
        bool end{};
        std::vector<std::uint8_t> payload;
        bool acked{};
        bool abandoned{};
        std::uint32_t missing_reports{};
        std::uint32_t retransmissions{};
    };

    struct OutMessage {
        std::uint64_t id{};
        std::uint16_t stream_id{};
        Ssn ssn{};
        bool unordered{};
        std::uint32_t ppid{};
        std::uint64_t lifetime_ms{};
        std::uint64_t first_sent_ms{};
        std::size_t payload_bytes{};
        std::size_t outstanding_chunks{};
        std::size_t outstanding_bytes{};
        std::uint64_t first_seq{};
        std::uint64_t last_seq{};
        bool any_abandoned{};
        bool forward_reported{};
    };

    static SenderConfig make_config(Tsn initial_tsn,
                                    std::size_t max_payload_per_chunk) {
        SenderConfig config;
        config.initial_tsn = initial_tsn;
        config.max_payload_per_chunk = max_payload_per_chunk;
        return config;
    }

    Tsn tsn_for_cumulative_seq(std::uint64_t sequence) const noexcept {
        if (sequence == 0U) {
            return static_cast<Tsn>(config_.initial_tsn - 1U);
        }
        return static_cast<Tsn>(
            config_.initial_tsn +
            static_cast<Tsn>(sequence - 1U));
    }

    static DataChunk make_data_chunk(const OutChunk& chunk) {
        DataChunk data;
        data.tsn = chunk.tsn;
        data.stream_id = chunk.stream_id;
        data.ssn = chunk.ssn;
        data.ppid = chunk.ppid;
        data.unordered = chunk.unordered;
        data.begin = chunk.begin;
        data.end = chunk.end;
        data.payload = chunk.payload;
        return data;
    }

    void mark_acked(OutChunk& chunk, SackProcessResult& result) {
        if (chunk.acked) {
            return;
        }
        chunk.acked = true;

        const auto message_it = messages_.find(chunk.message_id);
        if (message_it == messages_.end()) {
            return;
        }
        OutMessage& message = message_it->second;

        if (!chunk.abandoned) {
            const std::size_t bytes = chunk.payload.size();
            in_flight_bytes_ -= bytes;
            if (message.outstanding_chunks > 0U) {
                --message.outstanding_chunks;
            }
            if (message.outstanding_bytes >= bytes) {
                message.outstanding_bytes -= bytes;
            } else {
                message.outstanding_bytes = 0U;
            }
            result.newly_acked_chunks += 1U;
            result.newly_acked_bytes += bytes;
        }
        chunk.payload.clear();
        chunk.payload.shrink_to_fit();
    }

    void advance_cumulative_seq() {
        for (;;) {
            const auto it = chunks_.find(cumulative_seq_);
            if (it == chunks_.end()) {
                return;
            }
            if (!it->second.acked && !it->second.abandoned) {
                return;
            }
            ++cumulative_seq_;
        }
    }

    bool abandon_message(OutMessage& message) {
        bool changed = false;
        const std::uint64_t last = message.last_seq;
        for (std::uint64_t seq = message.first_seq;; ++seq) {
            const auto it = chunks_.find(seq);
            if (it != chunks_.end() &&
                it->second.message_id == message.id &&
                !it->second.acked && !it->second.abandoned) {
                OutChunk& chunk = it->second;
                const std::size_t bytes = chunk.payload.size();
                chunk.abandoned = true;
                chunk.missing_reports = 0U;
                in_flight_bytes_ -= bytes;
                if (message.outstanding_chunks > 0U) {
                    --message.outstanding_chunks;
                }
                if (message.outstanding_bytes >= bytes) {
                    message.outstanding_bytes -= bytes;
                } else {
                    message.outstanding_bytes = 0U;
                }
                chunk.payload.clear();
                chunk.payload.shrink_to_fit();
                message.any_abandoned = true;
                changed = true;
            }
            if (seq == last) {
                break;
            }
        }
        return changed;
    }

    std::vector<ForwardTsnChunk> build_forward_tsns() {
        std::vector<ForwardTsnChunk> result;

        std::unordered_map<std::uint16_t, Ssn> latest_ssn;
        for (const auto& entry : messages_) {
            const OutMessage& message = entry.second;
            if (message.unordered || !message.any_abandoned ||
                message.forward_reported) {
                continue;
            }
            const auto it = latest_ssn.find(message.stream_id);
            if (it == latest_ssn.end() ||
                ssn_gt(message.ssn, it->second)) {
                latest_ssn[message.stream_id] = message.ssn;
            }
        }

        bool newly_covered_abandoned = false;
        const std::uint64_t scan_end = cumulative_seq_;
        for (std::uint64_t seq = last_forwarded_seq_;
             seq < scan_end; ++seq) {
            const auto it = chunks_.find(seq);
            if (it != chunks_.end() && it->second.abandoned) {
                newly_covered_abandoned = true;
                break;
            }
        }

        if (!newly_covered_abandoned && latest_ssn.empty()) {
            return result;
        }

        ForwardTsnChunk chunk;
        chunk.new_cumulative_tsn = tsn_for_cumulative_seq(cumulative_seq_);

        std::vector<std::pair<std::uint16_t, Ssn>> sorted_streams(
            latest_ssn.begin(), latest_ssn.end());
        std::sort(sorted_streams.begin(), sorted_streams.end(),
                  [](const auto& lhs, const auto& rhs) {
                      return lhs.first < rhs.first;
                  });
        for (const auto& entry : sorted_streams) {
            chunk.skipped_streams.push_back(
                SkippedStream{entry.first, entry.second});
        }

        for (auto& entry : messages_) {
            OutMessage& message = entry.second;
            if (message.unordered || !message.any_abandoned ||
                message.forward_reported) {
                continue;
            }
            const auto latest = latest_ssn.find(message.stream_id);
            if (latest != latest_ssn.end() &&
                !ssn_gt(message.ssn, latest->second)) {
                message.forward_reported = true;
            }
        }

        if (cumulative_seq_ > last_forwarded_seq_) {
            last_forwarded_seq_ = cumulative_seq_;
        }
        result.push_back(std::move(chunk));
        return result;
    }

    SenderConfig config_;
    std::uint64_t next_seq_{};
    std::uint64_t cumulative_seq_{};
    std::uint64_t last_forwarded_seq_{};
    std::uint64_t next_message_id_{1U};
    std::size_t in_flight_bytes_{};
    std::uint32_t peer_a_rwnd_{};
    std::map<std::uint64_t, OutChunk> chunks_;
    std::unordered_map<std::uint64_t, OutMessage> messages_;
    std::unordered_map<std::uint16_t, Ssn> next_ordered_ssn_;
    std::unordered_map<std::uint16_t, Ssn> next_unordered_ssn_;
};

namespace detail {

inline void put_u16(std::vector<std::uint8_t>& out,
                    std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline void put_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline std::uint16_t get_u16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t get_u32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

constexpr std::uint8_t chunk_type_data = 0U;
constexpr std::uint8_t chunk_type_sack = 3U;
constexpr std::uint8_t chunk_type_forward_tsn = 192U;

constexpr std::uint8_t data_flag_unordered = 0x04U;
constexpr std::uint8_t data_flag_begin = 0x02U;
constexpr std::uint8_t data_flag_end = 0x01U;

}  // namespace detail

inline std::vector<std::uint8_t> encode_sack(const SackChunk& sack) {
    const std::size_t length =
        16U + 4U * (sack.gap_ack_blocks.size() +
                    sack.duplicate_tsns.size());
    if (length > 0xFFFFU ||
        sack.gap_ack_blocks.size() > 0xFFFFU ||
        sack.duplicate_tsns.size() > 0xFFFFU) {
        return {};
    }

    std::vector<std::uint8_t> out;
    out.reserve(length);
    out.push_back(detail::chunk_type_sack);
    out.push_back(0U);
    detail::put_u16(out, static_cast<std::uint16_t>(length));
    detail::put_u32(out, sack.cumulative_tsn_ack);
    detail::put_u32(out, sack.a_rwnd);
    detail::put_u16(
        out, static_cast<std::uint16_t>(sack.gap_ack_blocks.size()));
    detail::put_u16(
        out, static_cast<std::uint16_t>(sack.duplicate_tsns.size()));
    for (const GapAckBlock& gap : sack.gap_ack_blocks) {
        detail::put_u16(out, gap.start_offset);
        detail::put_u16(out, gap.end_offset);
    }
    for (Tsn tsn : sack.duplicate_tsns) {
        detail::put_u32(out, tsn);
    }
    return out;
}

inline bool decode_sack(const std::uint8_t* data, std::size_t size,
                        SackChunk& out) {
    if (data == nullptr || size < 16U ||
        data[0] != detail::chunk_type_sack) {
        return false;
    }
    const std::size_t length = detail::get_u16(data + 2U);
    if (length < 16U || length > size) {
        return false;
    }
    const std::uint16_t gap_count = detail::get_u16(data + 12U);
    const std::uint16_t duplicate_count = detail::get_u16(data + 14U);
    const std::size_t expected =
        16U + 4U * (static_cast<std::size_t>(gap_count) +
                    static_cast<std::size_t>(duplicate_count));
    if (expected != length) {
        return false;
    }

    SackChunk decoded;
    decoded.cumulative_tsn_ack = detail::get_u32(data + 4U);
    decoded.a_rwnd = detail::get_u32(data + 8U);
    decoded.gap_ack_blocks.reserve(gap_count);
    decoded.duplicate_tsns.reserve(duplicate_count);
    std::size_t offset = 16U;
    for (std::uint16_t index = 0U; index < gap_count; ++index) {
        GapAckBlock gap;
        gap.start_offset = detail::get_u16(data + offset);
        gap.end_offset = detail::get_u16(data + offset + 2U);
        decoded.gap_ack_blocks.push_back(gap);
        offset += 4U;
    }
    for (std::uint16_t index = 0U; index < duplicate_count; ++index) {
        decoded.duplicate_tsns.push_back(detail::get_u32(data + offset));
        offset += 4U;
    }
    out = std::move(decoded);
    return true;
}

inline bool decode_sack(const std::vector<std::uint8_t>& data,
                        SackChunk& out) {
    return decode_sack(data.data(), data.size(), out);
}

inline std::vector<std::uint8_t> encode_forward_tsn(
    const ForwardTsnChunk& chunk) {
    const std::size_t length = 8U + 4U * chunk.skipped_streams.size();
    if (length > 0xFFFFU || chunk.skipped_streams.size() > 0xFFFFU) {
        return {};
    }

    std::vector<std::uint8_t> out;
    out.reserve(length);
    out.push_back(detail::chunk_type_forward_tsn);
    out.push_back(0U);
    detail::put_u16(out, static_cast<std::uint16_t>(length));
    detail::put_u32(out, chunk.new_cumulative_tsn);
    for (const SkippedStream& skipped : chunk.skipped_streams) {
        detail::put_u16(out, skipped.stream_id);
        detail::put_u16(out, skipped.ssn);
    }
    return out;
}

inline bool decode_forward_tsn(const std::uint8_t* data, std::size_t size,
                               ForwardTsnChunk& out) {
    if (data == nullptr || size < 8U ||
        data[0] != detail::chunk_type_forward_tsn) {
        return false;
    }
    const std::size_t length = detail::get_u16(data + 2U);
    if (length < 8U || length > size || ((length - 8U) % 4U) != 0U) {
        return false;
    }

    ForwardTsnChunk decoded;
    decoded.new_cumulative_tsn = detail::get_u32(data + 4U);
    decoded.skipped_streams.reserve((length - 8U) / 4U);
    for (std::size_t offset = 8U; offset < length; offset += 4U) {
        SkippedStream skipped;
        skipped.stream_id = detail::get_u16(data + offset);
        skipped.ssn = detail::get_u16(data + offset + 2U);
        decoded.skipped_streams.push_back(skipped);
    }
    out = std::move(decoded);
    return true;
}

inline bool decode_forward_tsn(const std::vector<std::uint8_t>& data,
                               ForwardTsnChunk& out) {
    return decode_forward_tsn(data.data(), data.size(), out);
}

inline std::vector<std::uint8_t> encode_data_chunk(const DataChunk& chunk) {
    const std::size_t length = 16U + chunk.payload.size();
    if (length > 0xFFFFU) {
        return {};
    }
    const std::size_t padded = (length + 3U) & ~std::size_t{3U};

    std::uint8_t flags = 0U;
    if (chunk.unordered) {
        flags = static_cast<std::uint8_t>(flags |
                                          detail::data_flag_unordered);
    }
    if (chunk.begin) {
        flags = static_cast<std::uint8_t>(flags | detail::data_flag_begin);
    }
    if (chunk.end) {
        flags = static_cast<std::uint8_t>(flags | detail::data_flag_end);
    }

    std::vector<std::uint8_t> out;
    out.reserve(padded);
    out.push_back(detail::chunk_type_data);
    out.push_back(flags);
    detail::put_u16(out, static_cast<std::uint16_t>(length));
    detail::put_u32(out, chunk.tsn);
    detail::put_u16(out, chunk.stream_id);
    detail::put_u16(out, chunk.ssn);
    detail::put_u32(out, chunk.ppid);
    out.insert(out.end(), chunk.payload.begin(), chunk.payload.end());
    while (out.size() < padded) {
        out.push_back(0U);
    }
    return out;
}

inline bool decode_data_chunk(const std::uint8_t* data, std::size_t size,
                              DataChunk& out) {
    if (data == nullptr || size < 16U ||
        data[0] != detail::chunk_type_data) {
        return false;
    }
    const std::size_t length = detail::get_u16(data + 2U);
    if (length < 16U || length > size) {
        return false;
    }

    DataChunk decoded;
    const std::uint8_t flags = data[1];
    decoded.unordered = (flags & detail::data_flag_unordered) != 0U;
    decoded.begin = (flags & detail::data_flag_begin) != 0U;
    decoded.end = (flags & detail::data_flag_end) != 0U;
    decoded.tsn = detail::get_u32(data + 4U);
    decoded.stream_id = detail::get_u16(data + 8U);
    decoded.ssn = detail::get_u16(data + 10U);
    decoded.ppid = detail::get_u32(data + 12U);
    decoded.payload.assign(data + 16U, data + length);
    out = std::move(decoded);
    return true;
}

inline bool decode_data_chunk(const std::vector<std::uint8_t>& data,
                              DataChunk& out) {
    return decode_data_chunk(data.data(), data.size(), out);
}

}  // namespace sctp

#endif  // SCTP_SCTP_CORE_HPP
