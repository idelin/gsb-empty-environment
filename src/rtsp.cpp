#include "gsb/rtsp.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>

namespace gsb {
namespace {

std::string to_lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](char character) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    });
    return value;
}

bool equal_ignore_case(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (std::tolower(static_cast<unsigned char>(left[index])) !=
            std::tolower(static_cast<unsigned char>(right[index]))) {
            return false;
        }
    }
    return true;
}

bool is_token_character(char character) {
    const unsigned char value = static_cast<unsigned char>(character);
    if (std::isalnum(value) != 0) {
        return true;
    }
    static const char kTokenSymbols[] = "!#$%&'*+-.^_`|~";
    return std::strchr(kTokenSymbols, character) != nullptr;
}

std::string trim_ows(const std::string& value) {
    const std::size_t first = value.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1U);
}

bool parse_decimal_uint64(const std::string& text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }

    std::uint64_t result = 0;
    for (char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(character - '0');
        if (result > (UINT64_MAX - digit) / 10ULL) {
            return false;
        }
        result = result * 10ULL + digit;
    }
    value = result;
    return true;
}

std::string percent_decode_once(const std::string& input) {
    std::string output;
    output.reserve(input.size());
    for (std::size_t index = 0; index < input.size();) {
        if (input[index] == '%' && index + 2U < input.size()) {
            const char first = input[index + 1U];
            const char second = input[index + 2U];
            auto hex_value = [](char hex) -> int {
                if (hex >= '0' && hex <= '9') return hex - '0';
                if (hex >= 'a' && hex <= 'f') return hex - 'a' + 10;
                if (hex >= 'A' && hex <= 'F') return hex - 'A' + 10;
                return -1;
            };
            const int high = hex_value(first);
            const int low = hex_value(second);
            if (high >= 0 && low >= 0) {
                output.push_back(static_cast<char>((high << 4) | low));
                index += 3U;
                continue;
            }
        }
        output.push_back(input[index]);
        ++index;
    }
    return output;
}

std::string percent_decode_repeated(const std::string& input) {
    std::string current = input;
    for (unsigned int pass = 0; pass < 4U; ++pass) {
        const std::string decoded = percent_decode_once(current);
        if (decoded == current) {
            break;
        }
        current = decoded;
    }
    return current;
}

Status parse_start_line(const std::string& line, RtspTextMessage& message) {
    const std::size_t first_space = line.find(' ');
    if (first_space == std::string::npos || first_space == 0U) {
        return Status::failure(ErrorCode::MalformedRtsp, "missing RTSP start line");
    }

    const std::string first_token = line.substr(0, first_space);
    if (equal_ignore_case(first_token, "RTSP/1.0")) {
        message.is_request = false;
        message.version = first_token;
        const std::size_t code_start = first_space + 1U;
        const std::size_t second_space = line.find(' ', code_start);
        const std::string code_text = line.substr(
            code_start, second_space == std::string::npos ? std::string::npos
                                                          : second_space - code_start);
        if (code_text.size() != 3U ||
            std::all_of(code_text.begin(), code_text.end(),
                        [](char c) { return c >= '0' && c <= '9'; }) == false) {
            return Status::failure(ErrorCode::MalformedRtsp, "invalid RTSP status code");
        }
        message.status_code = static_cast<std::uint16_t>(std::stoul(code_text));
        message.reason = second_space == std::string::npos
                             ? std::string{}
                             : trim_ows(line.substr(second_space + 1U));
        return Status::success();
    }

    message.is_request = true;
    message.method = first_token;
    if (!std::all_of(message.method.begin(), message.method.end(), is_token_character)) {
        return Status::failure(ErrorCode::MalformedRtsp, "invalid RTSP method");
    }

    const std::size_t target_start = first_space + 1U;
    const std::size_t second_space = line.find(' ', target_start);
    if (second_space == std::string::npos || second_space == target_start) {
        return Status::failure(ErrorCode::MalformedRtsp, "missing RTSP request target/version");
    }
    message.target = line.substr(target_start, second_space - target_start);
    message.version = line.substr(second_space + 1U);
    if (message.target.empty() || message.version.empty()) {
        return Status::failure(ErrorCode::MalformedRtsp, "empty RTSP request target or version");
    }
    return Status::success();
}

bool session_header_allowed_for_request_method(const std::string& method) {
    static const char* const kAllowedMethods[] = {
        "SETUP", "PLAY", "PAUSE", "TEARDOWN", "GET_PARAMETER",
        "SET_PARAMETER", "RECORD"};
    for (const char* allowed : kAllowedMethods) {
        if (equal_ignore_case(method, std::string_view{allowed})) {
            return true;
        }
    }
    return false;
}

Status parse_header_block(const std::uint8_t* data,
                          std::size_t size,
                          std::size_t& header_block_size,
                          RtspTextMessage& message,
                          const RtspLimits& limits,
                          const RtspSecurityPolicy& policy) {
    const std::string_view whole(reinterpret_cast<const char*>(data), size);
    const std::size_t terminator = whole.find("\r\n\r\n");
    if (terminator == std::string_view::npos) {
        if (size > limits.max_header_block_bytes) {
            return Status::failure(ErrorCode::HeaderTooLarge, "RTSP header block exceeds limit");
        }
        return Status::failure(ErrorCode::NeedMoreData, "waiting for RTSP CRLFCRLF");
    }

    header_block_size = terminator + 4U;
    if (header_block_size > limits.max_header_block_bytes) {
        return Status::failure(ErrorCode::HeaderTooLarge, "RTSP header block exceeds limit");
    }

    const std::string block(reinterpret_cast<const char*>(data), header_block_size);
    std::size_t line_start = 0;
    std::size_t line_number = 0;
    bool start_line_seen = false;

    while (line_start < block.size()) {
        const std::size_t line_end = block.find("\r\n", line_start);
        if (line_end == std::string::npos) {
            return Status::failure(ErrorCode::MalformedRtsp, "RTSP line lacks CRLF");
        }

        const std::string line = block.substr(line_start, line_end - line_start);
        line_start = line_end + 2U;

        if (line.empty()) {
            break;
        }
        ++line_number;

        if (line.size() > limits.max_header_line_bytes) {
            return Status::failure(ErrorCode::HeaderTooLarge, "RTSP header line exceeds limit");
        }
        for (char character : line) {
            const unsigned char value = static_cast<unsigned char>(character);
            if ((value < 0x20U && value != '\t') || value == 0x7FU) {
                return Status::failure(ErrorCode::HeaderInjection,
                                        "control character in RTSP header");
            }
        }

        if (!start_line_seen) {
            const Status status = parse_start_line(line, message);
            if (!status.ok()) {
                return status;
            }
            if (message.version != "RTSP/1.0") {
                return Status::failure(ErrorCode::MalformedRtsp, "unsupported RTSP version");
            }
            start_line_seen = true;
            continue;
        }

        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0U) {
            return Status::failure(ErrorCode::MalformedRtsp, "RTSP header lacks colon");
        }

        RtspHeader header;
        header.name = line.substr(0, colon);
        header.line_number = line_number;
        if (!std::all_of(header.name.begin(), header.name.end(), is_token_character)) {
            return Status::failure(ErrorCode::MalformedRtsp, "invalid RTSP header name");
        }
        header.value = trim_ows(line.substr(colon + 1U));

        const std::string lower_name = to_lower_ascii(header.name);
        if (lower_name == "content-length") {
            std::uint64_t length_value = 0;
            if (!parse_decimal_uint64(header.value, length_value)) {
                return Status::failure(ErrorCode::MalformedRtsp, "invalid Content-Length");
            }
            if (length_value > static_cast<std::uint64_t>(limits.max_content_length)) {
                return Status::failure(ErrorCode::HeaderTooLarge, "Content-Length exceeds limit");
            }
            if (message.has_content_length) {
                if (policy.reject_duplicate_content_length) {
                    return Status::failure(
                        ErrorCode::DuplicateContentLength,
                        "duplicate or conflicting Content-Length header");
                }
            }
            message.has_content_length = true;
            message.content_length = length_value;
        }

        if (lower_name == "transport" || lower_name == "session") {
            const bool duplicate = std::any_of(
                message.headers.begin(), message.headers.end(),
                [&](const RtspHeader& existing) {
                    return equal_ignore_case(existing.name, header.name);
                });
            if (duplicate && policy.reject_duplicate_protected_headers) {
                return Status::failure(ErrorCode::HeaderInjection,
                                        "duplicate CRLF-injected Transport/Session header");
            }
            if (lower_name == "transport" && message.is_request &&
                message.method != "SETUP" && policy.reject_protected_header_in_wrong_method) {
                return Status::failure(ErrorCode::HeaderInjection,
                                        "Transport header outside SETUP");
            }
            if (lower_name == "session" && message.is_request &&
                policy.reject_protected_header_in_wrong_method &&
                !session_header_allowed_for_request_method(message.method)) {
                return Status::failure(ErrorCode::HeaderInjection,
                                        "Session header outside established-session method");
            }
            if (header.value.size() > 256U) {
                return Status::failure(ErrorCode::HeaderInjection,
                                        "overlong Transport/Session value");
            }
        }

        message.headers.push_back(std::move(header));
    }

    if (!start_line_seen) {
        return Status::failure(ErrorCode::MalformedRtsp, "empty RTSP message");
    }

    if (policy.reject_path_traversal && message.is_request &&
        rtsp_target_has_path_traversal(message.target)) {
        return Status::failure(ErrorCode::PathTraversal, "path traversal in RTSP target");
    }

    return Status::success();
}

}  // namespace

const RtspHeader* RtspTextMessage::find_header(std::string_view name) const {
    for (const RtspHeader& header : headers) {
        if (equal_ignore_case(header.name, name)) {
            return &header;
        }
    }
    return nullptr;
}

bool rtsp_target_has_path_traversal(std::string_view target) noexcept {
    if (target.empty()) {
        return false;
    }

    std::size_t scheme_end = 0;
    if (target.size() >= 7U &&
        equal_ignore_case(target.substr(0, 7U), std::string_view{"rtsp://"})) {
        scheme_end = 7U;
    } else if (target.size() >= 8U &&
               equal_ignore_case(target.substr(0, 8U), std::string_view{"rtspu://"})) {
        scheme_end = 8U;
    }

    std::size_t path_start = 0;
    if (scheme_end != 0) {
        const std::size_t first_slash = target.find('/', scheme_end);
        if (first_slash == std::string_view::npos) {
            return false;
        }
        path_start = first_slash;
    }

    const std::size_t path_end = target.find_first_of("?#", path_start);
    const std::string raw_path = std::string(
        target.substr(path_start, path_end == std::string_view::npos
                                         ? std::string_view::npos
                                         : path_end - path_start));
    std::string path = percent_decode_repeated(raw_path);
    std::replace(path.begin(), path.end(), '\\', '/');

    std::size_t segment_start = 0;
    while (segment_start < path.size()) {
        const std::size_t segment_end = path.find('/', segment_start);
        const std::string segment = segment_end == std::string::npos
                                         ? path.substr(segment_start)
                                         : path.substr(segment_start, segment_end - segment_start);
        if (segment == "..") {
            return true;
        }
        if (segment_end == std::string::npos) {
            break;
        }
        segment_start = segment_end + 1U;
    }
    return false;
}

Status parse_rtsp_text_message(const std::uint8_t* data,
                               std::size_t size,
                               RtspTextMessage& message,
                               const RtspLimits& limits,
                               const RtspSecurityPolicy& policy) {
    if (data == nullptr || size == 0U) {
        return Status::failure(ErrorCode::InvalidArgument, "empty RTSP input");
    }

    std::size_t header_block_size = 0;
    RtspTextMessage parsed;
    const Status header_status =
        parse_header_block(data, size, header_block_size, parsed, limits, policy);
    if (!header_status.ok()) {
        return header_status;
    }

    const std::uint64_t body_length =
        parsed.has_content_length ? parsed.content_length : 0U;
    const std::uint64_t required_size =
        static_cast<std::uint64_t>(header_block_size) + body_length;
    if (required_size > static_cast<std::uint64_t>(size)) {
        return Status::failure(ErrorCode::NeedMoreData, "RTSP body is truncated");
    }

    parsed.body.assign(data + header_block_size,
                       data + static_cast<std::size_t>(required_size));
    parsed.consumed = static_cast<std::size_t>(required_size);
    message = std::move(parsed);
    return Status::success();
}

Status parse_rtsp_interleaved_frame(const std::uint8_t* data,
                                    std::size_t size,
                                    RtspInterleavedFrame& frame,
                                    const RtspLimits& limits,
                                    const RtspChannelRegistry* registry) {
    if (data == nullptr || size < kInterleavedHeaderSize) {
        return Status::failure(ErrorCode::TruncatedFrame, "short interleaved header");
    }
    if (data[0] != '$') {
        return Status::failure(ErrorCode::MalformedRtsp, "interleaved frame must start with '$'");
    }

    const std::uint8_t channel = data[1];
    const std::uint16_t length = load_be16(data + 2U);
    if (length > limits.max_interleaved_payload) {
        return Status::failure(ErrorCode::FrameTooLarge, "interleaved length exceeds MTU limit");
    }
    if (registry != nullptr && !registry->is_registered(channel)) {
        return Status::failure(ErrorCode::ChannelNotRegistered, "interleaved channel is not SETUP-registered");
    }

    const std::size_t required_size = kInterleavedHeaderSize + static_cast<std::size_t>(length);
    if (size < required_size) {
        return Status::failure(ErrorCode::TruncatedFrame, "interleaved payload is truncated");
    }

    frame.channel = channel;
    frame.length = length;
    frame.payload.assign(data + kInterleavedHeaderSize, data + required_size);
    frame.consumed = required_size;
    return Status::success();
}

void RtspChannelRegistry::register_channel(std::uint8_t channel) noexcept {
    registered_[channel] = true;
}

bool RtspChannelRegistry::register_range(std::uint16_t first, std::uint16_t last) noexcept {
    if (first > last || last > 0xFFU) {
        return false;
    }
    for (std::uint16_t channel = first;; ++channel) {
        registered_[static_cast<std::size_t>(channel)] = true;
        if (channel == last) {
            break;
        }
    }
    return true;
}

bool RtspChannelRegistry::is_registered(std::uint8_t channel) const noexcept {
    return registered_[channel];
}

void RtspChannelRegistry::clear() noexcept {
    registered_.fill(false);
}

Status register_channels_from_message(const RtspTextMessage& message,
                                      RtspChannelRegistry& registry) {
    const bool setup_request = message.is_request && message.method == "SETUP";
    const bool successful_setup_response =
        !message.is_request && message.status_code >= 200U && message.status_code < 300U;
    if (!setup_request && !successful_setup_response) {
        return Status::success();
    }

    for (const RtspHeader& header : message.headers) {
        if (!equal_ignore_case(header.name, std::string_view{"Transport"})) {
            continue;
        }

        const std::string lower_value = to_lower_ascii(header.value);
        const std::string marker = "interleaved=";
        std::size_t position = lower_value.find(marker);
        if (position == std::string::npos) {
            continue;
        }
        position += marker.size();
        while (position < header.value.size() &&
               (header.value[position] == ' ' || header.value[position] == '\t')) {
            ++position;
        }

        std::size_t spec_end = position;
        while (spec_end < header.value.size()) {
            const char character = header.value[spec_end];
            if ((character >= '0' && character <= '9') || character == '-') {
                ++spec_end;
            } else {
                break;
            }
        }
        const std::string spec = header.value.substr(position, spec_end - position);
        if (spec.empty()) {
            return Status::failure(ErrorCode::MalformedRtsp, "empty interleaved channel specification");
        }

        const std::size_t dash = spec.find('-');
        if (dash == std::string::npos) {
            std::uint64_t channel = 0;
            if (!parse_decimal_uint64(spec, channel) || channel > 0xFFU) {
                return Status::failure(ErrorCode::MalformedRtsp, "invalid interleaved channel");
            }
            registry.register_channel(static_cast<std::uint8_t>(channel));
        } else {
            const std::string first_text = spec.substr(0, dash);
            const std::string last_text = spec.substr(dash + 1U);
            std::uint64_t first = 0;
            std::uint64_t last = 0;
            if (!parse_decimal_uint64(first_text, first) ||
                !parse_decimal_uint64(last_text, last) || first > 0xFFU || last > 0xFFU ||
                first > last) {
                return Status::failure(ErrorCode::MalformedRtsp, "invalid interleaved channel range");
            }
            if (!registry.register_range(static_cast<std::uint16_t>(first),
                                         static_cast<std::uint16_t>(last))) {
                return Status::failure(ErrorCode::MalformedRtsp, "interleaved range outside channel byte");
            }
        }
    }
    return Status::success();
}

RtspStreamDemuxer::RtspStreamDemuxer(RtspLimits limits, RtspSecurityPolicy policy)
    : limits_(limits), policy_(policy) {}

Status RtspStreamDemuxer::feed(const std::uint8_t* data, std::size_t size) {
    if (fatal_) {
        return Status::failure(ErrorCode::MalformedRtsp, "demuxer is in fatal error state");
    }
    if (data == nullptr && size != 0U) {
        return Status::failure(ErrorCode::InvalidArgument, "null RTSP input");
    }
    if (size != 0U) {
        buffer_.insert(buffer_.end(), data, data + size);
    }
    return process_buffer();
}

Status RtspStreamDemuxer::finish() {
    if (fatal_) {
        return Status::failure(ErrorCode::MalformedRtsp, "demuxer is in fatal error state");
    }
    const Status status = process_buffer();
    if (!status.ok()) {
        return status;
    }
    if (buffer_.empty()) {
        return Status::success();
    }
    if (!buffer_.empty() && buffer_[0] == '$') {
        return Status::failure(ErrorCode::TruncatedFrame, "truncated interleaved frame at end of stream");
    }
    return Status::failure(ErrorCode::MalformedRtsp, "truncated RTSP message at end of stream");
}

void RtspStreamDemuxer::reset() {
    buffer_.clear();
    events_.clear();
    fatal_ = false;
}

const std::vector<RtspEvent>& RtspStreamDemuxer::events() const noexcept {
    return events_;
}

std::vector<RtspEvent> RtspStreamDemuxer::take_events() {
    std::vector<RtspEvent> result;
    result.swap(events_);
    return result;
}

const RtspChannelRegistry& RtspStreamDemuxer::channels() const noexcept {
    return registry_;
}

RtspChannelRegistry& RtspStreamDemuxer::channels() noexcept {
    return registry_;
}

Status RtspStreamDemuxer::process_buffer() {
    while (!buffer_.empty()) {
        const Status status = buffer_[0] == '$' ? handle_interleaved_frame() : handle_text_message();
        if (!status.ok()) {
            if (status.code == ErrorCode::NeedMoreData) {
                return Status::success();
            }
            fatal_ = true;
            return status;
        }
    }
    return Status::success();
}

Status RtspStreamDemuxer::handle_text_message() {
    RtspTextMessage message;
    const Status status =
        parse_rtsp_text_message(buffer_.data(), buffer_.size(), message, limits_, policy_);
    if (!status.ok()) {
        return status;
    }

    if (policy_.auto_register_setup_transport) {
        const Status registration = register_channels_from_message(message, registry_);
        if (!registration.ok()) {
            return registration;
        }
    }

    const std::size_t consumed = message.consumed;
    RtspEvent event;
    event.type = RtspEventType::TextMessage;
    event.text = std::move(message);
    events_.push_back(std::move(event));
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(consumed));
    return Status::success();
}

Status RtspStreamDemuxer::handle_interleaved_frame() {
    if (buffer_.size() < kInterleavedHeaderSize) {
        return Status::failure(ErrorCode::NeedMoreData, "waiting for interleaved header");
    }

    const std::uint8_t channel = buffer_[1];
    const std::uint16_t length = load_be16(buffer_.data() + 2U);
    if (length > limits_.max_interleaved_payload) {
        return Status::failure(ErrorCode::FrameTooLarge, "interleaved length exceeds MTU limit");
    }
    if (policy_.require_registered_channels && !registry_.is_registered(channel)) {
        return Status::failure(ErrorCode::ChannelNotRegistered,
                               "interleaved channel is not SETUP-registered");
    }

    const std::size_t required_size =
        kInterleavedHeaderSize + static_cast<std::size_t>(length);
    if (buffer_.size() < required_size) {
        return Status::failure(ErrorCode::NeedMoreData, "waiting for interleaved payload");
    }

    RtspInterleavedFrame frame;
    frame.channel = channel;
    frame.length = length;
    frame.payload.assign(buffer_.begin() + kInterleavedHeaderSize,
                         buffer_.begin() + static_cast<std::ptrdiff_t>(required_size));
    frame.consumed = required_size;

    RtspEvent event;
    event.type = RtspEventType::InterleavedFrame;
    event.frame = std::move(frame);
    events_.push_back(std::move(event));
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(required_size));
    return Status::success();
}

}  // namespace gsb
