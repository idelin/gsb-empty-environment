#include "rtps_stream/rtps_stream.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>

namespace rtps_stream {

const char* toString(SubmessageKind kind) noexcept {
    switch (kind) {
        case SubmessageKind::Pad: return "PAD";
        case SubmessageKind::AckNack: return "ACKNACK";
        case SubmessageKind::Heartbeat: return "HEARTBEAT";
        case SubmessageKind::Gap: return "GAP";
        case SubmessageKind::InfoTs: return "INFO_TS";
        case SubmessageKind::InfoDst: return "INFO_DST";
        case SubmessageKind::Data: return "DATA";
        case SubmessageKind::DataFrag: return "DATA_FRAG";
        case SubmessageKind::Unknown: break;
    }
    return "UNKNOWN";
}

const char* toString(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None: return "ok";
        case ErrorCode::InvalidMagic: return "invalid RTPS magic";
        case ErrorCode::TruncatedHeader: return "truncated RTPS header";
        case ErrorCode::TruncatedSubmessageHeader: return "truncated submessage header";
        case ErrorCode::TruncatedSubmessageBody: return "truncated submessage body";
        case ErrorCode::BadLengthAlignment: return "submessage length is not 4-byte aligned";
        case ErrorCode::SubmessageOutOfRange: return "submessage field extends beyond its declared body";
        case ErrorCode::InvalidFixedLength: return "invalid fixed submessage length/offset";
        case ErrorCode::InvalidParameterList: return "invalid inline parameter list";
        case ErrorCode::InvalidAckNackBitmap: return "invalid ACKNACK bitmap";
    }
    return "unknown error";
}

const char* toString(FinishStatus status) noexcept {
    switch (status) {
        case FinishStatus::EmptyStream: return "empty-stream";
        case FinishStatus::EmptyFrame: return "empty-frame";
        case FinishStatus::Complete: return "complete";
        case FinishStatus::CompleteWithErrors: return "complete-with-errors";
        case FinishStatus::Truncated: return "truncated";
        case FinishStatus::Malformed: return "malformed";
    }
    return "unknown";
}

namespace {

constexpr std::uint8_t kMagicBytes[4] = {'R', 'T', 'P', 'S'};

std::uint16_t loadU16(const std::uint8_t* p, bool little_endian) noexcept {
    if (little_endian) {
        return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
    }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t loadU32(const std::uint8_t* p, bool little_endian) noexcept {
    if (little_endian) {
        return static_cast<std::uint32_t>(p[0]) |
               (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) |
               (static_cast<std::uint32_t>(p[3]) << 24);
    }
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint64_t loadSequenceNumber(const std::uint8_t* p, bool little_endian) noexcept {
    const std::uint32_t high = loadU32(p, little_endian);
    const std::uint32_t low = loadU32(p + 4, little_endian);
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

SubmessageKind classifySubmessage(std::uint8_t id) noexcept {
    switch (id) {
        case static_cast<std::uint8_t>(SubmessageKind::Pad): return SubmessageKind::Pad;
        case static_cast<std::uint8_t>(SubmessageKind::AckNack): return SubmessageKind::AckNack;
        case static_cast<std::uint8_t>(SubmessageKind::Heartbeat): return SubmessageKind::Heartbeat;
        case static_cast<std::uint8_t>(SubmessageKind::Gap): return SubmessageKind::Gap;
        case static_cast<std::uint8_t>(SubmessageKind::InfoTs): return SubmessageKind::InfoTs;
        case static_cast<std::uint8_t>(SubmessageKind::InfoDst): return SubmessageKind::InfoDst;
        case static_cast<std::uint8_t>(SubmessageKind::Data): return SubmessageKind::Data;
        case static_cast<std::uint8_t>(SubmessageKind::DataFrag): return SubmessageKind::DataFrag;
        default: return SubmessageKind::Unknown;
    }
}

std::string offsetText(std::uint64_t value) {
    return std::to_string(value);
}

}  // namespace

struct Decoder::State {
    explicit State(EventHandler& handler) : events(handler) {}

    EventHandler& events;
    FinishReport report;
    bool finished = false;

    enum class Phase {
        Magic,
        Header,
        Boundary,
        ControlBody,
        DataFixed,
        ParameterHeader,
        ParameterValue,
        Payload,
        SkipBody,
    };

    Phase phase = Phase::Magic;
    std::uint64_t total_bytes = 0;

    int magic_match = 0;
    std::uint64_t magic_start = 0;
    bool expect_initial_magic = true;
    bool initial_magic_error_reported = false;
    std::uint32_t recovered_error_count = 0;

    std::array<std::uint8_t, kRtpsHeaderSize> header_buffer{};
    std::size_t header_have = 0;
    std::uint64_t frame_offset = 0;

    std::array<std::uint8_t, kSubmessageHeaderSize> boundary_buffer{};
    std::size_t boundary_have = 0;
    std::uint64_t boundary_offset = 0;

    SubmessageEvent submessage{};
    std::uint64_t body_start = 0;

    std::vector<std::uint8_t> control_body;
    std::size_t control_have = 0;

    std::vector<std::uint8_t> fixed_body;
    std::size_t fixed_need = 0;
    std::size_t fixed_have = 0;
    DataInfo data_info{};

    std::array<std::uint8_t, 4> parameter_header{};
    std::size_t parameter_header_have = 0;
    std::uint64_t parameter_header_offset = 0;
    ParameterEvent parameter{};
    std::uint32_t parameter_value_remaining = 0;

    std::uint64_t payload_offset = 0;
    std::uint64_t payload_remaining = 0;
    std::uint64_t payload_total = 0;

    std::uint64_t skip_remaining = 0;
    bool end_truncation_reported = false;

    void feed(std::span<const std::byte> chunk) {
        if (finished) {
            return;
        }

        const auto* bytes = reinterpret_cast<const std::uint8_t*>(chunk.data());
        const std::size_t count = chunk.size();
        const std::uint64_t base_offset = total_bytes;
        std::size_t pos = 0;

        while (pos < count) {
            switch (phase) {
                case Phase::Magic:
                    pos = processMagic(bytes, count, pos, base_offset);
                    break;
                case Phase::Header:
                    pos = processHeader(bytes, count, pos);
                    break;
                case Phase::Boundary:
                    pos = processBoundary(bytes, count, pos, base_offset);
                    break;
                case Phase::ControlBody:
                    pos = processControlBody(bytes, count, pos);
                    break;
                case Phase::DataFixed:
                    pos = processDataFixed(bytes, count, pos);
                    break;
                case Phase::ParameterHeader:
                    pos = processParameterHeader(bytes, count, pos, base_offset);
                    break;
                case Phase::ParameterValue:
                    pos = processParameterValue(bytes, count, pos, base_offset);
                    break;
                case Phase::Payload:
                    pos = processPayload(bytes, count, pos, base_offset);
                    break;
                case Phase::SkipBody:
                    pos = processSkipBody(bytes, count, pos, base_offset);
                    break;
            }
        }

        total_bytes += count;
        report.total_bytes = total_bytes;
    }

    FinishReport finish() {
        if (finished) {
            return report;
        }
        finished = true;

        if (total_bytes == 0) {
            report.status = FinishStatus::EmptyStream;
            return report;
        }

        switch (phase) {
            case Phase::Magic:
                if (magic_match > 0) {
                    addTruncation(ErrorCode::TruncatedHeader, magic_start, magic_start + 4, 4,
                                  static_cast<std::uint64_t>(magic_match));
                }
                break;
            case Phase::Header:
                addTruncation(ErrorCode::TruncatedHeader, frame_offset, frame_offset + kRtpsHeaderSize,
                              kRtpsHeaderSize, header_have);
                break;
            case Phase::Boundary:
                if (boundary_have > 0) {
                    addTruncation(ErrorCode::TruncatedSubmessageHeader, boundary_offset,
                                  boundary_offset + kSubmessageHeaderSize, kSubmessageHeaderSize,
                                  boundary_have);
                }
                break;
            case Phase::ControlBody:
                addTruncation(ErrorCode::TruncatedSubmessageBody, submessage.offset,
                              submessage.end_offset, submessage.length, control_have);
                break;
            case Phase::DataFixed:
                addTruncation(ErrorCode::TruncatedSubmessageBody, submessage.offset,
                              submessage.end_offset, fixed_need, fixed_have);
                break;
            case Phase::ParameterHeader:
                addTruncation(ErrorCode::InvalidParameterList, parameter_header_offset,
                              parameter_header_offset + 4, 4, parameter_header_have);
                break;
            case Phase::ParameterValue:
                addTruncation(ErrorCode::TruncatedSubmessageBody, parameter.offset,
                              parameter.value_offset + parameter.length, parameter.length,
                              parameter.length - parameter_value_remaining);
                break;
            case Phase::Payload:
                addTruncation(ErrorCode::TruncatedSubmessageBody, payload_offset,
                              submessage.end_offset, payload_total,
                              payload_total - payload_remaining);
                break;
            case Phase::SkipBody:
                addTruncation(ErrorCode::TruncatedSubmessageBody, submessage.offset,
                              submessage.end_offset, submessage.length,
                              submessage.length - skip_remaining);
                break;
        }

        if (end_truncation_reported) {
            report.status = FinishStatus::Truncated;
        } else if (report.error_count > 0) {
            report.status = (report.frame_count == 0) ? FinishStatus::Malformed
                                                      : FinishStatus::CompleteWithErrors;
        } else if (report.frame_count == 0) {
            report.status = FinishStatus::Malformed;
        } else if (report.submessage_count == 0) {
            report.status = FinishStatus::EmptyFrame;
        } else {
            report.status = FinishStatus::Complete;
        }

        return report;
    }

    void emitError(ErrorCode code, std::uint64_t offset, std::uint64_t end_offset = 0,
                   std::uint64_t expected = 0, std::uint64_t actual = 0,
                   std::string message = {}) {
        DecodeError error;
        error.code = code;
        error.offset = offset;
        error.end_offset = end_offset;
        error.expected = expected;
        error.actual = actual;
        error.message = message.empty() ? std::string(toString(code)) : std::move(message);
        ++report.error_count;
        report.last_error = error;
        events.on_error(error);
    }

    void addTruncation(ErrorCode code, std::uint64_t offset, std::uint64_t end_offset,
                       std::uint64_t expected, std::uint64_t actual) {
        end_truncation_reported = true;
        emitError(code, offset, end_offset, expected, actual,
                  std::string(toString(code)) + " at offset " + offsetText(offset));
    }

    void maybeEmitRecovery(std::uint64_t magic_offset) {
        if (report.error_count <= recovered_error_count) {
            return;
        }
        RecoveryEvent recovery;
        recovery.magic_offset = magic_offset;
        recovery.previous_error_offset =
            report.last_error.has_value() ? report.last_error->offset : 0;
        recovery.recovery_index = report.recovery_count + 1;
        ++report.recovery_count;
        recovered_error_count = report.error_count;
        events.on_recovery(recovery);
    }

    void startHeaderAt(std::uint64_t offset, const std::uint8_t* magic) {
        frame_offset = offset;
        std::memcpy(header_buffer.data(), magic, 4);
        header_have = 4;
        phase = Phase::Header;
    }

    void beginBoundary(std::uint64_t offset) {
        boundary_offset = offset;
        boundary_have = 0;
        phase = Phase::Boundary;
    }

    void resetMagicScanner() {
        magic_match = 0;
        magic_start = 0;
        expect_initial_magic = false;
        phase = Phase::Magic;
    }

    std::size_t processMagic(const std::uint8_t* p, std::size_t n, std::size_t pos,
                             std::uint64_t base) {
        while (pos < n && phase == Phase::Magic) {
            const std::uint8_t byte = p[pos];
            const std::uint64_t absolute = base + pos;
            ++pos;

            if (magic_match < 4 && byte == kMagicBytes[magic_match]) {
                if (magic_match == 0) {
                    magic_start = absolute;
                }
                ++magic_match;
                if (magic_match == 4) {
                    const std::uint64_t magic_offset = magic_start;
                    maybeEmitRecovery(magic_offset);
                    expect_initial_magic = false;
                    startHeaderAt(magic_offset, kMagicBytes);
                }
            } else {
                if (expect_initial_magic && !initial_magic_error_reported) {
                    const std::uint64_t candidate = magic_match > 0 ? magic_start : 0;
                    emitError(ErrorCode::InvalidMagic, candidate, absolute + 1, 4, 1,
                              "invalid RTPS magic at offset " + offsetText(candidate));
                    initial_magic_error_reported = true;
                }
                magic_match = (byte == kMagicBytes[0]) ? 1 : 0;
                if (magic_match == 1) {
                    magic_start = absolute;
                }
            }
        }
        return pos;
    }

    std::size_t processHeader(const std::uint8_t* p, std::size_t n, std::size_t pos) {
        const std::size_t need = kRtpsHeaderSize - header_have;
        const std::size_t take = std::min(n - pos, need);
        std::memcpy(header_buffer.data() + header_have, p + pos, take);
        header_have += take;
        pos += take;
        if (header_have == kRtpsHeaderSize) {
            parseHeader();
        }
        return pos;
    }

    void parseHeader() {
        HeaderEvent header;
        header.offset = frame_offset;
        header.major_version = header_buffer[4];
        header.minor_version = header_buffer[5];
        std::memcpy(header.vendor_id.data(), header_buffer.data() + 6, 2);
        std::memcpy(header.guid_prefix.data(), header_buffer.data() + 8, 12);
        header.rtps_2_5 = (header.major_version == 2 && header.minor_version == 5);
        events.on_header(header);
        ++report.frame_count;
        beginBoundary(frame_offset + kRtpsHeaderSize);
    }

    std::size_t processBoundary(const std::uint8_t* p, std::size_t n, std::size_t pos,
                                std::uint64_t base) {
        (void)base;
        const std::size_t need = kSubmessageHeaderSize - boundary_have;
        const std::size_t take = std::min(n - pos, need);
        std::memcpy(boundary_buffer.data() + boundary_have, p + pos, take);
        boundary_have += take;
        pos += take;
        if (boundary_have < kSubmessageHeaderSize) {
            return pos;
        }

        const std::uint64_t offset = boundary_offset;
        if (std::memcmp(boundary_buffer.data(), kMagicBytes, 4) == 0) {
            maybeEmitRecovery(offset);
            startHeaderAt(offset, boundary_buffer.data());
        } else {
            parseSubmessageHeader(offset, boundary_buffer.data());
        }
        return pos;
    }

    void parseSubmessageHeader(std::uint64_t offset, const std::uint8_t* header) {
        SubmessageEvent sub;
        sub.offset = offset;
        sub.length_offset = offset + 2;
        sub.body_offset = offset + kSubmessageHeaderSize;
        sub.id = header[0];
        sub.flags = header[1];
        sub.little_endian = (sub.flags & kFlagEndian) != 0;
        sub.length = loadU16(header + 2, sub.little_endian);
        sub.end_offset = sub.body_offset + sub.length;
        sub.kind = classifySubmessage(sub.id);

        submessage = sub;
        body_start = sub.body_offset;
        ++report.submessage_count;
        events.on_submessage_start(sub);

        if ((sub.length % 4U) != 0) {
            emitError(ErrorCode::BadLengthAlignment, sub.length_offset, sub.end_offset, 4,
                      sub.length,
                      "octetsToNextHeader=" + std::to_string(sub.length) +
                          " at offset " + offsetText(sub.length_offset) +
                          " is not a multiple of 4");
            resetMagicScanner();
            return;
        }

        switch (sub.kind) {
            case SubmessageKind::Pad:
            case SubmessageKind::AckNack:
            case SubmessageKind::Heartbeat:
            case SubmessageKind::Gap:
            case SubmessageKind::InfoTs:
            case SubmessageKind::InfoDst:
                beginControlBody();
                break;
            case SubmessageKind::Data:
                beginDataFixed(20);
                break;
            case SubmessageKind::DataFrag:
                beginDataFixed(32);
                break;
            case SubmessageKind::Unknown:
                beginSkip(sub.length);
                if (sub.length == 0) {
                    completeSubmessage();
                }
                break;
        }
    }

    void beginControlBody() {
        control_body.assign(submessage.length, 0);
        control_have = 0;
        phase = Phase::ControlBody;
        if (submessage.length == 0) {
            parseControlBody();
            completeSubmessage();
        }
    }

    std::size_t processControlBody(const std::uint8_t* p, std::size_t n, std::size_t pos) {
        const std::size_t need = static_cast<std::size_t>(submessage.length) - control_have;
        const std::size_t take = std::min(n - pos, need);
        if (take != 0) {
            std::memcpy(control_body.data() + control_have, p + pos, take);
            control_have += take;
            pos += take;
        }
        if (control_have == submessage.length) {
            parseControlBody();
            completeSubmessage();
        }
        return pos;
    }

    void copyEntityId(const std::uint8_t* source, std::array<std::uint8_t, 4>& target) {
        std::memcpy(target.data(), source, 4);
    }

    void controlRangeError(std::uint64_t field_offset_relative, std::uint64_t required_length,
                           std::uint64_t actual_length, ErrorCode code) {
        emitError(code, body_start + field_offset_relative, body_start + required_length,
                  required_length, actual_length,
                  std::string(toString(code)) + " at offset " +
                      offsetText(body_start + field_offset_relative));
    }

    void parseControlBody() {
        ControlInfo control;
        control.kind = submessage.kind;
        const auto* body = control_body.data();
        const std::size_t length = control_body.size();
        const bool little = submessage.little_endian;

        switch (submessage.kind) {
            case SubmessageKind::Pad:
                events.on_control(control);
                break;

            case SubmessageKind::AckNack: {
                if (length < 20) {
                    controlRangeError(0, 24, length, ErrorCode::SubmessageOutOfRange);
                    return;
                }
                copyEntityId(body, control.reader_id);
                copyEntityId(body + 4, control.writer_id);
                control.first_sequence = loadSequenceNumber(body + 8, little);
                const std::uint32_t num_bits = loadU32(body + 16, little);
                control.bitmap_num_bits = num_bits;

                const std::uint64_t words = (static_cast<std::uint64_t>(num_bits) + 31U) / 32U;
                const std::uint64_t bitmap_bytes = words * 4U;
                const std::uint64_t required = 20U + bitmap_bytes + 4U;
                if (required > length) {
                    controlRangeError(16, required, length,
                                      ErrorCode::InvalidAckNackBitmap);
                    return;
                }

                control.count = static_cast<std::int32_t>(
                    loadU32(body + 20 + static_cast<std::size_t>(bitmap_bytes), little));
                control.bitmap_data = body + 20;
                control.bitmap_size = static_cast<std::size_t>(bitmap_bytes);
                events.on_control(control);
                break;
            }

            case SubmessageKind::Heartbeat: {
                if (length < 28) {
                    controlRangeError(24, 28, length, ErrorCode::InvalidFixedLength);
                    return;
                }
                copyEntityId(body, control.reader_id);
                copyEntityId(body + 4, control.writer_id);
                control.first_sequence = loadSequenceNumber(body + 8, little);
                control.second_sequence = loadSequenceNumber(body + 16, little);
                control.count = static_cast<std::int32_t>(loadU32(body + 24, little));
                events.on_control(control);
                break;
            }

            case SubmessageKind::Gap: {
                if (length < 24) {
                    controlRangeError(16, 24, length, ErrorCode::InvalidFixedLength);
                    return;
                }
                copyEntityId(body, control.reader_id);
                copyEntityId(body + 4, control.writer_id);
                control.first_sequence = loadSequenceNumber(body + 8, little);
                control.second_sequence = loadSequenceNumber(body + 16, little);
                events.on_control(control);
                break;
            }

            case SubmessageKind::InfoTs: {
                if (length < 8) {
                    controlRangeError(0, 8, length, ErrorCode::InvalidFixedLength);
                    return;
                }
                control.timestamp_present = true;
                control.timestamp_seconds = static_cast<std::int32_t>(loadU32(body, little));
                control.timestamp_fraction = loadU32(body + 4, little);
                events.on_control(control);
                break;
            }

            case SubmessageKind::InfoDst: {
                if (length < 12) {
                    controlRangeError(0, 12, length, ErrorCode::InvalidFixedLength);
                    return;
                }
                std::memcpy(control.guid_prefix.data(), body, 12);
                events.on_control(control);
                break;
            }

            default:
                break;
        }
    }

    void beginDataFixed(std::size_t required_size) {
        if (submessage.length < required_size) {
            emitError(ErrorCode::SubmessageOutOfRange, submessage.offset, submessage.end_offset,
                      required_size, submessage.length,
                      "DATA fixed fields require " + std::to_string(required_size) +
                          " body bytes at offset " + offsetText(submessage.offset));
            beginSkip(submessage.length);
            return;
        }
        fixed_need = required_size;
        fixed_have = 0;
        fixed_body.assign(required_size, 0);
        phase = Phase::DataFixed;
    }

    std::size_t processDataFixed(const std::uint8_t* p, std::size_t n, std::size_t pos) {
        const std::size_t need = fixed_need - fixed_have;
        const std::size_t take = std::min(n - pos, need);
        std::memcpy(fixed_body.data() + fixed_have, p + pos, take);
        fixed_have += take;
        pos += take;
        if (fixed_have == fixed_need) {
            parseDataFixed();
        }
        return pos;
    }

    void parseDataFixed() {
        const auto* body = fixed_body.data();
        const bool little = submessage.little_endian;
        DataInfo info;
        info.kind = submessage.kind;
        info.submessage_offset = submessage.offset;
        info.flags = submessage.flags;
        info.little_endian = little;
        info.extra_flags = loadU16(body, little);
        info.octets_to_inline_qos = loadU16(body + 2, little);
        copyEntityId(body + 4, info.reader_id);
        copyEntityId(body + 8, info.writer_id);
        info.writer_sequence_number = loadSequenceNumber(body + 12, little);

        if (submessage.kind == SubmessageKind::DataFrag) {
            info.fragment_starting_number = loadU32(body + 20, little);
            info.fragments_in_submessage = loadU16(body + 24, little);
            info.fragment_size = loadU16(body + 26, little);
            info.sample_size = loadU32(body + 28, little);
        }

        info.inline_qos_present = (submessage.flags & kDataFlagInlineQos) != 0;
        info.payload_flag = (submessage.flags & kDataFlagPayload) != 0;
        info.key_flag = (submessage.flags & kDataFlagKey) != 0;

        const std::uint64_t boundary_relative = 4U + info.octets_to_inline_qos;
        const std::uint64_t boundary_absolute = body_start + boundary_relative;
        info.qos_boundary_offset = boundary_absolute;
        data_info = info;
        events.on_data_start(info);

        const std::uint16_t minimum_distance =
            (submessage.kind == SubmessageKind::DataFrag) ? 28U : 16U;
        if (info.octets_to_inline_qos < minimum_distance ||
            boundary_absolute > submessage.end_offset) {
            emitError(ErrorCode::InvalidFixedLength, body_start + 2, submessage.end_offset,
                      minimum_distance, info.octets_to_inline_qos,
                      "invalid octetsToInlineQos at offset " + offsetText(body_start + 2));
            beginSkip(submessage.length - fixed_need);
            return;
        }

        if (info.inline_qos_present) {
            parameter_header_offset = boundary_absolute;
            parameter_header_have = 0;
            phase = Phase::ParameterHeader;
        } else {
            startPayload(boundary_absolute, submessage.end_offset);
        }
    }

    void startPayload(std::uint64_t offset, std::uint64_t end_offset) {
        payload_offset = offset;
        payload_remaining = end_offset > offset ? end_offset - offset : 0;
        payload_total = payload_remaining;
        PayloadInfo payload;
        payload.offset = offset;
        payload.length = payload_remaining;
        payload.is_data_fragment = (submessage.kind == SubmessageKind::DataFrag);
        events.on_payload_start(payload);

        if (payload_remaining == 0) {
            completeSubmessage();
        } else {
            phase = Phase::Payload;
        }
    }

    std::size_t processParameterHeader(const std::uint8_t* p, std::size_t n, std::size_t pos,
                                       std::uint64_t base) {
        const std::uint64_t next_absolute = base + pos;
        const std::uint64_t body_left =
            submessage.end_offset > next_absolute ? submessage.end_offset - next_absolute : 0;
        const std::size_t need = 4 - parameter_header_have;
        const std::size_t capped = static_cast<std::size_t>(std::min<std::uint64_t>(need, body_left));
        const std::size_t take = std::min(n - pos, capped);

        if (take != 0) {
            std::memcpy(parameter_header.data() + parameter_header_have, p + pos, take);
            parameter_header_have += take;
            pos += take;
        }

        if (parameter_header_have < 4) {
            if (base + pos >= submessage.end_offset) {
                emitError(ErrorCode::InvalidParameterList, parameter_header_offset,
                          submessage.end_offset, 4, parameter_header_have,
                          "parameter header crosses submessage boundary at offset " +
                              offsetText(parameter_header_offset));
                completeSubmessage();
            }
            return pos;
        }

        const bool little = submessage.little_endian;
        ParameterEvent param;
        param.offset = parameter_header_offset;
        param.id = loadU16(parameter_header.data(), little);
        param.length = loadU16(parameter_header.data() + 2, little);
        param.value_offset = param.offset + 4;
        param.sentinel = (param.id == kParameterIdSentinel);
        param.pad = (param.id == kParameterIdPad);
        parameter = param;

        if (param.value_offset + param.length > submessage.end_offset) {
            emitError(ErrorCode::InvalidParameterList, param.offset + 2, submessage.end_offset,
                      submessage.end_offset - param.value_offset, param.length,
                      "parameter length exceeds submessage at offset " + offsetText(param.offset + 2));
            const std::uint64_t current_absolute = base + pos;
            beginSkip(submessage.end_offset > current_absolute
                          ? submessage.end_offset - current_absolute
                          : 0);
            return pos;
        }

        ++report.parameter_count;
        events.on_parameter(param);

        if (param.length == 0) {
            completeParameter(param.value_offset);
        } else {
            parameter_value_remaining = param.length;
            phase = Phase::ParameterValue;
        }
        return pos;
    }

    std::size_t processParameterValue(const std::uint8_t* p, std::size_t n, std::size_t pos,
                                       std::uint64_t base) {
        const std::size_t take =
            std::min(n - pos, static_cast<std::size_t>(parameter_value_remaining));
        if (take == 0) {
            return pos;
        }

        ByteChunkEvent chunk;
        chunk.data = reinterpret_cast<const std::byte*>(p + pos);
        chunk.size = take;
        chunk.offset = base + pos;
        chunk.last = (take == parameter_value_remaining);
        events.on_parameter_data(chunk);

        pos += take;
        parameter_value_remaining = static_cast<std::uint32_t>(parameter_value_remaining - take);
        report.parameter_bytes += take;

        if (parameter_value_remaining == 0) {
            completeParameter(base + pos);
        }
        return pos;
    }

    void completeParameter(std::uint64_t next_offset) {
        if (parameter.sentinel) {
            startPayload(next_offset, submessage.end_offset);
            return;
        }
        parameter_header_offset = next_offset;
        parameter_header_have = 0;
        phase = Phase::ParameterHeader;
    }

    std::size_t processPayload(const std::uint8_t* p, std::size_t n, std::size_t pos,
                               std::uint64_t base) {
        const std::size_t take = std::min(n - pos, static_cast<std::size_t>(payload_remaining));
        if (take == 0) {
            return pos;
        }

        ByteChunkEvent chunk;
        chunk.data = reinterpret_cast<const std::byte*>(p + pos);
        chunk.size = take;
        chunk.offset = base + pos;
        chunk.last = (take == payload_remaining);
        events.on_payload_data(chunk);

        pos += take;
        payload_remaining -= take;
        report.payload_bytes += take;

        if (payload_remaining == 0) {
            completeSubmessage();
        }
        return pos;
    }

    void beginSkip(std::uint64_t bytes) {
        skip_remaining = bytes;
        phase = Phase::SkipBody;
        if (bytes == 0) {
            completeSubmessage();
        }
    }

    std::size_t processSkipBody(const std::uint8_t* p, std::size_t n, std::size_t pos,
                                std::uint64_t base) {
        const std::uint64_t available = static_cast<std::uint64_t>(n - pos);
        const std::uint64_t take64 = std::min(skip_remaining, available);
        const std::size_t take = static_cast<std::size_t>(take64);
        pos += take;
        skip_remaining -= take64;
        report.skipped_bytes += take;
        (void)p;
        (void)base;
        if (skip_remaining == 0) {
            completeSubmessage();
        }
        return pos;
    }

    void completeSubmessage() {
        SubmessageEndEvent end;
        end.offset = submessage.offset;
        end.end_offset = submessage.end_offset;
        end.body_length = submessage.length;
        events.on_submessage_end(end);
        beginBoundary(submessage.end_offset);
    }
};

Decoder::Decoder(EventHandler& handler) : state_(std::make_unique<State>(handler)) {}

Decoder::~Decoder() = default;

const FinishReport& Decoder::report() const noexcept {
    return state_->report;
}

void Decoder::feed(std::span<const std::byte> chunk) {
    state_->feed(chunk);
}

void Decoder::feed(const void* data, std::size_t size) {
    feed(std::span<const std::byte>(static_cast<const std::byte*>(data), size));
}

FinishReport Decoder::finish() {
    return state_->finish();
}

FinishReport decode_stream(std::span<const std::byte> stream, EventHandler& handler) {
    Decoder decoder(handler);
    decoder.feed(stream);
    return decoder.finish();
}

}  // namespace rtps_stream
