#include "mtfin/parser.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <utility>

namespace mtfin {
namespace {

constexpr bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

constexpr bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

constexpr bool is_upper(char c) noexcept {
    return c >= 'A' && c <= 'Z';
}

constexpr bool is_alnum_upper(char c) noexcept {
    return is_upper(c) || is_digit(c);
}

std::string_view trim(std::string_view value) noexcept {
    while (!value.empty() && is_space(value.front())) {
        value.remove_prefix(1);
    }
    while (!value.empty() && is_space(value.back())) {
        value.remove_suffix(1);
    }
    return value;
}

bool valid_tag(std::string_view tag) noexcept {
    if (tag.size() < 2 || tag.size() > 3) {
        return false;
    }
    if (!is_digit(tag[0]) || !is_digit(tag[1])) {
        return false;
    }
    return tag.size() == 2 || is_upper(tag[2]);
}

bool valid_qualifier(std::string_view qualifier) noexcept {
    if (qualifier.empty() || qualifier.size() > 4) {
        return false;
    }
    return std::all_of(qualifier.begin(), qualifier.end(), is_alnum_upper);
}

bool valid_trailer_tag(std::string_view tag) noexcept {
    if (tag.empty() || tag.size() > 8) {
        return false;
    }
    return std::all_of(tag.begin(), tag.end(), is_alnum_upper);
}

bool is_hex(char c) noexcept {
    return is_digit(c) || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

bool valid_sequence_identifier(std::string_view identifier) noexcept {
    if (identifier.empty() || identifier.size() > 32) {
        return false;
    }
    return std::all_of(identifier.begin(), identifier.end(), [](char c) {
        return is_alnum_upper(c) || c == '_';
    });
}

constexpr std::uint64_t zero_byte_mask(std::uint64_t value) noexcept {
    constexpr std::uint64_t ones = 0x0101010101010101ULL;
    constexpr std::uint64_t highs = 0x8080808080808080ULL;
    return (value - ones) & ~value & highs;
}

std::size_t find_two_bytes(std::string_view value, char first, char second,
                           std::size_t start = 0) noexcept {
    constexpr std::uint64_t ones = 0x0101010101010101ULL;
    const std::uint64_t first_word =
        static_cast<unsigned char>(first) * ones;
    const std::uint64_t second_word =
        static_cast<unsigned char>(second) * ones;

    std::size_t position = start;
    while (position + sizeof(std::uint64_t) <= value.size()) {
        std::uint64_t word = 0;
        std::memcpy(&word, value.data() + position, sizeof(word));
        const std::uint64_t mask =
            zero_byte_mask(word ^ first_word) |
            zero_byte_mask(word ^ second_word);
        if (mask != 0) {
            const unsigned int bit =
                std::endian::native == std::endian::little
                    ? std::countr_zero(mask)
                    : std::countl_zero(mask);
            return position + bit / 8U;
        }
        position += sizeof(std::uint64_t);
    }
    for (; position < value.size(); ++position) {
        if (value[position] == first || value[position] == second) {
            return position;
        }
    }
    return std::string_view::npos;
}

}  // namespace

class Parser::Impl {
public:
    Impl(Handler& handler, Options options)
        : handler_(handler), options_(options) {
        sequence_stack_.reserve(std::min<std::size_t>(options_.max_sequence_depth, 64));
        field_subfields_.reserve(8);
    }

    void feed(std::string_view bytes) {
        if (finished_) {
            return;
        }
        std::size_t index = 0;
        while (index < bytes.size()) {
            if (state_ == State::block4_line) {
                index = feed_block4(bytes, index);
            } else if (state_ == State::header_content) {
                index = feed_header(bytes, index);
            } else {
                consume(bytes[index], offset_);
                ++offset_;
                ++index;
            }
        }
        materialize_pending_field();
    }

    void finish() {
        if (finished_) {
            return;
        }

        switch (state_) {
            case State::seek:
                if (message_active_) {
                    finish_message(offset_);
                }
                break;
            case State::recovery:
                break;
            case State::open_brace:
            case State::block_colon:
            case State::header_content:
                truncated_ = true;
                fail(ErrorCode::truncated_message, offset_);
                break;
            case State::block4_line:
                if (!line_.empty()) {
                    process_line();
                }
                if (state_ == State::seek) {
                    if (message_active_) {
                        finish_message(offset_);
                    }
                } else if (state_ == State::block4_line) {
                    truncated_ = true;
                    fail(ErrorCode::truncated_message, offset_);
                }
                break;
        }

        Event event{};
        event.kind = EventKind::stream_end;
        event.offset = offset_;
        event.stream_status = stream_status();
        emit(event);
        finished_ = true;
    }

    void reset() {
        offset_ = 0;
        finished_ = false;
        state_ = State::seek;
        current_block_ = Block::none;
        block_start_ = 0;
        content_start_ = 0;
        block_content_.clear();
        line_.clear();
        line_offset_ = 0;
        header_depth_ = 0;
        last_was_cr_ = false;
        line_replaced_ = false;

        message_active_ = false;
        flags_ = {};
        sequence_stack_.clear();

        field_active_ = false;
        field_offset_ = 0;
        field_value_offset_ = 0;
        field_has_continuation_ = false;
        field_value_view_ = {};
        field_value_owned_ = false;
        field_tag_size_ = 0;
        field_qualifier_size_ = 0;
        field_value_.clear();
        field_subfields_.clear();

        recovery_match_ = 0;
        saw_non_whitespace_ = false;
        hard_errors_ = false;
        truncated_ = false;
        recovered_message_ = false;
        messages_started_ = 0;
        complete_messages_ = 0;
        incomplete_messages_ = 0;
        aborted_messages_ = 0;
    }

    [[nodiscard]] std::uint64_t bytes_consumed() const noexcept {
        return offset_;
    }

    [[nodiscard]] bool finished() const noexcept {
        return finished_;
    }

private:
    enum class State : std::uint8_t {
        seek,
        open_brace,
        block_colon,
        header_content,
        block4_line,
        recovery,
    };

    void consume(char byte, std::uint64_t offset) {
        switch (state_) {
            case State::seek:
                consume_seek(byte, offset);
                break;
            case State::open_brace:
                consume_open_brace(byte, offset);
                break;
            case State::block_colon:
                consume_block_colon(byte, offset);
                break;
            case State::header_content:
                consume_header(byte, offset);
                break;
            case State::block4_line:
                consume_block4_line(byte, offset);
                break;
            case State::recovery:
                consume_recovery(byte, offset);
                break;
        }
    }

    std::size_t feed_block4(std::string_view bytes, std::size_t index) {
        std::size_t segment_start = index;
        while (index < bytes.size()) {
            const std::size_t next =
                find_two_bytes(bytes, '\n', '\r', index);
            if (next == std::string_view::npos) {
                index = bytes.size();
                break;
            }
            index = next;
            const char byte = bytes[index];

            const std::string_view segment =
                bytes.substr(segment_start, index - segment_start);
            const std::uint64_t segment_offset = offset_;
            if (line_.empty()) {
                if (segment.size() > options_.max_line_size) {
                    fail(ErrorCode::resource_limit,
                         segment_offset + options_.max_line_size);
                    offset_ += options_.max_line_size;
                    return segment_start + options_.max_line_size;
                }
                process_line_view(segment, segment_offset, false);
                offset_ += segment.size();
            } else {
                const std::size_t accepted = append_line_segment(
                    segment, segment_offset);
                if (accepted != segment.size()) {
                    offset_ += accepted;
                    return segment_start + accepted;
                }
                offset_ += accepted;
                if (state_ != State::block4_line) {
                    return index;
                }
                process_line();
            }
            if (state_ != State::block4_line && !line_replaced_) {
                offset_ += 1;
                return index + 1;
            }

            const bool skip_lf = byte == '\n' && last_was_cr_;
            last_was_cr_ = byte == '\r';
            ++offset_;
            ++index;
            if (skip_lf) {
                last_was_cr_ = false;
                segment_start = index;
                continue;
            }

            if (line_replaced_) {
                line_replaced_ = false;
                segment_start = index;
                continue;
            }
            if (state_ != State::block4_line) {
                return index;
            }
            line_.clear();
            line_offset_ = offset_;
            segment_start = index;
        }

        const std::string_view segment =
            bytes.substr(segment_start, index - segment_start);
        const std::size_t accepted =
            append_line_segment(segment, offset_);
        if (accepted != segment.size()) {
            offset_ += accepted;
            return segment_start + accepted;
        }
        offset_ += accepted;
        return index;
    }

    std::size_t append_line_segment(std::string_view segment,
                                    std::uint64_t segment_offset) {
        if (segment.empty() || state_ != State::block4_line) {
            return segment.size();
        }
        if (line_.empty()) {
            line_offset_ = segment_offset;
        }
        const std::size_t room =
            line_.size() >= options_.max_line_size
                ? 0
                : options_.max_line_size - line_.size();
        const std::size_t accepted = std::min(segment.size(), room);
        if (accepted != 0) {
            line_.append(segment.data(), accepted);
        }
        if (accepted != segment.size()) {
            fail(ErrorCode::resource_limit, segment_offset + accepted);
        }
        return accepted;
    }

    std::size_t feed_header(std::string_view bytes, std::size_t index) {
        std::size_t segment_start = index;
        while (index < bytes.size()) {
            const char byte = bytes[index];
            if (byte != '{' && byte != '}') {
                ++index;
                continue;
            }

            const std::string_view segment =
                bytes.substr(segment_start, index - segment_start);
            const std::size_t accepted = append_header_segment(
                segment, offset_);
            if (accepted != segment.size()) {
                offset_ += accepted;
                return segment_start + accepted;
            }
            offset_ += accepted;
            if (state_ != State::header_content) {
                return index;
            }

            const std::uint64_t brace_offset = offset_;
            consume_header(byte, brace_offset);
            ++offset_;
            ++index;
            if (state_ != State::header_content) {
                return index;
            }
            segment_start = index;
        }

        const std::string_view segment =
            bytes.substr(segment_start, index - segment_start);
        const std::size_t accepted = append_header_segment(
            segment, offset_);
        if (accepted != segment.size()) {
            offset_ += accepted;
            return segment_start + accepted;
        }
        offset_ += accepted;
        return index;
    }

    std::size_t append_header_segment(std::string_view segment,
                                      std::uint64_t segment_offset) {
        if (segment.empty()) {
            return 0;
        }
        const std::size_t room =
            block_content_.size() >= options_.max_header_block_size
                ? 0
                : options_.max_header_block_size - block_content_.size();
        const std::size_t accepted = std::min(segment.size(), room);
        if (accepted != 0) {
            block_content_.append(segment.data(), accepted);
        }
        if (accepted != segment.size()) {
            fail(ErrorCode::resource_limit, segment_offset + accepted);
        }
        return accepted;
    }

    void consume_seek(char byte, std::uint64_t offset) {
        if (is_space(byte)) {
            return;
        }
        saw_non_whitespace_ = true;
        if (byte == '{') {
            block_start_ = offset;
            state_ = State::open_brace;
            return;
        }
        if (byte == '}') {
            fail(ErrorCode::brace_mismatch, offset);
            return;
        }
        fail(ErrorCode::unexpected_byte, offset);
    }

    void consume_open_brace(char byte, std::uint64_t offset) {
        if (byte < '1' || byte > '5') {
            fail(ErrorCode::illegal_block_number, offset);
            return;
        }
        pending_block_ = static_cast<Block>(byte - '0');
        state_ = State::block_colon;
    }

    void consume_block_colon(char byte, std::uint64_t offset) {
        if (byte != ':') {
            fail(ErrorCode::invalid_block_syntax, offset);
            return;
        }
        begin_block(pending_block_, block_start_, offset + 1);
    }

    void begin_block(Block block, std::uint64_t start, std::uint64_t content_start) {
        current_block_ = block;
        block_start_ = start;
        content_start_ = content_start;

        if (block == Block::basic_header) {
            if (message_active_) {
                finish_message(start);
            }
            begin_message(start);
            state_ = State::header_content;
            block_content_.clear();
            header_depth_ = 0;
            return;
        }

        if (!message_active_) {
            fail(ErrorCode::illegal_block_order, start);
            return;
        }
        if (options_.strict_block_order && !valid_block_order(block)) {
            fail(ErrorCode::illegal_block_order, start);
            return;
        }

        switch (block) {
            case Block::application_header:
            case Block::user_header:
            case Block::trailer:
                state_ = State::header_content;
                block_content_.clear();
                header_depth_ = 0;
                break;
            case Block::text:
                emit_block(EventKind::block4_begin, block);
                state_ = State::block4_line;
                line_.clear();
                line_offset_ = content_start;
                last_was_cr_ = false;
                break;
            case Block::basic_header:
            case Block::none:
                break;
        }
    }

    [[nodiscard]] bool valid_block_order(Block block) const noexcept {
        switch (block) {
            case Block::application_header:
                return flags_.block1 && !flags_.block2 && !flags_.block3 &&
                       !flags_.block4 && !flags_.block5;
            case Block::user_header:
                return flags_.block1 && flags_.block2 && !flags_.block3 &&
                       !flags_.block4 && !flags_.block5;
            case Block::text:
                return flags_.block1 && flags_.block2 && !flags_.block4 &&
                       !flags_.block5;
            case Block::trailer:
                return flags_.block1 && flags_.block2 && flags_.block4 &&
                       !flags_.block5;
            case Block::basic_header:
            case Block::none:
                return false;
        }
        return false;
    }

    void consume_header(char byte, std::uint64_t offset) {
        if (byte == '}') {
            if (header_depth_ > 0) {
                --header_depth_;
                append_header_byte(byte, offset);
                return;
            }
            finish_header(offset);
            return;
        }

        if (byte == '{') {
            if (current_block_ == Block::user_header ||
                current_block_ == Block::trailer) {
                ++header_depth_;
                append_header_byte(byte, offset);
                return;
            }
            fail(ErrorCode::brace_mismatch, offset);
            return;
        }

        append_header_byte(byte, offset);
    }

    void append_header_byte(char byte, std::uint64_t offset) {
        if (block_content_.size() >= options_.max_header_block_size) {
            fail(ErrorCode::resource_limit, offset);
            return;
        }
        block_content_.push_back(byte);
    }

    void finish_header(std::uint64_t close_offset) {
        const Block block = current_block_;
        switch (block) {
            case Block::basic_header:
                flags_.block1 = true;
                emit_block(EventKind::block1, block);
                state_ = State::seek;
                current_block_ = Block::none;
                block_content_.clear();
                break;
            case Block::application_header:
                flags_.block2 = true;
                emit_block(EventKind::block2, block);
                state_ = State::seek;
                current_block_ = Block::none;
                block_content_.clear();
                break;
            case Block::user_header:
                flags_.block3 = true;
                emit_block(EventKind::block3, block);
                state_ = State::seek;
                current_block_ = Block::none;
                block_content_.clear();
                break;
            case Block::trailer:
                if (!finish_trailer(close_offset)) {
                    return;
                }
                break;
            case Block::text:
            case Block::none:
                fail(ErrorCode::invalid_block_syntax, close_offset);
                break;
        }
    }

    bool finish_trailer(std::uint64_t close_offset) {
        std::string_view checksum{};
        bool found_checksum = false;
        std::size_t cursor = 0;
        const std::string_view content = block_content_;

        while (cursor < content.size()) {
            while (cursor < content.size() && is_space(content[cursor])) {
                ++cursor;
            }
            if (cursor == content.size()) {
                break;
            }
            if (content[cursor] != '{') {
                fail(ErrorCode::invalid_trailer, content_start_ + cursor);
                return false;
            }

            const std::size_t field_start = cursor;
            std::size_t depth = 0;
            std::size_t field_end = content.size();
            for (std::size_t index = field_start; index < content.size(); ++index) {
                if (content[index] == '{') {
                    ++depth;
                } else if (content[index] == '}') {
                    if (depth == 0) {
                        fail(ErrorCode::invalid_trailer, content_start_ + index);
                        return false;
                    }
                    --depth;
                    if (depth == 0) {
                        field_end = index;
                        break;
                    }
                }
            }
            if (field_end == content.size()) {
                fail(ErrorCode::invalid_trailer, content_start_ + field_start);
                return false;
            }

            const std::string_view inner =
                content.substr(field_start + 1, field_end - field_start - 1);
            const std::size_t colon = inner.find(':');
            if (colon == std::string_view::npos) {
                fail(ErrorCode::invalid_trailer, content_start_ + field_start);
                return false;
            }

            const std::string_view tag = trim(inner.substr(0, colon));
            if (!valid_trailer_tag(tag)) {
                fail(ErrorCode::invalid_trailer, content_start_ + field_start + 1);
                return false;
            }

            if (tag == "CHK") {
                if (found_checksum) {
                    fail(ErrorCode::invalid_trailer, content_start_ + field_start);
                    return false;
                }
                const std::string_view raw_value = inner.substr(colon + 1);
                const std::string_view value = trim(raw_value);
                const std::size_t leading =
                    static_cast<std::size_t>(value.data() - inner.data());
                const std::uint64_t value_offset =
                    content_start_ + field_start + 1 + leading;
                found_checksum = true;
                checksum = value;
                if (value.size() != options_.checksum_hex_length ||
                    !std::all_of(value.begin(), value.end(), is_hex)) {
                    fail(ErrorCode::invalid_checksum, value_offset);
                    return false;
                }
            }

            cursor = field_end + 1;
        }

        if (options_.require_checksum_when_trailer_present && !found_checksum) {
            fail(ErrorCode::missing_checksum, block_start_);
            return false;
        }

        flags_.block5 = true;
        Event event{};
        event.kind = EventKind::block5;
        event.block = Block::trailer;
        event.offset = block_start_;
        event.value = block_content_;
        event.checksum = checksum;
        event.flags = flags_;
        emit(event);

        state_ = State::seek;
        current_block_ = Block::none;
        block_content_.clear();
        finish_message(close_offset);
        return true;
    }

    void consume_block4_line(char byte, std::uint64_t offset) {
        if (byte == '\n' || byte == '\r') {
            if (byte == '\n' && last_was_cr_) {
                last_was_cr_ = false;
                return;
            }
            last_was_cr_ = (byte == '\r');
            process_line();
            if (line_replaced_) {
                line_replaced_ = false;
                return;
            }
            if (state_ != State::block4_line) {
                return;
            }
            line_.clear();
            line_offset_ = offset + 1;
            return;
        }

        last_was_cr_ = false;
        if (line_.empty()) {
            line_offset_ = offset;
        }
        if (line_.size() >= options_.max_line_size) {
            fail(ErrorCode::resource_limit, offset);
            return;
        }
        line_.push_back(byte);
    }

    void process_line() {
        process_line_view(line_, line_offset_, true);
    }

    void process_line_view(std::string_view line, std::uint64_t base_offset,
                           bool copy_value) {
        line_replaced_ = false;
        if (line.empty()) {
            return;
        }

        const std::string_view significant = trim(line);
        if (significant.empty()) {
            return;
        }

        std::size_t terminator = std::string_view::npos;
        if (significant.size() >= 2 && significant[0] == '-' &&
            significant[1] == '}') {
            terminator = static_cast<std::size_t>(significant.data() - line.data());
        } else if (line.size() >= 2 &&
                   line[line.size() - 2] == '-' &&
                   line.back() == '}') {
            terminator = line.size() - 2;
        }

        if (terminator != std::string_view::npos) {
            const std::string prefix(line.substr(0, terminator));
            const std::string suffix(line.substr(terminator + 2));
            const std::uint64_t suffix_offset =
                base_offset + terminator + 2;

            if (!trim(prefix).empty()) {
                process_line_content(prefix, base_offset, false);
                if (state_ != State::block4_line) {
                    replay_suffix(suffix, suffix_offset);
                    return;
                }
            }
            if (field_active_ && !emit_field()) {
                replay_suffix(suffix, suffix_offset);
                return;
            }
            close_block4(base_offset + terminator);
            if (state_ != State::seek) {
                replay_suffix(suffix, suffix_offset);
                return;
            }

            for (std::size_t index = 0; index < suffix.size(); ++index) {
                consume(suffix[index], suffix_offset + index);
            }
            if (state_ == State::block4_line && !line_.empty()) {
                line_replaced_ = true;
            }
            return;
        }

        process_line_content(line, base_offset, copy_value);
    }

    void replay_suffix(std::string_view suffix, std::uint64_t offset) {
        if (state_ != State::recovery) {
            return;
        }
        for (std::size_t index = 0; index < suffix.size(); ++index) {
            consume(suffix[index], offset + index);
        }
    }

    void process_line_content(std::string_view line, std::uint64_t base_offset,
                              bool copy_value) {
        if (line.empty()) {
            return;
        }

        if (!field_active_) {
            if (line.front() != ':') {
                const std::size_t brace = line.find_first_of("{}");
                if (brace != std::string_view::npos) {
                    fail(ErrorCode::brace_mismatch, base_offset + brace);
                    return;
                }
                fail(ErrorCode::continuation_without_field,
                     base_offset +
                         static_cast<std::size_t>(
                             line.find_first_not_of(" \t")));
                return;
            }
            parse_field_line(line, base_offset, copy_value);
            return;
        }

        if (line.front() == ':') {
            if (!emit_field()) {
                return;
            }
            parse_field_line(line, base_offset, copy_value);
            return;
        }

        append_continuation(line, base_offset);
    }

    void parse_field_line(std::string_view line, std::uint64_t base_offset,
                          bool copy_value) {
        const std::size_t second_colon = line.find(':', 1);
        if (second_colon == std::string_view::npos) {
            fail(ErrorCode::illegal_tag, base_offset);
            return;
        }

        const std::string_view tag = line.substr(1, second_colon - 1);
        if (!valid_tag(tag)) {
            fail(ErrorCode::illegal_tag, base_offset);
            return;
        }

        std::string_view rest = line.substr(second_colon + 1);
        std::string_view qualifier{};
        std::string_view value = rest;

        if (!rest.empty() && rest.front() == ':') {
            const std::size_t separator = rest.find("//", 1);
            const std::size_t qualifier_end =
                separator == std::string_view::npos ? rest.size() : separator;
            qualifier = rest.substr(1, qualifier_end - 1);
            if (!valid_qualifier(qualifier)) {
                fail(ErrorCode::illegal_tag, base_offset);
                return;
            }
            value = separator == std::string_view::npos
                        ? std::string_view{}
                        : rest.substr(separator + 2);
        }

        if (value.size() > options_.max_field_size) {
            fail(ErrorCode::resource_limit, base_offset);
            return;
        }

        field_offset_ = base_offset;
        std::size_t value_index = second_colon + 1;
        if (!rest.empty() && rest.front() == ':') {
            const std::size_t separator = rest.find("//", 1);
            value_index = separator == std::string_view::npos
                              ? line.size()
                              : second_colon + 1 + separator + 2;
        }
        field_value_offset_ = base_offset + value_index;
        field_has_continuation_ = false;
        field_tag_size_ = static_cast<std::uint8_t>(tag.size());
        std::memcpy(field_tag_.data(), tag.data(), tag.size());
        field_qualifier_size_ =
            static_cast<std::uint8_t>(qualifier.size());
        if (!qualifier.empty()) {
            std::memcpy(field_qualifier_.data(), qualifier.data(),
                        qualifier.size());
        }
        if (copy_value) {
            field_value_.assign(value);
            field_value_view_ = {};
            field_value_owned_ = true;
        } else {
            field_value_view_ = value;
            field_value_owned_ = false;
        }
        field_active_ = true;
    }

    void append_continuation(std::string_view line, std::uint64_t offset) {
        if (!field_has_continuation_) {
            const std::string_view current =
                field_value_owned_ ? std::string_view(field_value_)
                                   : field_value_view_;
            if (!validate_field_braces(current, field_value_offset_)) {
                return;
            }
            field_has_continuation_ = true;
        }
        if (!validate_field_braces(line, offset)) {
            return;
        }
        if (!materialize_pending_field()) {
            return;
        }
        if (field_value_.size() + 1 + line.size() > options_.max_field_size) {
            fail(ErrorCode::resource_limit, offset);
            return;
        }
        field_value_.push_back('\n');
        field_value_.append(line.data(), line.size());
    }

    bool validate_field_braces(std::string_view value, std::uint64_t offset) {
        const std::size_t brace = value.find_first_of("{}");
        if (brace == std::string_view::npos) {
            return true;
        }
        fail(ErrorCode::brace_mismatch, offset + brace);
        return false;
    }

    bool materialize_pending_field() {
        if (!field_active_ || field_value_owned_) {
            return true;
        }
        if (field_value_view_.size() > options_.max_field_size) {
            fail(ErrorCode::resource_limit, field_offset_);
            return false;
        }
        field_value_.assign(field_value_view_);
        field_value_owned_ = true;
        field_value_view_ = {};
        return true;
    }

    bool emit_field() {
        if (!field_active_) {
            return true;
        }

        const std::string_view tag(field_tag_.data(), field_tag_size_);
        const std::string_view qualifier(field_qualifier_.data(),
                                         field_qualifier_size_);
        const std::string_view value =
            field_value_owned_ ? std::string_view(field_value_)
                               : field_value_view_;
        bool sequence_begin = false;
        bool sequence_end = false;

        if (tag == "16R") {
            const std::string_view identifier = trim(value);
            if (!valid_sequence_identifier(identifier)) {
                fail(ErrorCode::sequence_start_without_identifier, field_offset_);
                return false;
            }
            if (sequence_stack_.size() >= options_.max_sequence_depth) {
                fail(ErrorCode::sequence_depth_exceeded, field_offset_);
                return false;
            }
            sequence_stack_.emplace_back(identifier);
            sequence_begin = true;
        } else if (tag == "16S") {
            const std::string_view identifier = trim(value);
            if (sequence_stack_.empty()) {
                fail(ErrorCode::sequence_end_without_start, field_offset_);
                return false;
            }
            if (!valid_sequence_identifier(identifier) ||
                identifier != sequence_stack_.back()) {
                fail(ErrorCode::sequence_mismatch, field_offset_);
                return false;
            }
            sequence_stack_.pop_back();
            sequence_end = true;
        }

        field_subfields_.clear();
        const std::size_t brace = find_two_bytes(value, '{', '}');
        if (brace != std::string_view::npos) {
            fail(ErrorCode::brace_mismatch, field_value_offset_ + brace);
            return false;
        }
        std::size_t start = 0;
        while (true) {
            const std::size_t separator = value.find("//", start);
            if (separator == std::string_view::npos) {
                field_subfields_.push_back(value.substr(start));
                break;
            }
            field_subfields_.push_back(value.substr(start, separator - start));
            start = separator + 2;
        }

        Event event{};
        event.kind = EventKind::field;
        event.block = Block::text;
        event.offset = field_offset_;
        event.tag = tag;
        event.qualifier = qualifier;
        event.value = value;
        event.subfields =
            std::span<const std::string_view>(field_subfields_.data(),
                                              field_subfields_.size());
        event.sequence_depth = static_cast<std::uint32_t>(sequence_stack_.size());
        emit(event);

        if (sequence_begin) {
            const std::string_view identifier = trim(value);
            Event sequence{};
            sequence.kind = EventKind::sequence_begin;
            sequence.block = Block::text;
            sequence.offset = field_offset_;
            sequence.value = identifier;
            sequence.sequence_depth =
                static_cast<std::uint32_t>(sequence_stack_.size());
            emit(sequence);
        } else if (sequence_end) {
            const std::string_view identifier = trim(value);
            Event sequence{};
            sequence.kind = EventKind::sequence_end;
            sequence.block = Block::text;
            sequence.offset = field_offset_;
            sequence.value = identifier;
            sequence.sequence_depth =
                static_cast<std::uint32_t>(sequence_stack_.size());
            emit(sequence);
        }

        field_active_ = false;
        field_offset_ = 0;
        field_value_offset_ = 0;
        field_has_continuation_ = false;
        field_value_view_ = {};
        field_value_owned_ = false;
        return true;
    }

    void close_block4(std::uint64_t terminator_offset) {
        if (!sequence_stack_.empty()) {
            fail(ErrorCode::unclosed_sequence, terminator_offset);
            return;
        }

        flags_.block4 = true;

        Event event{};
        event.kind = EventKind::block4_end;
        event.block = Block::text;
        event.offset = terminator_offset;
        event.flags = flags_;
        emit(event);

        state_ = State::seek;
        current_block_ = Block::none;
        line_.clear();
    }

    void consume_recovery(char byte, [[maybe_unused]] std::uint64_t offset) {
        switch (recovery_match_) {
            case 0:
                if (byte == '{') {
                    recovery_match_ = 1;
                }
                break;
            case 1:
                if (byte == '1') {
                    recovery_match_ = 2;
                } else if (byte != '{') {
                    recovery_match_ = 0;
                }
                break;
            case 2:
                if (byte == ':') {
                    const std::uint64_t start = offset - 2;
                    recovery_match_ = 0;
                    begin_message(start);
                    current_block_ = Block::basic_header;
                    block_start_ = start;
                    content_start_ = offset + 1;
                    block_content_.clear();
                    header_depth_ = 0;
                    state_ = State::header_content;
                } else if (byte == '{') {
                    recovery_match_ = 1;
                } else {
                    recovery_match_ = 0;
                }
                break;
            default:
                recovery_match_ = 0;
                break;
        }
    }

    void begin_message(std::uint64_t offset) {
        message_active_ = true;
        flags_ = {};
        recovered_message_ = false;
        sequence_stack_.clear();
        ++messages_started_;

        Event event{};
        event.kind = EventKind::message_begin;
        event.offset = offset;
        emit(event);
    }

    void finish_message(std::uint64_t end_offset) {
        if (!message_active_) {
            return;
        }

        MessageStatus status = flags_.required_blocks_present()
                                   ? MessageStatus::complete
                                   : MessageStatus::missing_required_blocks;

        if (status == MessageStatus::missing_required_blocks) {
            ++incomplete_messages_;
            Event event{};
            event.kind = EventKind::error;
            event.error = ErrorCode::missing_required_block;
            event.offset = end_offset;
            event.flags = flags_;
            emit(event);
        } else {
            ++complete_messages_;
            if (hard_errors_) {
                recovered_message_ = true;
            }
        }

        Event event{};
        event.kind = EventKind::message_end;
        event.offset = end_offset;
        event.message_status = status;
        event.flags = flags_;
        emit(event);

        message_active_ = false;
        flags_ = {};
        sequence_stack_.clear();
    }

    void fail(ErrorCode code, std::uint64_t offset) {
        hard_errors_ = true;
        recovered_message_ = false;

        Event event{};
        event.kind = EventKind::error;
        event.error = code;
        event.offset = offset;
        event.block = current_block_;
        event.flags = flags_;
        emit(event);

        if (message_active_) {
            Event end{};
            end.kind = EventKind::message_end;
            end.offset = offset;
            end.message_status = MessageStatus::aborted;
            end.flags = flags_;
            emit(end);
            message_active_ = false;
            ++aborted_messages_;
        }

        flags_ = {};
        sequence_stack_.clear();
        current_block_ = Block::none;
        block_content_.clear();
        line_.clear();
        field_active_ = false;
        field_value_offset_ = 0;
        field_has_continuation_ = false;
        field_value_view_ = {};
        field_value_owned_ = false;
        field_tag_size_ = 0;
        field_qualifier_size_ = 0;
        field_value_.clear();
        field_subfields_.clear();
        header_depth_ = 0;
        last_was_cr_ = false;
        recovery_match_ = 0;
        state_ = State::recovery;
    }

    void emit_block(EventKind kind, Block block) {
        Event event{};
        event.kind = kind;
        event.block = block;
        event.offset = block_start_;
        event.value = block_content_;
        event.flags = flags_;
        emit(event);
    }

    void emit(const Event& event) {
        handler_.on_event(event);
    }

    [[nodiscard]] StreamStatus stream_status() const noexcept {
        if (truncated_) {
            return StreamStatus::truncated;
        }
        if (hard_errors_) {
            return recovered_message_ ? StreamStatus::recovered
                                       : StreamStatus::invalid;
        }
        if (messages_started_ == 0) {
            return saw_non_whitespace_ ? StreamStatus::invalid
                                       : StreamStatus::empty;
        }
        if (incomplete_messages_ > 0 || aborted_messages_ > 0) {
            return StreamStatus::incomplete;
        }
        return complete_messages_ > 0 ? StreamStatus::complete
                                      : StreamStatus::incomplete;
    }

    Handler& handler_;
    Options options_;
    State state_ = State::seek;

    std::uint64_t offset_ = 0;
    bool finished_ = false;

    Block pending_block_ = Block::none;
    Block current_block_ = Block::none;
    std::uint64_t block_start_ = 0;
    std::uint64_t content_start_ = 0;
    std::string block_content_;
    std::string line_;
    std::uint64_t line_offset_ = 0;
    std::size_t header_depth_ = 0;
    bool last_was_cr_ = false;
    bool line_replaced_ = false;

    bool message_active_ = false;
    MessageFlags flags_{};
    std::vector<std::string> sequence_stack_;

    bool field_active_ = false;
    std::uint64_t field_offset_ = 0;
    std::uint64_t field_value_offset_ = 0;
    bool field_has_continuation_ = false;
    std::array<char, 4> field_tag_{};
    std::uint8_t field_tag_size_ = 0;
    std::array<char, 5> field_qualifier_{};
    std::uint8_t field_qualifier_size_ = 0;
    std::string field_value_;
    std::string_view field_value_view_{};
    bool field_value_owned_ = false;
    std::vector<std::string_view> field_subfields_;

    std::uint8_t recovery_match_ = 0;
    bool saw_non_whitespace_ = false;
    bool hard_errors_ = false;
    bool truncated_ = false;
    bool recovered_message_ = false;
    std::uint64_t messages_started_ = 0;
    std::uint64_t complete_messages_ = 0;
    std::uint64_t incomplete_messages_ = 0;
    std::uint64_t aborted_messages_ = 0;
};

CallbackHandler::CallbackHandler(Callback callback)
    : callback_(std::move(callback)) {}

void CallbackHandler::on_event(const Event& event) {
    callback_(event);
}

Parser::Parser(Handler& handler, Options options)
    : impl_(new Impl(handler, options)) {}

Parser::~Parser() {
    delete impl_;
}

void Parser::feed(std::string_view bytes) {
    impl_->feed(bytes);
}

void Parser::finish() {
    impl_->finish();
}

void Parser::reset() {
    impl_->reset();
}

std::uint64_t Parser::bytes_consumed() const noexcept {
    return impl_->bytes_consumed();
}

bool Parser::finished() const noexcept {
    return impl_->finished();
}

void CollectingHandler::on_event(const Event& event) {
    switch (event.kind) {
        case EventKind::message_begin: {
            OwnedMessage message;
            message.begin_offset = event.offset;
            result_.messages.push_back(std::move(message));
            break;
        }
        case EventKind::block1:
        case EventKind::block2:
        case EventKind::block3:
        case EventKind::block5: {
            if (result_.messages.empty()) {
                break;
            }
            OwnedMessage& message = result_.messages.back();
            if (event.kind == EventKind::block1) {
                message.block1.assign(event.value);
            } else if (event.kind == EventKind::block2) {
                message.block2.assign(event.value);
            } else if (event.kind == EventKind::block3) {
                message.block3.assign(event.value);
            } else {
                message.block5.assign(event.value);
                message.checksum.assign(event.checksum);
            }
            break;
        }
        case EventKind::field: {
            if (result_.messages.empty()) {
                break;
            }
            OwnedField field;
            field.offset = event.offset;
            field.tag.assign(event.tag);
            field.qualifier.assign(event.qualifier);
            field.value.assign(event.value);
            field.sequence_depth = event.sequence_depth;
            field.subfields.reserve(event.subfields.size());
            for (std::string_view subfield : event.subfields) {
                field.subfields.emplace_back(subfield);
            }
            result_.messages.back().fields.push_back(std::move(field));
            break;
        }
        case EventKind::message_end: {
            if (result_.messages.empty()) {
                break;
            }
            OwnedMessage& message = result_.messages.back();
            message.end_offset = event.offset;
            message.flags = event.flags;
            message.status = event.message_status;
            break;
        }
        case EventKind::error:
            result_.issues.push_back(
                Issue{event.error, event.offset, event.block});
            break;
        case EventKind::stream_end:
            result_.status = event.stream_status;
            break;
        case EventKind::block4_begin:
        case EventKind::sequence_begin:
        case EventKind::sequence_end:
        case EventKind::block4_end:
            break;
    }
}

const ParseResult& CollectingHandler::result() const noexcept {
    return result_;
}

ParseResult CollectingHandler::take_result() {
    ParseResult output = std::move(result_);
    result_ = ParseResult{};
    return output;
}

ParseResult parse(std::string_view bytes, Options options) {
    CollectingHandler collector;
    Parser parser(collector, options);
    parser.feed(bytes);
    parser.finish();
    return collector.take_result();
}

const char* to_string(Block block) noexcept {
    switch (block) {
        case Block::none:
            return "none";
        case Block::basic_header:
            return "1";
        case Block::application_header:
            return "2";
        case Block::user_header:
            return "3";
        case Block::text:
            return "4";
        case Block::trailer:
            return "5";
    }
    return "unknown";
}

const char* to_string(EventKind kind) noexcept {
    switch (kind) {
        case EventKind::message_begin:
            return "message_begin";
        case EventKind::block1:
            return "block1";
        case EventKind::block2:
            return "block2";
        case EventKind::block3:
            return "block3";
        case EventKind::block4_begin:
            return "block4_begin";
        case EventKind::field:
            return "field";
        case EventKind::sequence_begin:
            return "sequence_begin";
        case EventKind::sequence_end:
            return "sequence_end";
        case EventKind::block4_end:
            return "block4_end";
        case EventKind::block5:
            return "block5";
        case EventKind::message_end:
            return "message_end";
        case EventKind::error:
            return "error";
        case EventKind::stream_end:
            return "stream_end";
    }
    return "unknown";
}

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::none:
            return "none";
        case ErrorCode::unexpected_byte:
            return "unexpected_byte";
        case ErrorCode::brace_mismatch:
            return "brace_mismatch";
        case ErrorCode::illegal_block_number:
            return "illegal_block_number";
        case ErrorCode::illegal_block_order:
            return "illegal_block_order";
        case ErrorCode::invalid_block_syntax:
            return "invalid_block_syntax";
        case ErrorCode::illegal_tag:
            return "illegal_tag";
        case ErrorCode::continuation_without_field:
            return "continuation_without_field";
        case ErrorCode::sequence_start_without_identifier:
            return "sequence_start_without_identifier";
        case ErrorCode::sequence_end_without_start:
            return "sequence_end_without_start";
        case ErrorCode::sequence_mismatch:
            return "sequence_mismatch";
        case ErrorCode::unclosed_sequence:
            return "unclosed_sequence";
        case ErrorCode::sequence_depth_exceeded:
            return "sequence_depth_exceeded";
        case ErrorCode::invalid_trailer:
            return "invalid_trailer";
        case ErrorCode::missing_checksum:
            return "missing_checksum";
        case ErrorCode::invalid_checksum:
            return "invalid_checksum";
        case ErrorCode::missing_required_block:
            return "missing_required_block";
        case ErrorCode::resource_limit:
            return "resource_limit";
        case ErrorCode::truncated_message:
            return "truncated_message";
    }
    return "unknown";
}

const char* to_string(MessageStatus status) noexcept {
    switch (status) {
        case MessageStatus::none:
            return "none";
        case MessageStatus::complete:
            return "complete";
        case MessageStatus::missing_required_blocks:
            return "missing_required_blocks";
        case MessageStatus::aborted:
            return "aborted";
    }
    return "unknown";
}

const char* to_string(StreamStatus status) noexcept {
    switch (status) {
        case StreamStatus::empty:
            return "empty";
        case StreamStatus::complete:
            return "complete";
        case StreamStatus::incomplete:
            return "incomplete";
        case StreamStatus::truncated:
            return "truncated";
        case StreamStatus::recovered:
            return "recovered";
        case StreamStatus::invalid:
            return "invalid";
    }
    return "unknown";
}

}  // namespace mtfin
