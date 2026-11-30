#pragma once

#include "iscsi/pdu.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace iscsi {

struct WriteFlowConfig {
    bool immediate_data = true;
    bool initial_r2t = false;
    std::uint32_t first_burst_length = 65536u;
    std::uint32_t max_burst_length = 262144u;
    std::uint32_t max_recv_data_segment_length = 8192u;
    std::uint32_t max_outstanding_r2t = 1u;
};

enum class WriteError {
    None,
    InvalidConfiguration,
    AlreadyStarted,
    NotStarted,
    AlreadyComplete,
    ImmediateDataNotSupported,
    ImmediateDataTooLarge,
    FirstBurstLengthExceeded,
    InitialR2TViolation,
    UnexpectedPdu,
    InvalidTargetTransferTag,
    InvalidDataSn,
    InvalidBufferOffset,
    DataSegmentTooLarge,
    DataOverrun,
    UnexpectedFinalBit
};

enum class WriteAction {
    DataExpected,
    R2tRequired,
    Complete,
    ProtocolError
};

struct R2tRequest {
    std::uint32_t r2t_sn = 0;
    std::uint32_t buffer_offset = 0;
    std::uint32_t desired_length = 0;
};

struct WriteUpdate {
    WriteAction action = WriteAction::DataExpected;
    std::vector<R2tRequest> r2t_requests;
    WriteError error = WriteError::None;
    std::uint32_t expected_data_sn = 0;
    std::string message;

    bool ok() const noexcept {
        return action != WriteAction::ProtocolError;
    }
};

class WriteFlow {
public:
    WriteFlow(WriteFlowConfig config,
              std::uint32_t expected_data_transfer_length,
              std::uint32_t target_transfer_tag);

    WriteUpdate begin(const std::vector<std::uint8_t>& immediate_data);

    WriteUpdate on_data_out(const Pdu& pdu);

    bool started() const noexcept {
        return started_;
    }

    bool complete() const noexcept {
        return complete_;
    }

    bool failed() const noexcept {
        return failed_;
    }

    std::uint32_t expected_length() const noexcept {
        return expected_length_;
    }

    std::uint32_t received_length() const noexcept {
        return received_length_;
    }

    std::uint32_t target_transfer_tag() const noexcept {
        return target_transfer_tag_;
    }

    std::uint32_t next_r2t_sn() const noexcept {
        return next_r2t_sn_;
    }

    const std::vector<std::uint8_t>& received_data() const noexcept {
        return received_data_;
    }

    const WriteFlowConfig& config() const noexcept {
        return config_;
    }

private:
    struct ActiveR2t {
        std::uint32_t r2t_sn = 0;
        std::uint32_t offset = 0;
        std::uint32_t desired_length = 0;
        std::uint32_t next_offset = 0;
        std::uint32_t next_data_sn = 0;
    };

    WriteUpdate fail(WriteError error, const std::string& message);
    WriteUpdate finish_update(WriteAction action);
    void issue_r2ts(WriteUpdate& update);
    void enter_r2t_phase();
    bool validate_configuration(WriteUpdate& update) const;

    WriteFlowConfig config_;
    std::uint32_t expected_length_;
    std::uint32_t target_transfer_tag_;

    bool started_ = false;
    bool complete_ = false;
    bool failed_ = false;
    bool unsolicited_open_ = false;

    std::vector<std::uint8_t> received_data_;
    std::uint32_t received_length_ = 0;
    std::uint32_t immediate_length_ = 0;
    std::uint32_t unsolicited_length_ = 0;
    std::uint32_t unsolicited_data_sn_ = 0;
    std::uint32_t r2t_next_offset_ = 0;
    std::uint32_t next_r2t_sn_ = 0;
    std::vector<ActiveR2t> active_r2ts_;
};

} // namespace iscsi
