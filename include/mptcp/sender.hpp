#pragma once

#include "mptcp/byte_view.hpp"
#include "mptcp/dss.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace mptcp {

struct SenderConfig {
    /// Connection-level send window, in data-level octets.  It covers bytes
    /// that have been sent but not DATA_ACKed plus bytes still waiting to be
    /// assigned to a subflow.
    std::uint64_t send_window = 1024U * 1024U;
    /// Maximum payload octets per mapping.  The 16-bit Data-Level Length caps
    /// this at 65534 for data mappings (+1 when DATA_FIN is appended).
    std::size_t max_segment_size = 1200U;
};

struct SubflowConfig {
    std::uint32_t id = 0;
    bool backup = false;
    bool active = true;
    /// Per-subflow congestion window in bytes.  A subflow with no cwnd room is
    /// considered unavailable for scheduling.
    std::size_t cwnd = std::numeric_limits<std::size_t>::max();
    std::uint32_t initial_ssn = 0;
};

enum class SendStatus {
    Ok,
    UnknownSubflow,
    IneligibleSubflow,
    InvalidRange,
    AlreadyAcked,
    NoCapacity,
    FinAlreadySent
};

/// One TCP segment emitted by the sender.  `data_level_length` is
/// data.size() + (data_fin ? 1 : 0), matching the DSS mapping.
struct SentSegment {
    std::uint32_t subflow_id = 0;
    std::uint32_t ssn = 0;
    std::uint64_t dsn = 0;
    std::uint32_t data_level_length = 0;
    std::vector<std::uint8_t> data;
    bool data_fin = false;
};

struct MappingKey {
    std::uint32_t subflow_id = 0;
    std::uint64_t ssn = 0;  // unwrapped subflow sequence number

    bool operator<(const MappingKey& other) const noexcept {
        return std::tie(subflow_id, ssn) <
               std::tie(other.subflow_id, other.ssn);
    }
};

struct SentMapping {
    std::uint32_t subflow_id = 0;
    std::uint32_t ssn = 0;
    std::uint64_t ssn_unwrapped = 0;
    std::uint64_t dsn = 0;
    std::uint32_t data_level_length = 0;
    bool data_fin = false;
    std::uint32_t acked_length = 0;

    [[nodiscard]] bool fully_acked() const noexcept {
        return acked_length >= data_level_length;
    }
};

struct AckResult {
    SendStatus status = SendStatus::Ok;
    std::uint64_t data_ack = 0;
    std::uint64_t newly_acked = 0;
    bool fin_acked = false;
};

struct ReinjectResult {
    SendStatus status = SendStatus::Ok;
    std::vector<SentSegment> segments;
};

/// Send-side connection state and RFC 8684 mapping scheduler.
class Sender {
public:
    explicit Sender(std::uint64_t initial_dsn = 0, SenderConfig config = {});

    bool add_subflow(const SubflowConfig& config);
    bool remove_subflow(std::uint32_t id);
    bool set_subflow_backup(std::uint32_t id, bool backup);
    bool set_subflow_active(std::uint32_t id, bool active);
    bool isolate_subflow(std::uint32_t id);
    [[nodiscard]] bool has_subflow(std::uint32_t id) const;
    [[nodiscard]] bool is_subflow_isolated(std::uint32_t id) const;
    [[nodiscard]] bool is_subflow_backup(std::uint32_t id) const;
    [[nodiscard]] std::size_t subflow_inflight(std::uint32_t id) const;

    /// Queue application data subject to the connection send window.  Returns
    /// the number of octets accepted (which can be less than requested).
    std::size_t send(ByteView data);
    std::size_t send(const std::vector<std::uint8_t>& data);
    [[nodiscard]] std::size_t available_window() const noexcept;

    /// Request a DATA_FIN after all queued data.  No further send() calls are
    /// accepted after this.
    void finish();
    [[nodiscard]] bool fin_requested() const noexcept { return fin_requested_; }
    [[nodiscard]] bool fin_sent() const noexcept { return fin_sent_; }

    /// Assign queued data and/or the DATA_FIN to eligible subflows.  Primary
    /// subflows are always preferred; backup subflows receive new traffic only
    /// when no primary subflow can accept it.
    [[nodiscard]] std::vector<SentSegment> schedule();

    /// Reinject an unacknowledged DSN range that was sent on `slow_subflow`
    /// onto `target_subflow`.  The original mapping is left untouched, so the
    /// receiver may see the same DSNs on two subflows and must de-duplicate.
    [[nodiscard]] ReinjectResult reinject(std::uint32_t slow_subflow,
                                          std::uint64_t dsn,
                                          std::size_t length,
                                          std::uint32_t target_subflow);
    [[nodiscard]] ReinjectResult reinject_auto(std::uint32_t slow_subflow,
                                               std::uint64_t dsn,
                                               std::size_t length);

    /// Feed a cumulative TCP ACK for a subflow.  The SSN is translated through
    /// every mapping on that subflow to DSN space, and DATA_ACK advances over
    /// the lowest contiguous acknowledged DSN range.
    [[nodiscard]] AckResult on_tcp_ack(std::uint32_t subflow_id,
                                       std::uint32_t ack_ssn);

    /// Feed a peer DATA_ACK (the next DSN the peer expects).  This is the
    /// authoritative connection-level acknowledgment when available.
    [[nodiscard]] AckResult on_data_ack(std::uint64_t data_ack);

    [[nodiscard]] std::uint64_t data_ack() const noexcept { return data_ack_; }
    [[nodiscard]] std::uint64_t next_dsn() const noexcept { return next_dsn_; }
    [[nodiscard]] std::uint64_t fin_dsn() const noexcept { return fin_dsn_; }
    [[nodiscard]] bool fin_acked() const noexcept;
    [[nodiscard]] bool all_acked() const noexcept;

    [[nodiscard]] const SentMapping* find_mapping(std::uint32_t subflow_id,
                                                 std::uint32_t ssn) const;
    [[nodiscard]] const std::map<MappingKey, SentMapping>& mappings() const noexcept {
        return mappings_;
    }

private:
    struct SubflowState {
        SubflowConfig config{};
        bool active = true;
        bool isolated = false;
        std::uint64_t next_ssn_unwrapped = 0;
        std::size_t inflight = 0;
        std::map<std::uint32_t, std::uint64_t> wire_to_unwrapped;
    };

    [[nodiscard]] SubflowState* find_subflow(std::uint32_t id);
    [[nodiscard]] const SubflowState* find_subflow(std::uint32_t id) const;
    [[nodiscard]] bool eligible(const SubflowState& state) const;
    [[nodiscard]] SubflowState* select_subflow(std::optional<std::uint32_t> exclude);
    [[nodiscard]] bool range_was_sent_on(std::uint32_t subflow_id,
                                         std::uint64_t dsn,
                                         std::uint64_t end_dsn) const;
    [[nodiscard]] std::vector<std::uint8_t> copy_stream_data(std::uint64_t dsn,
                                                             std::size_t length) const;
    void add_mapping(SubflowState& subflow,
                     std::uint64_t dsn,
                     ByteView data,
                     bool data_fin);
    void apply_data_ack_to_mappings(std::uint64_t ack);
    void mark_acked(std::uint64_t begin, std::uint64_t end);
    void advance_data_ack();
    void erase_acked_stream_prefix();
    [[nodiscard]] std::uint64_t highest_sent_dsn() const noexcept {
        return next_dsn_;
    }

    SenderConfig config_{};
    std::uint64_t next_dsn_ = 0;
    std::uint64_t data_ack_ = 0;
    std::uint64_t fin_dsn_ = 0;
    bool fin_requested_ = false;
    bool fin_sent_ = false;
    std::uint64_t stream_base_dsn_ = 0;
    std::vector<std::uint8_t> pending_;
    std::vector<std::uint8_t> stream_data_;
    std::uint64_t last_scheduled_subflow_ = 0;
    std::map<std::uint32_t, SubflowState> subflows_;
    std::map<MappingKey, SentMapping> mappings_;
    std::map<std::uint64_t, std::uint64_t> acked_ranges_;
};

/// Convenience conversion for tests, proxies, and examples.
[[nodiscard]] DssOption dss_option_for_segment(const SentSegment& segment,
                                               bool include_data_ack = false,
                                               std::uint64_t data_ack = 0,
                                               bool checksum = false);

}  // namespace mptcp
