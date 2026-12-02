#include "profisafe_v26/session.hpp"

#include <cstdio>
#include <stdexcept>
#include <utility>

namespace profisafe::v26 {

SafetyChannel::SafetyChannel(FParameterBlock parameters,
                             Role role,
                             std::uint64_t now_ms)
    : parameters_(std::move(parameters)),
      role_(role),
      last_valid_ms_(now_ms),
      last_activity_ms_(now_ms) {
    Status validation = validate_parameter_block(parameters_);
    if (!validation.ok()) {
        throw std::invalid_argument(validation.message);
    }
    if (parameters_.f_par_crc != calculate_f_par_crc(parameters_)) {
        throw std::invalid_argument("F_Par_CRC does not match the F-Parameter block");
    }
}

void SafetyChannel::latch_fault(ResultCode code,
                                 std::string message,
                                 std::uint64_t /*now_ms*/) {
    latch_protection(code, std::move(message));
}

void SafetyChannel::latch_protection(ResultCode code, std::string message) {
    fv_activated_ = true;
    acknowledgement_required_ = true;
    oa_request_ = true;
    last_error_ = code;
    last_message_ = std::move(message);
    ++fault_count_;
    if (code == ResultCode::WatchdogTimeout) {
        wd_timeout_latched_ = true;
    }
}

bool SafetyChannel::watchdog_expired(std::uint64_t now_ms) const noexcept {
    if (now_ms < last_valid_ms_) {
        return false;
    }
    return now_ms - last_valid_ms_ >
           static_cast<std::uint64_t>(parameters_.f_wd_time_ms);
}

void SafetyChannel::check_watchdog(std::uint64_t now_ms) {
    if (watchdog_expired(now_ms)) {
        latch_protection(ResultCode::WatchdogTimeout,
                         "F_WD_Time expired before a valid Safety PDU arrived");
    }
}

std::uint8_t SafetyChannel::compose_byte(const OutgoingOptions& options,
                                         std::uint8_t toggle) const {
    std::uint8_t byte = 0;
    if (options.loopcheck) {
        byte |= control_status_bits::kLoopcheck;
    }
    if ((toggle & 0x01U) != 0U) {
        byte |= control_status_bits::kToggleHOrD;
    }

    if (role_ == Role::FHost) {
        if (options.activate_fv) {
            byte |= control_status_bits::kControlActivateFv;
        }
        if (options.use_to2) {
            byte |= control_status_bits::kControlUseTo2;
        }
        if (options.r_cons_nr) {
            byte |= control_status_bits::kControlRConsNr;
        }
        if (options.oa_c || oa_c_pending_) {
            byte |= control_status_bits::kControlOaReq;
        }
        if (options.i_par_en) {
            byte |= control_status_bits::kControlIParEn;
        }
    } else {
        if (options.cons_nr_r) {
            byte |= control_status_bits::kStatusConsNrR;
        }
        if (options.fv_activated || fv_activated_) {
            byte |= control_status_bits::kStatusFvActivated;
        }
        if (options.wd_timeout || wd_timeout_latched_) {
            byte |= control_status_bits::kStatusWdTimeout;
        }
        if (options.ce_crc ||
            last_error_ == ResultCode::CrcMismatch ||
            last_error_ == ResultCode::MnrDesync) {
            byte |= control_status_bits::kStatusCeCrc;
        }
        if (options.device_fault) {
            byte |= control_status_bits::kStatusDeviceFaultOrChfAckReq;
        }
        if (options.i_par_ok) {
            byte |= control_status_bits::kStatusIParOk;
        }
    }
    return byte;
}

std::vector<std::uint8_t> SafetyChannel::build_outgoing(
    const std::vector<std::uint8_t>& process_data,
    std::uint64_t now_ms,
    const OutgoingOptions& options) {
    last_activity_ms_ = now_ms;

    if (!FrameCodec::valid_process_data_length(process_data.size())) {
        latch_protection(ResultCode::FrameLengthOutOfRange,
                         "Outgoing F-I/O data length must be 1..123 octets");
        return {};
    }

    std::uint8_t toggle = sequence_.expected_toggle;
    std::uint32_t mnr = sequence_.next_mnr();
    if (role_ == Role::FDevice && has_pending_device_response_) {
        toggle = pending_device_toggle_;
        mnr = pending_device_mnr_;
    }

    const std::uint8_t control_status = compose_byte(options, toggle);
    std::vector<std::uint8_t> frame = FrameCodec::encode(
        process_data, control_status, parameters_.f_par_crc, mnr,
        parameters_.f_crc_length);

    if (role_ == Role::FHost && (options.oa_c || oa_c_pending_)) {
        oa_c_pending_ = false;
    }
    if (role_ == Role::FDevice) {
        has_pending_device_response_ = false;
    }
    return frame;
}

void SafetyChannel::handle_incoming_semantics(const AcceptResult& result,
                                              std::uint64_t now_ms) {
    if (role_ == Role::FHost) {
        const StatusByte& status = result.status_byte;
        peer_fv_activated_ = status.fv_activated;

        if (status.cons_nr_r) {
            sequence_.reset(1U, 0U);
        }
        if (status.wd_timeout) {
            latch_protection(ResultCode::WatchdogTimeout,
                             "F-Device Status Byte reports WD_timeout");
        } else if (status.ce_crc) {
            latch_protection(ResultCode::PeerCommunicationFault,
                             "F-Device Status Byte reports CE_CRC/MNR error");
        } else if (status.device_fault_or_chf_ack_req) {
            oa_request_ = true;
            latch_protection(ResultCode::PeerCommunicationFault,
                             "F-Device reports Device_Fault or ChF_Ack_Req/OA_Req");
        } else if (status.fv_activated) {
            latch_protection(ResultCode::ActivateFv,
                             "F-Device Status Byte reports FV_activated");
        }
    } else {
        const ControlByte& control = result.control;
        if (control.r_cons_nr) {
            sequence_.reset(1U, 0U);
        }
        if (control.activate_fv) {
            latch_protection(ResultCode::ActivateFv,
                             "F-Host Control Byte commands Activate_FV");
        }
        if (control.oa_req) {
            clear_protection_after_ack(now_ms);
        }
    }
}

void SafetyChannel::clear_protection_after_ack(std::uint64_t now_ms) {
    fv_activated_ = false;
    acknowledgement_required_ = false;
    oa_request_ = false;
    communication_restored_ = false;
    wd_timeout_latched_ = false;
    last_error_ = ResultCode::Ok;
    last_message_.clear();
    last_valid_ms_ = now_ms;
}

AcceptResult SafetyChannel::accept_incoming(const std::vector<std::uint8_t>& frame,
                                            std::uint64_t now_ms) {
    AcceptResult result;
    last_activity_ms_ = now_ms;
    check_watchdog(now_ms);

    Status decode_status =
        FrameCodec::decode(frame, parameters_.f_crc_length, result.pdu);
    if (!decode_status.ok()) {
        result.status = decode_status;
        latch_protection(decode_status.code, decode_status.message);
        return result;
    }

    result.control = FrameCodec::parse_control_byte(result.pdu.control_status);
    result.status_byte = FrameCodec::parse_status_byte(result.pdu.control_status);

    const std::uint8_t received_toggle =
        static_cast<std::uint8_t>((result.pdu.control_status &
                                    control_status_bits::kToggleHOrD) != 0U ? 1U : 0U);
    const std::uint32_t expected_mnr = sequence_.next_mnr();
    const std::uint8_t expected_toggle = sequence_.expected_toggle;
    const std::uint32_t calculated_crc = FrameCodec::expected_crc2(
        result.pdu, parameters_.f_par_crc, expected_mnr);

    result.toggle = received_toggle;
    result.mnr = expected_mnr;

    if (received_toggle != expected_toggle) {
        result.status = make_status(
            ResultCode::ReplayToggleFrozen,
            "Toggle bit is stale or out of synchronization; expected " +
                std::to_string(static_cast<unsigned>(expected_toggle)) +
                " but received " +
                std::to_string(static_cast<unsigned>(received_toggle)));
        latch_protection(ResultCode::ReplayToggleFrozen, result.status.message);
        return result;
    }

    if (result.pdu.crc2 != calculated_crc) {
        result.status = make_status(
            ResultCode::MnrDesync,
            "CRC2 mismatch for incremented MNR " + std::to_string(expected_mnr) +
                " with bound F_Par_CRC=0x" +
                [&] {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "%04X",
                                   static_cast<unsigned>(parameters_.f_par_crc));
                    return std::string(buffer);
                }());
        latch_protection(ResultCode::MnrDesync, result.status.message);
        return result;
    }

    sequence_.commit(expected_mnr, received_toggle);
    ++accepted_count_;
    last_valid_ms_ = now_ms;
    communication_restored_ = true;
    result.accepted = true;
    result.mnr = sequence_.committed_mnr;
    result.status = Status{};
    const ResultCode error_before_semantics = last_error_;

    if (role_ == Role::FDevice) {
        has_pending_device_response_ = true;
        pending_device_toggle_ = received_toggle;
        pending_device_mnr_ = sequence_.committed_mnr;
    }

    handle_incoming_semantics(result, now_ms);
    if (fv_activated_ && last_error_ != ResultCode::Ok &&
        last_error_ != error_before_semantics) {
        result.status = make_status(last_error_, last_message_);
    }
    return result;
}

Status SafetyChannel::tick(std::uint64_t now_ms) {
    if (watchdog_expired(now_ms)) {
        latch_protection(ResultCode::WatchdogTimeout,
                         "Watchdog timer exceeded F_WD_Time");
        return make_status(ResultCode::WatchdogTimeout, last_message_);
    }
    return Status{};
}

Status SafetyChannel::operator_acknowledge(std::uint64_t now_ms) {
    if (acknowledgement_required_ || fv_activated_) {
        if (!communication_restored_) {
            return make_status(ResultCode::AcknowledgementNotReady,
                                "Operator OA_C rejected until a valid resynchronized PDU is received");
        }
        clear_protection_after_ack(now_ms);
    } else {
        last_valid_ms_ = now_ms;
    }

    // The explicit OA_C edge is carried by the next outgoing Control Byte.
    oa_c_pending_ = true;
    return Status{};
}

void SafetyChannel::reset_sequence(std::uint32_t initial_mnr,
                                   std::uint8_t toggle,
                                   std::uint64_t now_ms) noexcept {
    sequence_.reset(initial_mnr, toggle);
    has_pending_device_response_ = false;
    last_valid_ms_ = now_ms;
}

} // namespace profisafe::v26
