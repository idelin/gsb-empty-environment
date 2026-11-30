#include "iscsi/write_flow.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace iscsi {
namespace {

std::uint32_t as_u32(std::size_t value) {
    return static_cast<std::uint32_t>(value);
}

} // namespace

WriteFlow::WriteFlow(WriteFlowConfig config,
                     std::uint32_t expected_data_transfer_length,
                     std::uint32_t target_transfer_tag)
    : config_(config),
      expected_length_(expected_data_transfer_length),
      target_transfer_tag_(target_transfer_tag) {
    received_data_.assign(static_cast<std::size_t>(expected_length_), 0u);
}

bool WriteFlow::validate_configuration(WriteUpdate& update) const {
    if (config_.max_recv_data_segment_length == 0u ||
        config_.max_burst_length == 0u ||
        config_.max_outstanding_r2t == 0u ||
        config_.first_burst_length > config_.max_burst_length) {
        update.action = WriteAction::ProtocolError;
        update.error = WriteError::InvalidConfiguration;
        update.message = "invalid write-flow limits";
        return false;
    }
    if (expected_length_ != 0u &&
        target_transfer_tag_ == kInvalidTargetTransferTag) {
        update.action = WriteAction::ProtocolError;
        update.error = WriteError::InvalidConfiguration;
        update.message = "a non-empty write requires a target transfer tag";
        return false;
    }
    return true;
}

WriteUpdate WriteFlow::fail(WriteError error, const std::string& message) {
    failed_ = true;
    WriteUpdate update;
    update.action = WriteAction::ProtocolError;
    update.error = error;
    update.message = message;
    return update;
}

WriteUpdate WriteFlow::finish_update(WriteAction action) {
    WriteUpdate update;
    update.action = action;
    update.expected_data_sn = unsolicited_open_ ? unsolicited_data_sn_ : 0u;
    return update;
}

void WriteFlow::issue_r2ts(WriteUpdate& update) {
    while (active_r2ts_.size() <
               static_cast<std::size_t>(config_.max_outstanding_r2t) &&
           r2t_next_offset_ < expected_length_) {
        const std::uint32_t remaining = expected_length_ - r2t_next_offset_;
        const std::uint32_t length = std::min(remaining, config_.max_burst_length);

        ActiveR2t active;
        active.r2t_sn = next_r2t_sn_;
        active.offset = r2t_next_offset_;
        active.desired_length = length;
        active.next_offset = r2t_next_offset_;

        R2tRequest request;
        request.r2t_sn = active.r2t_sn;
        request.buffer_offset = active.offset;
        request.desired_length = active.desired_length;

        active_r2ts_.push_back(active);
        update.r2t_requests.push_back(request);
        ++next_r2t_sn_;
        r2t_next_offset_ += length;
    }
}

void WriteFlow::enter_r2t_phase() {
    unsolicited_open_ = false;
    r2t_next_offset_ = received_length_;
}

WriteUpdate WriteFlow::begin(const std::vector<std::uint8_t>& immediate_data) {
    if (started_) {
        return fail(WriteError::AlreadyStarted, "write flow already started");
    }
    started_ = true;

    WriteUpdate update;
    if (!validate_configuration(update)) {
        failed_ = true;
        return update;
    }

    const std::uint64_t immediate_size =
        static_cast<std::uint64_t>(immediate_data.size());
    if (immediate_size > static_cast<std::uint64_t>(expected_length_)) {
        return fail(WriteError::ImmediateDataTooLarge,
                    "immediate data exceeds expected transfer length");
    }
    if (immediate_size >
        static_cast<std::uint64_t>(config_.max_recv_data_segment_length)) {
        return fail(WriteError::ImmediateDataTooLarge,
                    "immediate data exceeds MaxRecvDataSegmentLength");
    }
    if (immediate_size != 0u && !config_.immediate_data) {
        return fail(WriteError::ImmediateDataNotSupported,
                    "ImmediateData is disabled");
    }
    if (!config_.initial_r2t && immediate_size != 0u &&
        immediate_size > static_cast<std::uint64_t>(config_.first_burst_length)) {
        return fail(WriteError::FirstBurstLengthExceeded,
                    "immediate data exceeds FirstBurstLength");
    }

    immediate_length_ = as_u32(immediate_data.size());
    received_length_ = immediate_length_;
    if (immediate_length_ != 0u) {
        std::copy(immediate_data.begin(), immediate_data.end(),
                  received_data_.begin());
    }

    if (received_length_ == expected_length_) {
        complete_ = true;
        return finish_update(WriteAction::Complete);
    }

    if (config_.initial_r2t) {
        enter_r2t_phase();
        issue_r2ts(update);
        update.action = WriteAction::R2tRequired;
        update.expected_data_sn = 0u;
        return update;
    }

    unsolicited_open_ = true;
    if (config_.first_burst_length == 0u ||
        immediate_length_ >= config_.first_burst_length) {
        enter_r2t_phase();
        issue_r2ts(update);
        update.action = WriteAction::R2tRequired;
        update.expected_data_sn = 0u;
        return update;
    }

    update.action = WriteAction::DataExpected;
    update.expected_data_sn = unsolicited_data_sn_;
    return update;
}

WriteUpdate WriteFlow::on_data_out(const Pdu& pdu) {
    if (!started_) {
        return fail(WriteError::NotStarted, "write flow has not started");
    }
    if (failed_) {
        return fail(WriteError::NotStarted, "write flow is already failed");
    }
    if (complete_) {
        return fail(WriteError::AlreadyComplete, "write flow is already complete");
    }
    if (pdu.opcode != Opcode::ScsiDataOut) {
        return fail(WriteError::UnexpectedPdu, "expected a SCSI Data-Out PDU");
    }

    const std::uint64_t data_size = static_cast<std::uint64_t>(pdu.data.size());
    if (data_size >
        static_cast<std::uint64_t>(config_.max_recv_data_segment_length)) {
        return fail(WriteError::DataSegmentTooLarge,
                    "Data-Out exceeds MaxRecvDataSegmentLength");
    }

    if (unsolicited_open_) {
        if (config_.initial_r2t) {
            return fail(WriteError::InitialR2TViolation,
                        "unsolicited Data-Out is forbidden when InitialR2T=Yes");
        }
        if (pdu.target_transfer_tag != kInvalidTargetTransferTag) {
            return fail(WriteError::InvalidTargetTransferTag,
                        "unsolicited Data-Out must use the reserved TTT");
        }
        if (pdu.data_sn != unsolicited_data_sn_) {
            return fail(WriteError::InvalidDataSn,
                        "unsolicited Data-Out DataSN is not contiguous");
        }

        const std::uint32_t expected_offset =
            immediate_length_ + unsolicited_length_;
        if (pdu.buffer_offset != expected_offset) {
            return fail(WriteError::InvalidBufferOffset,
                        "unsolicited Data-Out BufferOffset is out of order");
        }

        const std::uint64_t new_burst_total =
            static_cast<std::uint64_t>(immediate_length_) +
            static_cast<std::uint64_t>(unsolicited_length_) + data_size;
        if (new_burst_total >
            static_cast<std::uint64_t>(config_.first_burst_length)) {
            return fail(WriteError::FirstBurstLengthExceeded,
                        "unsolicited data exceeds FirstBurstLength");
        }
        if (static_cast<std::uint64_t>(expected_offset) + data_size >
            static_cast<std::uint64_t>(expected_length_)) {
            return fail(WriteError::DataOverrun,
                        "unsolicited Data-Out exceeds expected transfer length");
        }

        std::copy(pdu.data.begin(), pdu.data.end(),
                  received_data_.begin() + expected_offset);
        unsolicited_length_ += as_u32(pdu.data.size());
        received_length_ += as_u32(pdu.data.size());
        ++unsolicited_data_sn_;

        if (received_length_ == expected_length_) {
            complete_ = true;
            unsolicited_open_ = false;
            return finish_update(WriteAction::Complete);
        }

        if (pdu.data_out_final() ||
            static_cast<std::uint64_t>(immediate_length_) +
                    static_cast<std::uint64_t>(unsolicited_length_) >=
                static_cast<std::uint64_t>(config_.first_burst_length)) {
            WriteUpdate update;
            enter_r2t_phase();
            issue_r2ts(update);
            update.action = WriteAction::R2tRequired;
            update.expected_data_sn = 0u;
            return update;
        }

        return finish_update(WriteAction::DataExpected);
    }

    if (pdu.target_transfer_tag == kInvalidTargetTransferTag &&
        config_.initial_r2t) {
        return fail(WriteError::InitialR2TViolation,
                    "unsolicited Data-Out is forbidden when InitialR2T=Yes");
    }
    if (pdu.target_transfer_tag != target_transfer_tag_) {
        return fail(WriteError::InvalidTargetTransferTag,
                    "Data-Out TargetTransferTag does not match the command");
    }

    auto active = active_r2ts_.end();
    for (auto entry = active_r2ts_.begin(); entry != active_r2ts_.end(); ++entry) {
        if (entry->next_offset == pdu.buffer_offset) {
            active = entry;
            break;
        }
    }
    if (active == active_r2ts_.end()) {
        return fail(WriteError::InvalidBufferOffset,
                    "Data-Out BufferOffset does not match an outstanding R2T");
    }
    if (pdu.data_sn != active->next_data_sn) {
        return fail(WriteError::InvalidDataSn,
                    "Data-Out DataSN is not contiguous for this R2T sequence");
    }

    const std::uint32_t consumed = active->next_offset - active->offset;
    const std::uint32_t remaining = active->desired_length - consumed;
    if (data_size > static_cast<std::uint64_t>(remaining)) {
        return fail(WriteError::DataOverrun,
                    "Data-Out exceeds the outstanding R2T length");
    }
    if (pdu.data_out_final() && data_size < static_cast<std::uint64_t>(remaining)) {
        return fail(WriteError::UnexpectedFinalBit,
                    "F bit set before the R2T sequence is complete");
    }

    std::copy(pdu.data.begin(), pdu.data.end(),
              received_data_.begin() + pdu.buffer_offset);
    active->next_offset += as_u32(pdu.data.size());
    ++active->next_data_sn;
    received_length_ += as_u32(pdu.data.size());

    if (active->next_offset - active->offset == active->desired_length) {
        active_r2ts_.erase(active);
    }

    if (received_length_ == expected_length_) {
        complete_ = true;
        active_r2ts_.clear();
        return finish_update(WriteAction::Complete);
    }

    WriteUpdate update;
    issue_r2ts(update);
    update.action = update.r2t_requests.empty()
                        ? WriteAction::DataExpected
                        : WriteAction::R2tRequired;
    update.expected_data_sn = active_r2ts_.empty() ? 0u : active_r2ts_.front().next_data_sn;
    return update;
}

} // namespace iscsi
