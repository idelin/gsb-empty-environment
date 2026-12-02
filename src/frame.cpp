#include "profisafe_v26/frame.hpp"

namespace profisafe::v26 {

bool FrameCodec::valid_process_data_length(std::size_t length) noexcept {
    return length >= kMinimumProcessDataLength &&
           length <= kMaximumProcessDataLength;
}

ControlByte FrameCodec::parse_control_byte(std::uint8_t value) noexcept {
    ControlByte result;
    result.raw = value;
    result.loopcheck = (value & control_status_bits::kLoopcheck) != 0U;
    result.toggle_h = (value & control_status_bits::kControlToggleH) != 0U;
    result.activate_fv = (value & control_status_bits::kControlActivateFv) != 0U;
    result.use_to2 = (value & control_status_bits::kControlUseTo2) != 0U;
    result.r_cons_nr = (value & control_status_bits::kControlRConsNr) != 0U;
    result.oa_req = (value & control_status_bits::kControlOaReq) != 0U;
    result.i_par_en = (value & control_status_bits::kControlIParEn) != 0U;
    return result;
}

StatusByte FrameCodec::parse_status_byte(std::uint8_t value) noexcept {
    StatusByte result;
    result.raw = value;
    result.reserved_or_loopcheck = (value & control_status_bits::kLoopcheck) != 0U;
    result.cons_nr_r = (value & control_status_bits::kStatusConsNrR) != 0U;
    result.toggle_d = (value & control_status_bits::kStatusToggleD) != 0U;
    result.fv_activated = (value & control_status_bits::kStatusFvActivated) != 0U;
    result.wd_timeout = (value & control_status_bits::kStatusWdTimeout) != 0U;
    result.ce_crc = (value & control_status_bits::kStatusCeCrc) != 0U;
    result.device_fault_or_chf_ack_req =
        (value & control_status_bits::kStatusDeviceFaultOrChfAckReq) != 0U;
    result.i_par_ok = (value & control_status_bits::kStatusIParOk) != 0U;
    return result;
}

std::vector<std::uint8_t> FrameCodec::encode(
    const std::vector<std::uint8_t>& process_data,
    std::uint8_t control_status,
    std::uint16_t f_par_crc,
    std::uint32_t mnr,
    CrcLength crc_length) {
    if (!valid_process_data_length(process_data.size())) {
        return {};
    }

    std::vector<std::uint8_t> body = process_data;
    body.push_back(control_status);
    const std::uint32_t crc =
        calculate_crc2(body.data(), body.size(), f_par_crc, mnr, crc_length);

    std::vector<std::uint8_t> frame = std::move(body);
    if (crc_length == CrcLength::Crc32) {
        const auto bytes = encode_crc32_big_endian(crc);
        frame.insert(frame.end(), bytes.begin(), bytes.end());
    } else {
        const auto bytes = encode_crc24_big_endian(crc);
        frame.insert(frame.end(), bytes.begin(), bytes.end());
    }
    return frame;
}

Status FrameCodec::decode(const std::vector<std::uint8_t>& frame,
                         CrcLength expected_crc_length,
                         SafetyPdu& output) {
    const std::size_t crc_size = static_cast<std::size_t>(expected_crc_length);
    if (expected_crc_length != CrcLength::Crc24 &&
        expected_crc_length != CrcLength::Crc32) {
        return make_status(ResultCode::UnsupportedCrcLength,
                           "CRC2 length must be 3 or 4 octets");
    }
    if (frame.size() < 1U + 1U + crc_size) {
        return make_status(ResultCode::TruncatedFrame,
                           "Safety PDU is shorter than data + status + CRC2");
    }

    const std::size_t data_size = frame.size() - 1U - crc_size;
    if (!valid_process_data_length(data_size)) {
        return make_status(ResultCode::FrameLengthOutOfRange,
                           "F-I/O process data length must be 1..123 octets");
    }

    output.process_data.assign(frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(data_size));
    output.control_status = frame[data_size];
    const std::size_t crc_offset = data_size + 1U;
    if (expected_crc_length == CrcLength::Crc32) {
        output.crc2 = decode_crc32_big_endian(frame.data() + crc_offset);
    } else {
        output.crc2 = decode_crc24_big_endian(frame.data() + crc_offset);
    }
    output.crc_length = expected_crc_length;
    return Status{};
}

std::uint32_t FrameCodec::expected_crc2(const SafetyPdu& pdu,
                                       std::uint16_t f_par_crc,
                                       std::uint32_t mnr) {
    std::vector<std::uint8_t> body = pdu.process_data;
    body.push_back(pdu.control_status);
    return calculate_crc2(body, f_par_crc, mnr, pdu.crc_length);
}

} // namespace profisafe::v26
