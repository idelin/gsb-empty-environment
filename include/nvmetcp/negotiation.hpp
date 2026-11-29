#pragma once

#include "nvmetcp/codec.hpp"
#include "nvmetcp/types.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace nvmetcp {

struct ControllerNegotiationConfig {
    bool support_header_digest = true;
    bool support_data_digest = true;
    bool require_requested_digests = false;
    bool enforce_minimum_max_h2c_data = true;
    std::uint32_t max_h2c_data = 65536;
    std::uint8_t controller_pdu_data_alignment = 0;
};

struct NegotiatedParameters {
    std::uint16_t protocol_format_version = kProtocolFormatVersion1;
    bool header_digest = false;
    bool data_digest = false;
    std::uint32_t max_r2t = 0;
    std::uint32_t max_h2c_data = 0;
    std::uint8_t host_pdu_data_alignment = 0;
    std::uint8_t controller_pdu_data_alignment = 0;
};

namespace detail {

inline bool valid_pdu_alignment(std::uint8_t alignment) noexcept {
    return alignment == 0U ||
           (alignment >= 4U && (alignment & (alignment - 1U)) == 0U);
}

inline void set_negotiation_error(ProtocolError& error,
                                  FatalErrorStatus status,
                                  std::uint32_t information,
                                  std::string message) {
    error = ProtocolError{};
    error.status = status;
    error.information = information;
    error.message = std::move(message);
}

} // namespace detail

inline bool validate_ic_req(const IcReq& request,
                            ProtocolError& error) noexcept {
    if (request.protocol_format_version != kProtocolFormatVersion1) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 8,
            "unsupported NVMe/TCP protocol format version");
        return false;
    }
    if ((request.digest & static_cast<std::uint8_t>(~kDigestAll)) != 0U) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 11,
            "ICReq digest field contains reserved bits");
        return false;
    }
    if (!detail::valid_pdu_alignment(request.host_pdu_data_alignment)) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 10,
            "ICReq host PDU data alignment is invalid");
        return false;
    }
    return true;
}

inline bool negotiate(const IcReq& request,
                      const ControllerNegotiationConfig& config,
                      IcResp& response,
                      ProtocolError* error = nullptr,
                      NegotiatedParameters* negotiated = nullptr) {
    ProtocolError local_error;
    if (!validate_ic_req(request, local_error)) {
        if (error != nullptr) {
            *error = std::move(local_error);
        }
        return false;
    }
    if (!detail::valid_pdu_alignment(
            config.controller_pdu_data_alignment)) {
        detail::set_negotiation_error(
            local_error, FatalErrorStatus::UnsupportedParameter, 10,
            "controller PDU data alignment is invalid");
        if (error != nullptr) {
            *error = std::move(local_error);
        }
        return false;
    }
    if (config.max_h2c_data == 0U ||
        (config.max_h2c_data % 4U) != 0U ||
        (config.enforce_minimum_max_h2c_data &&
         config.max_h2c_data < kMinimumMaxH2cData)) {
        detail::set_negotiation_error(
            local_error, FatalErrorStatus::UnsupportedParameter, 12,
            "MAXH2CDATA must be a dword-aligned value of at least 4096");
        if (error != nullptr) {
            *error = std::move(local_error);
        }
        return false;
    }

    const std::uint8_t supported =
        static_cast<std::uint8_t>(
            (config.support_header_digest ? kDigestHeader : 0U) |
            (config.support_data_digest ? kDigestData : 0U));
    const std::uint8_t accepted =
        static_cast<std::uint8_t>(request.digest & supported);
    if (config.require_requested_digests &&
        accepted != request.digest) {
        detail::set_negotiation_error(
            local_error, FatalErrorStatus::UnsupportedParameter, 11,
            "controller does not support all requested digests");
        if (error != nullptr) {
            *error = std::move(local_error);
        }
        return false;
    }

    response = IcResp{};
    response.protocol_format_version = kProtocolFormatVersion1;
    response.controller_pdu_data_alignment =
        config.controller_pdu_data_alignment;
    response.digest = accepted;
    response.max_h2c_data = config.max_h2c_data;

    if (negotiated != nullptr) {
        negotiated->protocol_format_version = kProtocolFormatVersion1;
        negotiated->header_digest = (accepted & kDigestHeader) != 0U;
        negotiated->data_digest = (accepted & kDigestData) != 0U;
        negotiated->max_r2t = request.max_r2t;
        negotiated->max_h2c_data = response.max_h2c_data;
        negotiated->host_pdu_data_alignment =
            request.host_pdu_data_alignment;
        negotiated->controller_pdu_data_alignment =
            response.controller_pdu_data_alignment;
    }
    return true;
}

inline bool validate_ic_resp(
    const IcReq& request,
    const IcResp& response,
    NegotiatedParameters& negotiated,
    ProtocolError& error,
    bool enforce_minimum_max_h2c_data = true) noexcept {
    if ((request.digest & static_cast<std::uint8_t>(~kDigestAll)) != 0U) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 11,
            "ICReq digest field contains reserved bits");
        return false;
    }
    if ((response.digest & static_cast<std::uint8_t>(~kDigestAll)) != 0U) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 11,
            "ICResp digest field contains reserved bits");
        return false;
    }
    if (response.protocol_format_version != kProtocolFormatVersion1) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 8,
            "unsupported NVMe/TCP protocol format version");
        return false;
    }
    if ((response.digest & static_cast<std::uint8_t>(~request.digest)) != 0U) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 11,
            "ICResp enables a digest that was not requested");
        return false;
    }
    if (!detail::valid_pdu_alignment(
            response.controller_pdu_data_alignment)) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 10,
            "ICResp controller PDU data alignment is invalid");
        return false;
    }
    if (response.max_h2c_data == 0U ||
        (response.max_h2c_data % 4U) != 0U ||
        (enforce_minimum_max_h2c_data &&
         response.max_h2c_data < kMinimumMaxH2cData)) {
        detail::set_negotiation_error(
            error, FatalErrorStatus::UnsupportedParameter, 12,
            "ICResp MAXH2CDATA is invalid");
        return false;
    }

    negotiated.protocol_format_version = response.protocol_format_version;
    negotiated.header_digest = (response.digest & kDigestHeader) != 0U;
    negotiated.data_digest = (response.digest & kDigestData) != 0U;
    negotiated.max_r2t = request.max_r2t;
    negotiated.max_h2c_data = response.max_h2c_data;
    negotiated.host_pdu_data_alignment =
        request.host_pdu_data_alignment;
    negotiated.controller_pdu_data_alignment =
        response.controller_pdu_data_alignment;
    return true;
}

} // namespace nvmetcp
