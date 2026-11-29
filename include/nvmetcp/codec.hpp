#pragma once

#include "nvmetcp/crc32c.hpp"
#include "nvmetcp/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nvmetcp {

namespace detail {

inline std::uint16_t read_le16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

inline std::uint32_t read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

inline void write_le16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

inline void write_le32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

inline void append_le16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

inline void append_le32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

inline bool is_valid_alignment(std::uint8_t alignment) noexcept {
    return alignment >= 4U && (alignment & (alignment - 1U)) == 0U;
}

inline std::uint32_t align_up(std::uint32_t value,
                              std::uint32_t alignment) {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

inline void require_pdu_type(const ParsedPdu& pdu,
                             PduType expected,
                             const char* expected_name) {
    if (pdu.common.type != expected) {
        throw std::invalid_argument(std::string("expected ") + expected_name +
                                    " PDU");
    }
}

inline void require_header_size(const ParsedPdu& pdu,
                                std::size_t expected,
                                const char* pdu_name) {
    if (pdu.header.size() != expected) {
        throw std::invalid_argument(std::string(pdu_name) +
                                    " has an invalid header length");
    }
}

inline void require_min_header_size(const ParsedPdu& pdu,
                                    std::size_t minimum,
                                    const char* pdu_name) {
    if (pdu.header.size() < minimum) {
        throw std::invalid_argument(std::string(pdu_name) +
                                    " has an invalid header length");
    }
}

} // namespace detail

inline void encode_common_header(const CommonHeader& header,
                                 std::uint8_t* out) noexcept {
    out[0] = static_cast<std::uint8_t>(header.type);
    out[1] = header.flags;
    out[2] = header.header_length;
    out[3] = header.pdu_data_offset;
    detail::write_le32(out + 4, header.pdu_length);
}

inline CommonHeader decode_common_header(const std::uint8_t* data) noexcept {
    CommonHeader header;
    header.type = static_cast<PduType>(data[0]);
    header.flags = data[1];
    header.header_length = data[2];
    header.pdu_data_offset = data[3];
    header.pdu_length = detail::read_le32(data + 4);
    return header;
}

namespace detail {

inline std::vector<std::uint8_t>
encode_wire_pdu(PduType type,
                std::uint8_t base_flags,
                const std::vector<std::uint8_t>& specific_header,
                const std::vector<std::uint8_t>& data,
                const EncodingOptions& options,
                bool allow_digests,
                bool force_data_offset) {
    const std::uint32_t alignment = options.pdu_data_alignment;
    if (!is_valid_alignment(options.pdu_data_alignment)) {
        throw std::invalid_argument(
            "PDU data alignment must be a power of two and at least 4");
    }

    const std::size_t header_length_size = kCommonHeaderSize +
                                           specific_header.size();
    if (header_length_size > 255U) {
        throw std::invalid_argument("PDU header exceeds 255 bytes");
    }

    const bool has_header_digest = allow_digests && options.header_digest;
    const bool has_data_digest =
        allow_digests && options.data_digest && !data.empty();

    std::uint8_t flags = base_flags;
    if (has_header_digest) {
        flags = static_cast<std::uint8_t>(flags | kFlagHeaderDigest);
    }
    if (has_data_digest) {
        flags = static_cast<std::uint8_t>(flags | kFlagDataDigest);
    }

    const std::uint32_t header_length =
        static_cast<std::uint32_t>(header_length_size);
    const std::uint32_t header_digest_length =
        has_header_digest ? static_cast<std::uint32_t>(kDigestSize) : 0U;
    const std::uint32_t data_digest_length =
        has_data_digest ? static_cast<std::uint32_t>(kDigestSize) : 0U;

    std::uint32_t data_offset = 0;
    if (force_data_offset || !data.empty()) {
        const std::uint32_t minimum_offset =
            header_length + header_digest_length;
        data_offset = align_up(minimum_offset, alignment);
        if (data_offset > 255U) {
            throw std::invalid_argument(
                "PDU data offset cannot be represented in the 8-bit field");
        }
    }

    const std::uint64_t pdu_length_64 =
        data_offset == 0U
            ? static_cast<std::uint64_t>(header_length) +
                  header_digest_length
            : static_cast<std::uint64_t>(data_offset) + data.size() +
                  data_digest_length;
    if (pdu_length_64 > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument("PDU length overflows 32 bits");
    }
    const std::uint32_t pdu_length =
        static_cast<std::uint32_t>(pdu_length_64);

    CommonHeader common;
    common.type = type;
    common.flags = flags;
    common.header_length = static_cast<std::uint8_t>(header_length);
    common.pdu_data_offset = static_cast<std::uint8_t>(data_offset);
    common.pdu_length = pdu_length;

    std::vector<std::uint8_t> out(pdu_length, 0);
    encode_common_header(common, out.data());
    std::copy(specific_header.begin(), specific_header.end(),
              out.begin() + static_cast<std::ptrdiff_t>(kCommonHeaderSize));

    if (has_header_digest) {
        const std::uint32_t digest =
            crc32c(out.data(), header_length);
        detail::write_le32(out.data() + header_length, digest);
    }

    if (!data.empty()) {
        std::copy(data.begin(), data.end(),
                  out.begin() + static_cast<std::ptrdiff_t>(data_offset));
    }

    if (has_data_digest) {
        const std::uint32_t digest = crc32c(data);
        detail::write_le32(
            out.data() + static_cast<std::size_t>(data_offset) + data.size(),
            digest);
    }

    return out;
}

inline std::vector<std::uint8_t> ic_req_specific(const IcReq& req) {
    if (req.protocol_format_version != kProtocolFormatVersion1) {
        throw std::invalid_argument("unsupported ICReq protocol version");
    }
    if ((req.digest & static_cast<std::uint8_t>(~kDigestAll)) != 0U) {
        throw std::invalid_argument("ICReq digest contains reserved bits");
    }
    if (req.host_pdu_data_alignment != 0U &&
        !is_valid_alignment(req.host_pdu_data_alignment)) {
        throw std::invalid_argument("invalid ICReq host PDU alignment");
    }

    std::vector<std::uint8_t> specific;
    specific.reserve(kIcPduSize - kCommonHeaderSize);
    append_le16(specific, req.protocol_format_version);
    specific.push_back(req.host_pdu_data_alignment);
    specific.push_back(req.digest);
    append_le32(specific, req.max_r2t);
    specific.resize(kIcPduSize - kCommonHeaderSize, 0);
    return specific;
}

inline std::vector<std::uint8_t> ic_resp_specific(const IcResp& resp) {
    if (resp.protocol_format_version != kProtocolFormatVersion1) {
        throw std::invalid_argument("unsupported ICResp protocol version");
    }
    if ((resp.digest & static_cast<std::uint8_t>(~kDigestAll)) != 0U) {
        throw std::invalid_argument("ICResp digest contains reserved bits");
    }
    if (resp.controller_pdu_data_alignment != 0U &&
        !is_valid_alignment(resp.controller_pdu_data_alignment)) {
        throw std::invalid_argument("invalid ICResp controller PDU alignment");
    }
    if (resp.max_h2c_data == 0U || (resp.max_h2c_data % 4U) != 0U) {
        throw std::invalid_argument(
            "ICResp MAXH2CDATA must be a non-zero multiple of four");
    }

    std::vector<std::uint8_t> specific;
    specific.reserve(kIcPduSize - kCommonHeaderSize);
    append_le16(specific, resp.protocol_format_version);
    specific.push_back(resp.controller_pdu_data_alignment);
    specific.push_back(resp.digest);
    append_le32(specific, resp.max_h2c_data);
    specific.resize(kIcPduSize - kCommonHeaderSize, 0);
    return specific;
}

inline std::vector<std::uint8_t> term_specific(const TermReq& term) {
    if (term.type != PduType::H2cTermReq &&
        term.type != PduType::C2hTermReq) {
        throw std::invalid_argument("TermReq has a non-TermReq PDU type");
    }

    const std::size_t base =
        term.type == PduType::C2hTermReq ? kC2hTermHeaderSize
                                         : kH2cTermHeaderSize;
    const std::size_t maximum_message = 252U - base;
    const std::size_t message_size =
        std::min(term.message.size(), maximum_message);
    const std::size_t unpadded = base + message_size;
    const std::size_t header_size =
        static_cast<std::size_t>(detail::align_up(
            static_cast<std::uint32_t>(unpadded), 4U));

    std::vector<std::uint8_t> specific(header_size - kCommonHeaderSize, 0);
    detail::write_le16(specific.data(),
                       static_cast<std::uint16_t>(term.fatal_error_status));
    detail::write_le16(specific.data() + 2,
                       static_cast<std::uint16_t>(
                           term.fatal_error_information & 0xFFFFU));
    detail::write_le16(
        specific.data() + 4,
        static_cast<std::uint16_t>(term.fatal_error_information >> 16U));
    if (term.type == PduType::C2hTermReq) {
        std::copy(term.terminated_header.begin(),
                  term.terminated_header.end(),
                  specific.begin() + 8);
        std::copy(term.message.begin(),
                  term.message.begin() +
                      static_cast<std::ptrdiff_t>(message_size),
                  specific.begin() +
                      static_cast<std::ptrdiff_t>(kC2hTermHeaderSize -
                                                  kCommonHeaderSize));
    } else {
        std::copy(term.message.begin(),
                  term.message.begin() +
                      static_cast<std::ptrdiff_t>(message_size),
                  specific.begin() +
                      static_cast<std::ptrdiff_t>(kH2cTermHeaderSize -
                                                  kCommonHeaderSize));
    }
    return specific;
}

} // namespace detail

inline std::vector<std::uint8_t>
encode_ic_req(const IcReq& request,
              const EncodingOptions& = EncodingOptions{}) {
    return detail::encode_wire_pdu(PduType::IcReq, 0,
                                   detail::ic_req_specific(request), {},
                                   EncodingOptions{}, false, false);
}

inline std::vector<std::uint8_t>
encode_ic_resp(const IcResp& response,
               const EncodingOptions& = EncodingOptions{}) {
    return detail::encode_wire_pdu(PduType::IcResp, 0,
                                   detail::ic_resp_specific(response), {},
                                   EncodingOptions{}, false, false);
}

inline std::vector<std::uint8_t>
encode_capsule_cmd(const CapsuleCmd& capsule,
                   const EncodingOptions& options = EncodingOptions{}) {
    std::vector<std::uint8_t> specific(capsule.command.begin(),
                                       capsule.command.end());
    return detail::encode_wire_pdu(PduType::CapsuleCmd, 0, specific,
                                   capsule.in_capsule_data, options, true,
                                   false);
}

inline std::vector<std::uint8_t>
encode_capsule_resp(const CapsuleResp& capsule,
                    const EncodingOptions& options = EncodingOptions{}) {
    std::vector<std::uint8_t> specific(capsule.completion.begin(),
                                       capsule.completion.end());
    return detail::encode_wire_pdu(PduType::CapsuleResp, 0, specific, {},
                                   options, true, false);
}

inline std::vector<std::uint8_t>
encode_h2c_data(const H2cData& data_pdu,
                const EncodingOptions& options = EncodingOptions{}) {
    if (data_pdu.data.empty()) {
        throw std::invalid_argument("H2CData must carry at least one byte");
    }
    if (data_pdu.data_length != 0U &&
        data_pdu.data_length != data_pdu.data.size()) {
        throw std::invalid_argument("H2CData data length mismatch");
    }
    std::vector<std::uint8_t> specific;
    specific.reserve(kDataHeaderSize - kCommonHeaderSize);
    detail::append_le16(specific, data_pdu.cccid);
    detail::append_le16(specific, data_pdu.ttag);
    detail::append_le32(specific, data_pdu.data_offset);
    detail::append_le32(
        specific, static_cast<std::uint32_t>(data_pdu.data.size()));
    detail::append_le32(specific, options.encode_data_sequence
                                      ? data_pdu.data_seq
                                      : 0U);
    const std::uint8_t base_flags =
        data_pdu.last_pdu ? kFlagLastPdu : 0U;
    return detail::encode_wire_pdu(PduType::H2cData, base_flags, specific,
                                   data_pdu.data, options, true, true);
}

inline std::vector<std::uint8_t>
encode_c2h_data(const C2hData& data_pdu,
                const EncodingOptions& options = EncodingOptions{}) {
    if (data_pdu.data.empty()) {
        throw std::invalid_argument("C2HData must carry at least one byte");
    }
    if (data_pdu.data_length != 0U &&
        data_pdu.data_length != data_pdu.data.size()) {
        throw std::invalid_argument("C2HData data length mismatch");
    }
    std::vector<std::uint8_t> specific;
    specific.reserve(kDataHeaderSize - kCommonHeaderSize);
    detail::append_le16(specific, data_pdu.cccid);
    detail::append_le16(specific, data_pdu.ttag);
    detail::append_le32(specific, data_pdu.data_offset);
    detail::append_le32(
        specific, static_cast<std::uint32_t>(data_pdu.data.size()));
    detail::append_le32(specific, options.encode_data_sequence
                                      ? data_pdu.data_seq
                                      : 0U);
    std::uint8_t base_flags = 0;
    if (data_pdu.last_pdu) {
        base_flags = static_cast<std::uint8_t>(base_flags | kFlagLastPdu);
    }
    if (data_pdu.success) {
        base_flags = static_cast<std::uint8_t>(base_flags | kFlagSuccess);
    }
    return detail::encode_wire_pdu(PduType::C2hData, base_flags, specific,
                                   data_pdu.data, options, true, true);
}

inline std::vector<std::uint8_t>
encode_r2t(const R2t& r2t,
           const EncodingOptions& options = EncodingOptions{}) {
    std::vector<std::uint8_t> specific;
    specific.reserve(kR2tHeaderSize - kCommonHeaderSize);
    detail::append_le16(specific, r2t.cccid);
    detail::append_le16(specific, r2t.ttag);
    detail::append_le32(specific, r2t.r2t_offset);
    detail::append_le32(specific, r2t.r2t_length);
    detail::append_le32(specific, 0U);
    return detail::encode_wire_pdu(PduType::R2t, 0, specific, {}, options,
                                   true, false);
}

inline std::vector<std::uint8_t>
encode_term_req(const TermReq& term,
                const EncodingOptions& options = EncodingOptions{}) {
    return detail::encode_wire_pdu(term.type, 0, detail::term_specific(term),
                                   {}, options, true, false);
}

inline TermReq make_term_req(
    FatalErrorStatus status,
    std::uint32_t information,
    std::string message,
    PduType type = PduType::H2cTermReq,
    const CommonHeader* offending_header = nullptr) {
    TermReq term;
    term.type = type;
    term.fatal_error_status = status;
    term.fatal_error_information = information;
    term.message = std::move(message);
    if (offending_header != nullptr) {
        encode_common_header(*offending_header, term.terminated_header.data());
    }
    return term;
}

inline TermReq make_term_req(
    const FlowError& flow_error,
    PduType type = PduType::H2cTermReq,
    const CommonHeader* offending_header = nullptr) {
    return make_term_req(
        flow_error.status,
        flow_error.information,
        flow_error.message, type, offending_header);
}

inline std::vector<std::uint8_t>
encode_error_term_request(const ProtocolError& error,
                          LocalSide local_side,
                          const EncodingOptions& options = EncodingOptions{}) {
    const PduType type = local_side == LocalSide::Host
                             ? PduType::H2cTermReq
                             : PduType::C2hTermReq;
    CommonHeader offending;
    offending.type = static_cast<PduType>(error.offending_header[0]);
    offending.flags = error.offending_header[1];
    offending.header_length = error.offending_header[2];
    offending.pdu_data_offset = error.offending_header[3];
    offending.pdu_length = detail::read_le32(error.offending_header.data() + 4);
    const TermReq term = make_term_req(error.status, error.information,
                                       error.message, type, &offending);
    return encode_term_req(term, options);
}

inline std::vector<std::uint8_t>
encode_flow_error_term_request(
    const FlowError& error,
    LocalSide local_side,
    const CommonHeader* offending_header = nullptr,
    const EncodingOptions& options = EncodingOptions{}) {
    const PduType type = local_side == LocalSide::Host
                             ? PduType::H2cTermReq
                             : PduType::C2hTermReq;
    return encode_term_req(make_term_req(error, type, offending_header),
                           options);
}

inline IcReq decode_ic_req(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::IcReq, "ICReq");
    detail::require_header_size(pdu, kIcPduSize, "ICReq");
    if (pdu.common.pdu_data_offset != 0U || !pdu.data.empty()) {
        throw std::invalid_argument("ICReq must not contain PDU data");
    }
    IcReq request;
    request.protocol_format_version = detail::read_le16(pdu.header.data() + 8);
    request.host_pdu_data_alignment = pdu.header[10];
    request.digest = pdu.header[11];
    request.max_r2t = detail::read_le32(pdu.header.data() + 12);
    return request;
}

inline IcResp decode_ic_resp(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::IcResp, "ICResp");
    detail::require_header_size(pdu, kIcPduSize, "ICResp");
    if (pdu.common.pdu_data_offset != 0U || !pdu.data.empty()) {
        throw std::invalid_argument("ICResp must not contain PDU data");
    }
    IcResp response;
    response.protocol_format_version =
        detail::read_le16(pdu.header.data() + 8);
    response.controller_pdu_data_alignment = pdu.header[10];
    response.digest = pdu.header[11];
    response.max_h2c_data = detail::read_le32(pdu.header.data() + 12);
    return response;
}

inline CapsuleCmd decode_capsule_cmd(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::CapsuleCmd, "CapsuleCmd");
    detail::require_header_size(pdu, kCapsuleCmdHeaderSize, "CapsuleCmd");
    CapsuleCmd capsule;
    std::copy(pdu.header.begin() + kCommonHeaderSize, pdu.header.end(),
              capsule.command.begin());
    capsule.in_capsule_data = pdu.data;
    return capsule;
}

inline CapsuleResp decode_capsule_resp(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::CapsuleResp, "CapsuleResp");
    detail::require_header_size(pdu, kCapsuleRespHeaderSize, "CapsuleResp");
    if (!pdu.data.empty()) {
        throw std::invalid_argument("CapsuleResp must not contain PDU data");
    }
    CapsuleResp capsule;
    std::copy(pdu.header.begin() + kCommonHeaderSize, pdu.header.end(),
              capsule.completion.begin());
    return capsule;
}

inline H2cData decode_h2c_data(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::H2cData, "H2CData");
    detail::require_header_size(pdu, kDataHeaderSize, "H2CData");
    H2cData data_pdu;
    data_pdu.cccid = detail::read_le16(pdu.header.data() + 8);
    data_pdu.ttag = detail::read_le16(pdu.header.data() + 10);
    data_pdu.data_offset = detail::read_le32(pdu.header.data() + 12);
    data_pdu.data_length = detail::read_le32(pdu.header.data() + 16);
    data_pdu.data_seq = detail::read_le32(pdu.header.data() + 20);
    data_pdu.last_pdu = (pdu.common.flags & kFlagLastPdu) != 0U;
    if (data_pdu.data_length != pdu.data.size()) {
        throw std::invalid_argument(
            "H2CData header length does not match PDU data");
    }
    data_pdu.data = pdu.data;
    return data_pdu;
}

inline C2hData decode_c2h_data(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::C2hData, "C2HData");
    detail::require_header_size(pdu, kDataHeaderSize, "C2HData");
    C2hData data_pdu;
    data_pdu.cccid = detail::read_le16(pdu.header.data() + 8);
    data_pdu.ttag = detail::read_le16(pdu.header.data() + 10);
    data_pdu.data_offset = detail::read_le32(pdu.header.data() + 12);
    data_pdu.data_length = detail::read_le32(pdu.header.data() + 16);
    data_pdu.data_seq = detail::read_le32(pdu.header.data() + 20);
    data_pdu.last_pdu = (pdu.common.flags & kFlagLastPdu) != 0U;
    data_pdu.success = (pdu.common.flags & kFlagSuccess) != 0U;
    if (data_pdu.data_length != pdu.data.size()) {
        throw std::invalid_argument(
            "C2HData header length does not match PDU data");
    }
    data_pdu.data = pdu.data;
    return data_pdu;
}

inline R2t decode_r2t(const ParsedPdu& pdu) {
    detail::require_pdu_type(pdu, PduType::R2t, "R2T");
    detail::require_header_size(pdu, kR2tHeaderSize, "R2T");
    if (!pdu.data.empty()) {
        throw std::invalid_argument("R2T must not contain PDU data");
    }
    R2t r2t;
    r2t.cccid = detail::read_le16(pdu.header.data() + 8);
    r2t.ttag = detail::read_le16(pdu.header.data() + 10);
    r2t.r2t_offset = detail::read_le32(pdu.header.data() + 12);
    r2t.r2t_length = detail::read_le32(pdu.header.data() + 16);
    return r2t;
}

inline TermReq decode_term_req(const ParsedPdu& pdu) {
    if (pdu.common.type != PduType::H2cTermReq &&
        pdu.common.type != PduType::C2hTermReq) {
        throw std::invalid_argument("PDU is not a TermReq");
    }
    const std::size_t base = pdu.common.type == PduType::C2hTermReq
                                 ? kC2hTermHeaderSize
                                 : kH2cTermHeaderSize;
    detail::require_min_header_size(pdu, base, "TermReq");
    if (!pdu.data.empty()) {
        throw std::invalid_argument("TermReq must not contain PDU data");
    }

    TermReq term;
    term.type = pdu.common.type;
    term.fatal_error_status = static_cast<FatalErrorStatus>(
        detail::read_le16(pdu.header.data() + 8));
    term.fatal_error_information =
        static_cast<std::uint32_t>(
            detail::read_le16(pdu.header.data() + 10)) |
        (static_cast<std::uint32_t>(
             detail::read_le16(pdu.header.data() + 12))
         << 16U);
    if (term.type == PduType::C2hTermReq) {
        std::copy(pdu.header.begin() + 16, pdu.header.begin() + 24,
                  term.terminated_header.begin());
    }
    const std::size_t message_offset =
        pdu.common.type == PduType::C2hTermReq ? kC2hTermHeaderSize
                                               : kH2cTermHeaderSize;
    std::size_t message_length = pdu.header.size() - message_offset;
    while (message_length > 0U &&
           pdu.header[message_offset + message_length - 1U] == 0U) {
        --message_length;
    }
    term.message.assign(
        reinterpret_cast<const char*>(pdu.header.data() + message_offset),
        message_length);
    return term;
}

} // namespace nvmetcp
