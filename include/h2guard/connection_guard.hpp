#pragma once

#include "h2guard/header_validation.hpp"
#include "h2guard/hpack_decoder.hpp"
#include "h2guard/rapid_reset.hpp"
#include "h2guard/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace h2guard {

class ConnectionGuard {
private:
    struct StreamRecord {
        std::uint32_t id = 0;
        StreamPhase phase = StreamPhase::Idle;
        bool response_started = false;
        bool response_finished = false;
        bool trailers_seen = false;
    };

    struct FrameHeader {
        std::uint32_t length = 0;
        std::uint8_t type = 0;
        std::uint8_t flags = 0;
        std::uint32_t stream_id = 0;
    };

    Limits limits_;
    HpackDecoder hpack_;
    RapidResetDetector rst_detector_;
    std::vector<std::uint8_t> receive_buffer_;
    std::size_t receive_position_ = 0;
    std::uint64_t consumed_offset_ = 0;
    bool preface_checked_ = false;
    bool failed_ = false;
    Error fatal_error_{};
    std::vector<Event> events_;
    std::unordered_map<std::uint32_t, StreamRecord> streams_;
    std::uint32_t last_client_stream_id_ = 0;
    std::uint32_t effective_max_frame_payload_;

    bool header_sequence_active_ = false;
    std::uint32_t header_sequence_stream_ = 0;
    bool current_block_is_trailer_ = false;
    bool current_block_end_stream_ = false;
    std::uint8_t current_header_flags_ = 0;
    std::uint32_t continuation_count_ = 0;
    std::vector<std::uint8_t> header_block_;

    static constexpr std::array<std::uint8_t, 24> kClientPreface = {
        'P', 'R', 'I', ' ', '*', ' ', 'H', 'T', 'T', 'P', '/', '2', '.', '0',
        '\r', '\n', '\r', '\n', 'S', 'M', '\r', '\n', '\r', '\n'
    };

    static std::uint16_t read_u16(const std::uint8_t* bytes) {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(bytes[0]) << 8) |
            static_cast<std::uint16_t>(bytes[1]));
    }

    static std::uint32_t read_u32(const std::uint8_t* bytes) {
        return (static_cast<std::uint32_t>(bytes[0]) << 24) |
               (static_cast<std::uint32_t>(bytes[1]) << 16) |
               (static_cast<std::uint32_t>(bytes[2]) << 8) |
               static_cast<std::uint32_t>(bytes[3]);
    }

    Result fail(ErrorCode code,
                 const std::string& message,
                 std::uint32_t stream_id = 0) {
        fatal_error_ = Error{code, message, stream_id, consumed_offset_};
        failed_ = true;
        return Result(code, message, stream_id, consumed_offset_);
    }

    void compact_receive_buffer() {
        if (receive_position_ == 0) {
            return;
        }
        if (receive_position_ == receive_buffer_.size()) {
            receive_buffer_.clear();
            receive_position_ = 0;
            return;
        }
        if (receive_position_ > 4096U &&
            receive_position_ > receive_buffer_.size() / 2U) {
            receive_buffer_.erase(
                receive_buffer_.begin(),
                receive_buffer_.begin() + static_cast<std::ptrdiff_t>(receive_position_));
            receive_position_ = 0;
        }
    }

    Result extract_header_fragment(const FrameHeader& frame,
                                   const std::uint8_t* payload,
                                   const std::uint8_t*& fragment,
                                   std::size_t& fragment_length) {
        constexpr std::uint8_t kEndStream = 0x01U;
        constexpr std::uint8_t kEndHeaders = 0x04U;
        constexpr std::uint8_t kPadded = 0x08U;
        constexpr std::uint8_t kPriority = 0x20U;

        if ((frame.flags & static_cast<std::uint8_t>(
                 ~(kEndStream | kEndHeaders | kPadded | kPriority))) != 0) {
            return Result(ErrorCode::InvalidFrameFlags, "invalid HEADERS flags");
        }

        std::size_t position = 0;
        std::size_t fragment_end = frame.length;
        if ((frame.flags & kPadded) != 0) {
            if (frame.length < 1U) {
                return Result(ErrorCode::InvalidFramePayload,
                              "PADDED HEADERS requires a padding length byte");
            }
            const std::size_t padding_length = static_cast<std::size_t>(payload[0]);
            if (padding_length > frame.length - 1U) {
                return Result(ErrorCode::InvalidFramePayload,
                              "HEADERS padding length exceeds payload");
            }
            fragment_end = frame.length - padding_length;
            position = 1;
        }
        if ((frame.flags & kPriority) != 0) {
            if (fragment_end - position < 5U) {
                return Result(ErrorCode::InvalidFramePayload,
                              "PRIORITY HEADERS requires five priority bytes");
            }
            position += 5U;
        }
        if (position > fragment_end) {
            return Result(ErrorCode::InvalidFramePayload, "invalid HEADERS fragment bounds");
        }

        fragment = payload + position;
        fragment_length = fragment_end - position;
        return Result::success();
    }

    Result complete_header_block(std::uint32_t stream_id,
                                 bool request_block,
                                 bool end_stream,
                                 std::uint64_t now_ms) {
        std::vector<HeaderField> headers;
        Result decode_result = hpack_.decode_block(
            header_block_.data(), header_block_.size(), headers);
        if (!decode_result.ok()) {
            return fail(decode_result.error().code,
                        decode_result.error().message, stream_id);
        }

        Result validation_result =
            validate_header_block(headers, request_block, limits_);
        if (!validation_result.ok()) {
            return fail(validation_result.error().code,
                        validation_result.error().message, stream_id);
        }

        auto stream_it = streams_.find(stream_id);
        if (stream_it != streams_.end()) {
            if (end_stream) {
                stream_it->second.phase = StreamPhase::HalfClosed;
            }
            if (!request_block) {
                stream_it->second.trailers_seen = true;
            }
        }

        Event event;
        event.type = EventType::Headers;
        event.frame_type = 0x01U;
        event.flags = current_header_flags_;
        event.stream_id = stream_id;
        event.frame_length = static_cast<std::uint32_t>(header_block_.size());
        event.timestamp_ms = now_ms;
        event.headers = std::move(headers);
        events_.push_back(std::move(event));

        header_block_.clear();
        header_sequence_active_ = false;
        return Result::success();
    }

    Result handle_settings(const FrameHeader& frame,
                          const std::uint8_t* payload) {
        constexpr std::uint8_t kAck = 0x01U;
        if (frame.stream_id != 0) {
            return fail(ErrorCode::InvalidStreamId,
                        "SETTINGS must use stream zero", frame.stream_id);
        }
        if ((frame.flags & static_cast<std::uint8_t>(~kAck)) != 0) {
            return fail(ErrorCode::InvalidFrameFlags, "invalid SETTINGS flags");
        }
        if ((frame.flags & kAck) != 0) {
            if (frame.length != 0) {
                return fail(ErrorCode::InvalidFramePayload,
                            "SETTINGS ACK must have zero-length payload");
            }
            Event event;
            event.type = EventType::SettingsAck;
            event.frame_type = frame.type;
            event.flags = frame.flags;
            event.stream_id = 0;
            event.frame_length = frame.length;
            events_.push_back(std::move(event));
            return Result::success();
        }
        if (frame.length % 6U != 0U) {
            return fail(ErrorCode::InvalidFramePayload,
                        "SETTINGS payload length must be a multiple of six");
        }

        Event event;
        event.type = EventType::Settings;
        event.frame_type = frame.type;
        event.flags = frame.flags;
        event.stream_id = 0;
        event.frame_length = frame.length;

        for (std::size_t offset = 0; offset < frame.length; offset += 6U) {
            const std::uint16_t setting_id = read_u16(payload + offset);
            const std::uint32_t setting_value = read_u32(payload + offset + 2U);
            Setting setting{setting_id, setting_value};

            if (setting_id == 0x01U) {
                Result table_result = hpack_.apply_negotiated_table_size(setting_value);
                if (!table_result.ok()) {
                    return fail(table_result.error().code,
                                table_result.error().message, 0);
                }
            } else if (setting_id == 0x02U && setting_value > 1U) {
                return fail(ErrorCode::InvalidSettings,
                            "SETTINGS_ENABLE_PUSH must be zero or one");
            } else if (setting_id == 0x04U && setting_value > 0x7FFFFFFFU) {
                return fail(ErrorCode::InvalidSettings,
                            "SETTINGS_INITIAL_WINDOW_SIZE exceeds 2^31-1");
            } else if (setting_id == 0x05U &&
                       (setting_value < 16384U || setting_value > 16777215U)) {
                return fail(ErrorCode::InvalidSettings,
                            "SETTINGS_MAX_FRAME_SIZE is outside RFC 9113 range");
            } else if (setting_id == 0x05U) {
                effective_max_frame_payload_ = setting_value;
            }
            event.settings.push_back(setting);
        }

        events_.push_back(std::move(event));
        return Result::success();
    }

    Result handle_headers(const FrameHeader& frame,
                          const std::uint8_t* payload,
                          std::uint64_t now_ms) {
        constexpr std::uint8_t kEndStream = 0x01U;
        constexpr std::uint8_t kEndHeaders = 0x04U;

        const std::uint8_t* fragment = nullptr;
        std::size_t fragment_length = 0;
        Result fragment_result =
            extract_header_fragment(frame, payload, fragment, fragment_length);
        if (!fragment_result.ok()) {
            return fail(fragment_result.error().code,
                        fragment_result.error().message, frame.stream_id);
        }
        if (fragment_length > limits_.max_header_block_bytes) {
            return fail(ErrorCode::HeaderBlockSizeExceeded,
                        "HEADERS fragment exceeds total header block limit",
                        frame.stream_id);
        }
        if (frame.stream_id == 0 || (frame.stream_id & 1U) == 0) {
            return fail(ErrorCode::InvalidStreamId,
                        "client-initiated streams must use odd nonzero StreamID",
                        frame.stream_id);
        }

        auto stream_it = streams_.find(frame.stream_id);
        bool request_block = true;
        if (stream_it == streams_.end()) {
            if (frame.stream_id <= last_client_stream_id_) {
                return fail(ErrorCode::StreamIdNotMonotonic,
                            "new client StreamID must be greater than previous stream",
                            frame.stream_id);
            }
            StreamRecord record;
            record.id = frame.stream_id;
            record.phase = StreamPhase::Open;
            streams_.emplace(frame.stream_id, record);
            last_client_stream_id_ = frame.stream_id;
            rst_detector_.note_request(now_ms);
            current_block_is_trailer_ = false;
        } else {
            if (stream_it->second.phase == StreamPhase::Closed) {
                return fail(ErrorCode::StreamStateViolation,
                            "HEADERS on a closed stream", frame.stream_id);
            }
            if (stream_it->second.trailers_seen) {
                return fail(ErrorCode::StreamStateViolation,
                            "duplicate trailer HEADERS block", frame.stream_id);
            }
            if ((frame.flags & kEndStream) == 0) {
                return fail(ErrorCode::StreamStateViolation,
                            "trailer HEADERS must set END_STREAM", frame.stream_id);
            }
            request_block = false;
            current_block_is_trailer_ = true;
        }

        header_block_.assign(fragment, fragment + fragment_length);
        continuation_count_ = 0;
        current_header_flags_ = frame.flags;
        current_block_end_stream_ = (frame.flags & kEndStream) != 0;

        if ((frame.flags & kEndHeaders) == 0) {
            header_sequence_active_ = true;
            header_sequence_stream_ = frame.stream_id;
            return Result::success();
        }

        header_sequence_active_ = false;
        return complete_header_block(frame.stream_id,
                                     request_block,
                                     current_block_end_stream_,
                                     now_ms);
    }

    Result handle_continuation(const FrameHeader& frame,
                               const std::uint8_t* payload,
                               std::uint64_t now_ms) {
        constexpr std::uint8_t kEndHeaders = 0x04U;
        if ((frame.flags & static_cast<std::uint8_t>(~kEndHeaders)) != 0) {
            return fail(ErrorCode::InvalidFrameFlags,
                        "invalid CONTINUATION flags", frame.stream_id);
        }
        if (frame.stream_id == 0) {
            return fail(ErrorCode::InvalidStreamId,
                        "CONTINUATION requires nonzero StreamID", frame.stream_id);
        }
        ++continuation_count_;
        if (continuation_count_ > limits_.max_consecutive_continuations) {
            return fail(ErrorCode::ContinuationCountExceeded,
                        "too many consecutive CONTINUATION frames", frame.stream_id);
        }
        if (header_block_.size() + static_cast<std::size_t>(frame.length) >
            limits_.max_header_block_bytes) {
            return fail(ErrorCode::HeaderBlockSizeExceeded,
                        "assembled header block exceeds byte limit", frame.stream_id);
        }
        header_block_.insert(header_block_.end(), payload, payload + frame.length);

        if ((frame.flags & kEndHeaders) != 0) {
            const bool request_block = !current_block_is_trailer_;
            return complete_header_block(header_sequence_stream_,
                                         request_block,
                                         current_block_end_stream_,
                                         now_ms);
        }
        return Result::success();
    }

    Result handle_rst_stream(const FrameHeader& frame,
                             const std::uint8_t* payload,
                             std::uint64_t now_ms) {
        if (frame.flags != 0 || frame.length != 4U) {
            return fail(ErrorCode::InvalidFramePayload,
                        "RST_STREAM requires four payload bytes and no flags",
                        frame.stream_id);
        }
        if (frame.stream_id == 0) {
            return fail(ErrorCode::InvalidStreamId,
                        "RST_STREAM requires nonzero StreamID", frame.stream_id);
        }
        auto stream_it = streams_.find(frame.stream_id);
        if (stream_it == streams_.end() ||
            stream_it->second.phase == StreamPhase::Closed) {
            return fail(ErrorCode::StreamStateViolation,
                        "RST_STREAM on idle or closed stream", frame.stream_id);
        }

        const std::uint32_t error_code = read_u32(payload);
        Event event;
        event.type = EventType::RstStream;
        event.frame_type = frame.type;
        event.flags = frame.flags;
        event.stream_id = frame.stream_id;
        event.frame_length = frame.length;
        event.error_code = error_code;
        event.timestamp_ms = now_ms;
        events_.push_back(std::move(event));

        const bool response_started = stream_it->second.response_started;
        Result reset_result =
            rst_detector_.observe_reset(now_ms, frame.stream_id, response_started);
        if (!reset_result.ok()) {
            return fail(reset_result.error().code,
                        reset_result.error().message, frame.stream_id);
        }
        stream_it->second.phase = StreamPhase::Closed;
        return Result::success();
    }

    Result handle_window_update(const FrameHeader& frame,
                                 const std::uint8_t* payload) {
        if (frame.flags != 0 || frame.length != 4U) {
            return fail(ErrorCode::InvalidFramePayload,
                        "WINDOW_UPDATE requires four payload bytes and no flags",
                        frame.stream_id);
        }
        const std::uint32_t raw_increment = read_u32(payload);
        const std::uint32_t increment = raw_increment & 0x7FFFFFFFU;
        if ((raw_increment & 0x80000000U) != 0 || increment == 0U) {
            return fail(ErrorCode::WindowUpdateIncrement,
                        "WINDOW_UPDATE increment must be nonzero and below 2^31",
                        frame.stream_id);
        }
        if (frame.stream_id != 0) {
            auto stream_it = streams_.find(frame.stream_id);
            if (stream_it == streams_.end() ||
                stream_it->second.phase == StreamPhase::Closed) {
                return fail(ErrorCode::StreamStateViolation,
                            "WINDOW_UPDATE on idle or closed stream",
                            frame.stream_id);
            }
        }

        Event event;
        event.type = EventType::WindowUpdate;
        event.frame_type = frame.type;
        event.flags = frame.flags;
        event.stream_id = frame.stream_id;
        event.frame_length = frame.length;
        event.increment = increment;
        events_.push_back(std::move(event));
        return Result::success();
    }

    Result handle_data(const FrameHeader& frame, const std::uint8_t* payload) {
        constexpr std::uint8_t kEndStream = 0x01U;
        constexpr std::uint8_t kPadded = 0x08U;
        if ((frame.flags & static_cast<std::uint8_t>(~(kEndStream | kPadded))) != 0) {
            return fail(ErrorCode::InvalidFrameFlags, "invalid DATA flags", frame.stream_id);
        }
        if (frame.stream_id == 0) {
            return fail(ErrorCode::InvalidStreamId, "DATA requires nonzero StreamID");
        }
        if ((frame.flags & kPadded) != 0) {
            if (frame.length < 1U ||
                static_cast<std::size_t>(payload[0]) > frame.length - 1U) {
                return fail(ErrorCode::InvalidFramePayload,
                            "DATA padding length is invalid", frame.stream_id);
            }
        }
        auto stream_it = streams_.find(frame.stream_id);
        if (stream_it == streams_.end() ||
            stream_it->second.phase == StreamPhase::Closed) {
            return fail(ErrorCode::StreamStateViolation,
                        "DATA on idle or closed stream", frame.stream_id);
        }
        if ((frame.flags & kEndStream) != 0) {
            stream_it->second.phase = StreamPhase::HalfClosed;
        } else if (stream_it->second.phase == StreamPhase::HalfClosed) {
            return fail(ErrorCode::StreamStateViolation,
                        "DATA after END_STREAM", frame.stream_id);
        }

        Event event;
        event.type = EventType::Data;
        event.frame_type = frame.type;
        event.flags = frame.flags;
        event.stream_id = frame.stream_id;
        event.frame_length = frame.length;
        events_.push_back(std::move(event));
        return Result::success();
    }

    Result handle_simple_control(const FrameHeader& frame,
                                 const std::uint8_t* payload) {
        Event event;
        event.frame_type = frame.type;
        event.flags = frame.flags;
        event.stream_id = frame.stream_id;
        event.frame_length = frame.length;

        if (frame.type == 0x02U) {
            if (frame.flags != 0 || frame.length != 5U) {
                return fail(ErrorCode::InvalidFramePayload,
                            "PRIORITY requires five bytes and no flags",
                            frame.stream_id);
            }
            event.type = EventType::Priority;
        } else if (frame.type == 0x06U) {
            if (frame.stream_id != 0 || frame.length != 8U ||
                (frame.flags & static_cast<std::uint8_t>(~0x01U)) != 0) {
                return fail(ErrorCode::InvalidFramePayload,
                            "invalid PING frame", frame.stream_id);
            }
            event.type = EventType::Ping;
        } else if (frame.type == 0x07U) {
            if (frame.stream_id != 0 || frame.length < 8U || frame.flags != 0) {
                return fail(ErrorCode::InvalidFramePayload,
                            "invalid GOAWAY frame", frame.stream_id);
            }
            const std::uint32_t last_stream = read_u32(payload);
            if ((last_stream & 0x80000000U) != 0) {
                return fail(ErrorCode::InvalidFramePayload,
                            "GOAWAY reserved StreamID bit is set");
            }
            event.type = EventType::GoAway;
            event.error_code = read_u32(payload + 4U);
        } else {
            event.type = EventType::UnknownFrame;
        }

        events_.push_back(std::move(event));
        return Result::success();
    }

    Result dispatch_frame(const FrameHeader& frame,
                          const std::uint8_t* payload,
                          std::uint64_t now_ms) {
        switch (frame.type) {
        case 0x00U:
            return handle_data(frame, payload);
        case 0x01U:
            return handle_headers(frame, payload, now_ms);
        case 0x02U:
        case 0x06U:
        case 0x07U:
            return handle_simple_control(frame, payload);
        case 0x03U:
            return handle_rst_stream(frame, payload, now_ms);
        case 0x04U:
            return handle_settings(frame, payload);
        case 0x05U:
            return fail(ErrorCode::UnsupportedClientFrame,
                        "PUSH_PROMISE is only sent by a server");
        case 0x08U:
            return handle_window_update(frame, payload);
        case 0x09U:
            return handle_continuation(frame, payload, now_ms);
        default:
            return handle_simple_control(frame, payload);
        }
    }

    Result process_buffer(std::uint64_t now_ms) {
        while (!failed_) {
            compact_receive_buffer();
            const std::size_t available = receive_buffer_.size() - receive_position_;

            if (!preface_checked_) {
                if (available < kClientPreface.size()) {
                    return Result::success();
                }
                if (std::memcmp(receive_buffer_.data() + receive_position_,
                                kClientPreface.data(), kClientPreface.size()) != 0) {
                    return fail(ErrorCode::PrefaceMismatch,
                                "client connection preface does not match RFC 9113");
                }
                receive_position_ += kClientPreface.size();
                consumed_offset_ += kClientPreface.size();
                preface_checked_ = true;
                Event preface_event;
                preface_event.type = EventType::ConnectionPreface;
                preface_event.frame_length = static_cast<std::uint32_t>(kClientPreface.size());
                events_.push_back(std::move(preface_event));
                continue;
            }

            if (available < 9U) {
                return Result::success();
            }
            const std::uint8_t* header = receive_buffer_.data() + receive_position_;
            FrameHeader frame;
            frame.length =
                (static_cast<std::uint32_t>(header[0]) << 16) |
                (static_cast<std::uint32_t>(header[1]) << 8) |
                static_cast<std::uint32_t>(header[2]);
            frame.type = header[3];
            frame.flags = header[4];
            frame.stream_id =
                (static_cast<std::uint32_t>(header[5] & 0x7FU) << 24) |
                (static_cast<std::uint32_t>(header[6]) << 16) |
                (static_cast<std::uint32_t>(header[7]) << 8) |
                static_cast<std::uint32_t>(header[8]);

            if ((header[5] & 0x80U) != 0) {
                return fail(ErrorCode::ReservedStreamBit,
                            "frame header reserved R bit is set", frame.stream_id);
            }
            if (frame.length > effective_max_frame_payload_) {
                return fail(ErrorCode::InvalidFrameLength,
                            "frame length exceeds configured maximum", frame.stream_id);
            }

            if (header_sequence_active_) {
                if (frame.type != 0x09U || frame.stream_id != header_sequence_stream_) {
                    return fail(ErrorCode::FrameSequenceInterleaving,
                                "frames are interleaved inside an unfinished HEADERS sequence",
                                frame.stream_id);
                }
            } else if (frame.type == 0x09U) {
                return fail(ErrorCode::UnexpectedContinuation,
                            "CONTINUATION without an active HEADERS sequence",
                            frame.stream_id);
            }

            const std::uint64_t frame_total = 9U + static_cast<std::uint64_t>(frame.length);
            if (static_cast<std::uint64_t>(available) < frame_total) {
                return Result::success();
            }

            const std::uint8_t* payload = header + 9U;
            Result dispatch_result = dispatch_frame(frame, payload, now_ms);
            if (!dispatch_result.ok()) {
                return dispatch_result;
            }

            receive_position_ += static_cast<std::size_t>(frame_total);
            consumed_offset_ += frame_total;
        }
        return Result::success();
    }

public:
    explicit ConnectionGuard(Limits limits = Limits{})
        : limits_(std::move(limits)),
          hpack_(limits_),
          rst_detector_(limits_.rst),
          effective_max_frame_payload_(limits_.max_frame_payload) {}

    Result feed(const std::uint8_t* data, std::size_t length, std::uint64_t now_ms) {
        if (failed_) {
            return Result(fatal_error_.code, fatal_error_.message,
                          fatal_error_.stream_id, fatal_error_.offset);
        }
        if (data != nullptr && length != 0) {
            receive_buffer_.insert(receive_buffer_.end(), data, data + length);
        }
        return process_buffer(now_ms);
    }

    Result feed(std::string_view data, std::uint64_t now_ms) {
        return feed(reinterpret_cast<const std::uint8_t*>(data.data()),
                    data.size(), now_ms);
    }

    Result feed(std::string_view data) {
        return feed(data, steady_now_ms());
    }

    const std::vector<Event>& events() const noexcept { return events_; }

    std::vector<Event> take_events() {
        std::vector<Event> drained = std::move(events_);
        events_.clear();
        return drained;
    }

    void clear_events() { events_.clear(); }

    StreamPhase stream_state(std::uint32_t stream_id) const {
        auto stream_it = streams_.find(stream_id);
        if (stream_it == streams_.end()) {
            return StreamPhase::Idle;
        }
        return stream_it->second.phase;
    }

    void note_response_started(std::uint32_t stream_id) {
        auto stream_it = streams_.find(stream_id);
        if (stream_it != streams_.end()) {
            stream_it->second.response_started = true;
        }
    }

    void note_response_finished(std::uint32_t stream_id) {
        auto stream_it = streams_.find(stream_id);
        if (stream_it != streams_.end()) {
            stream_it->second.response_finished = true;
            stream_it->second.phase = StreamPhase::Closed;
        }
    }

    RapidResetDetector& rapid_reset_detector() noexcept { return rst_detector_; }
    const RapidResetDetector& rapid_reset_detector() const noexcept { return rst_detector_; }

    const Limits& limits() const noexcept { return limits_; }

    bool failed() const noexcept { return failed_; }
    const Error& fatal_error() const noexcept { return fatal_error_; }
};

} // namespace h2guard
