#ifndef RACK_SACK_RACK_SACK_HPP
#define RACK_SACK_RACK_SACK_HPP

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace rack_sack {

using Seq32 = std::uint32_t;
using Duration = std::chrono::nanoseconds;
using TimePoint = std::chrono::steady_clock::time_point;

const char* version() noexcept;

namespace seq {

// Sequence comparisons are valid while the distance between the operands is
// less than 2^31, which is the TCP window limit assumed by this component.
inline bool before(Seq32 lhs, Seq32 rhs) noexcept {
    return lhs != rhs && static_cast<Seq32>(rhs - lhs) < 0x80000000U;
}

inline bool before_equal(Seq32 lhs, Seq32 rhs) noexcept {
    return !before(rhs, lhs);
}

inline bool after(Seq32 lhs, Seq32 rhs) noexcept {
    return before(rhs, lhs);
}

inline bool after_equal(Seq32 lhs, Seq32 rhs) noexcept {
    return !before(lhs, rhs);
}

inline Seq32 distance(Seq32 from, Seq32 to) noexcept {
    return static_cast<Seq32>(to - from);
}

inline Seq32 add(Seq32 base, Seq32 length) noexcept {
    return static_cast<Seq32>(base + length);
}

inline bool in_range(Seq32 value, Seq32 start, Seq32 end) noexcept {
    return before_equal(start, end) && before_equal(start, value) &&
           before(value, end);
}

inline bool valid_range(Seq32 start, Seq32 end) noexcept {
    return start != end && distance(start, end) < 0x80000000U;
}

}  // namespace seq

struct SackBlock {
    Seq32 left{0};
    Seq32 right{0};
};

struct SeqRange {
    Seq32 start{0};
    Seq32 end{0};
};

struct SackOption {
    std::array<SackBlock, 4> blocks{};
    std::uint8_t count{0};
    bool malformed{false};
};

// Parses the complete TCP SACK option, including the kind and length bytes.
SackOption parse_sack_option(const std::uint8_t* data,
                             std::size_t length) noexcept;

// Parses only the transparent option bytes (pairs of 32-bit SACK edges).
SackOption parse_sack_blocks(const std::uint8_t* data,
                             std::size_t length) noexcept;

bool range_contains(const SackBlock& outer, const SackBlock& inner) noexcept;

// RFC 2883: the first SACK block is a D-SACK block when it starts below the
// cumulative ACK, or when the second block completely contains the first.
bool is_dsack(const SackOption& option, Seq32 snd_una) noexcept;

// True when the first block is a D-SACK block and fully covers the supplied
// sequence range.
bool dsack_confirms(const SackOption& option, Seq32 snd_una, Seq32 start,
                    Seq32 end) noexcept;

enum class SackUpdate : std::uint8_t {
    Preserve,
    Replace,
};

struct SackApplyResult {
    bool malformed{false};
    bool dsack{false};
    std::uint64_t newly_sacked_bytes{0};
    std::vector<SeqRange> newly_sacked;
    std::vector<SeqRange> cleared;
};

class Scoreboard {
public:
    explicit Scoreboard(Seq32 snd_una = 0) noexcept;

    void reset(Seq32 snd_una) noexcept;
    bool advance(Seq32 new_snd_una) noexcept;

    Seq32 snd_una() const noexcept { return snd_una_; }

    bool insert(Seq32 start, Seq32 end) noexcept;
    bool remove(Seq32 start, Seq32 end) noexcept;
    void clear() noexcept;

    bool is_sacked(Seq32 sequence) const noexcept;
    bool empty() const noexcept { return spans_.empty(); }
    std::size_t block_count() const noexcept { return spans_.size(); }
    std::uint64_t sacked_bytes() const noexcept;
    std::vector<SeqRange> blocks() const;

    std::optional<Seq32> highest_sacked() const noexcept;

    SackApplyResult apply(const SackOption& option,
                          SackUpdate update = SackUpdate::Replace) noexcept;

private:
    struct Span {
        std::int64_t start{0};
        std::int64_t end{0};
    };

    class Mapper {
    public:
        explicit Mapper(Seq32 anchor) noexcept : anchor32_(anchor) {}

        std::int64_t unwrap(Seq32 value) const noexcept;
        Seq32 wrap(std::int64_t value) const noexcept;
        bool advance(Seq32 value) noexcept;

    private:
        Seq32 anchor32_{0};
        std::int64_t anchor64_{0};
    };

    static void normalize(std::vector<Span>& spans);
    static std::uint64_t byte_count(const std::vector<Span>& spans) noexcept;
    static std::vector<Span> subtract(const std::vector<Span>& source,
                                      const std::vector<Span>& coverage);

    void insert_span(Span span);
    void remove_span(Span span) noexcept;
    std::optional<Span> span_at(std::int64_t position) const noexcept;

    Mapper mapper_;
    Seq32 snd_una_{0};
    std::vector<Span> spans_;
};

struct RackState {
    bool has_sample{false};
    TimePoint xmit_ts{};
    Seq32 end_seq{0};
    Duration rtt{0};
    Duration min_rtt{0};
    Duration srtt{0};
    Duration reo_wnd{0};
    bool has_min_rtt{false};
    bool has_srtt{false};
    std::uint32_t dsack_rounds{0};
};

enum class LossReason : std::uint8_t {
    TimeThreshold,
    PacketThreshold,
    Rto,
    TailLossProbe,
};

const char* to_string(LossReason reason) noexcept;

struct Retransmission {
    Seq32 seq{0};
    Seq32 length{0};
    LossReason reason{LossReason::TimeThreshold};
};

struct TlpProbe {
    Seq32 seq{0};
    Seq32 length{0};
    TimePoint timer_expiry{};
};

struct SegmentInfo {
    Seq32 seq{0};
    Seq32 length{0};
    TimePoint first_xmit_ts{};
    TimePoint last_xmit_ts{};
    std::uint32_t transmissions{0};
    bool retransmitted{false};
    bool sacked{false};
    bool lost{false};
    bool tlp_probe{false};
    std::uint32_t loss_episodes{0};
};

struct AckResult {
    bool valid{false};
    bool stale{false};
    bool duplicate{false};
    bool advanced{false};
    bool sack_valid{true};
    bool dsack{false};
    bool reneging{false};
    bool spurious_loss_recovery{false};
    bool spurious_tlp_recovery{false};
    bool tlp_recovered{false};
    Seq32 newly_acked{0};
    std::uint64_t newly_sacked{0};
    std::size_t sample_count{0};
    std::vector<Retransmission> lost;
    std::optional<TimePoint> next_reorder_timer;
    std::optional<TimePoint> next_tlp_timer;
};

struct Config {
    Duration initial_rto{std::chrono::seconds{1}};
    Duration tlp_min_timeout{std::chrono::milliseconds{10}};
    Duration wc_delack{std::chrono::milliseconds{200}};
    std::size_t reorder_threshold{3};
    bool replace_sack_on_report{true};
    bool detect_losses_on_ack{true};
};

class RackSack {
public:
    explicit RackSack(Seq32 initial_snd_una = 0, Config config = {});

    void reset(Seq32 snd_una);

    void on_send(Seq32 sequence, Seq32 length, TimePoint now);
    void on_retransmit(Seq32 sequence, Seq32 length, TimePoint now);

    AckResult on_ack(Seq32 snd_una, const SackOption& option, TimePoint now);
    AckResult on_ack(Seq32 snd_una, const std::uint8_t* option,
                     std::size_t length, TimePoint now);
    AckResult on_ack(Seq32 snd_una, const std::vector<SackBlock>& blocks,
                     TimePoint now);

    std::vector<Retransmission> detect_losses(TimePoint now);
    std::vector<Retransmission> on_rto(TimePoint now);
    std::optional<TlpProbe> on_tlp_timer(TimePoint now);

    Seq32 snd_una() const noexcept { return snd_una_; }
    Seq32 snd_nxt() const noexcept { return snd_nxt_; }
    const RackState& rack() const noexcept { return rack_; }
    const Scoreboard& scoreboard() const noexcept { return scoreboard_; }

    std::optional<SegmentInfo> segment_at(Seq32 sequence) const;
    std::vector<SegmentInfo> segments() const;
    std::size_t outstanding_segments() const noexcept;

    const std::deque<Retransmission>& retransmission_queue() const noexcept {
        return retransmissions_;
    }
    std::vector<Retransmission> take_retransmissions();

    std::optional<TimePoint> next_reorder_timer() const noexcept;
    std::optional<TimePoint> next_tlp_timer() const noexcept;
    std::optional<TimePoint> next_rto_timer() const noexcept;
    std::optional<TimePoint> next_wakeup() const noexcept;

private:
    struct Record {
        std::int64_t start{0};
        std::int64_t end{0};
        TimePoint first_xmit_ts{};
        TimePoint last_xmit_ts{};
        std::uint32_t transmissions{1};
        bool sacked{false};
        bool lost{false};
        bool tlp_probe{false};
        std::uint32_t loss_episodes{0};
    };

    struct Sample {
        TimePoint xmit_ts{};
        Seq32 end_seq{0};
        Duration rtt{0};
    };

    class Mapper {
    public:
        explicit Mapper(Seq32 anchor) noexcept : anchor32_(anchor) {}

        std::int64_t unwrap(Seq32 value) const noexcept;
        Seq32 wrap(std::int64_t value) const noexcept;
        bool advance(Seq32 value) noexcept;

    private:
        Seq32 anchor32_{0};
        std::int64_t anchor64_{0};
    };

    static bool sent_after(TimePoint lhs_ts, Seq32 lhs_end,
                           TimePoint rhs_ts, Seq32 rhs_end) noexcept;
    static Duration positive_elapsed(TimePoint now, TimePoint then) noexcept;

    void split_at(std::int64_t position);
    bool transmit(Seq32 sequence, Seq32 length, TimePoint now);

    void deliver_ack_range(std::int64_t end,
                           const std::optional<std::pair<std::int64_t,
                                                         std::int64_t>>& dsack,
                           TimePoint now, std::vector<Sample>& samples);
    void mark_sacked(const std::vector<SeqRange>& ranges,
                     const std::optional<std::pair<std::int64_t,
                                                   std::int64_t>>& dsack,
                     TimePoint now, std::vector<Sample>& samples);
    void mark_reneged(const std::vector<SeqRange>& ranges);

    void add_sample(const Record& record, bool dsack_confirmed, TimePoint now,
                    std::vector<Sample>& samples) const;
    void apply_samples(const std::vector<Sample>& samples, TimePoint now);
    void adapt_reo_window(TimePoint now);
    void recompute_reo_window() noexcept;

    std::optional<std::pair<std::int64_t, std::int64_t>> first_dsack_range(
        const SackOption& option, Seq32 snd_una) const noexcept;

    void purge_retransmissions(Seq32 start, Seq32 end);
    void queue_loss(Record& record, LossReason reason);
    std::optional<TlpProbe> make_tlp_probe(TimePoint now);
    void note_activity(TimePoint now);
    Duration tlp_timeout() const noexcept;
    SegmentInfo describe(const Record& record) const;

    Config config_;
    Mapper mapper_;
    Seq32 snd_una_{0};
    Seq32 snd_nxt_{0};
    std::int64_t highest_sent_{0};
    Scoreboard scoreboard_;
    RackState rack_;
    std::map<std::int64_t, Record> sent_;
    std::deque<Retransmission> retransmissions_;
    std::optional<std::pair<std::int64_t, std::int64_t>> tlp_probe_range_;
    std::optional<TimePoint> tlp_anchor_;
    std::optional<TimePoint> next_reorder_deadline_;
    std::optional<TimePoint> last_dsack_ts_;
    bool tlp_probe_active_{false};
};

}  // namespace rack_sack

#include "rack_sack_impl.hpp"

#endif  // RACK_SACK_RACK_SACK_HPP
