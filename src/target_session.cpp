#include "iscsi/target_session.hpp"

#include <utility>

namespace iscsi {

TargetSession::TargetSession(TargetSessionConfig config)
    : config_(config),
      parser_(config.digest, config.max_recv_data_segment_length),
      command_window_(config.initial_exp_cmd_sn,
                      config.command_window == 0u
                          ? 0xffffffffu
                          : config.initial_exp_cmd_sn + config.command_window - 1u,
                      config.command_window),
      next_stat_sn_(config.initial_stat_sn) {
}

std::uint32_t TargetSession::allocate_target_transfer_tag() noexcept {
    std::uint32_t tag = next_target_transfer_tag_;
    ++next_target_transfer_tag_;
    if (next_target_transfer_tag_ == 0u ||
        next_target_transfer_tag_ == kInvalidTargetTransferTag) {
        next_target_transfer_tag_ = 1u;
    }
    return tag;
}

void TargetSession::add_reject(RejectReason reason,
                               const Pdu& source,
                               TargetResult& result,
                               std::uint16_t detail) {
    std::vector<std::uint8_t> rejected_header;
    if (source.has_raw_bhs) {
        rejected_header.assign(source.raw_bhs.begin(), source.raw_bhs.end());
    } else {
        const auto encoded = source.encode_bhs();
        rejected_header.assign(encoded.begin(), encoded.end());
    }

    result.outgoing.push_back(Pdu::reject(
        reason, source.initiator_task_tag, next_stat_sn_,
        command_window_.exp_cmd_sn(), command_window_.max_cmd_sn(), detail,
        std::move(rejected_header)));
    ++next_stat_sn_;
}

void TargetSession::add_r2t_pdus(const Pdu& command,
                                 const WriteFlow& flow,
                                 const WriteUpdate& update,
                                 TargetResult& result) {
    for (const R2tRequest& request : update.r2t_requests) {
        result.outgoing.push_back(Pdu::r2t(
            command.initiator_task_tag, flow.target_transfer_tag(), next_stat_sn_,
            command_window_.exp_cmd_sn(), command_window_.max_cmd_sn(),
            request.r2t_sn, request.buffer_offset, request.desired_length,
            command.lun));
    }
}

void TargetSession::process_delivered_command(const Pdu& pdu,
                                              TargetResult& result) {
    result.delivered_commands.push_back(pdu);
    if (!pdu.command_write()) {
        return;
    }
    if (writes_.find(pdu.initiator_task_tag) != writes_.end()) {
        add_reject(RejectReason::FormatError, pdu, result);
        return;
    }

    const std::uint32_t target_transfer_tag = allocate_target_transfer_tag();
    auto flow = std::make_unique<WriteFlow>(
        WriteFlowConfig{config_.immediate_data, config_.initial_r2t,
                        config_.first_burst_length, config_.max_burst_length,
                        config_.max_recv_data_segment_length,
                        config_.max_outstanding_r2t},
        pdu.expected_data_transfer_length, target_transfer_tag);

    const WriteUpdate update = flow->begin(pdu.data);
    switch (update.action) {
    case WriteAction::R2tRequired:
        add_r2t_pdus(pdu, *flow, update, result);
        writes_.emplace(pdu.initiator_task_tag, std::move(flow));
        break;
    case WriteAction::DataExpected:
        writes_.emplace(pdu.initiator_task_tag, std::move(flow));
        break;
    case WriteAction::Complete:
        result.completed_writes.push_back(
            CompletedWrite{pdu.initiator_task_tag, target_transfer_tag,
                           flow->received_data()});
        result.outgoing.push_back(Pdu::scsi_response(
            pdu.initiator_task_tag, next_stat_sn_,
            command_window_.exp_cmd_sn(), command_window_.max_cmd_sn()));
        ++next_stat_sn_;
        break;
    case WriteAction::ProtocolError:
        add_reject(RejectReason::FormatError, pdu, result);
        break;
    }
}

void TargetSession::process_data_out(const Pdu& pdu, TargetResult& result) {
    const auto entry = writes_.find(pdu.initiator_task_tag);
    if (entry == writes_.end()) {
        add_reject(RejectReason::FormatError, pdu, result);
        return;
    }

    WriteFlow& flow = *entry->second;
    const WriteUpdate update = flow.on_data_out(pdu);
    switch (update.action) {
    case WriteAction::R2tRequired:
        add_r2t_pdus(pdu, flow, update, result);
        break;
    case WriteAction::DataExpected:
        break;
    case WriteAction::Complete:
        result.completed_writes.push_back(
            CompletedWrite{pdu.initiator_task_tag, flow.target_transfer_tag(),
                           flow.received_data()});
        result.outgoing.push_back(Pdu::scsi_response(
            pdu.initiator_task_tag, next_stat_sn_,
            command_window_.exp_cmd_sn(), command_window_.max_cmd_sn()));
        ++next_stat_sn_;
        writes_.erase(entry);
        break;
    case WriteAction::ProtocolError:
        add_reject(RejectReason::FormatError, pdu, result);
        writes_.erase(entry);
        break;
    }
}

void TargetSession::process_pdu(const Pdu& pdu, TargetResult& result) {
    if (!is_supported_opcode(pdu.opcode)) {
        add_reject(RejectReason::FormatError, pdu, result);
        return;
    }

    switch (pdu.opcode) {
    case Opcode::ScsiCommand: {
        CmdSnResult admission = command_window_.receive(pdu);
        switch (admission.disposition) {
        case CmdSnDisposition::Delivered:
        case CmdSnDisposition::ImmediateDelivered:
            for (const Pdu& delivered : admission.delivered) {
                process_delivered_command(delivered, result);
            }
            break;
        case CmdSnDisposition::Queued:
            break;
        case CmdSnDisposition::Duplicate:
        case CmdSnDisposition::OutOfWindow:
            result.dropped_commands.push_back(pdu);
            break;
        }
        break;
    }
    case Opcode::ScsiDataOut:
        process_data_out(pdu, result);
        break;
    case Opcode::NopOut:
        if (pdu.initiator_task_tag != 0xffffffffu) {
            result.outgoing.push_back(Pdu::nop_in(
                pdu.initiator_task_tag, pdu.target_transfer_tag, next_stat_sn_,
                command_window_.exp_cmd_sn(), command_window_.max_cmd_sn(), pdu.data));
            ++next_stat_sn_;
        }
        break;
    case Opcode::ScsiResponse:
    case Opcode::ScsiDataIn:
    case Opcode::R2t:
    case Opcode::NopIn:
    case Opcode::Reject:
        add_reject(RejectReason::FormatError, pdu, result);
        break;
    }
}

TargetResult TargetSession::receive_pdu(const Pdu& pdu) {
    TargetResult result;
    process_pdu(pdu, result);
    return result;
}

TargetResult TargetSession::receive_bytes(const std::uint8_t* data,
                                          std::size_t size) {
    TargetResult result;
    parser_.append(data, size);

    while (true) {
        ParseResult parsed = parser_.next();
        if (parsed.status == ParseStatus::NeedMore) {
            break;
        }
        if (parsed.status == ParseStatus::ProtocolError) {
            result.error = parsed.message;
            result.connection_fatal = true;
            break;
        }
        if (parsed.status == ParseStatus::DigestError) {
            const RejectReason reason = parsed.digest_error == DigestError::Header
                                            ? RejectReason::HeaderDigestError
                                            : RejectReason::DataDigestError;
            add_reject(reason, parsed.pdu, result);
            continue;
        }
        process_pdu(parsed.pdu, result);
    }

    return result;
}

TargetResult TargetSession::receive_bytes(const std::vector<std::uint8_t>& data) {
    return receive_bytes(data.data(), data.size());
}

} // namespace iscsi
