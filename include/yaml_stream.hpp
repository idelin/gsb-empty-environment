#ifndef YAML_STREAM_HPP
#define YAML_STREAM_HPP

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace yamlstream {

#if defined(__clang__) || defined(__GNUC__)
#define YAML_STREAM_ALWAYS_INLINE [[gnu::always_inline]] inline
#else
#define YAML_STREAM_ALWAYS_INLINE inline
#endif

enum class EventType : std::uint8_t {
    DocumentStart,
    DocumentEnd,
    MappingStart,
    MappingEnd,
    SequenceStart,
    SequenceEnd,
    Scalar,
    Alias
};

enum class ScalarStyle : std::uint8_t {
    Plain,
    SingleQuoted,
    DoubleQuoted,
    Literal,
    Folded
};

enum class ErrorCode : std::uint8_t {
    None = 0,
    TabIndentation,
    InvalidDirective,
    InvalidDocumentMarker,
    UnclosedFlow,
    UnclosedQuoted,
    InvalidEscape,
    UndefinedAlias,
    CircularAlias,
    DuplicateAnchor,
    AnchorLimit,
    UnexpectedToken,
    InvalidBlockScalar,
    UnexpectedEof
};

struct Position {
    std::uint64_t offset = 0;
    std::uint32_t line = 1;
    std::uint32_t column = 1;
};

struct Span {
    Position begin;
    Position end;
};

struct Event {
    EventType type = EventType::Scalar;
    Span span;
    ScalarStyle style = ScalarStyle::Plain;
    // Views are valid only for the duration of the EventSink callback.
    std::string_view value;
    std::string_view anchor;
    std::string_view tag;
    std::string_view directives;
};

struct ParseError {
    ErrorCode code = ErrorCode::None;
    std::string message;
    Position at;
    Position related;
};

struct Options {
    std::size_t max_anchors = 100000;
};

using EventSink = std::function<void(const Event&)>;

inline const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::None: return "none";
        case ErrorCode::TabIndentation: return "tab-indentation";
        case ErrorCode::InvalidDirective: return "invalid-directive";
        case ErrorCode::InvalidDocumentMarker: return "invalid-document-marker";
        case ErrorCode::UnclosedFlow: return "unclosed-flow";
        case ErrorCode::UnclosedQuoted: return "unclosed-quoted";
        case ErrorCode::InvalidEscape: return "invalid-escape";
        case ErrorCode::UndefinedAlias: return "undefined-alias";
        case ErrorCode::CircularAlias: return "circular-alias";
        case ErrorCode::DuplicateAnchor: return "duplicate-anchor";
        case ErrorCode::AnchorLimit: return "anchor-limit";
        case ErrorCode::UnexpectedToken: return "unexpected-token";
        case ErrorCode::InvalidBlockScalar: return "invalid-block-scalar";
        case ErrorCode::UnexpectedEof: return "unexpected-eof";
    }
    return "unknown";
}

struct ParseResult {
    bool ok = true;
    ParseError error;
};

namespace detail {

struct LineInfo {
    std::string_view text;
    std::uint64_t start;
    std::uint32_t line;
    std::uint64_t break_end;
    bool final_line;
};

struct Cursor {
    std::string_view text;
    std::uint64_t base;
    std::uint32_t line;
    std::size_t pos = 0;

    Cursor(std::string_view text_, std::uint64_t base_, std::uint32_t line_)
        : text(text_), base(base_), line(line_) {}

    bool eof() const { return pos >= text.size(); }
    char peek(std::size_t offset = 0) const {
        return pos + offset < text.size() ? text[pos + offset] : '\0';
    }
    char get() { return text[pos++]; }

    Position position_at(std::size_t index) const {
        return Position{base + index, line, static_cast<std::uint32_t>(index + 1)};
    }
    Position here() const { return position_at(pos); }

    void skip_spaces() {
        while (!eof() && (peek() == ' ' || peek() == '\t')) ++pos;
    }

    void skip_comment_to_end() {
        while (!eof()) ++pos;
    }

    void skip_horizontal_ws_and_comment() {
        skip_spaces();
        if (peek() == '#') skip_comment_to_end();
    }
};

enum class FrameKind : std::uint8_t { BlockMap, BlockSeq, FlowMap, FlowSeq };

enum class FlowPhase : std::uint8_t {
    MapEntry,
    MapKeyDone,
    MapValueEntry,
    MapValueDone,
    SeqEntry,
    SeqItemDone
};

struct Properties {
    std::string anchor;
    std::string tag;
    Position anchor_at{};
};

struct Frame {
    FrameKind kind;
    std::uint32_t indent = 0;
    Position open_at{};
    std::string anchor;
    std::string tag;
    bool anchor_open = false;

    bool map_await_value = false;
    Position value_hint{};
    Properties map_pending_props;

    bool seq_await_item = false;
    Properties seq_pending_props;

    FlowPhase phase = FlowPhase::MapEntry;
};

enum class NodePosition : std::uint8_t {
    BlockKey,
    BlockValue,
    SeqItem,
    FlowKey,
    FlowValue,
    FlowItem,
    Root
};

enum class NodeResult : std::uint8_t { Complete, Suspended, PropertyOnly };

struct AnchorInfo {
    std::string name;
    Position at{};
    bool open = false;
};

struct QuoteState {
    ScalarStyle style = ScalarStyle::DoubleQuoted;
    Position start{};
    Properties props;
    NodePosition position = NodePosition::Root;
    std::size_t parent_depth = 0;
    std::string raw;
};

struct BlockLine {
    std::string text;
    bool deep = false;
    bool terminated = true;
};

struct BlockScalarState {
    ScalarStyle style = ScalarStyle::Literal;
    Position start{};
    Position end_pos{};
    std::uint32_t base_indent = 0;
    std::uint32_t indent = 0;
    int explicit_indent = 0;
    char chomp = '\0';
    bool indent_known = false;
    NodePosition position = NodePosition::BlockValue;
    Properties props;
    std::size_t parent_depth = 0;
    std::vector<BlockLine> lines;
};

inline void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace detail

class Parser {
public:
    Parser(EventSink sink = {}, Options options = {})
        : sink_(std::move(sink)), options_(options) {}

    bool feed(std::string_view chunk) {
        if (failed_) return false;
        for (char raw_byte : chunk) {
            const std::uint64_t offset = consumed_++;
            const unsigned char c = static_cast<unsigned char>(raw_byte);

            if (bom_remaining_ > 0) {
                static const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
                if (c == bom[3 - bom_remaining_]) {
                    --bom_remaining_;
                    if (bom_remaining_ == 0) line_start_ = consumed_;
                    continue;
                }
                bom_remaining_ = 0;
                line_start_ = offset;
            }

            if (c == '\n') {
                if (cr_skip_lf_) {
                    cr_skip_lf_ = false;
                    line_start_ = consumed_;
                    continue;
                }
                if (!finish_line(consumed_)) return false;
            } else if (c == '\r') {
                if (!finish_line(consumed_)) return false;
                cr_skip_lf_ = true;
            } else {
                cr_skip_lf_ = false;
                line_.push_back(raw_byte);
            }
        }
        return !failed_;
    }

    bool finish() {
        if (failed_) return false;
        cr_skip_lf_ = false;

        if (!line_.empty()) {
            detail::LineInfo info{line_, line_start_, line_no_, consumed_, true};
            process_line(info);
            if (failed_) return false;
            line_.clear();
        }

        if (block_) {
            finalize_block_scalar();
            if (failed_) return false;
        }
        if (quote_) {
            fail(ErrorCode::UnclosedQuoted, "unterminated quoted scalar", quote_->start);
            return false;
        }

        if (!stack_.empty() && is_flow(stack_.back().kind)) {
            const detail::Frame& frame = stack_.back();
            fail(ErrorCode::UnclosedFlow, "unterminated flow collection",
                  frame.open_at, eof_position());
            return false;
        }

        if (doc_active_) {
            close_document(Span{eof_position(), eof_position()});
            return !failed_;
        }
        if (!directives_.empty()) {
            fail(ErrorCode::UnexpectedEof, "directive without a document start marker",
                 eof_position());
            return false;
        }
        return true;
    }

    bool ok() const { return !failed_; }
    const ParseError& error() const { return error_; }
    std::uint64_t bytes_processed() const { return consumed_; }
    std::size_t anchor_count() const { return anchors_.size(); }

private:
    using Frame = detail::Frame;
    using Cursor = detail::Cursor;
    using LineInfo = detail::LineInfo;
    using Properties = detail::Properties;
    using NodePosition = detail::NodePosition;
    using NodeResult = detail::NodeResult;
    using BlockScalarState = detail::BlockScalarState;
    using BlockLine = detail::BlockLine;
    using QuoteState = detail::QuoteState;
    using FrameKind = detail::FrameKind;
    using FlowPhase = detail::FlowPhase;

    EventSink sink_;
    Options options_;

    std::string line_;
    std::string scalar_storage_;
    std::uint64_t consumed_ = 0;
    std::uint64_t line_start_ = 0;
    std::uint32_t line_no_ = 1;
    bool cr_skip_lf_ = false;
    std::uint32_t bom_remaining_ = 3;

    bool failed_ = false;
    ParseError error_;

    bool doc_active_ = false;
    std::vector<std::string> directives_;

    std::vector<Frame> stack_;
    std::unordered_map<std::string, detail::AnchorInfo> anchors_;
    std::optional<QuoteState> quote_;
    std::optional<BlockScalarState> block_;

    Position eof_position() const {
        if (line_.empty()) return Position{consumed_, line_no_, 1};
        return Position{consumed_, line_no_, static_cast<std::uint32_t>(line_.size() + 1)};
    }

    bool fail(ErrorCode code, std::string message, Position at, Position related = {}) {
        if (failed_) return false;
        failed_ = true;
        error_ = ParseError{code, std::move(message), at, related};
        return false;
    }

    void emit_event(const Event& event) {
        if (sink_) sink_(event);
    }

    void emit_simple(EventType type, Span span, ScalarStyle style = ScalarStyle::Plain,
                      std::string_view value = {}, const Properties& props = Properties{}) {
        Event event;
        event.type = type;
        event.span = span;
        event.style = style;
        event.value = value;
        event.anchor = props.anchor;
        event.tag = props.tag;
        emit_event(std::move(event));
    }

    void emit_scalar(Position begin, Position end, std::string_view value,
                     ScalarStyle style, const Properties& props) {
        if (!props.anchor.empty()) {
            declare_anchor(props.anchor, props.anchor_at.offset ? props.anchor_at
                                                                 : begin,
                           false, static_cast<std::size_t>(-1));
            if (failed_) return;
        }
        emit_simple(EventType::Scalar, Span{begin, end}, style, value, props);
    }

    static bool is_flow(FrameKind kind) {
        return kind == FrameKind::FlowMap || kind == FrameKind::FlowSeq;
    }

    bool finish_line(std::uint64_t break_end) {
        LineInfo info{line_, line_start_, line_no_, break_end, false};
        process_line(info);
        if (failed_) return false;
        line_.clear();
        ++line_no_;
        line_start_ = break_end;
        return true;
    }

    void reset_document_state() {
        stack_.clear();
        anchors_.clear();
        quote_.reset();
        block_.reset();
    }

    void begin_document(Span span, std::string_view directives) {
        doc_active_ = true;
        Event event;
        event.type = EventType::DocumentStart;
        event.span = span;
        event.directives = directives;
        emit_event(std::move(event));
    }

    void close_document(Span end_span) {
        Position at = end_span.begin;
        while (!stack_.empty()) close_top_frame(at);
        emit_simple(EventType::DocumentEnd, end_span);
        doc_active_ = false;
        reset_document_state();
    }

    void close_frame(std::size_t index, Position at) {
        Frame& frame = stack_[index];
        if (frame.kind == FrameKind::BlockMap && frame.map_await_value) {
            emit_simple(EventType::Scalar, Span{frame.value_hint, frame.value_hint},
                        ScalarStyle::Plain, std::string{}, Properties{});
            frame.map_await_value = false;
        }
        if (frame.kind == FrameKind::BlockSeq && frame.seq_await_item) {
            emit_simple(EventType::Scalar, Span{frame.open_at, frame.open_at},
                        ScalarStyle::Plain, std::string{}, Properties{});
            frame.seq_await_item = false;
        }

        EventType end_type = frame.kind == FrameKind::BlockMap || frame.kind == FrameKind::FlowMap
                                 ? EventType::MappingEnd
                                 : EventType::SequenceEnd;
        Event event;
        event.type = end_type;
        event.span = Span{at, at};
        event.anchor = frame.anchor;
        event.tag = frame.tag;
        emit_event(std::move(event));

        if (!frame.anchor.empty()) {
            auto it = anchors_.find(frame.anchor);
            if (it != anchors_.end()) it->second.open = false;
        }
    }

    void close_top_frame(Position at) {
        close_frame(stack_.size() - 1, at);
        stack_.pop_back();
    }

    bool declare_anchor(const std::string& name, Position at, bool open,
                        std::size_t frame_index) {
        if (name.empty()) {
            return fail(ErrorCode::UnexpectedToken, "empty anchor name", at);
        }
        if (anchors_.size() >= options_.max_anchors && anchors_.find(name) == anchors_.end()) {
            return fail(ErrorCode::AnchorLimit, "anchor table limit reached", at);
        }
        auto [it, inserted] = anchors_.emplace(name, detail::AnchorInfo{name, at, open});
        if (!inserted) {
            return fail(ErrorCode::DuplicateAnchor, "duplicate anchor: " + name, at,
                       it->second.at);
        }
        if (frame_index != static_cast<std::size_t>(-1) && frame_index < stack_.size()) {
            stack_[frame_index].anchor_open = true;
            it->second.open = true;
        }
        return true;
    }

    bool resolve_alias(const std::string& name, Position at) {
        auto it = anchors_.find(name);
        if (it == anchors_.end()) {
            return fail(ErrorCode::UndefinedAlias, "undefined alias: " + name, at);
        }
        if (it->second.open) {
            return fail(ErrorCode::CircularAlias, "circular alias reference: " + name, at,
                       it->second.at);
        }
        return true;
    }

    void process_line(const LineInfo& line);
    bool sync_block_stack(std::uint32_t indent, bool dash_line, Position boundary);
    bool handle_dash_line(Cursor& cursor, const LineInfo& line, std::uint32_t indent);
    bool handle_mapping_line(Cursor& cursor, const LineInfo& line, std::uint32_t indent);
    bool parse_mapping_entry(Cursor& cursor, std::size_t map_index, const LineInfo& line);
    bool parse_value_after_colon(Cursor& cursor, std::size_t map_index, const LineInfo& line);
    NodeResult parse_node(Cursor& cursor, NodePosition position, const LineInfo& line,
                          Properties props = {}, bool props_ready = false);
    bool parse_properties(Cursor& cursor, Properties& props);
    std::string parse_anchor_name(Cursor& cursor);
    std::string parse_tag(Cursor& cursor);
    bool start_quoted(Cursor& cursor, const LineInfo& line, NodePosition position,
                       Properties props);
    bool scan_quote_body(Cursor& cursor, const LineInfo& line);
    void complete_quoted(Cursor& cursor, const LineInfo& line);
    void continue_after_quoted(Cursor& cursor, const LineInfo& line,
                               NodePosition position, std::size_t parent_depth);
    std::string decode_single_quoted(const std::string& raw) const;
    std::string decode_double_quoted(const std::string& raw) const;
    bool start_block_scalar(Cursor& cursor, const LineInfo& line, NodePosition position,
                             Properties props);
    void consume_block_line(const LineInfo& line);
    bool block_line_terminates(const LineInfo& line);
    void finalize_block_scalar();
    std::string render_block_value(const BlockScalarState& state) const;
    void drive_flow(Cursor& cursor, const LineInfo& line, std::size_t target_depth);
    bool flow_step(Cursor& cursor, const LineInfo& line);
    bool close_flow(Cursor& cursor);
    bool find_block_colon(const Cursor& cursor) const;
    bool parse_directive(Cursor& cursor, const LineInfo& line);
    void resume_quote_line(const LineInfo& line);
};

inline ParseResult parse_all(std::string_view input, EventSink sink, Options options = {}) {
    Parser parser(std::move(sink), std::move(options));
    parser.feed(input);
    parser.finish();
    ParseResult result;
    result.ok = parser.ok();
    result.error = parser.error();
    return result;
}

} // namespace yamlstream

#include "yaml_stream_impl.hpp"

#endif
