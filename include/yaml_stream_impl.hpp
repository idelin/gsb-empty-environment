#ifndef YAML_STREAM_IMPL_HPP
#define YAML_STREAM_IMPL_HPP

#include "yaml_stream.hpp"

namespace yamlstream {

namespace detail {

inline bool marker_boundary(std::string_view text, std::size_t length) {
    if (text.size() == length) return true;
    const char c = text[length];
    return c == ' ' || c == '\t';
}

inline bool is_blank_text(std::string_view text) {
    for (char c : text) {
        if (c != ' ' && c != '\t') return false;
    }
    return true;
}

inline std::string decode_hex_escape(const std::string& raw, std::size_t& index,
                                    int digits, std::uint32_t& codepoint) {
    if (index + static_cast<std::size_t>(digits) > raw.size()) return {};
    codepoint = 0;
    for (int i = 0; i < digits; ++i) {
        int value = hex_value(raw[index + i]);
        if (value < 0) return {};
        codepoint = (codepoint << 4) | static_cast<std::uint32_t>(value);
    }
    index += static_cast<std::size_t>(digits);
    return "ok";
}

} // namespace detail

YAML_STREAM_ALWAYS_INLINE void Parser::process_line(const LineInfo& line) {
    if (failed_) return;

    if (block_) {
        if (block_line_terminates(line)) {
            finalize_block_scalar();
            if (failed_) return;
        } else {
            consume_block_line(line);
            return;
        }
    }

    if (quote_) {
        resume_quote_line(line);
        return;
    }

    Cursor cursor(line.text, line.start, line.line);
    if (!stack_.empty() && is_flow(stack_.back().kind)) {
        drive_flow(cursor, line, 0);
        return;
    }

    std::size_t leading = 0;
    std::uint32_t indent = 0;
    while (leading < line.text.size() && line.text[leading] == ' ') {
        ++leading;
        ++indent;
    }
    if (leading < line.text.size() && line.text[leading] == '\t') {
        fail(ErrorCode::TabIndentation, "tab character used for indentation",
             cursor.position_at(leading));
        return;
    }
    if (leading >= line.text.size()) return;
    if (line.text[leading] == '#') return;

    cursor.pos = leading;
    if (cursor.peek() == '-' &&
        (cursor.peek(1) == '\0' || cursor.peek(1) == ' ' || cursor.peek(1) == '\t')) {
        handle_dash_line(cursor, line, indent);
        return;
    }
    if (indent == 0) {
        if (line.text.size() >= 3 && line.text.compare(0, 3, "---") == 0 &&
            detail::marker_boundary(line.text, 3)) {
            Position start = cursor.position_at(0);
            Position end = cursor.position_at(3);
            if (doc_active_) close_document(Span{start, start});
            if (failed_) return;
            std::string directives;
            for (const std::string& directive : directives_) {
                if (!directives.empty()) directives.push_back('\n');
                directives += directive;
            }
            directives_.clear();
            begin_document(Span{start, end}, std::move(directives));
            return;
        }
        if (line.text.size() >= 3 && line.text.compare(0, 3, "...") == 0 &&
            detail::marker_boundary(line.text, 3)) {
            Position start = cursor.position_at(0);
            Position end = cursor.position_at(3);
            if (doc_active_) {
                close_document(Span{start, end});
            } else {
                begin_document(Span{start, end}, {});
                close_document(Span{start, end});
            }
            return;
        }
        if (line.text[0] == '%') {
            parse_directive(cursor, line);
            return;
        }
    }

    handle_mapping_line(cursor, line, indent);
}

inline bool Parser::parse_directive(Cursor& cursor, const LineInfo& line) {
    if (doc_active_) {
        return fail(ErrorCode::InvalidDirective,
                     "directive appears after document content", cursor.here());
    }
    Position directive_at = cursor.here();
    cursor.get(); // '%'
    cursor.skip_spaces();
    std::size_t name_begin = cursor.pos;
    while (!cursor.eof() && cursor.peek() != ' ' && cursor.peek() != '\t') cursor.get();
    std::string name(line.text.substr(name_begin, cursor.pos - name_begin));
    cursor.skip_spaces();

    if (name == "YAML") {
        std::size_t version_begin = cursor.pos;
        while (!cursor.eof() && cursor.peek() != ' ' && cursor.peek() != '\t') cursor.get();
        std::string version(line.text.substr(version_begin, cursor.pos - version_begin));
        if (version != "1.2") {
            return fail(ErrorCode::InvalidDirective,
                         "unsupported YAML version directive; this parser targets YAML 1.2",
                         cursor.position_at(version_begin), directive_at);
        }
        directives_.push_back(std::string(line.text));
    } else if (name == "TAG") {
        std::size_t handle_begin = cursor.pos;
        while (!cursor.eof() && cursor.peek() != ' ' && cursor.peek() != '\t') cursor.get();
        std::string handle(line.text.substr(handle_begin, cursor.pos - handle_begin));
        cursor.skip_spaces();
        std::size_t uri_begin = cursor.pos;
        while (!cursor.eof() && cursor.peek() != ' ' && cursor.peek() != '\t') cursor.get();
        std::string uri(line.text.substr(uri_begin, cursor.pos - uri_begin));
        if (handle.empty() || uri.empty()) {
            return fail(ErrorCode::InvalidDirective, "malformed %TAG directive",
                        directive_at);
        }
        directives_.push_back(std::string(line.text));
    } else {
        return fail(ErrorCode::InvalidDirective, "unknown YAML directive: " + name,
                     directive_at);
    }

    cursor.skip_horizontal_ws_and_comment();
    if (!cursor.eof()) {
        return fail(ErrorCode::InvalidDirective, "unexpected text in directive line",
                     cursor.here());
    }
    return true;
}

inline bool Parser::sync_block_stack(std::uint32_t indent, bool dash_line,
                                     Position boundary) {
    while (!failed_ && !stack_.empty()) {
        Frame& frame = stack_.back();
        if (is_flow(frame.kind)) return true;

        if (frame.indent > indent) {
            close_top_frame(boundary);
            continue;
        }
        if (frame.indent < indent) return true;

        if (frame.kind == FrameKind::BlockSeq) {
            if (dash_line) {
                if (frame.seq_await_item) {
                    emit_simple(EventType::Scalar,
                                Span{frame.open_at, frame.open_at}, ScalarStyle::Plain,
                                std::string{}, Properties{});
                    frame.seq_await_item = false;
                }
                return true;
            }
            close_top_frame(boundary);
            continue;
        }

        // BlockMap at the same indentation.
        if (dash_line && frame.map_await_value) {
            frame.map_await_value = false;
            return true;
        }
        if (!dash_line) {
            if (frame.map_await_value) {
                emit_simple(EventType::Scalar,
                            Span{frame.value_hint, frame.value_hint}, ScalarStyle::Plain,
                            std::string{}, Properties{});
                frame.map_await_value = false;
            }
            return true;
        }
        return fail(ErrorCode::UnexpectedToken,
                    "sequence entry is not a value of the preceding mapping key",
                    boundary, frame.open_at);
    }
    return true;
}

inline bool Parser::handle_dash_line(Cursor& cursor, const LineInfo& line,
                                     std::uint32_t indent) {
    Position dash_start = cursor.here();
    cursor.get(); // '-'
    Position dash_end = cursor.here();
    cursor.skip_spaces();

    if (!sync_block_stack(indent, true, dash_start)) return false;
    if (failed_) return false;

    Properties inherited;
    if (!stack_.empty()) {
        Frame& top = stack_.back();
        if (top.kind == FrameKind::BlockMap) {
            inherited = std::move(top.map_pending_props);
            top.map_pending_props = {};
            top.map_await_value = false;
        } else if (top.kind == FrameKind::BlockSeq && top.indent < indent) {
            inherited = std::move(top.seq_pending_props);
            top.seq_pending_props = {};
            top.seq_await_item = false;
        }
    }

    std::size_t seq_index;
    bool existing_seq = !stack_.empty() && stack_.back().kind == FrameKind::BlockSeq &&
                        stack_.back().indent == indent;
    if (existing_seq) {
        seq_index = stack_.size() - 1;
    } else {
        if (!doc_active_) begin_document(Span{dash_start, dash_start}, {});
        Frame frame(FrameKind::BlockSeq);
        frame.indent = indent;
        frame.open_at = dash_start;
        frame.anchor = inherited.anchor;
        frame.tag = inherited.tag;
        seq_index = stack_.size();
        stack_.push_back(std::move(frame));
        Event event;
        event.type = EventType::SequenceStart;
        event.span = Span{dash_start, dash_end};
        event.anchor = stack_[seq_index].anchor;
        event.tag = stack_[seq_index].tag;
        emit_event(std::move(event));
        if (!inherited.anchor.empty() &&
            !declare_anchor(inherited.anchor, inherited.anchor_at.offset
                                                ? inherited.anchor_at
                                                : dash_start,
                            true, seq_index)) {
            return false;
        }
    }

    stack_[seq_index].seq_await_item = true;

    if (cursor.eof() || cursor.peek() == '#') {
        cursor.skip_horizontal_ws_and_comment();
        return true;
    }

    Properties dash_props;
    Cursor content_cursor = cursor;
    parse_properties(content_cursor, dash_props);
    content_cursor.skip_spaces();

    Cursor colon_probe = content_cursor;
    if (find_block_colon(colon_probe)) {
        std::uint32_t key_indent = static_cast<std::uint32_t>(content_cursor.pos);
        if (!doc_active_) begin_document(Span{content_cursor.here(), content_cursor.here()}, {});
        Frame map_frame(FrameKind::BlockMap);
        map_frame.indent = key_indent;
        map_frame.open_at = content_cursor.here();
        map_frame.anchor = dash_props.anchor;
        map_frame.tag = dash_props.tag;
        std::size_t map_index = stack_.size();
        stack_.push_back(std::move(map_frame));
        Event map_event;
        map_event.type = EventType::MappingStart;
        map_event.span = Span{content_cursor.here(), content_cursor.here()};
        map_event.anchor = stack_[map_index].anchor;
        map_event.tag = stack_[map_index].tag;
        emit_event(std::move(map_event));
        if (!dash_props.anchor.empty() &&
            !declare_anchor(dash_props.anchor,
                           dash_props.anchor_at.offset ? dash_props.anchor_at
                                                      : content_cursor.here(),
                           true, map_index)) {
            return false;
        }
        stack_[seq_index].seq_await_item = false;
        cursor = content_cursor;
        return parse_mapping_entry(cursor, map_index, line);
    }

    if (content_cursor.eof() || content_cursor.peek() == '#') {
        content_cursor.skip_horizontal_ws_and_comment();
        stack_[seq_index].seq_pending_props = std::move(dash_props);
        return true;
    }

    NodeResult result = parse_node(content_cursor, NodePosition::SeqItem, line,
                                   std::move(dash_props), true);
    if (failed_) return false;
    (void)result;
    stack_[seq_index].seq_await_item = false;
    content_cursor.skip_horizontal_ws_and_comment();
    if (!content_cursor.eof()) {
        return fail(ErrorCode::UnexpectedToken, "unexpected text after sequence item",
                     content_cursor.here());
    }
    return true;
}

YAML_STREAM_ALWAYS_INLINE bool Parser::handle_mapping_line(
    Cursor& cursor, const LineInfo& line, std::uint32_t indent) {
    Position boundary = cursor.position_at(cursor.pos);
    if (!sync_block_stack(indent, false, boundary)) return false;
    if (failed_) return false;

    if (!stack_.empty() && stack_.back().kind == FrameKind::BlockMap &&
        stack_.back().indent == indent) {
        return parse_mapping_entry(cursor, stack_.size() - 1, line);
    }

    Properties leading_props;
    Cursor property_cursor = cursor;
    bool parsed_props = parse_properties(property_cursor, leading_props);
    (void)parsed_props;
    property_cursor.skip_spaces();

    Cursor colon_probe = property_cursor;
    bool has_colon = find_block_colon(colon_probe);

    if (stack_.empty()) {
        if (!doc_active_) begin_document(Span{boundary, boundary}, {});
        if (!has_colon) {
            NodeResult result = parse_node(cursor, NodePosition::Root, line);
            if (failed_) return false;
            if (result == NodeResult::PropertyOnly) return true;
            cursor.skip_horizontal_ws_and_comment();
            return cursor.eof() ||
                   fail(ErrorCode::UnexpectedToken, "unexpected trailing text",
                        cursor.here());
        }

        Frame map_frame(FrameKind::BlockMap);
        map_frame.indent = indent;
        map_frame.open_at = property_cursor.here();
        map_frame.anchor = leading_props.anchor;
        map_frame.tag = leading_props.tag;
        std::size_t map_index = stack_.size();
        stack_.push_back(std::move(map_frame));
        Event event;
        event.type = EventType::MappingStart;
        event.span = Span{property_cursor.here(), property_cursor.here()};
        event.anchor = stack_[map_index].anchor;
        event.tag = stack_[map_index].tag;
        emit_event(std::move(event));
        if (!leading_props.anchor.empty() &&
            !declare_anchor(leading_props.anchor,
                            leading_props.anchor_at.offset ? leading_props.anchor_at
                                                           : property_cursor.here(),
                            true, map_index)) {
            return false;
        }
        cursor = property_cursor;
        return parse_mapping_entry(cursor, map_index, line);
    }

    std::size_t top_index = stack_.size() - 1;
    Frame& top = stack_[top_index];
    if (top.kind == FrameKind::BlockMap && top.indent == indent) {
        return parse_mapping_entry(cursor, stack_.size() - 1, line);
    }

    if (top.kind == FrameKind::BlockMap && top.indent < indent && top.map_await_value) {
        Properties child_props = std::move(top.map_pending_props);
        top.map_pending_props = {};
        top.map_await_value = false;

        if (!has_colon) {
            return fail(ErrorCode::UnexpectedToken,
                        "expected a block mapping key at deeper indentation",
                        property_cursor.here(), top.open_at);
        }
        Frame child(FrameKind::BlockMap);
        child.indent = indent;
        child.open_at = property_cursor.here();
        child.anchor = child_props.anchor;
        child.tag = child_props.tag;
        std::size_t map_index = stack_.size();
        stack_.push_back(std::move(child));
        Event event;
        event.type = EventType::MappingStart;
        event.span = Span{property_cursor.here(), property_cursor.here()};
        event.anchor = stack_[map_index].anchor;
        event.tag = stack_[map_index].tag;
        emit_event(std::move(event));
        if (!child_props.anchor.empty() &&
            !declare_anchor(child_props.anchor,
                            child_props.anchor_at.offset ? child_props.anchor_at
                                                         : property_cursor.here(),
                            true, map_index)) {
            return false;
        }
        cursor = property_cursor;
        return parse_mapping_entry(cursor, map_index, line);
    }

    if (top.kind == FrameKind::BlockSeq && top.indent < indent && top.seq_await_item) {
        if (!has_colon) {
            (void)parse_node(cursor, NodePosition::SeqItem, line);
            if (failed_) return false;
            stack_[top_index].seq_await_item = false;
            return true;
        }
        std::uint32_t key_indent = static_cast<std::uint32_t>(property_cursor.pos);
        Frame map_frame(FrameKind::BlockMap);
        map_frame.indent = key_indent;
        map_frame.open_at = property_cursor.here();
        Properties item_props = std::move(stack_[top_index].seq_pending_props);
        map_frame.anchor = item_props.anchor;
        map_frame.tag = item_props.tag;
        std::size_t map_index = stack_.size();
        stack_.push_back(std::move(map_frame));
        Event event;
        event.type = EventType::MappingStart;
        event.span = Span{property_cursor.here(), property_cursor.here()};
        event.anchor = stack_[map_index].anchor;
        event.tag = stack_[map_index].tag;
        emit_event(std::move(event));
        if (!item_props.anchor.empty() &&
            !declare_anchor(item_props.anchor,
                           item_props.anchor_at.offset ? item_props.anchor_at
                                                      : property_cursor.here(),
                           true, map_index)) {
            return false;
        }
        stack_[stack_.size() - 2].seq_await_item = false;
        cursor = property_cursor;
        return parse_mapping_entry(cursor, map_index, line);
    }

    return fail(ErrorCode::UnexpectedToken, "invalid block indentation", boundary,
                top.open_at);
}

YAML_STREAM_ALWAYS_INLINE bool Parser::parse_properties(Cursor& cursor,
                                                                    Properties& props) {
    bool any = false;
    for (;;) {
        cursor.skip_spaces();
        if (cursor.peek() == '&') {
            Position at = cursor.here();
            cursor.get();
            std::string name = parse_anchor_name(cursor);
            if (name.empty()) {
                fail(ErrorCode::UnexpectedToken, "empty anchor name", at);
                return false;
            }
            if (!props.anchor.empty()) {
                fail(ErrorCode::DuplicateAnchor, "duplicate anchor property", at);
                return false;
            }
            props.anchor = std::move(name);
            props.anchor_at = at;
            any = true;
        } else if (cursor.peek() == '!') {
            Position at = cursor.here();
            cursor.get();
            props.tag = parse_tag(cursor);
            if (props.tag.empty()) {
                fail(ErrorCode::UnexpectedToken, "empty tag", at);
                return false;
            }
            any = true;
        } else {
            break;
        }
    }
    return any;
}

inline std::string Parser::parse_anchor_name(Cursor& cursor) {
    std::size_t begin = cursor.pos;
    while (!cursor.eof()) {
        char c = cursor.peek();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' ||
            c == '[' || c == ']' || c == '{' || c == '}' || c == '#' || c == ':' ||
            c == '*' || c == '?' || c == '!' || c == '&') {
            break;
        }
        cursor.get();
    }
    return std::string(cursor.text.substr(begin, cursor.pos - begin));
}

inline std::string Parser::parse_tag(Cursor& cursor) {
    std::string tag = "!";
    while (!cursor.eof()) {
        char c = cursor.peek();
        if (c == ' ' || c == '\t' || c == ',' || c == '[' || c == ']' || c == '{' ||
            c == '}' || c == '#' || c == ':') {
            break;
        }
        tag.push_back(cursor.get());
    }
    return tag;
}

inline bool Parser::find_block_colon(const Cursor& source) const {
    Cursor cursor = source;
    bool single_quote = false;
    bool double_quote = false;
    int flow_depth = 0;

    while (!cursor.eof()) {
        char c = cursor.get();
        if (single_quote) {
            if (c == '\'') {
                if (cursor.peek() == '\'') {
                    cursor.get();
                } else {
                    single_quote = false;
                }
            }
            continue;
        }
        if (double_quote) {
            if (c == '\\' && !cursor.eof()) cursor.get();
            else if (c == '"') double_quote = false;
            continue;
        }
        if (c == '\'') {
            single_quote = true;
        } else if (c == '"') {
            double_quote = true;
        } else if (c == '[' || c == '{') {
            ++flow_depth;
        } else if (c == ']' || c == '}') {
            if (flow_depth > 0) --flow_depth;
        } else if (c == ':' && flow_depth == 0) {
            char next = cursor.peek();
            if (next == '\0' || next == ' ' || next == '\t') return true;
        }
    }
    return false;
}

YAML_STREAM_ALWAYS_INLINE bool Parser::parse_mapping_entry(
    Cursor& cursor, std::size_t map_index, const LineInfo& line) {
    NodeResult key_result = parse_node(cursor, NodePosition::BlockKey, line);
    if (failed_) return false;
    if (key_result == NodeResult::Suspended) {
        stack_[map_index].map_await_value = true;
        return true;
    }

    cursor.skip_spaces();
    if (cursor.peek() != ':') {
        return fail(ErrorCode::UnexpectedToken, "expected ':' after mapping key",
                     cursor.here());
    }
    cursor.get();
    stack_[map_index].map_await_value = true;
    stack_[map_index].value_hint = cursor.here();
    return parse_value_after_colon(cursor, map_index, line);
}

YAML_STREAM_ALWAYS_INLINE bool Parser::parse_value_after_colon(
    Cursor& cursor, std::size_t map_index, const LineInfo& line) {
    Properties props;
    bool has_properties = parse_properties(cursor, props);
    cursor.skip_spaces();

    if (cursor.eof() || cursor.peek() == '#') {
        if (cursor.peek() == '#') cursor.skip_comment_to_end();
        if (has_properties) stack_[map_index].map_pending_props = std::move(props);
        return true;
    }

    NodeResult result = parse_node(cursor, NodePosition::BlockValue, line,
                                    std::move(props), true);
    if (failed_) return false;
    if (result == NodeResult::PropertyOnly) {
        stack_[map_index].map_pending_props = std::move(props);
        return true;
    }

    stack_[map_index].map_await_value = false;
    cursor.skip_horizontal_ws_and_comment();
    if (!cursor.eof()) {
        return fail(ErrorCode::UnexpectedToken, "unexpected text after mapping value",
                     cursor.here());
    }
    return true;
}

YAML_STREAM_ALWAYS_INLINE detail::NodeResult Parser::parse_node(
    Cursor& cursor, NodePosition position, const LineInfo& line, Properties props,
    bool props_ready) {
    if (failed_) return NodeResult::Complete;
    if (!props_ready) parse_properties(cursor, props);
    cursor.skip_spaces();

    if (cursor.eof()) return NodeResult::PropertyOnly;
    char c = cursor.peek();

    if (c == '\'' || c == '"') {
        if (!start_quoted(cursor, line, position, std::move(props))) {
            return NodeResult::Complete;
        }
        return quote_ ? NodeResult::Suspended : NodeResult::Complete;
    }

    if (c == '[' || c == '{') {
        Position opener_at = cursor.here();
        char opener = cursor.get();
        FrameKind kind = opener == '[' ? FrameKind::FlowSeq : FrameKind::FlowMap;
        std::size_t depth = stack_.size();
        Frame frame(kind);
        frame.open_at = opener_at;
        frame.anchor = props.anchor;
        frame.tag = props.tag;
        frame.phase = kind == FrameKind::FlowSeq ? FlowPhase::SeqEntry
                                                 : FlowPhase::MapEntry;
        std::size_t frame_index = stack_.size();
        stack_.push_back(std::move(frame));

        Event event;
        event.type = kind == FrameKind::FlowSeq ? EventType::SequenceStart
                                                : EventType::MappingStart;
        event.span = Span{opener_at, cursor.here()};
        event.anchor = stack_[frame_index].anchor;
        event.tag = stack_[frame_index].tag;
        emit_event(std::move(event));

        if (!props.anchor.empty() &&
            !declare_anchor(props.anchor,
                            props.anchor_at.offset ? props.anchor_at : opener_at,
                            true, frame_index)) {
            return NodeResult::Complete;
        }

        drive_flow(cursor, line, depth);
        if (failed_) return NodeResult::Complete;
        return stack_.size() > depth ? NodeResult::Suspended : NodeResult::Complete;
    }

    if ((position == NodePosition::BlockValue || position == NodePosition::SeqItem ||
         position == NodePosition::Root) &&
        (c == '|' || c == '>')) {
        if (!start_block_scalar(cursor, line, position, std::move(props))) {
            return NodeResult::Complete;
        }
        return NodeResult::Complete;
    }

    if (c == '*') {
        Position alias_at = cursor.here();
        cursor.get();
        std::string name = parse_anchor_name(cursor);
        if (name.empty()) {
            fail(ErrorCode::UnexpectedToken, "empty alias name", alias_at);
            return NodeResult::Complete;
        }
        if (!resolve_alias(name, alias_at)) return NodeResult::Complete;
        if (!props.anchor.empty()) {
            declare_anchor(props.anchor,
                            props.anchor_at.offset ? props.anchor_at : alias_at,
                            false, static_cast<std::size_t>(-1));
            if (failed_) return NodeResult::Complete;
        }
        Event event;
        event.type = EventType::Alias;
        event.span = Span{alias_at, cursor.here()};
        event.value = name;
        event.anchor = props.anchor;
        event.tag = props.tag;
        emit_event(event);
        return NodeResult::Complete;
    }

    Position scalar_begin = cursor.here();
    std::size_t scalar_begin_index = cursor.pos;
    bool flow_context = position == NodePosition::FlowKey ||
                        position == NodePosition::FlowValue ||
                        position == NodePosition::FlowItem;
    bool key_context = position == NodePosition::BlockKey ||
                       position == NodePosition::FlowKey;

    while (!cursor.eof()) {
        char current = cursor.peek();
        if (flow_context && (current == ',' || current == ']' || current == '}')) break;
        if (key_context && current == ':' && detail::marker_boundary(cursor.text, cursor.pos + 1) &&
            (cursor.pos + 1 >= cursor.text.size() ||
             cursor.text[cursor.pos + 1] == ' ' || cursor.text[cursor.pos + 1] == '\t' ||
             cursor.text[cursor.pos + 1] == '\0')) {
            break;
        }
        if (current == ' ' || current == '\t') {
            std::size_t run_end = cursor.pos;
            while (run_end < cursor.text.size() &&
                   (cursor.text[run_end] == ' ' || cursor.text[run_end] == '\t')) {
                ++run_end;
            }
            char next = run_end < cursor.text.size() ? cursor.text[run_end] : '\0';
            bool trailing = next == '\0' || next == '#' || next == ',' || next == ']' ||
                            next == '}' || (key_context && next == ':');
            if (trailing) break;
            cursor.pos = run_end;
            continue;
        }
        cursor.get();
    }

    Position scalar_end = cursor.here();
    std::string_view value = cursor.text.substr(scalar_begin_index,
                                                cursor.pos - scalar_begin_index);
    emit_scalar(scalar_begin, scalar_end, value, ScalarStyle::Plain, props);
    return failed_ ? NodeResult::Complete : NodeResult::Complete;
}

inline bool Parser::start_quoted(Cursor& cursor, const LineInfo& line,
                                 NodePosition position, Properties props) {
    Position start = cursor.here();
    char quote = cursor.get();
    quote_.emplace();
    QuoteState& state = *quote_;
    state.style = quote == '"' ? ScalarStyle::DoubleQuoted : ScalarStyle::SingleQuoted;
    state.start = start;
    state.props = std::move(props);
    state.position = position;
    state.parent_depth = stack_.size();

    bool closed = scan_quote_body(cursor, line);
    if (failed_) return false;
    if (closed) {
        complete_quoted(cursor, line);
        return !failed_;
    }
    if (line.final_line) {
        quote_.reset();
        return fail(ErrorCode::UnclosedQuoted, "unterminated quoted scalar", start);
    }
    state.raw.push_back('\n');
    return true;
}

inline bool Parser::scan_quote_body(Cursor& cursor, const LineInfo& line) {
    QuoteState& state = *quote_;
    while (!cursor.eof()) {
        char current = cursor.peek();
        Position at = cursor.here();

        if (state.style == ScalarStyle::SingleQuoted) {
            if (current == '\'') {
                if (cursor.peek(1) == '\'') {
                    state.raw.push_back('\'');
                    state.raw.push_back('\'');
                    cursor.pos += 2;
                } else {
                    cursor.get();
                    return true;
                }
            } else {
                state.raw.push_back(cursor.get());
            }
            continue;
        }

        if (current == '"') {
            cursor.get();
            return true;
        }
        if (current != '\\') {
            state.raw.push_back(cursor.get());
            continue;
        }

        if (cursor.pos + 1 >= cursor.text.size()) {
            if (line.final_line) {
                return fail(ErrorCode::InvalidEscape, "incomplete escape at end of line", at);
            }
            state.raw.push_back(cursor.get());
            return false;
        }

        char escape = cursor.peek(1);
        bool valid = false;
        std::size_t sequence_length = 2;
        switch (escape) {
            case '0': case 'a': case 'b': case 't': case 'n': case 'v': case 'f':
            case 'r': case 'e': case '"': case '\\': case '/': case ' ':
            case 'N': case 'L': case 'P': case '\n':
                valid = true;
                break;
            case 'x':
                sequence_length = 4;
                valid = cursor.pos + 4 <= cursor.text.size() &&
                        detail::hex_value(cursor.text[cursor.pos + 2]) >= 0 &&
                        detail::hex_value(cursor.text[cursor.pos + 3]) >= 0;
                break;
            case 'u':
                sequence_length = 6;
                valid = cursor.pos + 6 <= cursor.text.size();
                for (int digit = 0; digit < 4 && valid; ++digit)
                    valid = detail::hex_value(cursor.text[cursor.pos + 2 + digit]) >= 0;
                break;
            case 'U':
                sequence_length = 10;
                valid = cursor.pos + 10 <= cursor.text.size();
                for (int digit = 0; digit < 8 && valid; ++digit)
                    valid = detail::hex_value(cursor.text[cursor.pos + 2 + digit]) >= 0;
                break;
            default:
                valid = false;
                break;
        }
        if (!valid) {
            return fail(ErrorCode::InvalidEscape, "invalid double-quoted escape sequence", at);
        }
        for (std::size_t i = 0; i < sequence_length; ++i) state.raw.push_back(cursor.get());
    }
    return false;
}

inline void Parser::complete_quoted(Cursor& cursor, const LineInfo&) {
    QuoteState state = std::move(*quote_);
    quote_.reset();
    scalar_storage_.clear();
    if (state.style == ScalarStyle::SingleQuoted)
        scalar_storage_ = decode_single_quoted(state.raw);
    else
        scalar_storage_ = decode_double_quoted(state.raw);
    emit_scalar(state.start, cursor.here(), std::string_view(scalar_storage_),
                state.style, state.props);
}

inline void Parser::resume_quote_line(const LineInfo& line) {
    if (!quote_) return;
    Cursor cursor(line.text, line.start, line.line);
    NodePosition position = quote_->position;
    std::size_t parent_depth = quote_->parent_depth;

    bool closed = scan_quote_body(cursor, line);
    if (failed_) return;
    if (!closed) {
        if (line.final_line) {
            Position start = quote_->start;
            quote_.reset();
            fail(ErrorCode::UnclosedQuoted, "unterminated quoted scalar", start);
            return;
        }
        quote_->raw.push_back('\n');
        return;
    }

    complete_quoted(cursor, line);
    if (failed_) return;
    continue_after_quoted(cursor, line, position, parent_depth);
}

inline void Parser::continue_after_quoted(Cursor& cursor, const LineInfo& line,
                                           NodePosition position,
                                           std::size_t parent_depth) {
    switch (position) {
        case NodePosition::BlockKey: {
            if (parent_depth == 0 || parent_depth > stack_.size()) {
                fail(ErrorCode::UnexpectedToken, "quoted key lost its mapping context",
                     cursor.here());
                return;
            }
            std::size_t map_index = parent_depth - 1;
            cursor.skip_spaces();
            if (cursor.peek() != ':') {
                fail(ErrorCode::UnexpectedToken, "expected ':' after multi-line quoted key",
                     cursor.here());
                return;
            }
            cursor.get();
            stack_[map_index].map_await_value = true;
            stack_[map_index].value_hint = cursor.here();
            parse_value_after_colon(cursor, map_index, line);
            return;
        }
        case NodePosition::BlockValue:
            if (parent_depth > 0 && parent_depth <= stack_.size()) {
                stack_[parent_depth - 1].map_await_value = false;
            }
            cursor.skip_horizontal_ws_and_comment();
            if (!cursor.eof())
                fail(ErrorCode::UnexpectedToken, "unexpected text after quoted value",
                     cursor.here());
            return;
        case NodePosition::SeqItem:
            if (parent_depth > 0 && parent_depth <= stack_.size()) {
                Frame& frame = stack_[parent_depth - 1];
                if (frame.kind == FrameKind::BlockSeq) frame.seq_await_item = false;
            }
            cursor.skip_horizontal_ws_and_comment();
            if (!cursor.eof())
                fail(ErrorCode::UnexpectedToken, "unexpected text after quoted item",
                     cursor.here());
            return;
        case NodePosition::Root:
            cursor.skip_horizontal_ws_and_comment();
            if (!cursor.eof())
                fail(ErrorCode::UnexpectedToken, "unexpected text after quoted scalar",
                     cursor.here());
            return;
        case NodePosition::FlowKey:
        case NodePosition::FlowValue:
        case NodePosition::FlowItem:
            drive_flow(cursor, line, 0);
            return;
    }
}

inline std::string Parser::decode_single_quoted(const std::string& raw) const {
    std::string unescaped;
    unescaped.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\'' && i + 1 < raw.size() && raw[i + 1] == '\'') {
            unescaped.push_back('\'');
            ++i;
        } else {
            unescaped.push_back(raw[i]);
        }
    }

    std::string folded;
    folded.reserve(unescaped.size());
    for (std::size_t i = 0; i < unescaped.size();) {
        if (unescaped[i] != '\n') {
            folded.push_back(unescaped[i++]);
            continue;
        }
        std::size_t break_end = i;
        while (break_end < unescaped.size() && unescaped[break_end] == '\n') ++break_end;
        std::size_t indent_end = break_end;
        while (indent_end < unescaped.size() &&
               (unescaped[indent_end] == ' ' || unescaped[indent_end] == '\t')) {
            ++indent_end;
        }
        std::size_t run = break_end - i;
        if (run == 1) folded.push_back(' ');
        else folded.append(run - 1, '\n');
        i = indent_end;
    }
    return folded;
}

inline std::string Parser::decode_double_quoted(const std::string& raw) const {
    std::string out;
    out.reserve(raw.size());

    auto append_codepoint = [&](std::uint32_t cp) { detail::append_utf8(out, cp); };
    auto hex_at = [&](std::size_t position, int digits) -> std::uint32_t {
        std::uint32_t codepoint = 0;
        for (int digit = 0; digit < digits; ++digit) {
            int value = detail::hex_value(raw[position + static_cast<std::size_t>(digit)]);
            codepoint = (codepoint << 4) | static_cast<std::uint32_t>(value < 0 ? 0 : value);
        }
        return codepoint;
    };

    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '\n') {
            std::size_t break_end = i;
            while (break_end < raw.size() && raw[break_end] == '\n') ++break_end;
            std::size_t indent_end = break_end;
            while (indent_end < raw.size() &&
                   (raw[indent_end] == ' ' || raw[indent_end] == '\t')) {
                ++indent_end;
            }
            std::size_t run = break_end - i;
            if (run == 1) out.push_back(' ');
            else out.append(run - 1, '\n');
            i = indent_end;
            continue;
        }

        if (raw[i] != '\\' || i + 1 >= raw.size()) {
            out.push_back(raw[i++]);
            continue;
        }

        char escape = raw[i + 1];
        switch (escape) {
            case '0': out.push_back('\0'); i += 2; break;
            case 'a': out.push_back('\a'); i += 2; break;
            case 'b': out.push_back('\b'); i += 2; break;
            case 't': out.push_back('\t'); i += 2; break;
            case 'n': out.push_back('\n'); i += 2; break;
            case 'v': out.push_back('\v'); i += 2; break;
            case 'f': out.push_back('\f'); i += 2; break;
            case 'r': out.push_back('\r'); i += 2; break;
            case 'e': out.push_back('\x1B'); i += 2; break;
            case '"': out.push_back('"'); i += 2; break;
            case '\\': out.push_back('\\'); i += 2; break;
            case '/': out.push_back('/'); i += 2; break;
            case ' ': out.push_back(' '); i += 2; break;
            case 'N': append_codepoint(0x85); i += 2; break;
            case 'L': append_codepoint(0x2028); i += 2; break;
            case 'P': append_codepoint(0x2029); i += 2; break;
            case '\n': {
                i += 2;
                while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t')) ++i;
                break;
            }
            case 'x': {
                append_codepoint(hex_at(i + 2, 2));
                i += 4;
                break;
            }
            case 'u': {
                append_codepoint(hex_at(i + 2, 4));
                i += 6;
                break;
            }
            case 'U': {
                append_codepoint(hex_at(i + 2, 8));
                i += 10;
                break;
            }
            default:
                out.push_back(raw[i++]);
                break;
        }
    }
    return out;
}

inline bool Parser::start_block_scalar(Cursor& cursor, const LineInfo& line,
                                       NodePosition position, Properties props) {
    Position start = cursor.here();
    char indicator = cursor.get();
    BlockScalarState& state = block_.emplace();
    state.style = indicator == '|' ? ScalarStyle::Literal : ScalarStyle::Folded;
    state.start = start;
    state.props = std::move(props);
    state.position = position;
    state.parent_depth = stack_.size();

    if (!stack_.empty()) {
        const Frame& parent = stack_.back();
        if (parent.kind == FrameKind::BlockMap || parent.kind == FrameKind::BlockSeq) {
            state.base_indent = parent.indent;
        }
    }

    while (!cursor.eof()) {
        char header = cursor.peek();
        if (header >= '1' && header <= '9') {
            if (state.explicit_indent != 0) {
                return fail(ErrorCode::InvalidBlockScalar,
                            "duplicate block scalar indentation indicator", cursor.here());
            }
            state.explicit_indent = header - '0';
            cursor.get();
        } else if (header == '-' || header == '+') {
            if (state.chomp != '\0') {
                return fail(ErrorCode::InvalidBlockScalar,
                            "duplicate block scalar chomping indicator", cursor.here());
            }
            state.chomp = header;
            cursor.get();
        } else if (header == ' ' || header == '\t' || header == '#') {
            break;
        } else {
            return fail(ErrorCode::InvalidBlockScalar, "invalid block scalar header",
                         cursor.here());
        }
    }

    cursor.skip_spaces();
    if (cursor.peek() == '#') cursor.skip_comment_to_end();
    if (!cursor.eof()) {
        return fail(ErrorCode::InvalidBlockScalar, "unexpected text in block scalar header",
                     cursor.here());
    }

    if (state.explicit_indent != 0) {
        state.indent = state.base_indent + static_cast<std::uint32_t>(state.explicit_indent);
        state.indent_known = true;
    }
    state.end_pos = line.final_line
                        ? Position{line.start + line.text.size(), line.line,
                                   static_cast<std::uint32_t>(line.text.size() + 1)}
                        : Position{line.break_end, line.line + 1, 1};
    return true;
}

inline bool Parser::block_line_terminates(const LineInfo& line) {
    if (!block_) return false;
    BlockScalarState& state = *block_;
    std::string_view text = line.text;
    if (detail::is_blank_text(text)) return false;

    std::uint32_t spaces = 0;
    while (spaces < text.size() && text[spaces] == ' ') ++spaces;
    if (spaces < text.size() && text[spaces] == '\t') return true;

    if (!state.indent_known) {
        state.indent = spaces;
        state.indent_known = true;
    }
    return spaces < state.indent;
}

inline void Parser::consume_block_line(const LineInfo& line) {
    BlockScalarState& state = *block_;
    std::string_view text = line.text;

    if (detail::is_blank_text(text)) {
        state.lines.push_back(BlockLine{"", false, !line.final_line});
    } else {
        std::uint32_t spaces = 0;
        while (spaces < text.size() && text[spaces] == ' ') ++spaces;
        if (!state.indent_known) {
            state.indent = spaces;
            state.indent_known = true;
        }
        std::size_t cut = std::min<std::size_t>(state.indent, text.size());
        std::string content(text.substr(cut));
        bool deep = !content.empty() && content[0] == ' ';
        state.lines.push_back(BlockLine{std::move(content), deep, !line.final_line});
    }

    state.end_pos = line.final_line
                        ? Position{line.start + text.size(), line.line,
                                   static_cast<std::uint32_t>(text.size() + 1)}
                        : Position{line.break_end, line.line + 1, 1};
}

inline std::string Parser::render_block_value(const BlockScalarState& state) const {
    const std::vector<BlockLine>& lines = state.lines;
    if (lines.empty()) return {};

    std::size_t last_nonblank = static_cast<std::size_t>(-1);
    for (std::size_t i = lines.size(); i-- > 0;) {
        if (!lines[i].text.empty()) {
            last_nonblank = i;
            break;
        }
    }

    auto apply_chomp = [&](std::string core) -> std::string {
        std::size_t trailing_breaks = 0;
        if (last_nonblank == static_cast<std::size_t>(-1)) {
            for (const BlockLine& line : lines)
                if (line.terminated) ++trailing_breaks;
        } else {
            if (lines[last_nonblank].terminated) ++trailing_breaks;
            for (std::size_t i = last_nonblank + 1; i < lines.size(); ++i)
                if (lines[i].terminated) ++trailing_breaks;
        }

        if (state.chomp == '-') return core;
        if (state.chomp == '+') return core + std::string(trailing_breaks, '\n');
        if (core.empty()) return {};
        return core + (trailing_breaks == 0 ? std::string{} : std::string(1, '\n'));
    };

    if (state.style == ScalarStyle::Literal) {
        std::string core;
        if (last_nonblank != static_cast<std::size_t>(-1)) {
            for (std::size_t i = 0; i <= last_nonblank; ++i) {
                if (i != 0) core.push_back('\n');
                core += lines[i].text;
            }
        }
        return apply_chomp(std::move(core));
    }

    std::vector<std::size_t> nonblank;
    if (last_nonblank != static_cast<std::size_t>(-1)) {
        for (std::size_t i = 0; i <= last_nonblank; ++i)
            if (!lines[i].text.empty()) nonblank.push_back(i);
    }

    std::string core;
    for (std::size_t k = 0; k < nonblank.size(); ++k) {
        std::size_t current = nonblank[k];
        core += lines[current].text;
        if (k + 1 == nonblank.size()) break;
        std::size_t next = nonblank[k + 1];
        std::size_t blank_count = next - current - 1;
        if (blank_count > 0) {
            core.append(blank_count, '\n');
        } else if (lines[current].deep || lines[next].deep) {
            core.push_back('\n');
        } else {
            core.push_back(' ');
        }
    }
    return apply_chomp(std::move(core));
}

inline void Parser::finalize_block_scalar() {
    if (!block_) return;
    BlockScalarState state = std::move(*block_);
    block_.reset();
    ScalarStyle style = state.style;
    scalar_storage_ = render_block_value(state);
    emit_scalar(state.start, state.end_pos, std::string_view(scalar_storage_), style,
                state.props);
    if (failed_) return;

    if (state.parent_depth > 0 && state.parent_depth <= stack_.size()) {
        Frame& parent = stack_[state.parent_depth - 1];
        if (parent.kind == FrameKind::BlockMap) parent.map_await_value = false;
        else if (parent.kind == FrameKind::BlockSeq) parent.seq_await_item = false;
    }
}

inline void Parser::drive_flow(Cursor& cursor, const LineInfo& line,
                               std::size_t target_depth) {
    while (!failed_ && stack_.size() > target_depth && is_flow(stack_.back().kind)) {
        cursor.skip_spaces();
        if (cursor.eof()) return;
        if (cursor.peek() == '#') {
            cursor.skip_comment_to_end();
            return;
        }
        if (!flow_step(cursor, line)) return;
    }
}

inline bool Parser::close_flow(Cursor& cursor) {
    std::size_t index = stack_.size() - 1;
    Frame& frame = stack_[index];
    char expected = frame.kind == FrameKind::FlowMap ? '}' : ']';
    if (cursor.peek() != expected) {
        return fail(ErrorCode::UnexpectedToken,
                    frame.kind == FrameKind::FlowMap
                        ? "expected '}' to close flow mapping"
                        : "expected ']' to close flow sequence",
                    cursor.here(), frame.open_at);
    }

    Position begin = cursor.here();
    cursor.get();
    Position end = cursor.here();
    EventType type = frame.kind == FrameKind::FlowMap ? EventType::MappingEnd
                                                      : EventType::SequenceEnd;
    Event event;
    event.type = type;
    event.span = Span{begin, end};
    event.anchor = frame.anchor;
    event.tag = frame.tag;
    emit_event(std::move(event));

    if (!frame.anchor.empty()) {
        auto it = anchors_.find(frame.anchor);
        if (it != anchors_.end()) it->second.open = false;
    }
    stack_.pop_back();

    if (index > 0 && stack_[index - 1].kind == FrameKind::BlockMap) {
        stack_[index - 1].map_await_value = false;
    }
    return true;
}

inline bool Parser::flow_step(Cursor& cursor, const LineInfo& line) {
    std::size_t index = stack_.size() - 1;
    FrameKind kind = stack_[index].kind;
    FlowPhase phase = stack_[index].phase;
    char current = cursor.peek();

    if ((kind == FrameKind::FlowMap && current == '}') ||
        (kind == FrameKind::FlowSeq && current == ']')) {
        return close_flow(cursor);
    }

    if (current == ',') {
        if ((kind == FrameKind::FlowMap && phase == FlowPhase::MapValueDone) ||
            (kind == FrameKind::FlowSeq && phase == FlowPhase::SeqItemDone)) {
            cursor.get();
            stack_[index].phase = kind == FrameKind::FlowMap
                                      ? FlowPhase::MapEntry
                                      : FlowPhase::SeqEntry;
            return true;
        }
        return fail(ErrorCode::UnexpectedToken, "unexpected ',' in flow collection",
                     cursor.here());
    }

    if (kind == FrameKind::FlowMap) {
        if (phase == FlowPhase::MapEntry) {
            NodeResult result = parse_node(cursor, NodePosition::FlowKey, line);
            if (failed_) return false;
            stack_[index].phase = FlowPhase::MapKeyDone;
            (void)result;
            return true;
        }

        if (phase == FlowPhase::MapKeyDone) {
            cursor.skip_spaces();
            if (cursor.peek() == ',' || cursor.peek() == '}') {
                Position null_at = cursor.here();
                emit_simple(EventType::Scalar, Span{null_at, null_at},
                            ScalarStyle::Plain, std::string{}, Properties{});
                stack_[index].phase = FlowPhase::MapValueDone;
                return true;
            }
            if (cursor.peek() != ':') {
                return fail(ErrorCode::UnexpectedToken,
                            "expected ':' in flow mapping", cursor.here());
            }
            Position colon_at = cursor.here();
            cursor.get();
            stack_[index].value_hint = cursor.here();
            stack_[index].phase = FlowPhase::MapValueEntry;
            (void)colon_at;
            return true;
        }

        if (phase == FlowPhase::MapValueEntry) {
            cursor.skip_spaces();
            if (cursor.peek() == ',' || cursor.peek() == '}') {
                Position null_at = stack_[index].value_hint;
                emit_simple(EventType::Scalar, Span{null_at, null_at},
                            ScalarStyle::Plain, std::string{}, Properties{});
                stack_[index].phase = FlowPhase::MapValueDone;
                return true;
            }
            (void)parse_node(cursor, NodePosition::FlowValue, line);
            if (failed_) return false;
            stack_[index].phase = FlowPhase::MapValueDone;
            return true;
        }

        if (phase == FlowPhase::MapValueDone) {
            return fail(ErrorCode::UnexpectedToken,
                        "expected ',' or '}' after flow mapping value", cursor.here());
        }
    }

    if (kind == FrameKind::FlowSeq) {
        if (phase == FlowPhase::SeqEntry) {
            (void)parse_node(cursor, NodePosition::FlowItem, line);
            if (failed_) return false;
            stack_[index].phase = FlowPhase::SeqItemDone;
            return true;
        }
        if (phase == FlowPhase::SeqItemDone) {
            return fail(ErrorCode::UnexpectedToken,
                        "expected ',' or ']' after flow sequence item", cursor.here());
        }
    }

    return fail(ErrorCode::UnexpectedToken, "invalid flow parser state", cursor.here());
}

} // namespace yamlstream

#endif
