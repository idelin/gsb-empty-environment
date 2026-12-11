#ifndef MTFIN_PARSER_HPP
#define MTFIN_PARSER_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mtfin {

enum class Block : std::uint8_t {
    none = 0,
    basic_header = 1,
    application_header = 2,
    user_header = 3,
    text = 4,
    trailer = 5,
};

enum class EventKind : std::uint8_t {
    message_begin,
    block1,
    block2,
    block3,
    block4_begin,
    field,
    sequence_begin,
    sequence_end,
    block4_end,
    block5,
    message_end,
    error,
    stream_end,
};

enum class ErrorCode : std::uint8_t {
    none = 0,
    unexpected_byte,
    brace_mismatch,
    illegal_block_number,
    illegal_block_order,
    invalid_block_syntax,
    illegal_tag,
    continuation_without_field,
    sequence_start_without_identifier,
    sequence_end_without_start,
    sequence_mismatch,
    unclosed_sequence,
    sequence_depth_exceeded,
    invalid_trailer,
    missing_checksum,
    invalid_checksum,
    missing_required_block,
    resource_limit,
    truncated_message,
};

enum class MessageStatus : std::uint8_t {
    none = 0,
    complete,
    missing_required_blocks,
    aborted,
};

enum class StreamStatus : std::uint8_t {
    empty = 0,
    complete,
    incomplete,
    truncated,
    recovered,
    invalid,
};

struct MessageFlags {
    bool block1 = false;
    bool block2 = false;
    bool block3 = false;
    bool block4 = false;
    bool block5 = false;

    [[nodiscard]] bool required_blocks_present() const noexcept {
        return block1 && block2 && block4;
    }
};

struct Event {
    EventKind kind = EventKind::error;
    ErrorCode error = ErrorCode::none;
    std::uint64_t offset = 0;
    Block block = Block::none;
    MessageStatus message_status = MessageStatus::none;
    StreamStatus stream_status = StreamStatus::empty;
    MessageFlags flags{};

    std::string_view tag{};
    std::string_view qualifier{};
    std::string_view value{};
    std::string_view checksum{};
    std::span<const std::string_view> subfields{};
    std::uint32_t sequence_depth = 0;
};

class Handler {
public:
    virtual ~Handler() = default;
    virtual void on_event(const Event& event) = 0;
};

class CallbackHandler final : public Handler {
public:
    using Callback = std::function<void(const Event&)>;

    explicit CallbackHandler(Callback callback);
    void on_event(const Event& event) override;

private:
    Callback callback_;
};

struct Options {
    std::size_t max_header_block_size = 1U << 20U;
    std::size_t max_field_size = 4U << 20U;
    std::size_t max_line_size = 4U << 20U;
    std::size_t max_sequence_depth = 64;

    bool require_checksum_when_trailer_present = true;
    std::size_t checksum_hex_length = 12;
    bool strict_block_order = true;
};

class Parser {
public:
    explicit Parser(Handler& handler, Options options = {});
    ~Parser();

    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;
    Parser(Parser&&) = delete;
    Parser& operator=(Parser&&) = delete;

    // feed() is incremental and accepts arbitrary chunk boundaries.
    void feed(std::string_view bytes);
    void finish();
    void reset();

    [[nodiscard]] std::uint64_t bytes_consumed() const noexcept;
    [[nodiscard]] bool finished() const noexcept;

private:
    class Impl;
    Impl* impl_;
};

struct OwnedField {
    std::uint64_t offset = 0;
    std::string tag;
    std::string qualifier;
    std::string value;
    std::vector<std::string> subfields;
    std::uint32_t sequence_depth = 0;
};

struct OwnedMessage {
    std::uint64_t begin_offset = 0;
    std::uint64_t end_offset = 0;
    MessageFlags flags{};
    MessageStatus status = MessageStatus::none;
    std::string block1;
    std::string block2;
    std::string block3;
    std::string block5;
    std::string checksum;
    std::vector<OwnedField> fields;
};

struct Issue {
    ErrorCode code = ErrorCode::none;
    std::uint64_t offset = 0;
    Block block = Block::none;
};

struct ParseResult {
    StreamStatus status = StreamStatus::empty;
    std::vector<OwnedMessage> messages;
    std::vector<Issue> issues;
};

// Convenience collector. It owns every string and can be used directly with
// Parser::feed() for callers that do not need a custom event handler.
class CollectingHandler final : public Handler {
public:
    CollectingHandler() = default;

    void on_event(const Event& event) override;
    [[nodiscard]] const ParseResult& result() const noexcept;
    [[nodiscard]] ParseResult take_result();

private:
    ParseResult result_;
};

// One-shot helper. The input is parsed in one increment both for convenience
// and to keep the returned ownership model straightforward.
[[nodiscard]] ParseResult parse(std::string_view bytes, Options options = {});

[[nodiscard]] const char* to_string(Block block) noexcept;
[[nodiscard]] const char* to_string(EventKind kind) noexcept;
[[nodiscard]] const char* to_string(ErrorCode code) noexcept;
[[nodiscard]] const char* to_string(MessageStatus status) noexcept;
[[nodiscard]] const char* to_string(StreamStatus status) noexcept;

}  // namespace mtfin

#endif
