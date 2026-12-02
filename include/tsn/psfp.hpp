#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tsn
{
namespace psfp
{

enum class Color : std::uint8_t
{
    Green = 0,
    Yellow = 1,
    Red = 2
};

enum class GateState : std::uint8_t
{
    Closed = 0,
    Open = 1
};

enum class ColorMode : std::uint8_t
{
    Blind = 0,
    Aware = 1
};

enum class DropReason : std::uint8_t
{
    None = 0,
    NoMatchingFilter,
    StreamLocked,
    InvalidFrame,
    OversizeFrame,
    GateNotActive,
    GateClosed,
    GateOctetLimitExceeded,
    MeterRed,
    ConfigurationError
};

enum class LockReason : std::uint8_t
{
    None = 0,
    OversizeFrame,
    GateClosedInvalidRx,
    GateOctetsExceeded,
    MeterRed
};

struct FrameMetadata
{
    std::uint32_t stream_handle = 0;
    std::uint8_t priority = 0;
    std::uint64_t frame_length_octets = 0;
    std::uint64_t arrival_time_ns = 0;
    Color ingress_color = Color::Green;
};

struct StreamFilterConfig
{
    // An empty stream handle is the wildcard entry for all stream handles.
    std::optional<std::uint32_t> stream_handle;

    // An empty priority is the wildcard entry. Exact stream handles take
    // precedence over wildcard handles; within the same handle specificity,
    // an exact priority takes precedence over the wildcard priority.
    std::optional<std::uint8_t> priority;

    std::uint64_t max_sdu = 0;
    bool stream_blocked_due_to_oversize_frame_enable = false;

    std::optional<std::uint32_t> stream_gate_id;
    std::optional<std::uint32_t> flow_meter_id;
};

struct GateControlEntry
{
    GateState gate_state = GateState::Closed;
    std::uint8_t ipv = 0;
    std::uint64_t interval_ns = 0;

    // Zero means that this interval has no octet limit.
    std::uint64_t interval_octet_max = 0;
};

struct StreamGateConfig
{
    std::uint32_t id = 0;
    bool enabled = true;

    // The administrative configuration becomes operational when the frame
    // timestamp reaches admin_base_time_ns. Before that point an older
    // operational configuration, if present, remains in use.
    std::uint64_t admin_base_time_ns = 0;
    std::uint64_t admin_cycle_time_ns = 0;

    // When a newer AdminBaseTime is pending, this value may extend the last
    // complete cycle of this operational configuration so that it ends at the
    // new base time. The last GCL entry remains in effect during that window.
    std::uint64_t admin_cycle_time_extension_ns = 0;

    // Entry intervals must sum exactly to admin_cycle_time_ns.
    std::vector<GateControlEntry> admin_gcl;

    bool gate_closed_due_to_invalid_rx_enable = false;
    bool gate_closed_due_to_octets_exceeded_enable = false;
};

struct FlowMeterConfig
{
    std::uint32_t id = 0;
    bool enabled = true;

    std::uint64_t cir_bps = 0;
    std::uint64_t cbs_bytes = 0;
    std::uint64_t eir_bps = 0;
    std::uint64_t ebs_bytes = 0;

    bool coupling_flag = false;
    ColorMode color_mode = ColorMode::Blind;
    bool mark_all_frames_red_enable = false;
};

struct Verdict
{
    bool forwarded = false;
    DropReason reason = DropReason::NoMatchingFilter;
    Color color = Color::Green;
    std::uint8_t internal_priority = 0;
    std::uint32_t stream_handle = 0;
    std::optional<LockReason> lock_reason;
};

const char* to_string(Color value) noexcept;
const char* to_string(GateState value) noexcept;
const char* to_string(ColorMode value) noexcept;
const char* to_string(DropReason value) noexcept;
const char* to_string(LockReason value) noexcept;

class Engine
{
public:
    Engine();
    ~Engine();

    Engine(Engine&&) noexcept;
    Engine& operator=(Engine&&) noexcept;

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool set_stream_filter(const StreamFilterConfig& config,
                           std::string* error = nullptr);
    bool remove_stream_filter(const std::optional<std::uint32_t>& stream_handle,
                              const std::optional<std::uint8_t>& priority,
                              std::string* error = nullptr);
    bool clear_stream_filters(std::string* error = nullptr);

    bool set_stream_gate(const StreamGateConfig& config,
                         std::string* error = nullptr);
    bool remove_stream_gate(std::uint32_t gate_id,
                            std::string* error = nullptr);

    bool set_flow_meter(const FlowMeterConfig& config,
                        std::string* error = nullptr);
    bool remove_flow_meter(std::uint32_t meter_id,
                           std::string* error = nullptr);

    Verdict process(const FrameMetadata& frame);

    // Clears a permanent stream lock. Gates referenced by exact-handle filters
    // for this stream are also reopened and their quota state is discarded.
    // Use reset_gate() when the gate is reached through a wildcard filter.
    bool reset_stream(std::uint32_t stream_handle);
    bool reset_gate(std::uint32_t gate_id);
    bool reset_meter(std::uint32_t meter_id);
    void reset_all_runtime_state();

    bool is_stream_locked(std::uint32_t stream_handle) const;
    std::optional<LockReason> stream_lock_reason(std::uint32_t stream_handle) const;
    bool is_gate_forced_closed(std::uint32_t gate_id) const;
    std::optional<std::uint64_t> oper_base_time(std::uint32_t gate_id) const;
    std::optional<std::uint64_t> oper_cycle_time(std::uint32_t gate_id) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace psfp
} // namespace tsn
