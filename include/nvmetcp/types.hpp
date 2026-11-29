#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nvmetcp {

inline constexpr std::size_t kCommonHeaderSize = 8;
inline constexpr std::size_t kDigestSize = 4;
inline constexpr std::size_t kIcPduSize = 128;
inline constexpr std::size_t kCapsuleCmdHeaderSize = 72;
inline constexpr std::size_t kCapsuleRespHeaderSize = 24;
inline constexpr std::size_t kDataHeaderSize = 24;
inline constexpr std::size_t kR2tHeaderSize = 24;
inline constexpr std::size_t kH2cTermHeaderSize = 24;
inline constexpr std::size_t kC2hTermHeaderSize = 24;
inline constexpr std::uint32_t kMinimumMaxH2cData = 4096;

enum class PduType : std::uint8_t {
    IcReq = 0x00,
    IcResp = 0x01,
    H2cTermReq = 0x02,
    C2hTermReq = 0x03,
    CapsuleCmd = 0x04,
    CapsuleResp = 0x05,
    H2cData = 0x06,
    C2hData = 0x07,
    R2t = 0x09,
};

enum class FatalErrorStatus : std::uint16_t {
    InvalidPduHeader = 0x01,
    PduSequenceError = 0x02,
    HeaderDigestError = 0x03,
    DataOutOfRange = 0x04,
    DataLimitExceeded = 0x05,
    R2tLimitExceeded = 0x05,
    UnsupportedParameter = 0x06,
    InvalidDataDigest = 0x07,
};

enum class LocalSide : std::uint8_t {
    Host,
    Controller,
};

inline constexpr std::uint8_t kFlagHeaderDigest = 0x01;
inline constexpr std::uint8_t kFlagDataDigest = 0x02;
inline constexpr std::uint8_t kFlagLastPdu = 0x04;
inline constexpr std::uint8_t kFlagSuccess = 0x08;

inline constexpr std::uint8_t kDigestHeader = 0x01;
inline constexpr std::uint8_t kDigestData = 0x02;
inline constexpr std::uint8_t kDigestAll = 0x03;

inline constexpr std::uint16_t kProtocolFormatVersion1 = 0x0000;

inline constexpr bool is_known_pdu_type(PduType type) noexcept {
    switch (type) {
    case PduType::IcReq:
    case PduType::IcResp:
    case PduType::H2cTermReq:
    case PduType::C2hTermReq:
    case PduType::CapsuleCmd:
    case PduType::CapsuleResp:
    case PduType::H2cData:
    case PduType::C2hData:
    case PduType::R2t:
        return true;
    }
    return false;
}

inline constexpr const char* pdu_type_name(PduType type) noexcept {
    switch (type) {
    case PduType::IcReq:
        return "ICReq";
    case PduType::IcResp:
        return "ICResp";
    case PduType::H2cTermReq:
        return "H2CTermReq";
    case PduType::C2hTermReq:
        return "C2HTermReq";
    case PduType::CapsuleCmd:
        return "CapsuleCmd";
    case PduType::CapsuleResp:
        return "CapsuleResp";
    case PduType::H2cData:
        return "H2CData";
    case PduType::C2hData:
        return "C2HData";
    case PduType::R2t:
        return "R2T";
    }
    return "Unknown";
}

inline constexpr const char* fatal_error_name(FatalErrorStatus status) noexcept {
    switch (status) {
    case FatalErrorStatus::InvalidPduHeader:
        return "Invalid PDU Header Field";
    case FatalErrorStatus::PduSequenceError:
        return "PDU Sequence Error";
    case FatalErrorStatus::HeaderDigestError:
        return "Header Digest Error";
    case FatalErrorStatus::DataOutOfRange:
        return "Data Transfer Out Of Range";
    case FatalErrorStatus::DataLimitExceeded:
        return "Data Transfer Limit Exceeded";
    case FatalErrorStatus::UnsupportedParameter:
        return "Unsupported Parameter";
    case FatalErrorStatus::InvalidDataDigest:
        return "Invalid Data Digest";
    }
    return "Unknown Fatal Error";
}

struct CommonHeader {
    PduType type = PduType::IcReq;
    std::uint8_t flags = 0;
    std::uint8_t header_length = 0;
    std::uint8_t pdu_data_offset = 0;
    std::uint32_t pdu_length = 0;
};

struct IcReq {
    std::uint16_t protocol_format_version = kProtocolFormatVersion1;
    std::uint8_t host_pdu_data_alignment = 0;
    std::uint8_t digest = 0;
    std::uint32_t max_r2t = 1;
};

struct IcResp {
    std::uint16_t protocol_format_version = kProtocolFormatVersion1;
    std::uint8_t controller_pdu_data_alignment = 0;
    std::uint8_t digest = 0;
    std::uint32_t max_h2c_data = kMinimumMaxH2cData;
};

struct CapsuleCmd {
    std::array<std::uint8_t, 64> command{};
    std::vector<std::uint8_t> in_capsule_data;
};

struct CapsuleResp {
    std::array<std::uint8_t, 16> completion{};
};

struct R2t {
    std::uint16_t cccid = 0;
    std::uint16_t ttag = 0;
    std::uint32_t r2t_offset = 0;
    std::uint32_t r2t_length = 0;
};

struct H2cData {
    std::uint16_t cccid = 0;
    std::uint16_t ttag = 0;
    std::uint32_t data_offset = 0;
    std::uint32_t data_length = 0;

    // NVMe/TCP reserves bytes 20..23 of the data PDU header.  This
    // implementation can carry a monotonically increasing send sequence in
    // that dword (zero preserves the standard all-zero reserved form).
    std::uint32_t data_seq = 0;
    bool last_pdu = false;
    std::vector<std::uint8_t> data;
};

struct C2hData {
    std::uint16_t cccid = 0;
    std::uint16_t ttag = 0;
    std::uint32_t data_offset = 0;
    std::uint32_t data_length = 0;
    std::uint32_t data_seq = 0;
    bool last_pdu = false;
    bool success = false;
    std::vector<std::uint8_t> data;
};

struct TermReq {
    PduType type = PduType::H2cTermReq;
    FatalErrorStatus fatal_error_status = FatalErrorStatus::InvalidPduHeader;
    std::uint32_t fatal_error_information = 0;
    std::array<std::uint8_t, kCommonHeaderSize> terminated_header{};
    std::string message;
};

struct EncodingOptions {
    bool header_digest = false;
    bool data_digest = false;
    std::uint8_t pdu_data_alignment = 4;

    // When true (the default), a non-zero H2CData data_seq is placed in the
    // reserved dword at offset 20.  A zero value therefore remains wire
    // compatible with peers that require reserved bytes to be zero.
    bool encode_data_sequence = true;
};

struct ParsedPdu {
    CommonHeader common;
    std::vector<std::uint8_t> header;
    std::vector<std::uint8_t> data;
    std::uint32_t padding_length = 0;
    bool has_header_digest = false;
    bool has_data_digest = false;
    std::uint32_t header_digest = 0;
    std::uint32_t data_digest = 0;
};

struct ProtocolError {
    FatalErrorStatus status = FatalErrorStatus::InvalidPduHeader;
    std::uint32_t information = 0;
    std::string message;
    std::array<std::uint8_t, kCommonHeaderSize> offending_header{};
    std::vector<std::uint8_t> term_request;
};

struct FlowError {
    bool failed = false;
    FatalErrorStatus status = FatalErrorStatus::InvalidPduHeader;
    std::uint32_t information = 0;
    std::string message;

    static FlowError none() { return {}; }

    static FlowError make(FatalErrorStatus error_status,
                          std::uint32_t error_information,
                          std::string error_message) {
        FlowError error;
        error.failed = true;
        error.status = error_status;
        error.information = error_information;
        error.message = std::move(error_message);
        return error;
    }

    explicit operator bool() const noexcept { return failed; }
};

} // namespace nvmetcp
