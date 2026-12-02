#include "tsn/psfp.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <unordered_map>
#include <utility>

namespace tsn
{
namespace psfp
{
namespace
{

constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint64_t kHalfRange = std::uint64_t{1} << 63;
constexpr std::uint64_t kNanosecondsPerSecond = 1000000000ULL;
constexpr std::uint64_t kBitsPerByte = 8;
constexpr std::uint64_t kTokenDenominator = kNanosecondsPerSecond * kBitsPerByte;

struct U128
{
    std::uint64_t hi;
    std::uint64_t lo;
};

U128 multiply_64x64(std::uint64_t lhs, std::uint64_t rhs) noexcept
{
    const std::uint64_t lhs_low = lhs & 0xffffffffULL;
    const std::uint64_t lhs_high = lhs >> 32;
    const std::uint64_t rhs_low = rhs & 0xffffffffULL;
    const std::uint64_t rhs_high = rhs >> 32;

    const std::uint64_t p00 = lhs_low * rhs_low;
    const std::uint64_t p01 = lhs_low * rhs_high;
    const std::uint64_t p10 = lhs_high * rhs_low;
    const std::uint64_t p11 = lhs_high * rhs_high;

    const std::uint64_t middle =
        (p00 >> 32) + (p01 & 0xffffffffULL) + (p10 & 0xffffffffULL);

    U128 result;
    result.lo = (middle << 32) | (p00 & 0xffffffffULL);
    result.hi = p11 + (p01 >> 32) + (p10 >> 32) + (middle >> 32);
    return result;
}

std::uint64_t divide_128_by_64(std::uint64_t hi,
                               std::uint64_t lo,
                               std::uint64_t divisor,
                               std::uint64_t* remainder) noexcept
{
    if (divisor == 0)
    {
        if (remainder != nullptr)
        {
            *remainder = 0;
        }
        return kMax;
    }

    // For this library the divisor is 8,000,000,000, i.e. much smaller than
    // 2^63. That keeps the remainder shift below safe for 64 bits.
    if (hi >= divisor)
    {
        if (remainder != nullptr)
        {
            *remainder = 0;
        }
        return kMax;
    }

    std::uint64_t quotient = 0;
    std::uint64_t rem = 0;

    for (int bit_index = 127; bit_index >= 0; --bit_index)
    {
        std::uint64_t bit = 0;
        if (bit_index >= 64)
        {
            bit = (hi >> (bit_index - 64)) & 1ULL;
        }
        else
        {
            bit = (lo >> bit_index) & 1ULL;
        }

        rem = (rem << 1) | bit;
        if (rem >= divisor)
        {
            rem -= divisor;
            if (bit_index < 64)
            {
                quotient |= (1ULL << bit_index);
            }
        }
    }

    if (remainder != nullptr)
    {
        *remainder = rem;
    }
    return quotient;
}

std::uint64_t saturating_add(std::uint64_t lhs, std::uint64_t rhs) noexcept
{
    if (lhs > kMax - rhs)
    {
        return kMax;
    }
    return lhs + rhs;
}

std::uint64_t refill_bytes(std::uint64_t elapsed_ns,
                           std::uint64_t rate_bps) noexcept
{
    if (elapsed_ns == 0 || rate_bps == 0)
    {
        return 0;
    }

    const U128 product = multiply_64x64(elapsed_ns, rate_bps);
    return divide_128_by_64(product.hi, product.lo, kTokenDenominator, nullptr);
}

// Modular timestamps are compared over the half-open range [0, 2^63). This
// handles 64-bit wrap without performing BaseTime + k * CycleTime.
bool time_reached(std::uint64_t now, std::uint64_t target) noexcept
{
    return (now - target) < kHalfRange;
}

bool fail(std::string* error, const char* message)
{
    if (error != nullptr)
    {
        *error = message;
    }
    return false;
}

template <typename Config>
bool has_entries(const Config& config) noexcept
{
    return !config.admin_gcl.empty();
}

bool validate_filter(const StreamFilterConfig& config, std::string* error)
{
    if (config.priority.has_value() && *config.priority > 7)
    {
        return fail(error, "stream filter priority must be in the range 0..7");
    }
    return true;
}

bool validate_gate(const StreamGateConfig& config, std::string* error)
{
    if (config.admin_cycle_time_ns == 0)
    {
        return fail(error, "gate cycle time must be greater than zero");
    }

    if (!has_entries(config))
    {
        return fail(error, "gate control list must not be empty");
    }

    std::uint64_t sum = 0;
    for (const GateControlEntry& entry : config.admin_gcl)
    {
        if (entry.gate_state != GateState::Closed &&
            entry.gate_state != GateState::Open)
        {
            return fail(error, "gate state must be Open or Closed");
        }
        if (entry.ipv > 7)
        {
            return fail(error, "gate IPV must be in the range 0..7");
        }
        if (entry.interval_ns == 0)
        {
            return fail(error, "gate interval must be greater than zero");
        }
        if (entry.interval_ns > config.admin_cycle_time_ns - sum)
        {
            return fail(error, "gate intervals exceed the configured cycle time");
        }
        sum += entry.interval_ns;
    }

    if (sum != config.admin_cycle_time_ns)
    {
        return fail(error, "gate intervals must sum exactly to the cycle time");
    }

    return true;
}

bool validate_meter(const FlowMeterConfig& config, std::string* error)
{
    if (config.color_mode != ColorMode::Blind &&
        config.color_mode != ColorMode::Aware)
    {
        return fail(error, "flow meter color mode must be Blind or Aware");
    }
    return true;
}

bool same_filter_key(const StreamFilterConfig& config,
                     const std::optional<std::uint32_t>& stream_handle,
                     const std::optional<std::uint8_t>& priority) noexcept
{
    return config.stream_handle == stream_handle && config.priority == priority;
}

struct GateRuntime
{
    StreamGateConfig oper;
    StreamGateConfig pending;
    bool has_oper = false;
    bool has_pending = false;
    std::uint64_t generation = 0;

    bool forced_closed = false;
    LockReason forced_reason = LockReason::None;

    bool quota_valid = false;
    std::uint64_t quota_generation = 0;
    std::uint64_t quota_cycle_index = 0;
    std::size_t quota_entry_index = 0;
    std::uint64_t quota_used_octets = 0;
};

struct MeterRuntime
{
    bool initialized = false;
    std::uint64_t last_update_ns = 0;
    std::uint64_t committed_tokens = 0;
    std::uint64_t excess_tokens = 0;
};

struct GateEvaluation
{
    bool passed = false;
    DropReason reason = DropReason::GateNotActive;
    std::uint8_t ipv = 0;
    std::optional<LockReason> lock_reason;
};

struct MeterEvaluation
{
    Color color = Color::Green;
    std::uint64_t committed_tokens = 0;
    std::uint64_t excess_tokens = 0;
};

} // namespace

struct Engine::Impl
{
    std::vector<StreamFilterConfig> filters;
    std::unordered_map<std::uint32_t, StreamGateConfig> gate_configs;
    std::unordered_map<std::uint32_t, GateRuntime> gate_runtime;
    std::unordered_map<std::uint32_t, FlowMeterConfig> meter_configs;
    std::unordered_map<std::uint32_t, MeterRuntime> meter_runtime;
    std::unordered_map<std::uint32_t, LockReason> stream_locks;

    const StreamFilterConfig* find_filter(std::uint32_t stream_handle,
                                          std::uint8_t priority) const
    {
        const StreamFilterConfig* best = nullptr;
        int best_specificity = -1;

        for (const StreamFilterConfig& filter : filters)
        {
            int specificity = 0;
            if (filter.stream_handle.has_value())
            {
                if (*filter.stream_handle != stream_handle)
                {
                    continue;
                }
                specificity += 2;
            }

            if (filter.priority.has_value())
            {
                if (*filter.priority != priority)
                {
                    continue;
                }
                specificity += 1;
            }

            if (specificity > best_specificity)
            {
                best = &filter;
                best_specificity = specificity;
            }
        }
        return best;
    }

    bool lock_stream(std::uint32_t stream_handle, LockReason reason)
    {
        const auto inserted = stream_locks.emplace(stream_handle, reason);
        return inserted.second;
    }

    void promote_gate_if_due(GateRuntime& runtime, std::uint64_t now) const
    {
        if (runtime.has_pending &&
            time_reached(now, runtime.pending.admin_base_time_ns))
        {
            runtime.oper = std::move(runtime.pending);
            runtime.has_oper = true;
            runtime.has_pending = false;
            ++runtime.generation;
            runtime.quota_valid = false;
        }
    }

    static const GateControlEntry* locate_entry(const StreamGateConfig& config,
                                                std::uint64_t cycle_phase,
                                                std::size_t* entry_index) noexcept
    {
        std::uint64_t remaining = cycle_phase;
        for (std::size_t index = 0; index < config.admin_gcl.size(); ++index)
        {
            const GateControlEntry& entry = config.admin_gcl[index];
            if (remaining < entry.interval_ns)
            {
                if (entry_index != nullptr)
                {
                    *entry_index = index;
                }
                return &entry;
            }
            remaining -= entry.interval_ns;
        }
        return nullptr;
    }

    GateEvaluation evaluate_gate(std::uint32_t gate_id,
                                 std::uint64_t now,
                                 std::uint64_t frame_length,
                                 std::uint8_t fallback_priority)
    {
        GateEvaluation evaluation;

        const auto config_it = gate_configs.find(gate_id);
        auto runtime_it = gate_runtime.find(gate_id);
        if (config_it == gate_configs.end() || runtime_it == gate_runtime.end())
        {
            evaluation.reason = DropReason::ConfigurationError;
            return evaluation;
        }

        GateRuntime& runtime = runtime_it->second;
        promote_gate_if_due(runtime, now);

        if (runtime.has_oper && !runtime.oper.enabled)
        {
            evaluation.passed = true;
            evaluation.ipv = fallback_priority;
            return evaluation;
        }

        if (runtime.forced_closed)
        {
            evaluation.reason = DropReason::GateClosed;
            evaluation.lock_reason = runtime.forced_reason;
            return evaluation;
        }

        if (!runtime.has_oper)
        {
            evaluation.reason = DropReason::GateNotActive;
            return evaluation;
        }

        const StreamGateConfig& gate = runtime.oper;
        if (!time_reached(now, gate.admin_base_time_ns))
        {
            evaluation.reason = DropReason::GateNotActive;
            return evaluation;
        }

        const std::uint64_t elapsed = now - gate.admin_base_time_ns;
        std::uint64_t cycle_index = 0;
        std::uint64_t cycle_phase = 0;
        bool extension_window = false;

        if (runtime.has_pending &&
            time_reached(runtime.pending.admin_base_time_ns,
                         gate.admin_base_time_ns))
        {
            const std::uint64_t delta_to_new_base =
                runtime.pending.admin_base_time_ns -
                gate.admin_base_time_ns;

            if (delta_to_new_base >= gate.admin_cycle_time_ns)
            {
                const std::uint64_t gap =
                    delta_to_new_base % gate.admin_cycle_time_ns;
                if (gap != 0 &&
                    gap < gate.admin_cycle_time_extension_ns)
                {
                    const std::uint64_t last_cycle_end_offset =
                        delta_to_new_base - gap;
                    if (elapsed >= last_cycle_end_offset &&
                        elapsed < delta_to_new_base)
                    {
                        extension_window = true;
                        cycle_index =
                            (last_cycle_end_offset /
                             gate.admin_cycle_time_ns) -
                            1;
                        cycle_phase = gate.admin_cycle_time_ns - 1;
                    }
                }
            }
        }

        if (!extension_window)
        {
            cycle_index = elapsed / gate.admin_cycle_time_ns;
            cycle_phase = elapsed % gate.admin_cycle_time_ns;
        }

        std::size_t entry_index = 0;
        const GateControlEntry* entry =
            locate_entry(gate, cycle_phase, &entry_index);
        if (entry == nullptr)
        {
            if (gate.gate_closed_due_to_invalid_rx_enable)
            {
                runtime.forced_closed = true;
                runtime.forced_reason = LockReason::GateClosedInvalidRx;
                evaluation.lock_reason = runtime.forced_reason;
            }
            evaluation.reason = DropReason::GateClosed;
            return evaluation;
        }

        if (entry->gate_state == GateState::Closed)
        {
            if (gate.gate_closed_due_to_invalid_rx_enable)
            {
                runtime.forced_closed = true;
                runtime.forced_reason = LockReason::GateClosedInvalidRx;
                evaluation.lock_reason = runtime.forced_reason;
            }
            evaluation.reason = DropReason::GateClosed;
            return evaluation;
        }

        const bool same_quota_interval =
            runtime.quota_valid &&
            runtime.quota_generation == runtime.generation &&
            runtime.quota_cycle_index == cycle_index &&
            runtime.quota_entry_index == entry_index;

        if (!same_quota_interval)
        {
            runtime.quota_valid = true;
            runtime.quota_generation = runtime.generation;
            runtime.quota_cycle_index = cycle_index;
            runtime.quota_entry_index = entry_index;
            runtime.quota_used_octets = 0;
        }

        if (entry->interval_octet_max != 0)
        {
            const std::uint64_t used = runtime.quota_used_octets;
            const bool exceeds =
                used > entry->interval_octet_max ||
                frame_length > entry->interval_octet_max - used;

            if (exceeds)
            {
                if (gate.gate_closed_due_to_octets_exceeded_enable)
                {
                    runtime.forced_closed = true;
                    runtime.forced_reason = LockReason::GateOctetsExceeded;
                    evaluation.lock_reason = runtime.forced_reason;
                }
                evaluation.reason = DropReason::GateOctetLimitExceeded;
                return evaluation;
            }
        }

        runtime.quota_used_octets = saturating_add(
            runtime.quota_used_octets, frame_length);
        evaluation.passed = true;
        evaluation.ipv = entry->ipv;
        return evaluation;
    }

    static void refill_meter(const FlowMeterConfig& config,
                             MeterRuntime& runtime,
                             std::uint64_t now)
    {
        if (!runtime.initialized)
        {
            runtime.initialized = true;
            runtime.last_update_ns = now;
            runtime.committed_tokens = config.cbs_bytes;
            runtime.excess_tokens = config.ebs_bytes;
            return;
        }

        const std::uint64_t elapsed = now - runtime.last_update_ns;
        if (elapsed == 0)
        {
            return;
        }

        // A timestamp that appears to move backwards must not be treated as a
        // 584-year refill. Timestamps that wrap forward produce a small
        // unsigned delta and are still refilled normally.
        if (elapsed >= kHalfRange)
        {
            runtime.last_update_ns = now;
            return;
        }

        const std::uint64_t committed_credit =
            refill_bytes(elapsed, config.cir_bps);
        const std::uint64_t excess_credit =
            refill_bytes(elapsed, config.eir_bps);

        const std::uint64_t committed_space =
            runtime.committed_tokens < config.cbs_bytes
                ? config.cbs_bytes - runtime.committed_tokens
                : 0;
        const std::uint64_t committed_overflow =
            committed_credit > committed_space
                ? committed_credit - committed_space
                : 0;
        const std::uint64_t new_committed = std::min(
            config.cbs_bytes,
            saturating_add(runtime.committed_tokens, committed_credit));

        std::uint64_t excess_increment = excess_credit;
        if (config.coupling_flag && committed_overflow != 0)
        {
            excess_increment =
                saturating_add(excess_increment, committed_overflow);
        }

        runtime.committed_tokens = new_committed;
        runtime.excess_tokens = std::min(
            config.ebs_bytes,
            saturating_add(runtime.excess_tokens, excess_increment));
        runtime.last_update_ns = now;
    }

    static MeterEvaluation meter_frame(const FlowMeterConfig& config,
                                       MeterRuntime& runtime,
                                       std::uint64_t now,
                                       std::uint64_t frame_length,
                                       Color ingress_color)
    {
        refill_meter(config, runtime, now);

        MeterEvaluation result;
        result.committed_tokens = runtime.committed_tokens;
        result.excess_tokens = runtime.excess_tokens;

        if (config.color_mode == ColorMode::Aware &&
            ingress_color == Color::Red)
        {
            result.color = Color::Red;
            return result;
        }

        const bool may_use_committed =
            config.color_mode == ColorMode::Blind ||
            ingress_color == Color::Green;

        if (may_use_committed &&
            frame_length <= runtime.committed_tokens)
        {
            runtime.committed_tokens -= frame_length;
            result.color = Color::Green;
            result.committed_tokens = runtime.committed_tokens;
            result.excess_tokens = runtime.excess_tokens;
            return result;
        }

        if (frame_length <= runtime.excess_tokens)
        {
            runtime.excess_tokens -= frame_length;
            result.color = Color::Yellow;
            result.committed_tokens = runtime.committed_tokens;
            result.excess_tokens = runtime.excess_tokens;
            return result;
        }

        result.color = Color::Red;
        return result;
    }

    Verdict process(const FrameMetadata& frame)
    {
        Verdict verdict;
        verdict.stream_handle = frame.stream_handle;
        verdict.internal_priority = frame.priority;

        if (frame.priority > 7)
        {
            verdict.reason = DropReason::InvalidFrame;
            return verdict;
        }

        if (frame.ingress_color != Color::Green &&
            frame.ingress_color != Color::Yellow &&
            frame.ingress_color != Color::Red)
        {
            verdict.reason = DropReason::InvalidFrame;
            return verdict;
        }

        const auto lock_it = stream_locks.find(frame.stream_handle);
        if (lock_it != stream_locks.end())
        {
            verdict.reason = DropReason::StreamLocked;
            verdict.lock_reason = lock_it->second;
            return verdict;
        }

        const StreamFilterConfig* filter =
            find_filter(frame.stream_handle, frame.priority);
        if (filter == nullptr)
        {
            verdict.reason = DropReason::NoMatchingFilter;
            return verdict;
        }

        if (frame.frame_length_octets > filter->max_sdu)
        {
            verdict.reason = DropReason::OversizeFrame;
            if (filter->stream_blocked_due_to_oversize_frame_enable)
            {
                lock_stream(frame.stream_handle, LockReason::OversizeFrame);
                verdict.lock_reason = LockReason::OversizeFrame;
            }
            return verdict;
        }

        std::uint8_t internal_priority = frame.priority;
        if (filter->stream_gate_id.has_value())
        {
            const GateEvaluation gate_result = evaluate_gate(
                *filter->stream_gate_id,
                frame.arrival_time_ns,
                frame.frame_length_octets,
                frame.priority);
            if (!gate_result.passed)
            {
                verdict.reason = gate_result.reason;
                verdict.lock_reason = gate_result.lock_reason;
                return verdict;
            }
            internal_priority = gate_result.ipv;
        }

        verdict.internal_priority = internal_priority;
        verdict.color = Color::Green;
        verdict.forwarded = true;
        verdict.reason = DropReason::None;

        if (!filter->flow_meter_id.has_value())
        {
            return verdict;
        }

        const auto meter_config_it =
            meter_configs.find(*filter->flow_meter_id);
        if (meter_config_it == meter_configs.end())
        {
            verdict.forwarded = false;
            verdict.reason = DropReason::ConfigurationError;
            return verdict;
        }

        const FlowMeterConfig& meter = meter_config_it->second;
        if (!meter.enabled)
        {
            verdict.color = frame.ingress_color;
            return verdict;
        }

        const auto meter_runtime_it =
            meter_runtime.find(*filter->flow_meter_id);
        if (meter_runtime_it == meter_runtime.end())
        {
            verdict.forwarded = false;
            verdict.reason = DropReason::ConfigurationError;
            return verdict;
        }

        MeterRuntime& runtime = meter_runtime_it->second;
        const MeterEvaluation meter_result = meter_frame(
            meter,
            runtime,
            frame.arrival_time_ns,
            frame.frame_length_octets,
            frame.ingress_color);

        verdict.color = meter_result.color;
        if (meter_result.color == Color::Red)
        {
            verdict.forwarded = false;
            verdict.reason = DropReason::MeterRed;
            if (meter.mark_all_frames_red_enable)
            {
                lock_stream(frame.stream_handle, LockReason::MeterRed);
                verdict.lock_reason = LockReason::MeterRed;
            }
        }

        return verdict;
    }
};

Engine::Engine() : impl_(std::make_unique<Impl>()) {}

Engine::~Engine() = default;

Engine::Engine(Engine&&) noexcept = default;

Engine& Engine::operator=(Engine&&) noexcept = default;

bool Engine::set_stream_filter(const StreamFilterConfig& config,
                               std::string* error)
{
    if (!validate_filter(config, error))
    {
        return false;
    }

    for (StreamFilterConfig& existing : impl_->filters)
    {
        if (same_filter_key(existing, config.stream_handle, config.priority))
        {
            existing = config;
            return true;
        }
    }

    impl_->filters.push_back(config);
    return true;
}

bool Engine::remove_stream_filter(
    const std::optional<std::uint32_t>& stream_handle,
    const std::optional<std::uint8_t>& priority,
    std::string* error)
{
    const auto before = impl_->filters.size();
    impl_->filters.erase(
        std::remove_if(
            impl_->filters.begin(),
            impl_->filters.end(),
            [stream_handle, &priority](const StreamFilterConfig& filter) {
                return same_filter_key(filter, stream_handle, priority);
            }),
        impl_->filters.end());

    if (impl_->filters.size() == before)
    {
        return fail(error, "stream filter was not found");
    }
    return true;
}

bool Engine::clear_stream_filters(std::string*)
{
    impl_->filters.clear();
    return true;
}

bool Engine::set_stream_gate(const StreamGateConfig& config,
                             std::string* error)
{
    if (!validate_gate(config, error))
    {
        return false;
    }

    auto config_it = impl_->gate_configs.find(config.id);
    if (config_it == impl_->gate_configs.end())
    {
        impl_->gate_configs.emplace(config.id, config);
        GateRuntime runtime;
        runtime.pending = config;
        runtime.has_pending = true;
        impl_->gate_runtime.emplace(config.id, std::move(runtime));
        return true;
    }

    config_it->second = config;
    GateRuntime& runtime = impl_->gate_runtime[config.id];
    runtime.pending = config;
    runtime.has_pending = true;
    return true;
}

bool Engine::remove_stream_gate(std::uint32_t gate_id, std::string* error)
{
    const auto erased_config = impl_->gate_configs.erase(gate_id);
    impl_->gate_runtime.erase(gate_id);
    if (erased_config == 0)
    {
        return fail(error, "stream gate was not found");
    }
    return true;
}

bool Engine::set_flow_meter(const FlowMeterConfig& config,
                            std::string* error)
{
    if (!validate_meter(config, error))
    {
        return false;
    }

    impl_->meter_configs[config.id] = config;
    impl_->meter_runtime[config.id] = MeterRuntime{};
    return true;
}

bool Engine::remove_flow_meter(std::uint32_t meter_id, std::string* error)
{
    const auto erased_config = impl_->meter_configs.erase(meter_id);
    impl_->meter_runtime.erase(meter_id);
    if (erased_config == 0)
    {
        return fail(error, "flow meter was not found");
    }
    return true;
}

Verdict Engine::process(const FrameMetadata& frame)
{
    return impl_->process(frame);
}

bool Engine::reset_stream(std::uint32_t stream_handle)
{
    bool changed = impl_->stream_locks.erase(stream_handle) != 0;

    for (const StreamFilterConfig& filter : impl_->filters)
    {
        if (!filter.stream_handle.has_value() ||
            *filter.stream_handle != stream_handle ||
            !filter.stream_gate_id.has_value())
        {
            continue;
        }

        const auto gate_it = impl_->gate_runtime.find(*filter.stream_gate_id);
        if (gate_it != impl_->gate_runtime.end())
        {
            gate_it->second.forced_closed = false;
            gate_it->second.forced_reason = LockReason::None;
            gate_it->second.quota_valid = false;
            changed = true;
        }
    }

    return changed;
}

bool Engine::reset_gate(std::uint32_t gate_id)
{
    const auto gate_it = impl_->gate_runtime.find(gate_id);
    if (gate_it == impl_->gate_runtime.end())
    {
        return false;
    }

    gate_it->second.forced_closed = false;
    gate_it->second.forced_reason = LockReason::None;
    gate_it->second.quota_valid = false;
    return true;
}

bool Engine::reset_meter(std::uint32_t meter_id)
{
    const auto runtime_it = impl_->meter_runtime.find(meter_id);
    if (runtime_it == impl_->meter_runtime.end())
    {
        return false;
    }
    runtime_it->second = MeterRuntime{};
    return true;
}

void Engine::reset_all_runtime_state()
{
    impl_->stream_locks.clear();
    for (auto& entry : impl_->meter_runtime)
    {
        entry.second = MeterRuntime{};
    }
    for (auto& entry : impl_->gate_runtime)
    {
        entry.second.forced_closed = false;
        entry.second.forced_reason = LockReason::None;
        entry.second.quota_valid = false;
    }
}

bool Engine::is_stream_locked(std::uint32_t stream_handle) const
{
    return impl_->stream_locks.find(stream_handle) !=
           impl_->stream_locks.end();
}

std::optional<LockReason> Engine::stream_lock_reason(
    std::uint32_t stream_handle) const
{
    const auto lock_it = impl_->stream_locks.find(stream_handle);
    if (lock_it == impl_->stream_locks.end())
    {
        return std::nullopt;
    }
    return lock_it->second;
}

bool Engine::is_gate_forced_closed(std::uint32_t gate_id) const
{
    const auto gate_it = impl_->gate_runtime.find(gate_id);
    return gate_it != impl_->gate_runtime.end() &&
           gate_it->second.forced_closed;
}

std::optional<std::uint64_t> Engine::oper_base_time(
    std::uint32_t gate_id) const
{
    const auto gate_it = impl_->gate_runtime.find(gate_id);
    if (gate_it == impl_->gate_runtime.end() || !gate_it->second.has_oper)
    {
        return std::nullopt;
    }
    return gate_it->second.oper.admin_base_time_ns;
}

std::optional<std::uint64_t> Engine::oper_cycle_time(
    std::uint32_t gate_id) const
{
    const auto gate_it = impl_->gate_runtime.find(gate_id);
    if (gate_it == impl_->gate_runtime.end() || !gate_it->second.has_oper)
    {
        return std::nullopt;
    }
    return gate_it->second.oper.admin_cycle_time_ns;
}

const char* to_string(Color value) noexcept
{
    switch (value)
    {
    case Color::Green:
        return "Green";
    case Color::Yellow:
        return "Yellow";
    case Color::Red:
        return "Red";
    }
    return "Unknown";
}

const char* to_string(GateState value) noexcept
{
    switch (value)
    {
    case GateState::Closed:
        return "Closed";
    case GateState::Open:
        return "Open";
    }
    return "Unknown";
}

const char* to_string(ColorMode value) noexcept
{
    switch (value)
    {
    case ColorMode::Blind:
        return "Blind";
    case ColorMode::Aware:
        return "Aware";
    }
    return "Unknown";
}

const char* to_string(DropReason value) noexcept
{
    switch (value)
    {
    case DropReason::None:
        return "None";
    case DropReason::NoMatchingFilter:
        return "NoMatchingFilter";
    case DropReason::StreamLocked:
        return "StreamLocked";
    case DropReason::InvalidFrame:
        return "InvalidFrame";
    case DropReason::OversizeFrame:
        return "OversizeFrame";
    case DropReason::GateNotActive:
        return "GateNotActive";
    case DropReason::GateClosed:
        return "GateClosed";
    case DropReason::GateOctetLimitExceeded:
        return "GateOctetLimitExceeded";
    case DropReason::MeterRed:
        return "MeterRed";
    case DropReason::ConfigurationError:
        return "ConfigurationError";
    }
    return "Unknown";
}

const char* to_string(LockReason value) noexcept
{
    switch (value)
    {
    case LockReason::None:
        return "None";
    case LockReason::OversizeFrame:
        return "OversizeFrame";
    case LockReason::GateClosedInvalidRx:
        return "GateClosedInvalidRx";
    case LockReason::GateOctetsExceeded:
        return "GateOctetsExceeded";
    case LockReason::MeterRed:
        return "MeterRed";
    }
    return "Unknown";
}

} // namespace psfp
} // namespace tsn
