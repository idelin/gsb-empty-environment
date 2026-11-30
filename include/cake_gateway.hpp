#ifndef CAKE_GATEWAY_HPP
#define CAKE_GATEWAY_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cake {

using Timestamp = std::int64_t;

inline constexpr std::size_t kSetWays = 8;
inline constexpr std::uint8_t kUdpProtocol = 17;

enum class EcnCodepoint : std::uint8_t {
    NotEct = 0,
    Ect1 = 1,
    Ect0 = 2,
    Ce = 3,
};

inline bool ecn_capable(EcnCodepoint codepoint) noexcept {
    return codepoint != EcnCodepoint::NotEct;
}

struct FlowKey {
    std::array<std::uint8_t, 16> src_address{};
    std::array<std::uint8_t, 16> dst_address{};
    std::uint16_t src_port = 0;
    std::uint16_t dst_port = 0;
    std::uint8_t protocol = 0;
    std::uint8_t address_family = 4;

    static FlowKey ipv4(const std::array<std::uint8_t, 4>& src,
                        const std::array<std::uint8_t, 4>& dst,
                        std::uint16_t src_port,
                        std::uint16_t dst_port,
                        std::uint8_t protocol) noexcept {
        FlowKey key;
        key.src_address[0] = src[0];
        key.src_address[1] = src[1];
        key.src_address[2] = src[2];
        key.src_address[3] = src[3];
        key.dst_address[0] = dst[0];
        key.dst_address[1] = dst[1];
        key.dst_address[2] = dst[2];
        key.dst_address[3] = dst[3];
        key.src_port = src_port;
        key.dst_port = dst_port;
        key.protocol = protocol;
        key.address_family = 4;
        return key;
    }
};

inline bool operator==(const FlowKey& lhs, const FlowKey& rhs) noexcept {
    return lhs.src_address == rhs.src_address &&
           lhs.dst_address == rhs.dst_address &&
           lhs.src_port == rhs.src_port &&
           lhs.dst_port == rhs.dst_port &&
           lhs.protocol == rhs.protocol &&
           lhs.address_family == rhs.address_family;
}

inline bool operator!=(const FlowKey& lhs, const FlowKey& rhs) noexcept {
    return !(lhs == rhs);
}

namespace detail {

inline std::uint64_t mix64(std::uint64_t value) noexcept {
    value ^= value >> 30U;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27U;
    value *= 0x94d049bb133111ebULL;
    value ^= value >> 31U;
    return value;
}

inline std::uint64_t mix_key(const FlowKey& key) noexcept {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const std::uint8_t byte : key.src_address) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 0x100000001b3ULL;
    }
    for (const std::uint8_t byte : key.dst_address) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 0x100000001b3ULL;
    }
    hash ^= static_cast<std::uint64_t>(key.src_port);
    hash *= 0x100000001b3ULL;
    hash ^= static_cast<std::uint64_t>(key.dst_port);
    hash *= 0x100000001b3ULL;
    hash ^= static_cast<std::uint64_t>(key.protocol);
    hash *= 0x100000001b3ULL;
    hash ^= static_cast<std::uint64_t>(key.address_family);
    return mix64(hash);
}

}  // namespace detail

struct FlowKeyHash {
    std::size_t operator()(const FlowKey& key) const noexcept {
        return static_cast<std::size_t>(detail::mix_key(key));
    }
};

struct Packet {
    std::uint64_t id = 0;
    std::uint32_t bytes = 0;
    EcnCodepoint ecn = EcnCodepoint::NotEct;
};

struct CobaltConfig {
    Timestamp target_ns = 5'000'000;
    Timestamp interval_ns = 100'000'000;
};

struct BlueConfig {
    double increment = 1.0 / 32.0;
    double decrement = 1.0 / 32.0;
    double max_probability = 1.0;
    Timestamp freeze_time_ns = 1'000'000'000;
};

struct DrrConfig {
    std::int64_t quantum = 3'000;
};

struct GatewayConfig {
    std::size_t set_count = 1'024;
    std::uint64_t max_total_bytes = 4ULL * 1024ULL * 1024ULL;
    std::uint64_t max_total_packets = 8'192;
    CobaltConfig cobalt;
    BlueConfig blue;
    DrrConfig drr;
    std::uint64_t random_seed = 0x6a09e667f3bcc909ULL;
};

enum class FlowLane : std::uint8_t {
    Inactive = 0,
    NewFlows = 1,
    OldFlows = 2,
};

enum class EnqueueStatus : std::uint8_t {
    Enqueued,
    DroppedBlue,
    RejectedCapacity,
    InvalidPacket,
};

struct EnqueueResult {
    EnqueueStatus status = EnqueueStatus::Enqueued;
    bool replaced_table_entry = false;
    std::uint64_t overflow_dropped_packets = 0;
    std::uint64_t overflow_dropped_bytes = 0;
    std::uint64_t classification_dropped_packets = 0;
    std::uint64_t classification_dropped_bytes = 0;
    std::size_t queue_packets_after = 0;
};

enum class DequeueStatus : std::uint8_t {
    Empty = 0,
    Delivered = 1,
    CongestionMarked = 2,
    Dropped = 3,
};

enum class DropReason : std::uint8_t {
    None = 0,
    Cobalt = 1,
    Blue = 2,
    FattestFlowHead = 3,
    ClassificationEviction = 4,
    Capacity = 5,
};

struct DequeueResult {
    DequeueStatus status = DequeueStatus::Empty;
    std::optional<Packet> packet;
    std::optional<FlowKey> flow;
    DropReason drop_reason = DropReason::None;
};

struct FlowStats {
    FlowLane lane = FlowLane::Inactive;
    std::size_t queue_packets = 0;
    std::uint64_t queue_bytes = 0;
    std::int64_t deficit = 0;
    Timestamp oldest_enqueue_ns = -1;
    std::uint64_t oldest_packet_id = 0;
    std::uint32_t cobalt_count = 0;
    bool cobalt_dropping = false;
    double blue_drop_probability = 0.0;
    std::uint64_t enqueued_packets = 0;
    std::uint64_t enqueued_bytes = 0;
    std::uint64_t delivered_packets = 0;
    std::uint64_t delivered_bytes = 0;
    std::uint64_t cobalt_marks = 0;
    std::uint64_t cobalt_drops = 0;
    std::uint64_t blue_drops = 0;
    std::uint64_t overflow_head_drops = 0;
    std::uint64_t classification_drops = 0;
};

struct GatewayStats {
    std::uint64_t enqueued_packets = 0;
    std::uint64_t enqueued_bytes = 0;
    std::uint64_t delivered_packets = 0;
    std::uint64_t delivered_bytes = 0;
    std::uint64_t dropped_packets = 0;
    std::uint64_t dropped_bytes = 0;
    std::uint64_t cobalt_ce_marks = 0;
    std::uint64_t cobalt_drops = 0;
    std::uint64_t blue_drops = 0;
    std::uint64_t fattest_head_drops = 0;
    std::uint64_t capacity_drops = 0;
    std::uint64_t classifier_misses = 0;
    std::uint64_t classifier_hits = 0;
    std::uint64_t classifier_replacements = 0;
    std::uint64_t classifier_evictions = 0;
    std::uint64_t classifier_evicted_packets = 0;
    std::uint64_t classifier_evicted_bytes = 0;
};

class CobaltBlue {
public:
    struct Verdict {
        bool drop = false;
        bool mark_ce = false;
    };

    explicit CobaltBlue(CobaltConfig cobalt = {},
                        BlueConfig blue = {},
                        std::uint64_t random_seed = 0x510e527fade682d1ULL)
        : cobalt_(cobalt), blue_(blue), random_state_(random_seed) {
        validate(cobalt_, blue_);
        if (random_state_ == 0) {
            random_state_ = 0x510e527fade682d1ULL;
        }
    }

    Verdict evaluate(Timestamp now_ns,
                     Timestamp enqueue_ns,
                     bool packet_is_ecn_capable) noexcept {
        tick(now_ns);
        const Timestamp sojourn_ns =
            now_ns > enqueue_ns ? now_ns - enqueue_ns : 0;
        Verdict verdict;

        if (sojourn_ns < cobalt_.target_ns) {
            above_target_ = false;
            if (dropping_) {
                dropping_ = false;
                if (count_ > 1U) {
                    count_ = (count_ + 1U) / 2U;
                }
                count_decay_next_ns_ = saturating_add(now_ns, cobalt_.interval_ns);
            }
            return verdict;
        }

        if (!above_target_) {
            above_target_ = true;
            above_since_ns_ = now_ns;
        }

        bool action_due = false;
        if (!dropping_) {
            if (now_ns - above_since_ns_ >= cobalt_.interval_ns) {
                dropping_ = true;
                if (count_ == 0U) {
                    count_ = 1U;
                }
                action_due = true;
            }
        } else if (now_ns >= drop_next_ns_) {
            if (count_ < std::numeric_limits<std::uint32_t>::max()) {
                ++count_;
            }
            action_due = true;
        }

        if (!action_due) {
            return verdict;
        }

        schedule_next(now_ns);
        if (packet_is_ecn_capable) {
            verdict.mark_ce = true;
        } else {
            verdict.drop = true;
        }
        return verdict;
    }

    void tick(Timestamp now_ns) noexcept {
        decay_blue_if_idle(now_ns);
        if (!dropping_ && count_decay_next_ns_ >= 0 &&
            now_ns >= count_decay_next_ns_) {
            const Timestamp periods =
                (now_ns - count_decay_next_ns_) / cobalt_.interval_ns + 1;
            for (Timestamp i = 0; i < periods && count_ > 1U; ++i) {
                count_ = (count_ + 1U) / 2U;
            }
            count_decay_next_ns_ =
                saturating_add(count_decay_next_ns_,
                               periods * cobalt_.interval_ns);
            if (count_ <= 1U) {
                count_decay_next_ns_ = -1;
            }
        }
    }

    void on_enqueue(Timestamp now_ns) noexcept {
        tick(now_ns);
        empty_since_ns_ = -1;
    }

    void on_queue_empty(Timestamp now_ns) noexcept {
        if (empty_since_ns_ < 0) {
            empty_since_ns_ = now_ns;
        }
        tick(now_ns);
    }

    void on_overflow(Timestamp now_ns) noexcept {
        tick(now_ns);
        p_drop_ = std::min(blue_.max_probability, p_drop_ + blue_.increment);
        if (p_drop_ < 0.0) {
            p_drop_ = 0.0;
        }
    }

    bool should_blue_drop(Timestamp now_ns,
                          bool packet_is_ecn_capable,
                          bool is_udp) noexcept {
        tick(now_ns);
        if (!is_udp || packet_is_ecn_capable || p_drop_ <= 0.0) {
            return false;
        }
        return uniform01() < p_drop_;
    }

    std::uint32_t cobalt_count() const noexcept {
        return count_;
    }

    bool cobalt_dropping() const noexcept {
        return dropping_;
    }

    double blue_drop_probability() const noexcept {
        return p_drop_;
    }

private:
    static Timestamp saturating_add(Timestamp lhs, Timestamp rhs) noexcept {
        if (rhs > 0 &&
            lhs > std::numeric_limits<Timestamp>::max() - rhs) {
            return std::numeric_limits<Timestamp>::max();
        }
        return lhs + rhs;
    }

    static void validate(const CobaltConfig& cobalt, const BlueConfig& blue) {
        if (cobalt.target_ns <= 0 || cobalt.interval_ns <= 0) {
            throw std::invalid_argument(
                "COBALT target and interval must be positive");
        }
        if (!std::isfinite(blue.increment) || blue.increment < 0.0 ||
            !std::isfinite(blue.decrement) || blue.decrement < 0.0 ||
            !std::isfinite(blue.max_probability) ||
            blue.max_probability < 0.0 || blue.max_probability > 1.0 ||
            blue.freeze_time_ns <= 0) {
            throw std::invalid_argument("invalid BLUE configuration");
        }
    }

    void schedule_next(Timestamp now_ns) noexcept {
        const double divisor = std::sqrt(static_cast<double>(count_));
        const double spacing =
            static_cast<double>(cobalt_.interval_ns) / divisor;
        const Timestamp spacing_ns =
            std::max<Timestamp>(1, static_cast<Timestamp>(spacing));
        drop_next_ns_ = saturating_add(now_ns, spacing_ns);
        count_decay_next_ns_ = -1;
    }

    void decay_blue_if_idle(Timestamp now_ns) noexcept {
        if (empty_since_ns_ < 0 || p_drop_ <= 0.0 ||
            now_ns - empty_since_ns_ < blue_.freeze_time_ns) {
            return;
        }
        const Timestamp periods =
            (now_ns - empty_since_ns_) / blue_.freeze_time_ns;
        p_drop_ = std::max(0.0, p_drop_ -
                                    static_cast<double>(periods) *
                                        blue_.decrement);
        empty_since_ns_ = saturating_add(
            empty_since_ns_, periods * blue_.freeze_time_ns);
    }

    double uniform01() noexcept {
        random_state_ ^= random_state_ >> 12U;
        random_state_ ^= random_state_ << 25U;
        random_state_ ^= random_state_ >> 27U;
        const std::uint64_t value = random_state_ * 0x2545f4914f6cdd1dULL;
        return static_cast<double>(value >> 11U) *
               (1.0 / 9007199254740992.0);
    }

    CobaltConfig cobalt_;
    BlueConfig blue_;
    std::uint64_t random_state_;
    Timestamp above_since_ns_ = 0;
    Timestamp drop_next_ns_ = 0;
    Timestamp count_decay_next_ns_ = -1;
    Timestamp empty_since_ns_ = -1;
    std::uint32_t count_ = 0;
    double p_drop_ = 0.0;
    bool above_target_ = false;
    bool dropping_ = false;
};

class CakeGateway {
public:
    explicit CakeGateway(GatewayConfig config = {})
        : config_(std::move(config)) {
        validate_config(config_);
        table_.resize(config_.set_count);
    }

    CakeGateway(const CakeGateway&) = delete;
    CakeGateway& operator=(const CakeGateway&) = delete;
    CakeGateway(CakeGateway&&) = delete;
    CakeGateway& operator=(CakeGateway&&) = delete;

    EnqueueResult enqueue(const FlowKey& key,
                          Packet packet,
                          Timestamp now_ns) {
        EnqueueResult result;
        if (now_ns < 0 || packet.bytes == 0U) {
            result.status = EnqueueStatus::InvalidPacket;
            return result;
        }

        const std::uint64_t packet_bytes =
            static_cast<std::uint64_t>(packet.bytes);
        if (packet_bytes > config_.max_total_bytes ||
            config_.max_total_packets == 0U) {
            result.status = EnqueueStatus::RejectedCapacity;
            ++stats_.capacity_drops;
            ++stats_.dropped_packets;
            stats_.dropped_bytes += packet_bytes;
            return result;
        }

        Flow* flow = find_or_create_flow(key, now_ns, result);
        if (flow->aqm.should_blue_drop(
                now_ns, ecn_capable(packet.ecn), key.protocol == kUdpProtocol)) {
            ++stats_.blue_drops;
            ++stats_.dropped_packets;
            stats_.dropped_bytes += packet_bytes;
            ++flow->blue_drops;
            result.status = EnqueueStatus::DroppedBlue;
            result.queue_packets_after = flow->queue.size();
            return result;
        }

        make_room_for(now_ns, packet_bytes, result);
        if (!has_room_for(packet_bytes)) {
            result.status = EnqueueStatus::RejectedCapacity;
            ++stats_.capacity_drops;
            ++stats_.dropped_packets;
            stats_.dropped_bytes += packet_bytes;
            return result;
        }

        const bool was_empty = flow->queue.empty();
        if (was_empty && flow->lane == FlowLane::Inactive) {
            activate_flow(flow);
        }

        flow->queue.push_back(QueuedPacket{packet, now_ns, packet_sequence_++});
        flow->bytes += packet_bytes;
        total_packets_ += 1U;
        total_bytes_ += packet_bytes;
        ++flow->enqueued_packets;
        flow->enqueued_bytes += packet_bytes;
        flow->aqm.on_enqueue(now_ns);

        ++stats_.enqueued_packets;
        stats_.enqueued_bytes += packet_bytes;
        result.status = EnqueueStatus::Enqueued;
        result.queue_packets_after = flow->queue.size();
        return result;
    }

    DequeueResult dequeue(Timestamp now_ns) {
        DequeueResult result;
        if (now_ns < 0) {
            throw std::invalid_argument("timestamp must be non-negative");
        }

        Flow* flow = new_head_ != nullptr ? new_head_ : old_head_;
        if (flow == nullptr) {
            return result;
        }
        if (flow->queue.empty()) {
            deactivate_flow(flow, now_ns);
            return result;
        }

        QueuedPacket queued = std::move(flow->queue.front());
        flow->queue.pop_front();
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(queued.packet.bytes);
        flow->bytes -= bytes;
        total_packets_ -= 1U;
        total_bytes_ -= bytes;

        const CobaltBlue::Verdict verdict =
            flow->aqm.evaluate(now_ns,
                               queued.enqueue_ns,
                               ecn_capable(queued.packet.ecn));
        result.flow = flow->key;

        if (verdict.drop) {
            result.status = DequeueStatus::Dropped;
            result.drop_reason = DropReason::Cobalt;
            ++stats_.dropped_packets;
            stats_.dropped_bytes += bytes;
            ++stats_.cobalt_drops;
            ++flow->cobalt_drops;
        } else {
            if (verdict.mark_ce) {
                queued.packet.ecn = EcnCodepoint::Ce;
                result.status = DequeueStatus::CongestionMarked;
                ++stats_.cobalt_ce_marks;
                ++flow->cobalt_marks;
            } else {
                result.status = DequeueStatus::Delivered;
            }
            result.packet = queued.packet;
            ++stats_.delivered_packets;
            stats_.delivered_bytes += bytes;
            ++flow->delivered_packets;
            flow->delivered_bytes += bytes;
        }

        flow->deficit -= static_cast<std::int64_t>(queued.packet.bytes);
        if (flow->queue.empty()) {
            deactivate_flow(flow, now_ns);
        } else if (flow->deficit <= 0) {
            flow->deficit += config_.drr.quantum;
            if (flow->lane == FlowLane::NewFlows) {
                move_new_to_old(flow);
            } else {
                move_old_to_tail(flow);
            }
        }
        return result;
    }

    void tick(Timestamp now_ns) {
        if (now_ns < 0) {
            throw std::invalid_argument("timestamp must be non-negative");
        }
        for (auto& entry : flows_) {
            entry.second->aqm.tick(now_ns);
        }
    }

    std::optional<FlowStats> flow_stats(const FlowKey& key) const {
        const auto iterator = flows_.find(key);
        if (iterator == flows_.end()) {
            return std::nullopt;
        }
        const Flow& flow = *iterator->second;
        FlowStats stats;
        stats.lane = flow.lane;
        stats.queue_packets = flow.queue.size();
        stats.queue_bytes = flow.bytes;
        stats.deficit = flow.deficit;
        stats.oldest_enqueue_ns =
            flow.queue.empty() ? -1 : flow.queue.front().enqueue_ns;
        stats.oldest_packet_id =
            flow.queue.empty() ? 0U : flow.queue.front().packet.id;
        stats.cobalt_count = flow.aqm.cobalt_count();
        stats.cobalt_dropping = flow.aqm.cobalt_dropping();
        stats.blue_drop_probability = flow.aqm.blue_drop_probability();
        stats.enqueued_packets = flow.enqueued_packets;
        stats.enqueued_bytes = flow.enqueued_bytes;
        stats.delivered_packets = flow.delivered_packets;
        stats.delivered_bytes = flow.delivered_bytes;
        stats.cobalt_marks = flow.cobalt_marks;
        stats.cobalt_drops = flow.cobalt_drops;
        stats.blue_drops = flow.blue_drops;
        stats.overflow_head_drops = flow.overflow_head_drops;
        stats.classification_drops = flow.classification_drops;
        return stats;
    }

    const GatewayStats& stats() const noexcept {
        return stats_;
    }

    std::size_t set_count() const noexcept {
        return config_.set_count;
    }

    static constexpr std::size_t way_count() noexcept {
        return kSetWays;
    }

    std::size_t hash_key(const FlowKey& key) const noexcept {
        return static_cast<std::size_t>(detail::mix_key(key));
    }

    std::size_t set_index(const FlowKey& key) const noexcept {
        return hash_key(key) % config_.set_count;
    }

    std::size_t set_usage(std::size_t set_index_value) const {
        if (set_index_value >= table_.size()) {
            throw std::out_of_range("set index out of range");
        }
        std::size_t used = 0;
        for (const Slot& slot : table_[set_index_value]) {
            if (slot.flow != nullptr) {
                ++used;
            }
        }
        return used;
    }

    std::size_t flow_count() const noexcept {
        return flows_.size();
    }

    std::size_t active_flow_count() const noexcept {
        return active_flow_count_;
    }

    std::size_t new_flow_count() const noexcept {
        return new_flow_count_;
    }

    std::size_t old_flow_count() const noexcept {
        return old_flow_count_;
    }

    std::uint64_t queued_packets() const noexcept {
        return total_packets_;
    }

    std::uint64_t queued_bytes() const noexcept {
        return total_bytes_;
    }

private:
    struct QueuedPacket {
        Packet packet;
        Timestamp enqueue_ns = 0;
        std::uint64_t sequence = 0;
    };

    struct Flow {
        Flow(const FlowKey& flow_key,
             std::uint64_t flow_serial,
             const GatewayConfig& config,
             std::uint64_t seed)
            : key(flow_key),
              serial(flow_serial),
              aqm(config.cobalt, config.blue, seed) {}

        FlowKey key;
        std::uint64_t serial = 0;
        std::deque<QueuedPacket> queue;
        std::uint64_t bytes = 0;
        std::int64_t deficit = 0;
        std::uint64_t last_used = 0;
        FlowLane lane = FlowLane::Inactive;
        Flow* previous = nullptr;
        Flow* next = nullptr;
        CobaltBlue aqm;
        std::uint64_t enqueued_packets = 0;
        std::uint64_t enqueued_bytes = 0;
        std::uint64_t delivered_packets = 0;
        std::uint64_t delivered_bytes = 0;
        std::uint64_t cobalt_marks = 0;
        std::uint64_t cobalt_drops = 0;
        std::uint64_t blue_drops = 0;
        std::uint64_t overflow_head_drops = 0;
        std::uint64_t classification_drops = 0;
    };

    struct Slot {
        Flow* flow = nullptr;
        std::uint64_t last_used = 0;
    };

    static void validate_config(const GatewayConfig& config) {
        if (config.set_count == 0U || config.drr.quantum <= 0) {
            throw std::invalid_argument(
                "set_count and DRR quantum must be positive");
        }
        if (config.max_total_bytes == 0U ||
            config.max_total_packets == 0U) {
            throw std::invalid_argument(
                "global byte and packet limits must be positive");
        }
        if (config.cobalt.target_ns <= 0 || config.cobalt.interval_ns <= 0) {
            throw std::invalid_argument(
                "COBALT target and interval must be positive");
        }
        if (!std::isfinite(config.blue.increment) ||
            config.blue.increment < 0.0 ||
            !std::isfinite(config.blue.decrement) ||
            config.blue.decrement < 0.0 ||
            !std::isfinite(config.blue.max_probability) ||
            config.blue.max_probability < 0.0 ||
            config.blue.max_probability > 1.0 ||
            config.blue.freeze_time_ns <= 0) {
            throw std::invalid_argument("invalid BLUE configuration");
        }
    }

    Flow* find_or_create_flow(const FlowKey& key,
                              Timestamp now_ns,
                              EnqueueResult& result) {
        const std::size_t index = set_index(key);
        auto& slots = table_[index];

        for (Slot& slot : slots) {
            if (slot.flow != nullptr && slot.flow->key == key) {
                ++classifier_clock_;
                slot.last_used = classifier_clock_;
                slot.flow->last_used = classifier_clock_;
                ++stats_.classifier_hits;
                return slot.flow;
            }
        }

        ++stats_.classifier_misses;
        Slot* destination = nullptr;
        for (Slot& slot : slots) {
            if (slot.flow == nullptr) {
                destination = &slot;
                break;
            }
        }

        if (destination == nullptr) {
            Slot* oldest_idle = nullptr;
            for (Slot& slot : slots) {
                if (slot.flow->lane == FlowLane::Inactive &&
                    (oldest_idle == nullptr ||
                     slot.last_used < oldest_idle->last_used)) {
                    oldest_idle = &slot;
                }
            }
            if (oldest_idle != nullptr) {
                destination = oldest_idle;
            } else {
                destination = &slots[0];
                for (Slot& slot : slots) {
                    if (slot.last_used < destination->last_used) {
                        destination = &slot;
                    }
                }
            }
        }

        if (destination->flow != nullptr) {
            result.replaced_table_entry = true;
            result.classification_dropped_packets +=
                static_cast<std::uint64_t>(destination->flow->queue.size());
            result.classification_dropped_bytes += destination->flow->bytes;
            evict_classified_flow(destination->flow, now_ns);
            ++stats_.classifier_replacements;
        }

        const std::uint64_t flow_serial = ++flow_serial_;
        const std::uint64_t seed =
            detail::mix64(config_.random_seed ^ hash_key(key) ^
                          (flow_serial * 0x9e3779b97f4a7c15ULL));
        auto owned = std::make_unique<Flow>(key, flow_serial, config_, seed);
        Flow* flow = owned.get();
        flows_.emplace(key, std::move(owned));
        ++classifier_clock_;
        flow->last_used = classifier_clock_;
        destination->flow = flow;
        destination->last_used = classifier_clock_;
        return flow;
    }

    void evict_classified_flow(Flow* flow, Timestamp now_ns) {
        std::uint64_t dropped = 0;
        std::uint64_t dropped_bytes = 0;
        while (!flow->queue.empty()) {
            const QueuedPacket& queued = flow->queue.front();
            ++dropped;
            dropped_bytes +=
                static_cast<std::uint64_t>(queued.packet.bytes);
            flow->queue.pop_front();
        }
        flow->bytes = 0;
        total_packets_ -= dropped;
        total_bytes_ -= dropped_bytes;
        stats_.dropped_packets += dropped;
        stats_.dropped_bytes += dropped_bytes;
        stats_.classifier_evictions += dropped > 0U ? 1U : 0U;
        stats_.classifier_evicted_packets += dropped;
        stats_.classifier_evicted_bytes += dropped_bytes;
        flow->classification_drops += dropped;

        scheduler_unlink(flow);
        flow->aqm.on_queue_empty(now_ns);
        const auto iterator = flows_.find(flow->key);
        if (iterator != flows_.end()) {
            flows_.erase(iterator);
        }
    }

    void make_room_for(Timestamp now_ns,
                       std::uint64_t packet_bytes,
                       EnqueueResult& result) {
        while (!has_room_for(packet_bytes)) {
            if (total_packets_ == 0U) {
                break;
            }
            const std::uint64_t evicted = evict_fattest_head(now_ns);
            if (evicted == 0U) {
                break;
            }
            result.overflow_dropped_packets += 1U;
            result.overflow_dropped_bytes += evicted;
        }
    }

    bool has_room_for(std::uint64_t packet_bytes) const noexcept {
        return packet_bytes <= config_.max_total_bytes &&
               total_packets_ < config_.max_total_packets &&
               total_bytes_ <= config_.max_total_bytes - packet_bytes;
    }

    std::uint64_t evict_fattest_head(Timestamp now_ns) {
        Flow* fattest = nullptr;
        for (auto& entry : flows_) {
            Flow* candidate = entry.second.get();
            if (candidate->bytes == 0U) {
                continue;
            }
            if (fattest == nullptr ||
                candidate->bytes > fattest->bytes ||
                (candidate->bytes == fattest->bytes &&
                 candidate->queue.size() > fattest->queue.size()) ||
                (candidate->bytes == fattest->bytes &&
                 candidate->queue.size() == fattest->queue.size() &&
                 candidate->serial < fattest->serial)) {
                fattest = candidate;
            }
        }
        if (fattest == nullptr || fattest->queue.empty()) {
            return 0U;
        }

        const QueuedPacket& queued = fattest->queue.front();
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(queued.packet.bytes);
        fattest->queue.pop_front();
        fattest->bytes -= bytes;
        total_packets_ -= 1U;
        total_bytes_ -= bytes;
        ++stats_.dropped_packets;
        stats_.dropped_bytes += bytes;
        ++stats_.fattest_head_drops;
        ++fattest->overflow_head_drops;
        fattest->aqm.on_overflow(now_ns);
        if (fattest->queue.empty()) {
            deactivate_flow(fattest, now_ns);
        }
        return bytes;
    }

    void activate_flow(Flow* flow) noexcept {
        flow->deficit = config_.drr.quantum;
        scheduler_push_new(flow);
    }

    void deactivate_flow(Flow* flow, Timestamp now_ns) noexcept {
        const bool was_active = flow->lane != FlowLane::Inactive;
        scheduler_unlink(flow);
        if (was_active) {
            flow->aqm.on_queue_empty(now_ns);
        }
    }

    void scheduler_push_new(Flow* flow) noexcept {
        flow->lane = FlowLane::NewFlows;
        flow->previous = new_tail_;
        flow->next = nullptr;
        if (new_tail_ != nullptr) {
            new_tail_->next = flow;
        } else {
            new_head_ = flow;
        }
        new_tail_ = flow;
        ++new_flow_count_;
        ++active_flow_count_;
    }

    void scheduler_push_old(Flow* flow) noexcept {
        flow->lane = FlowLane::OldFlows;
        flow->previous = old_tail_;
        flow->next = nullptr;
        if (old_tail_ != nullptr) {
            old_tail_->next = flow;
        } else {
            old_head_ = flow;
        }
        old_tail_ = flow;
        ++old_flow_count_;
        ++active_flow_count_;
    }

    void scheduler_unlink(Flow* flow) noexcept {
        if (flow->lane == FlowLane::Inactive) {
            return;
        }

        if (flow->lane == FlowLane::NewFlows) {
            if (flow->previous != nullptr) {
                flow->previous->next = flow->next;
            } else {
                new_head_ = flow->next;
            }
            if (flow->next != nullptr) {
                flow->next->previous = flow->previous;
            } else {
                new_tail_ = flow->previous;
            }
            --new_flow_count_;
        } else {
            if (flow->previous != nullptr) {
                flow->previous->next = flow->next;
            } else {
                old_head_ = flow->next;
            }
            if (flow->next != nullptr) {
                flow->next->previous = flow->previous;
            } else {
                old_tail_ = flow->previous;
            }
            --old_flow_count_;
        }

        flow->previous = nullptr;
        flow->next = nullptr;
        flow->lane = FlowLane::Inactive;
        --active_flow_count_;
    }

    void move_new_to_old(Flow* flow) noexcept {
        scheduler_unlink(flow);
        scheduler_push_old(flow);
    }

    void move_old_to_tail(Flow* flow) noexcept {
        if (old_tail_ == flow) {
            return;
        }
        scheduler_unlink(flow);
        scheduler_push_old(flow);
    }

    GatewayConfig config_;
    std::vector<std::array<Slot, kSetWays>> table_;
    std::unordered_map<FlowKey, std::unique_ptr<Flow>, FlowKeyHash> flows_;

    Flow* new_head_ = nullptr;
    Flow* new_tail_ = nullptr;
    Flow* old_head_ = nullptr;
    Flow* old_tail_ = nullptr;

    std::size_t active_flow_count_ = 0;
    std::size_t new_flow_count_ = 0;
    std::size_t old_flow_count_ = 0;
    std::uint64_t total_packets_ = 0;
    std::uint64_t total_bytes_ = 0;
    std::uint64_t classifier_clock_ = 0;
    std::uint64_t flow_serial_ = 0;
    std::uint64_t packet_sequence_ = 0;
    GatewayStats stats_;
};

inline const char* version() noexcept {
    return "1.0.0";
}

}  // namespace cake

#endif  // CAKE_GATEWAY_HPP
