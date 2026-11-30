#ifndef RACK_SACK_RACK_SACK_IMPL_HPP
#define RACK_SACK_RACK_SACK_IMPL_HPP

#include "rack_sack.hpp"

namespace rack_sack {
namespace detail {

inline Seq32 load_be32(const std::uint8_t* data) noexcept {
    const Seq32 b0 = static_cast<Seq32>(data[0]) << 24U;
    const Seq32 b1 = static_cast<Seq32>(data[1]) << 16U;
    const Seq32 b2 = static_cast<Seq32>(data[2]) << 8U;
    const Seq32 b3 = static_cast<Seq32>(data[3]);
    return static_cast<Seq32>(b0 | b1 | b2 | b3);
}

}  // namespace detail

inline SackOption parse_sack_blocks(const std::uint8_t* data,
                                    std::size_t length) noexcept {
    SackOption option;
    if (data == nullptr) {
        option.malformed = length != 0;
        return option;
    }

    std::size_t usable = length;
    if (usable > 32U) {
        option.malformed = true;
        usable = 32U;
    }
    if ((usable % 8U) != 0U) {
        option.malformed = true;
        usable -= usable % 8U;
    }

    const std::size_t block_count = usable / 8U;
    option.count = static_cast<std::uint8_t>(block_count);
    for (std::size_t index = 0; index < block_count; ++index) {
        const std::size_t offset = index * 8U;
        SackBlock block;
        block.left = detail::load_be32(data + offset);
        block.right = detail::load_be32(data + offset + 4U);
        option.blocks[index] = block;
        if (!seq::valid_range(block.left, block.right)) {
            option.malformed = true;
        }
    }
    return option;
}

inline SackOption parse_sack_option(const std::uint8_t* data,
                                    std::size_t length) noexcept {
    SackOption option;
    if (data == nullptr || length < 2U) {
        option.malformed = true;
        return option;
    }
    if (data[0] != 5U) {
        option.malformed = true;
        return option;
    }

    const std::size_t option_length = static_cast<std::size_t>(data[1]);
    if (option_length < 10U || option_length > 34U ||
        option_length > length || ((option_length - 2U) % 8U) != 0U) {
        option.malformed = true;
        return option;
    }

    option = parse_sack_blocks(data + 2U, option_length - 2U);
    return option;
}

inline bool range_contains(const SackBlock& outer,
                           const SackBlock& inner) noexcept {
    if (!seq::valid_range(outer.left, outer.right) ||
        !seq::valid_range(inner.left, inner.right)) {
        return false;
    }
    return seq::before_equal(outer.left, inner.left) &&
           seq::before_equal(inner.right, outer.right);
}

inline bool is_dsack(const SackOption& option, Seq32 snd_una) noexcept {
    if (option.malformed || option.count == 0U || option.count > 4U) {
        return false;
    }
    const SackBlock& first = option.blocks[0];
    if (seq::before(first.left, snd_una)) {
        return true;
    }
    return option.count >= 2U &&
           range_contains(option.blocks[1], first);
}

inline bool dsack_confirms(const SackOption& option, Seq32 snd_una,
                           Seq32 start, Seq32 end) noexcept {
    if (!is_dsack(option, snd_una) || option.count == 0U) {
        return false;
    }
    const SackBlock target{start, end};
    return range_contains(option.blocks[0], target);
}

inline const char* to_string(LossReason reason) noexcept {
    switch (reason) {
        case LossReason::TimeThreshold:
            return "time-threshold";
        case LossReason::PacketThreshold:
            return "packet-threshold";
        case LossReason::Rto:
            return "rto";
        case LossReason::TailLossProbe:
            return "tail-loss-probe";
    }
    return "unknown";
}

inline Scoreboard::Scoreboard(Seq32 snd_una) noexcept
    : mapper_(snd_una), snd_una_(snd_una) {}

inline void Scoreboard::reset(Seq32 snd_una) noexcept {
    mapper_ = Mapper(snd_una);
    snd_una_ = snd_una;
    spans_.clear();
}

inline bool Scoreboard::advance(Seq32 new_snd_una) noexcept {
    if (new_snd_una == snd_una_ || !seq::after(new_snd_una, snd_una_)) {
        return false;
    }
    if (!mapper_.advance(new_snd_una)) {
        return false;
    }
    snd_una_ = new_snd_una;
    const std::int64_t boundary = mapper_.unwrap(new_snd_una);
    for (Span& span : spans_) {
        if (span.end <= boundary) {
            span.start = span.end;
        } else if (span.start < boundary) {
            span.start = boundary;
        }
    }
    spans_.erase(std::remove_if(spans_.begin(), spans_.end(),
                                [](const Span& span) {
                                    return span.start >= span.end;
                                }),
                 spans_.end());
    return true;
}

inline bool Scoreboard::insert(Seq32 start, Seq32 end) noexcept {
    if (!seq::valid_range(start, end)) {
        return false;
    }
    Span span{mapper_.unwrap(start), mapper_.unwrap(end)};
    const std::int64_t una = mapper_.unwrap(snd_una_);
    if (span.end <= una) {
        return false;
    }
    if (span.start < una) {
        span.start = una;
    }
    const std::uint64_t before = sacked_bytes();
    insert_span(span);
    return sacked_bytes() > before;
}

inline bool Scoreboard::remove(Seq32 start, Seq32 end) noexcept {
    if (!seq::valid_range(start, end)) {
        return false;
    }
    const std::uint64_t before = sacked_bytes();
    remove_span(Span{mapper_.unwrap(start), mapper_.unwrap(end)});
    return sacked_bytes() < before;
}

inline void Scoreboard::clear() noexcept {
    spans_.clear();
}

inline bool Scoreboard::is_sacked(Seq32 sequence) const noexcept {
    if (seq::before(sequence, snd_una_)) {
        return false;
    }
    return span_at(mapper_.unwrap(sequence)).has_value();
}

inline std::uint64_t Scoreboard::sacked_bytes() const noexcept {
    return byte_count(spans_);
}

inline std::vector<SeqRange> Scoreboard::blocks() const {
    std::vector<SeqRange> result;
    result.reserve(spans_.size());
    for (const Span& span : spans_) {
        result.push_back(SeqRange{mapper_.wrap(span.start),
                                  mapper_.wrap(span.end)});
    }
    return result;
}

inline std::optional<Seq32> Scoreboard::highest_sacked() const noexcept {
    if (spans_.empty()) {
        return std::nullopt;
    }
    return mapper_.wrap(spans_.back().end - 1);
}

inline SackApplyResult Scoreboard::apply(const SackOption& option,
                                         SackUpdate update) noexcept {
    SackApplyResult result;
    result.malformed = option.malformed || option.count > 4U;
    result.dsack = is_dsack(option, snd_una_);
    if (result.malformed) {
        return result;
    }

    std::vector<Span> coverage;
    const std::size_t first_current =
        (result.dsack && option.count > 1U) ? 1U : 0U;
    for (std::size_t index = first_current;
         index < static_cast<std::size_t>(option.count); ++index) {
        const SackBlock& block = option.blocks[index];
        if (!seq::valid_range(block.left, block.right)) {
            continue;
        }
        Span span{mapper_.unwrap(block.left), mapper_.unwrap(block.right)};
        span.start = std::max(span.start, mapper_.unwrap(snd_una_));
        if (span.start < span.end) {
            coverage.push_back(span);
        }
    }
    normalize(coverage);

    const std::vector<Span> old = spans_;
    const bool may_replace =
        update == SackUpdate::Replace &&
        (!result.dsack || option.count > 1U);
    if (may_replace) {
        const std::vector<Span> missing = subtract(old, coverage);
        for (const Span& span : missing) {
            remove_span(span);
            result.cleared.push_back(
                SeqRange{mapper_.wrap(span.start), mapper_.wrap(span.end)});
        }
    }

    for (const Span& span : coverage) {
        insert_span(span);
    }

    const std::vector<Span> newly_sacked = subtract(spans_, old);
    result.newly_sacked_bytes = byte_count(newly_sacked);
    result.newly_sacked.reserve(newly_sacked.size());
    for (const Span& span : newly_sacked) {
        result.newly_sacked.push_back(
            SeqRange{mapper_.wrap(span.start), mapper_.wrap(span.end)});
    }
    return result;
}

inline std::int64_t Scoreboard::Mapper::unwrap(Seq32 value) const noexcept {
    const Seq32 forward = static_cast<Seq32>(value - anchor32_);
    if (forward < 0x80000000U) {
        return anchor64_ + static_cast<std::int64_t>(forward);
    }
    const std::uint64_t backward =
        0x100000000ULL - static_cast<std::uint64_t>(forward);
    return anchor64_ - static_cast<std::int64_t>(backward);
}

inline Seq32 Scoreboard::Mapper::wrap(std::int64_t value) const noexcept {
    const std::int64_t delta = value - anchor64_;
    const Seq32 offset =
        static_cast<Seq32>(static_cast<std::uint64_t>(delta));
    return static_cast<Seq32>(anchor32_ + offset);
}

inline bool Scoreboard::Mapper::advance(Seq32 value) noexcept {
    if (value == anchor32_) {
        return true;
    }
    const Seq32 forward = static_cast<Seq32>(value - anchor32_);
    if (forward >= 0x80000000U) {
        return false;
    }
    anchor64_ += static_cast<std::int64_t>(forward);
    anchor32_ = value;
    return true;
}

inline void Scoreboard::normalize(std::vector<Span>& spans) {
    std::sort(spans.begin(), spans.end(),
              [](const Span& lhs, const Span& rhs) {
                  return lhs.start < rhs.start;
              });
    std::vector<Span> merged;
    merged.reserve(spans.size());
    for (const Span& span : spans) {
        if (span.start >= span.end) {
            continue;
        }
        if (merged.empty() || span.start > merged.back().end) {
            merged.push_back(span);
        } else if (span.end > merged.back().end) {
            merged.back().end = span.end;
        }
    }
    spans.swap(merged);
}

inline std::uint64_t Scoreboard::byte_count(
    const std::vector<Span>& spans) noexcept {
    std::uint64_t total = 0;
    for (const Span& span : spans) {
        if (span.end > span.start) {
            total += static_cast<std::uint64_t>(span.end - span.start);
        }
    }
    return total;
}

inline std::vector<Scoreboard::Span> Scoreboard::subtract(
    const std::vector<Span>& source, const std::vector<Span>& coverage) {
    std::vector<Span> result;
    for (const Span& span : source) {
        std::int64_t cursor = span.start;
        for (const Span& cut : coverage) {
            if (cut.end <= cursor) {
                continue;
            }
            if (cut.start >= span.end) {
                break;
            }
            if (cut.start > cursor) {
                result.push_back(
                    Span{cursor, std::min(cut.start, span.end)});
            }
            if (cut.end > cursor) {
                cursor = cut.end;
            }
            if (cursor >= span.end) {
                break;
            }
        }
        if (cursor < span.end) {
            result.push_back(Span{cursor, span.end});
        }
    }
    normalize(result);
    return result;
}

inline void Scoreboard::insert_span(Span span) {
    if (span.start >= span.end) {
        return;
    }
    spans_.push_back(span);
    normalize(spans_);
}

inline void Scoreboard::remove_span(Span span) noexcept {
    if (span.start >= span.end || spans_.empty()) {
        return;
    }
    std::vector<Span> result;
    result.reserve(spans_.size() + 1U);
    for (const Span& current : spans_) {
        if (current.end <= span.start || current.start >= span.end) {
            result.push_back(current);
            continue;
        }
        if (current.start < span.start) {
            result.push_back(Span{current.start, span.start});
        }
        if (current.end > span.end) {
            result.push_back(Span{span.end, current.end});
        }
    }
    normalize(result);
    spans_.swap(result);
}

inline std::optional<Scoreboard::Span> Scoreboard::span_at(
    std::int64_t position) const noexcept {
    if (spans_.empty()) {
        return std::nullopt;
    }
    auto it = std::upper_bound(
        spans_.begin(), spans_.end(), position,
        [](std::int64_t value, const Span& span) {
            return value < span.start;
        });
    if (it == spans_.begin()) {
        return std::nullopt;
    }
    --it;
    if (it->start <= position && position < it->end) {
        return *it;
    }
    return std::nullopt;
}

inline RackSack::RackSack(Seq32 initial_snd_una, Config config)
    : config_(config),
      mapper_(initial_snd_una),
      snd_una_(initial_snd_una),
      snd_nxt_(initial_snd_una),
      highest_sent_(mapper_.unwrap(initial_snd_una)),
      scoreboard_(initial_snd_una) {}

inline void RackSack::reset(Seq32 snd_una) {
    mapper_ = Mapper(snd_una);
    snd_una_ = snd_una;
    snd_nxt_ = snd_una;
    highest_sent_ = mapper_.unwrap(snd_una);
    scoreboard_.reset(snd_una);
    rack_ = RackState{};
    sent_.clear();
    retransmissions_.clear();
    tlp_probe_range_.reset();
    tlp_anchor_.reset();
    next_reorder_deadline_.reset();
    last_dsack_ts_.reset();
    tlp_probe_active_ = false;
}

inline void RackSack::on_send(Seq32 sequence, Seq32 length, TimePoint now) {
    (void)transmit(sequence, length, now);
}

inline void RackSack::on_retransmit(Seq32 sequence, Seq32 length,
                                    TimePoint now) {
    (void)transmit(sequence, length, now);
}

inline bool RackSack::transmit(Seq32 sequence, Seq32 length, TimePoint now) {
    if (length == 0U || length >= 0x80000000U) {
        return false;
    }
    const Seq32 end_seq = seq::add(sequence, length);
    if (seq::after(end_seq, snd_una_) &&
        seq::distance(snd_una_, end_seq) >= 0x80000000U) {
        return false;
    }

    const std::int64_t begin = mapper_.unwrap(sequence);
    const std::int64_t end = begin + static_cast<std::int64_t>(length);
    split_at(begin);
    split_at(end);

    auto it = sent_.lower_bound(begin);
    std::int64_t cursor = begin;
    while (it != sent_.end() && it->second.start < end) {
        if (it->second.end <= begin) {
            ++it;
            continue;
        }
        if (it->second.start > cursor) {
            Record gap;
            gap.start = cursor;
            gap.end = it->second.start;
            gap.first_xmit_ts = now;
            gap.last_xmit_ts = now;
            gap.transmissions = 1U;
            sent_.emplace(gap.start, gap);
        }
        Record& record = it->second;
        record.last_xmit_ts = now;
        record.transmissions =
            static_cast<std::uint32_t>(record.transmissions + 1U);
        record.sacked = false;
        record.lost = false;
        record.tlp_probe = false;
        cursor = std::max(cursor, record.end);
        ++it;
    }
    if (cursor < end) {
        Record tail;
        tail.start = cursor;
        tail.end = end;
        tail.first_xmit_ts = now;
        tail.last_xmit_ts = now;
        tail.transmissions = 1U;
        sent_.emplace(tail.start, tail);
    }

    if (end > highest_sent_) {
        highest_sent_ = end;
        snd_nxt_ = mapper_.wrap(highest_sent_);
    }
    purge_retransmissions(sequence, end_seq);
    note_activity(now);
    return true;
}

inline void RackSack::split_at(std::int64_t position) {
    auto it = sent_.upper_bound(position);
    if (it == sent_.begin()) {
        return;
    }
    --it;
    if (position <= it->second.start || position >= it->second.end) {
        return;
    }
    Record right = it->second;
    right.start = position;
    it->second.end = position;
    sent_.emplace(right.start, right);
}

inline AckResult RackSack::on_ack(Seq32 ack, const SackOption& option,
                                  TimePoint now) {
    if (option.count > 4U) {
        SackOption malformed;
        malformed.malformed = true;
        return on_ack(ack, malformed, now);
    }
    AckResult result;
    result.sack_valid = !option.malformed;

    if (seq::after(ack, snd_nxt_)) {
        return result;
    }
    if (seq::before(ack, snd_una_)) {
        result.stale = true;
        return result;
    }

    result.valid = true;
    result.duplicate = ack == snd_una_;
    result.advanced = !result.duplicate;
    result.dsack = result.sack_valid && is_dsack(option, ack);
    note_activity(now);

    const auto dsack = first_dsack_range(option, ack);
    if (dsack.has_value()) {
        for (const auto& entry : sent_) {
            const Record& record = entry.second;
            if (record.end <= dsack->first ||
                record.start >= dsack->second) {
                continue;
            }
            if (record.loss_episodes > 0U) {
                result.spurious_loss_recovery = true;
            }
            if (record.tlp_probe) {
                result.spurious_tlp_recovery = true;
            }
        }
        purge_retransmissions(mapper_.wrap(dsack->first),
                              mapper_.wrap(dsack->second));
    }

    SackOption applied;
    bool all_blocks_valid = !option.malformed;
    if (!option.malformed) {
        for (std::size_t index = 0;
             index < static_cast<std::size_t>(option.count); ++index) {
            SackBlock block = option.blocks[index];
            if (!seq::valid_range(block.left, block.right)) {
                all_blocks_valid = false;
                continue;
            }
            if (seq::after(block.left, snd_nxt_)) {
                all_blocks_valid = false;
                continue;
            }
            if (seq::after(block.right, snd_nxt_)) {
                block.right = snd_nxt_;
                all_blocks_valid = false;
            }
            if (block.left == block.right) {
                all_blocks_valid = false;
                continue;
            }
            applied.blocks[applied.count] = block;
            applied.count =
                static_cast<std::uint8_t>(applied.count + 1U);
        }
    }
    result.sack_valid = result.sack_valid && all_blocks_valid;

    std::vector<Sample> samples;
    if (result.advanced) {
        const Seq32 old_una = snd_una_;
        (void)scoreboard_.advance(ack);
        (void)mapper_.advance(ack);
        snd_una_ = ack;
        result.newly_acked = seq::distance(old_una, ack);
        deliver_ack_range(mapper_.unwrap(ack), dsack, now, samples);
        purge_retransmissions(old_una, ack);
    }

    const SackUpdate update =
        (config_.replace_sack_on_report && result.sack_valid)
            ? SackUpdate::Replace
            : SackUpdate::Preserve;
    const SackApplyResult sack_result = scoreboard_.apply(applied, update);
    if (result.sack_valid) {
        result.newly_sacked = sack_result.newly_sacked_bytes;
        result.reneging = !sack_result.cleared.empty();
    }
    mark_sacked(sack_result.newly_sacked, dsack, now, samples);
    mark_reneged(sack_result.cleared);

    result.sample_count = samples.size();
    apply_samples(samples, now);
    if (result.dsack) {
        adapt_reo_window(now);
    }

    if (tlp_probe_active_ && tlp_probe_range_.has_value()) {
        const Seq32 probe_end = mapper_.wrap(tlp_probe_range_->second);
        const Seq32 probe_last = mapper_.wrap(tlp_probe_range_->second - 1);
        const bool ack_covers_probe = !seq::before(ack, probe_end);
        const bool sacked_probe = scoreboard_.is_sacked(probe_last);
        if (ack_covers_probe || sacked_probe ||
            result.spurious_tlp_recovery) {
            result.tlp_recovered = true;
            tlp_probe_active_ = false;
            tlp_probe_range_.reset();
        }
    }

    if (config_.detect_losses_on_ack) {
        result.lost = detect_losses(now);
    }
    result.next_reorder_timer = next_reorder_deadline_;
    result.next_tlp_timer = next_tlp_timer();
    return result;
}

inline AckResult RackSack::on_ack(Seq32 ack, const std::uint8_t* option,
                                  std::size_t length, TimePoint now) {
    if (option == nullptr || length == 0U) {
        return on_ack(ack, SackOption{}, now);
    }
    return on_ack(ack, parse_sack_option(option, length), now);
}

inline AckResult RackSack::on_ack(Seq32 ack,
                                  const std::vector<SackBlock>& blocks,
                                  TimePoint now) {
    if (blocks.size() > 4U) {
        SackOption invalid;
        invalid.malformed = true;
        return on_ack(ack, invalid, now);
    }
    SackOption option;
    option.count = static_cast<std::uint8_t>(blocks.size());
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        option.blocks[index] = blocks[index];
    }
    return on_ack(ack, option, now);
}

inline std::vector<Retransmission> RackSack::detect_losses(TimePoint now) {
    std::vector<Retransmission> lost;
    next_reorder_deadline_.reset();
    if (!rack_.has_sample) {
        return lost;
    }

    const Duration loss_delay = rack_.rtt + rack_.reo_wnd;
    for (auto& entry : sent_) {
        Record& record = entry.second;
        if (record.sacked || record.lost) {
            continue;
        }
        if (!(record.last_xmit_ts < rack_.xmit_ts)) {
            continue;
        }

        const TimePoint deadline = record.last_xmit_ts + loss_delay;
        const bool timed_out = now >= deadline;

        bool packet_threshold = false;
        if (config_.reorder_threshold > 0U) {
            std::size_t higher_sacked = 0;
            for (const auto& other : sent_) {
                if (other.second.sacked &&
                    other.second.start >= record.end) {
                    ++higher_sacked;
                    if (higher_sacked >= config_.reorder_threshold) {
                        packet_threshold = true;
                        break;
                    }
                }
            }
        }

        if (timed_out || packet_threshold) {
            queue_loss(record,
                       timed_out ? LossReason::TimeThreshold
                                 : LossReason::PacketThreshold);
            lost.push_back(retransmissions_.back());
        } else if (!next_reorder_deadline_.has_value() ||
                   deadline < *next_reorder_deadline_) {
            next_reorder_deadline_ = deadline;
        }
    }
    return lost;
}

inline std::vector<Retransmission> RackSack::on_rto(TimePoint now) {
    retransmissions_.clear();
    scoreboard_.reset(snd_una_);
    for (auto& entry : sent_) {
        Record& record = entry.second;
        record.sacked = false;
        record.lost = true;
        record.tlp_probe = false;
        record.loss_episodes =
            static_cast<std::uint32_t>(record.loss_episodes + 1U);
        const std::uint64_t length =
            static_cast<std::uint64_t>(record.end - record.start);
        retransmissions_.push_back(
            Retransmission{mapper_.wrap(record.start),
                           static_cast<Seq32>(length), LossReason::Rto});
    }

    tlp_probe_active_ = false;
    tlp_probe_range_.reset();
    next_reorder_deadline_.reset();
    rack_.has_sample = false;
    rack_.xmit_ts = TimePoint{};
    rack_.end_seq = snd_una_;
    rack_.rtt = Duration::zero();
    recompute_reo_window();
    note_activity(now);
    return std::vector<Retransmission>(retransmissions_.begin(),
                                       retransmissions_.end());
}

inline std::optional<TlpProbe> RackSack::on_tlp_timer(TimePoint now) {
    const std::optional<TimePoint> deadline = next_tlp_timer();
    if (!deadline.has_value() || now < *deadline) {
        return std::nullopt;
    }
    return make_tlp_probe(now);
}

inline std::optional<SegmentInfo> RackSack::segment_at(
    Seq32 sequence) const {
    if (sent_.empty()) {
        return std::nullopt;
    }
    const std::int64_t position = mapper_.unwrap(sequence);
    auto it = sent_.upper_bound(position);
    if (it == sent_.begin()) {
        return std::nullopt;
    }
    --it;
    if (it->second.start <= position && position < it->second.end) {
        return describe(it->second);
    }
    return std::nullopt;
}

inline std::vector<SegmentInfo> RackSack::segments() const {
    std::vector<SegmentInfo> result;
    result.reserve(sent_.size());
    for (const auto& entry : sent_) {
        result.push_back(describe(entry.second));
    }
    return result;
}

inline std::size_t RackSack::outstanding_segments() const noexcept {
    std::size_t count = 0;
    for (const auto& entry : sent_) {
        if (!entry.second.sacked) {
            ++count;
        }
    }
    return count;
}

inline std::vector<Retransmission> RackSack::take_retransmissions() {
    std::vector<Retransmission> result(retransmissions_.begin(),
                                       retransmissions_.end());
    retransmissions_.clear();
    return result;
}

inline std::optional<TimePoint> RackSack::next_reorder_timer() const noexcept {
    return next_reorder_deadline_;
}

inline std::optional<TimePoint> RackSack::next_tlp_timer() const noexcept {
    if (tlp_probe_active_ || !tlp_anchor_.has_value() ||
        !retransmissions_.empty() || outstanding_segments() == 0U) {
        return std::nullopt;
    }
    return *tlp_anchor_ + tlp_timeout();
}

inline std::optional<TimePoint> RackSack::next_rto_timer() const noexcept {
    std::optional<TimePoint> oldest;
    for (const auto& entry : sent_) {
        if (entry.second.sacked) {
            continue;
        }
        if (!oldest.has_value() ||
            entry.second.last_xmit_ts < *oldest) {
            oldest = entry.second.last_xmit_ts;
        }
    }
    if (!oldest.has_value()) {
        return std::nullopt;
    }
    return *oldest + config_.initial_rto;
}

inline std::optional<TimePoint> RackSack::next_wakeup() const noexcept {
    std::optional<TimePoint> result = next_reorder_timer();
    const auto consider = [&result](const std::optional<TimePoint>& candidate) {
        if (candidate.has_value() &&
            (!result.has_value() || *candidate < *result)) {
            result = candidate;
        }
    };
    consider(next_tlp_timer());
    consider(next_rto_timer());
    return result;
}

inline bool RackSack::sent_after(TimePoint lhs_ts, Seq32 lhs_end,
                                 TimePoint rhs_ts, Seq32 rhs_end) noexcept {
    if (lhs_ts > rhs_ts) {
        return true;
    }
    if (lhs_ts < rhs_ts) {
        return false;
    }
    return seq::after(lhs_end, rhs_end);
}

inline Duration RackSack::positive_elapsed(TimePoint now,
                                           TimePoint then) noexcept {
    if (now <= then) {
        return Duration::zero();
    }
    return std::chrono::duration_cast<Duration>(now - then);
}

inline void RackSack::deliver_ack_range(
    std::int64_t end,
    const std::optional<std::pair<std::int64_t, std::int64_t>>& dsack,
    TimePoint now, std::vector<Sample>& samples) {
    split_at(end);
    auto it = sent_.begin();
    while (it != sent_.end() && it->second.start < end) {
        const Record& record = it->second;
        if (!record.sacked) {
            const bool confirmed =
                dsack.has_value() && dsack->first <= record.start &&
                dsack->second >= record.end;
            add_sample(record, confirmed, now, samples);
        }
        it = sent_.erase(it);
    }
}

inline void RackSack::mark_sacked(
    const std::vector<SeqRange>& ranges,
    const std::optional<std::pair<std::int64_t, std::int64_t>>& dsack,
    TimePoint now, std::vector<Sample>& samples) {
    for (const SeqRange& range : ranges) {
        if (!seq::valid_range(range.start, range.end)) {
            continue;
        }
        const std::int64_t begin = mapper_.unwrap(range.start);
        const std::int64_t end = mapper_.unwrap(range.end);
        split_at(begin);
        split_at(end);
        auto it = sent_.lower_bound(begin);
        while (it != sent_.end() && it->second.start < end) {
            Record& record = it->second;
            if (!record.sacked) {
                const bool confirmed =
                    dsack.has_value() && dsack->first <= record.start &&
                    dsack->second >= record.end;
                add_sample(record, confirmed, now, samples);
                record.sacked = true;
                record.lost = false;
            }
            ++it;
        }
        purge_retransmissions(range.start, range.end);
    }
}

inline void RackSack::mark_reneged(const std::vector<SeqRange>& ranges) {
    for (const SeqRange& range : ranges) {
        if (!seq::valid_range(range.start, range.end)) {
            continue;
        }
        const std::int64_t begin = mapper_.unwrap(range.start);
        const std::int64_t end = mapper_.unwrap(range.end);
        split_at(begin);
        split_at(end);
        auto it = sent_.lower_bound(begin);
        while (it != sent_.end() && it->second.start < end) {
            it->second.sacked = false;
            it->second.lost = false;
            ++it;
        }
    }
}

inline void RackSack::add_sample(const Record& record, bool dsack_confirmed,
                                 TimePoint now,
                                 std::vector<Sample>& samples) const {
    if (record.transmissions > 1U && !dsack_confirmed) {
        return;
    }
    samples.push_back(Sample{record.last_xmit_ts,
                             mapper_.wrap(record.end),
                             positive_elapsed(now, record.last_xmit_ts)});
}

inline void RackSack::apply_samples(const std::vector<Sample>& samples,
                                    TimePoint /*now*/) {
    for (const Sample& sample : samples) {
        if (!rack_.has_min_rtt || sample.rtt < rack_.min_rtt) {
            rack_.min_rtt = sample.rtt;
            rack_.has_min_rtt = true;
        }
        if (!rack_.has_srtt) {
            rack_.srtt = sample.rtt;
            rack_.has_srtt = true;
        } else {
            rack_.srtt = (rack_.srtt * 7 + sample.rtt) / 8;
        }

        if (!rack_.has_sample ||
            sent_after(sample.xmit_ts, sample.end_seq,
                       rack_.xmit_ts, rack_.end_seq)) {
            rack_.xmit_ts = sample.xmit_ts;
            rack_.end_seq = sample.end_seq;
            rack_.rtt = sample.rtt;
            rack_.has_sample = true;
        }
    }
    recompute_reo_window();
}

inline void RackSack::adapt_reo_window(TimePoint now) {
    bool next_round = true;
    if (last_dsack_ts_.has_value() && rack_.has_srtt &&
        rack_.srtt > Duration::zero()) {
        next_round = positive_elapsed(now, *last_dsack_ts_) >= rack_.srtt;
    }
    if (next_round && rack_.dsack_rounds < 64U) {
        rack_.dsack_rounds =
            static_cast<std::uint32_t>(rack_.dsack_rounds + 1U);
    }
    if (next_round) {
        last_dsack_ts_ = now;
    }
    recompute_reo_window();
}

inline void RackSack::recompute_reo_window() noexcept {
    if (!rack_.has_min_rtt) {
        rack_.reo_wnd = Duration::zero();
        return;
    }
    const Duration base = rack_.min_rtt / 4;
    const std::uint64_t factor =
        static_cast<std::uint64_t>(rack_.dsack_rounds) + 1U;
    Duration expanded =
        base * static_cast<Duration::rep>(factor);
    if (rack_.has_srtt && rack_.srtt > Duration::zero() &&
        expanded > rack_.srtt) {
        expanded = rack_.srtt;
    }
    if (expanded < base) {
        expanded = base;
    }
    rack_.reo_wnd = expanded;
}

inline std::optional<std::pair<std::int64_t, std::int64_t>>
RackSack::first_dsack_range(const SackOption& option,
                            Seq32 snd_una) const noexcept {
    if (option.malformed || option.count == 0U ||
        !is_dsack(option, snd_una)) {
        return std::nullopt;
    }
    const SackBlock& block = option.blocks[0];
    if (!seq::valid_range(block.left, block.right)) {
        return std::nullopt;
    }
    return std::make_pair(mapper_.unwrap(block.left),
                          mapper_.unwrap(block.right));
}

inline void RackSack::purge_retransmissions(Seq32 start, Seq32 end) {
    if (!seq::valid_range(start, end)) {
        return;
    }
    const std::int64_t remove_begin = mapper_.unwrap(start);
    const std::int64_t remove_end = mapper_.unwrap(end);
    if (remove_end <= remove_begin) {
        return;
    }

    std::deque<Retransmission> rebuilt;
    for (const Retransmission& item : retransmissions_) {
        const std::int64_t item_begin = mapper_.unwrap(item.seq);
        const std::int64_t item_end =
            item_begin + static_cast<std::int64_t>(item.length);
        if (item_end <= remove_begin || item_begin >= remove_end) {
            rebuilt.push_back(item);
            continue;
        }
        if (item_begin < remove_begin) {
            Retransmission piece = item;
            piece.seq = mapper_.wrap(item_begin);
            piece.length = static_cast<Seq32>(remove_begin - item_begin);
            rebuilt.push_back(piece);
        }
        if (item_end > remove_end) {
            Retransmission piece = item;
            piece.seq = mapper_.wrap(remove_end);
            piece.length = static_cast<Seq32>(item_end - remove_end);
            rebuilt.push_back(piece);
        }
    }
    retransmissions_.swap(rebuilt);
}

inline void RackSack::queue_loss(Record& record, LossReason reason) {
    record.lost = true;
    record.loss_episodes =
        static_cast<std::uint32_t>(record.loss_episodes + 1U);
    const std::uint64_t length =
        static_cast<std::uint64_t>(record.end - record.start);
    retransmissions_.push_back(
        Retransmission{mapper_.wrap(record.start),
                       static_cast<Seq32>(length), reason});
}

inline Duration RackSack::tlp_timeout() const noexcept {
    Duration timeout = Duration::zero();
    if (rack_.has_srtt) {
        timeout = rack_.srtt + rack_.srtt;
    }
    if (timeout < config_.tlp_min_timeout) {
        timeout = config_.tlp_min_timeout;
    }
    if (outstanding_segments() == 1U) {
        timeout += config_.wc_delack;
    }
    return timeout;
}

inline std::optional<TlpProbe> RackSack::make_tlp_probe(TimePoint now) {
    const Record* tail = nullptr;
    for (auto it = sent_.rbegin(); it != sent_.rend(); ++it) {
        if (!it->second.sacked) {
            tail = &it->second;
            break;
        }
    }
    if (tail == nullptr) {
        return std::nullopt;
    }

    const std::int64_t begin = tail->start;
    const std::int64_t end = tail->end;
    const Seq32 sequence = mapper_.wrap(begin);
    const Seq32 length = static_cast<Seq32>(end - begin);
    if (!transmit(sequence, length, now)) {
        return std::nullopt;
    }

    auto it = sent_.lower_bound(begin);
    while (it != sent_.end() && it->second.start < end) {
        it->second.tlp_probe = true;
        it->second.lost = false;
        ++it;
    }
    tlp_probe_range_ = std::make_pair(begin, end);
    tlp_probe_active_ = true;
    return TlpProbe{sequence, length, now + tlp_timeout()};
}

inline void RackSack::note_activity(TimePoint now) {
    if (!tlp_anchor_.has_value() || now > *tlp_anchor_) {
        tlp_anchor_ = now;
    }
}

inline SegmentInfo RackSack::describe(const Record& record) const {
    const std::uint64_t length =
        static_cast<std::uint64_t>(record.end - record.start);
    return SegmentInfo{
        mapper_.wrap(record.start),
        static_cast<Seq32>(length),
        record.first_xmit_ts,
        record.last_xmit_ts,
        record.transmissions,
        record.transmissions > 1U,
        record.sacked,
        record.lost,
        record.tlp_probe,
        record.loss_episodes,
    };
}

inline std::int64_t RackSack::Mapper::unwrap(Seq32 value) const noexcept {
    const Seq32 forward = static_cast<Seq32>(value - anchor32_);
    if (forward < 0x80000000U) {
        return anchor64_ + static_cast<std::int64_t>(forward);
    }
    const std::uint64_t backward =
        0x100000000ULL - static_cast<std::uint64_t>(forward);
    return anchor64_ - static_cast<std::int64_t>(backward);
}

inline Seq32 RackSack::Mapper::wrap(std::int64_t value) const noexcept {
    const std::int64_t delta = value - anchor64_;
    const Seq32 offset =
        static_cast<Seq32>(static_cast<std::uint64_t>(delta));
    return static_cast<Seq32>(anchor32_ + offset);
}

inline bool RackSack::Mapper::advance(Seq32 value) noexcept {
    if (value == anchor32_) {
        return true;
    }
    const Seq32 forward = static_cast<Seq32>(value - anchor32_);
    if (forward >= 0x80000000U) {
        return false;
    }
    anchor64_ += static_cast<std::int64_t>(forward);
    anchor32_ = value;
    return true;
}

}  // namespace rack_sack

#endif  // RACK_SACK_RACK_SACK_IMPL_HPP
