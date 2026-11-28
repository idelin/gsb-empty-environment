#pragma once

#include "mptcp/dss.hpp"
#include "mptcp/reassembly.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace mptcp {

enum class ChecksumFailurePolicy {
    /// Send MP_FAIL and quarantine the bad subflow.  Its DSN ranges must be
    /// retransmitted on another subflow.
    ResetSubflow,
    /// Send MP_FAIL and mark the subflow for ordinary-TCP fallback.
    FallbackToRegularTcp
};

struct ReceiverConfig {
    ChecksumFailurePolicy checksum_failure_policy =
        ChecksumFailurePolicy::ResetSubflow;
    bool isolate_on_checksum_failure = true;
};

enum class ReceiveStatus {
    Ok,
    Duplicate,
    UnknownSubflow,
    SubflowIsolated,
    ChecksumFailure,
    ConflictingMapping,
    UnmappedData,
    DataOverlapsFin,
    ReassemblyInconsistentOverlap,
    ConnectionClosed,
    InvalidOption
};

/// One TCP segment delivered to the MPTCP receiver.  `ssn` is the absolute
/// 32-bit TCP sequence number of the first payload octet.  `options` contains
/// decoded DSS options carried by the segment (zero or more).
struct SubflowPacket {
    std::uint32_t subflow_id = 0;
    std::uint32_t ssn = 0;
    ByteView payload;
    std::vector<DssOption> options;
};

struct ReceiveResult {
    ReceiveStatus status = ReceiveStatus::Ok;
    /// Newly contiguous connection-level bytes.
    std::vector<std::uint8_t> data;
    bool data_fin = false;
    bool connection_closed = false;
    bool mp_fail = false;
    bool subflow_isolated = false;
    bool fallback_to_tcp = false;
    std::uint64_t mp_fail_dsn = 0;
    /// Lowest DSN not yet received; place this in the outgoing DATA_ACK.
    std::uint64_t data_ack = 0;

    [[nodiscard]] bool ok() const noexcept {
        return status == ReceiveStatus::Ok ||
               status == ReceiveStatus::Duplicate;
    }
};

/// Receive-side state machine for one MPTCP connection.
class Receiver {
public:
    explicit Receiver(std::uint64_t initial_dsn = 0,
                      ReceiverConfig config = {});

    bool add_subflow(std::uint32_t id);
    [[nodiscard]] bool has_subflow(std::uint32_t id) const;
    bool isolate_subflow(std::uint32_t id);
    [[nodiscard]] bool is_isolated(std::uint32_t id) const;
    bool set_backup(std::uint32_t id, bool backup);
    [[nodiscard]] bool is_backup(std::uint32_t id) const;

    [[nodiscard]] ReceiveResult on_packet(const SubflowPacket& packet);
    [[nodiscard]] ReceiveResult on_packet(std::uint32_t subflow_id,
                                          std::uint32_t ssn,
                                          ByteView payload,
                                          const std::vector<DssOption>& options);

    /// Decode options from their wire representation and process the packet.
    [[nodiscard]] ReceiveResult on_raw_packet(
        std::uint32_t subflow_id,
        std::uint32_t ssn,
        ByteView payload,
        const std::vector<ByteView>& encoded_options);

    [[nodiscard]] std::uint64_t data_ack() const noexcept;
    [[nodiscard]] std::uint64_t next_dsn() const noexcept;
    [[nodiscard]] bool connection_closed() const noexcept;
    [[nodiscard]] bool fin_delivered() const noexcept;
    [[nodiscard]] const Reassembler& reassembler() const noexcept { return reassembler_; }
    [[nodiscard]] std::optional<std::uint64_t> peer_data_ack() const noexcept {
        return peer_data_ack_;
    }

    struct MappingState {
        std::uint64_t ssn_unwrapped = 0;
        std::uint32_t ssn_wire = 0;
        std::uint64_t dsn = 0;
        std::uint16_t data_level_length = 0;
        bool data_fin = false;
    };

    [[nodiscard]] std::vector<MappingState> subflow_mappings(
        std::uint32_t subflow_id) const;

private:
    struct SubflowState {
        std::uint32_t id = 0;
        bool isolated = false;
        bool backup = false;
        bool ssn_initialized = false;
        std::uint32_t ssn_last_wire = 0;
        std::uint64_t ssn_last_unwrapped = 0;
        std::map<std::uint64_t, MappingState> mappings;
    };

    [[nodiscard]] SubflowState* find_subflow(std::uint32_t id);
    [[nodiscard]] const SubflowState* find_subflow(std::uint32_t id) const;
    [[nodiscard]] std::uint64_t unwrap_ssn(SubflowState& state,
                                          std::uint32_t wire_ssn) const;
    [[nodiscard]] const MappingState* mapping_at(const SubflowState& state,
                                                std::uint64_t ssn_unwrapped) const;
    [[nodiscard]] ReceiveResult isolate_for_checksum_failure(SubflowState& state);
    [[nodiscard]] ReceiveStatus register_mapping(SubflowState& state,
                                                 const DssOption& option,
                                                 ReceiveResult& result);
    [[nodiscard]] ReceiveStatus map_and_insert(SubflowState& state,
                                               std::uint32_t packet_ssn,
                                               ByteView payload,
                                               ReceiveResult& result);

    ReceiverConfig config_{};
    Reassembler reassembler_;
    std::map<std::uint32_t, SubflowState> subflows_;
    std::optional<std::uint64_t> peer_data_ack_;
};

}  // namespace mptcp
