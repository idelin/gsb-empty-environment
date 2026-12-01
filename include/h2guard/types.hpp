#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace h2guard {

enum class ErrorCode {
    Ok = 0,
    PrefaceMismatch,
    ReservedStreamBit,
    InvalidStreamId,
    StreamIdNotMonotonic,
    UnexpectedContinuation,
    FrameSequenceInterleaving,
    ContinuationCountExceeded,
    HeaderBlockSizeExceeded,
    InvalidFrameFlags,
    InvalidFrameLength,
    InvalidFramePayload,
    UnsupportedClientFrame,
    WindowUpdateIncrement,
    FlowControlWindowOverflow,
    StreamStateViolation,
    InvalidSettings,
    SettingsTableSizeExceeded,
    HpackTruncated,
    VarintOverflow,
    HpackDecodeError,
    HpackInvalidIndex,
    DynamicTableUpdatePosition,
    DynamicTableSizeExceeded,
    HuffmanInvalidPadding,
    HuffmanEosSymbol,
    HuffmanDecodeError,
    HeaderCountExceeded,
    HeaderBlockDecodedSizeExceeded,
    HeaderExpansionRatio,
    HeaderNameUppercase,
    InvalidHeaderName,
    PseudoHeaderAfterRegular,
    DuplicatePseudoHeader,
    MissingPseudoHeader,
    UnknownPseudoHeader,
    PseudoHeaderInTrailer,
    ForbiddenHopByHop,
    InvalidTeHeader,
    HeaderValueInjection,
    HeaderStringTooLong,
    RstRateExceeded,
    ZeroResponseResetRatio,
    InternalError
};

inline const char* error_code_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::PrefaceMismatch: return "PrefaceMismatch";
    case ErrorCode::ReservedStreamBit: return "ReservedStreamBit";
    case ErrorCode::InvalidStreamId: return "InvalidStreamId";
    case ErrorCode::StreamIdNotMonotonic: return "StreamIdNotMonotonic";
    case ErrorCode::UnexpectedContinuation: return "UnexpectedContinuation";
    case ErrorCode::FrameSequenceInterleaving: return "FrameSequenceInterleaving";
    case ErrorCode::ContinuationCountExceeded: return "ContinuationCountExceeded";
    case ErrorCode::HeaderBlockSizeExceeded: return "HeaderBlockSizeExceeded";
    case ErrorCode::InvalidFrameFlags: return "InvalidFrameFlags";
    case ErrorCode::InvalidFrameLength: return "InvalidFrameLength";
    case ErrorCode::InvalidFramePayload: return "InvalidFramePayload";
    case ErrorCode::UnsupportedClientFrame: return "UnsupportedClientFrame";
    case ErrorCode::WindowUpdateIncrement: return "WindowUpdateIncrement";
    case ErrorCode::FlowControlWindowOverflow: return "FlowControlWindowOverflow";
    case ErrorCode::StreamStateViolation: return "StreamStateViolation";
    case ErrorCode::InvalidSettings: return "InvalidSettings";
    case ErrorCode::SettingsTableSizeExceeded: return "SettingsTableSizeExceeded";
    case ErrorCode::HpackTruncated: return "HpackTruncated";
    case ErrorCode::VarintOverflow: return "VarintOverflow";
    case ErrorCode::HpackDecodeError: return "HpackDecodeError";
    case ErrorCode::HpackInvalidIndex: return "HpackInvalidIndex";
    case ErrorCode::DynamicTableUpdatePosition: return "DynamicTableUpdatePosition";
    case ErrorCode::DynamicTableSizeExceeded: return "DynamicTableSizeExceeded";
    case ErrorCode::HuffmanInvalidPadding: return "HuffmanInvalidPadding";
    case ErrorCode::HuffmanEosSymbol: return "HuffmanEosSymbol";
    case ErrorCode::HuffmanDecodeError: return "HuffmanDecodeError";
    case ErrorCode::HeaderCountExceeded: return "HeaderCountExceeded";
    case ErrorCode::HeaderBlockDecodedSizeExceeded: return "HeaderBlockDecodedSizeExceeded";
    case ErrorCode::HeaderExpansionRatio: return "HeaderExpansionRatio";
    case ErrorCode::HeaderNameUppercase: return "HeaderNameUppercase";
    case ErrorCode::InvalidHeaderName: return "InvalidHeaderName";
    case ErrorCode::PseudoHeaderAfterRegular: return "PseudoHeaderAfterRegular";
    case ErrorCode::DuplicatePseudoHeader: return "DuplicatePseudoHeader";
    case ErrorCode::MissingPseudoHeader: return "MissingPseudoHeader";
    case ErrorCode::UnknownPseudoHeader: return "UnknownPseudoHeader";
    case ErrorCode::PseudoHeaderInTrailer: return "PseudoHeaderInTrailer";
    case ErrorCode::ForbiddenHopByHop: return "ForbiddenHopByHop";
    case ErrorCode::InvalidTeHeader: return "InvalidTeHeader";
    case ErrorCode::HeaderValueInjection: return "HeaderValueInjection";
    case ErrorCode::HeaderStringTooLong: return "HeaderStringTooLong";
    case ErrorCode::RstRateExceeded: return "RstRateExceeded";
    case ErrorCode::ZeroResponseResetRatio: return "ZeroResponseResetRatio";
    case ErrorCode::InternalError: return "InternalError";
    }
    return "UnknownError";
}

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    std::uint32_t stream_id = 0;
    std::uint64_t offset = 0;
};

class Result {
public:
    Result() = default;

    Result(ErrorCode code,
           std::string message,
           std::uint32_t stream_id = 0,
           std::uint64_t offset = 0)
        : ok_(false), error_{code, std::move(message), stream_id, offset} {}

    static Result success() { return Result{}; }

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }

    const Error& error() const noexcept { return error_; }

private:
    bool ok_ = true;
    Error error_{};
};

struct HeaderField {
    std::string name;
    std::string value;
};

struct Setting {
    std::uint16_t id = 0;
    std::uint32_t value = 0;
};

enum class EventType {
    ConnectionPreface,
    Settings,
    SettingsAck,
    Headers,
    Data,
    RstStream,
    WindowUpdate,
    Ping,
    GoAway,
    Priority,
    UnknownFrame
};

struct Event {
    EventType type = EventType::UnknownFrame;
    std::uint8_t frame_type = 0;
    std::uint8_t flags = 0;
    std::uint32_t stream_id = 0;
    std::uint32_t frame_length = 0;
    std::uint32_t error_code = 0;
    std::uint32_t increment = 0;
    std::uint64_t timestamp_ms = 0;
    std::vector<Setting> settings;
    std::vector<HeaderField> headers;
};

enum class StreamPhase {
    Idle,
    Open,
    HalfClosed,
    Closed
};

struct RstPolicy {
    std::uint64_t window_ms = 1000;
    std::size_t max_rst_in_window = 64;
    std::size_t min_rst_for_ratio = 8;
    double max_zero_response_ratio = 0.5;
    std::size_t max_tracked_events = 8192;
};

struct Limits {
    std::uint32_t initial_header_table_size = 4096;
    std::uint32_t max_header_table_size = 1U << 20;
    std::uint32_t max_frame_payload = (1U << 24) - 1U;
    std::uint32_t max_header_list_size = 1U << 20;
    std::uint32_t max_headers_per_block = 256;
    std::uint32_t max_header_name_bytes = 16U * 1024U;
    std::uint32_t max_header_value_bytes = 256U * 1024U;
    std::size_t max_header_block_bytes = 256U * 1024U;
    std::uint32_t max_consecutive_continuations = 16;
    std::size_t max_decoded_header_bytes = 1U << 20;
    std::uint32_t max_header_expansion_ratio = 256;
    bool require_request_pseudos = true;
    RstPolicy rst;
};

inline std::uint64_t steady_now_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

} // namespace h2guard
