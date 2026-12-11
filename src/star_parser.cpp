#include "pdbx/star/star_parser.hpp"

#include <cctype>
#include <optional>
#include <unordered_set>
#include <utility>

namespace pdbx::star {

StarEventHandler::~StarEventHandler() = default;

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::None: return "none";
    case ErrorCode::OrphanItem: return "orphan_item";
    case ErrorCode::MissingValue: return "missing_value";
    case ErrorCode::DuplicateTag: return "duplicate_tag";
    case ErrorCode::LoopShape: return "loop_shape";
    case ErrorCode::LoopWithoutTags: return "loop_without_tags";
    case ErrorCode::UnclosedQuote: return "unclosed_quote";
    case ErrorCode::TruncatedTextBlock: return "truncated_text_block";
    case ErrorCode::InvalidTextDelimiter: return "invalid_text_delimiter";
    case ErrorCode::TokenTooLong: return "token_too_long";
    case ErrorCode::UnexpectedStructuralToken: return "unexpected_structural_token";
  }
  return "unknown";
}

ValueSemantic special_value_semantic(std::string_view token) noexcept {
  if (token == ".") return ValueSemantic::Missing;
  if (token == "?") return ValueSemantic::Unknown;
  return ValueSemantic::Text;
}

namespace {

bool is_blank(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

char ascii_lower(char c) noexcept {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

std::string lower_ascii(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  for (char c : value) {
    result.push_back(ascii_lower(c));
  }
  return result;
}

bool equals_ignore_case(std::string_view left, std::string_view right) noexcept {
  if (left.size() != right.size()) return false;
  for (std::size_t i = 0; i < left.size(); ++i) {
    if (ascii_lower(left[i]) != ascii_lower(right[i])) return false;
  }
  return true;
}

bool starts_with_ignore_case(std::string_view value, std::string_view prefix) noexcept {
  if (value.size() < prefix.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (ascii_lower(value[i]) != ascii_lower(prefix[i])) return false;
  }
  return true;
}

enum class LexMode : std::uint8_t {
  Whitespace,
  Bare,
  Quote,
  Comment,
  Text
};

enum class TokenKind : std::uint8_t {
  Bare,
  Quoted,
  Text
};

enum class KeywordKind : std::uint8_t {
  None,
  Data,
  Loop,
  Save,
  Stop,
  Global
};

KeywordKind classify_keyword(std::string_view token) noexcept {
  if (token.empty()) return KeywordKind::None;
  switch (ascii_lower(token.front())) {
    case 'd':
      return starts_with_ignore_case(token, "data_") ? KeywordKind::Data
                                                    : KeywordKind::None;
    case 'l':
      return equals_ignore_case(token, "loop_") ? KeywordKind::Loop
                                                : KeywordKind::None;
    case 's':
      if (starts_with_ignore_case(token, "save_")) return KeywordKind::Save;
      if (equals_ignore_case(token, "stop_")) return KeywordKind::Stop;
      return KeywordKind::None;
    case 'g':
      return equals_ignore_case(token, "global_") ? KeywordKind::Global
                                                 : KeywordKind::None;
    default:
      return KeywordKind::None;
  }
  return KeywordKind::None;
}

struct ScanCursor {
  const char* ptr;
  const char* end;
  std::uint64_t offset;
  std::uint64_t line;
  std::uint32_t column;

  bool done() const noexcept { return ptr == end; }
  char peek() const noexcept { return *ptr; }
  SourceLocation location() const noexcept {
    return SourceLocation{line, column, offset};
  }
  void advance() noexcept {
    char c = *ptr++;
    ++offset;
    if (c == '\n') {
      ++line;
      column = 1;
    } else if (c == '\r') {
      column = 1;
    } else {
      ++column;
    }
  }
};

struct LoopContext {
  std::uint64_t index = 0;
  SourceLocation start{};
  std::vector<std::string> tags;
  std::uint32_t columns = 0;
  std::uint64_t values = 0;
  std::uint64_t records = 0;
  std::uint32_t next_column = 0;
  SourceLocation partial_row_start{};
  bool header_emitted = false;
};

struct TokenView {
  std::string_view text;
  TokenKind kind;
  SourceLocation start;
};

}  // namespace

struct Parser::Impl {
  StarEventHandler* handler;
  ParserOptions options;
  ParseCounters counters;
  Diagnostic last_diagnostic;

  std::uint64_t position_offset = 0;
  std::uint64_t position_line = 1;
  std::uint32_t position_column = 1;

  LexMode lex_mode = LexMode::Whitespace;
  char quote_delimiter = 0;
  bool quote_pending_lookahead = false;
  bool token_oversize = false;
  bool bare_cross_chunk = false;
  std::string lexeme;
  SourceLocation token_start{};
  SourceLocation comment_start{};

  bool text_on_opening_line = false;
  bool text_opening_has_content = false;

  bool recover_to_next_data = false;
  bool has_pending_tag = false;
  std::string pending_tag;
  SourceLocation pending_tag_location{};

  bool has_current_block = false;
  std::string current_block;
  std::uint64_t current_block_tag_count = 0;
  bool block_had_diagnostic = false;

  std::optional<LoopContext> active_loop;
  std::vector<std::unordered_set<std::string>> tag_scopes;
  std::vector<std::string> frame_stack;

  bool finished = false;

  Impl(StarEventHandler* handler_pointer, ParserOptions parsed_options)
      : handler(handler_pointer), options(std::move(parsed_options)) {
    tag_scopes.emplace_back();
    lexeme.reserve(512);
  }

  SourceLocation eof_location() const noexcept {
    return SourceLocation{position_line, position_column, position_offset};
  }

  void diagnose(ErrorCode code, std::string message, SourceLocation location,
                std::optional<SourceLocation> token_location = std::nullopt) {
    ++counters.diagnostics;
    last_diagnostic.code = code;
    last_diagnostic.message = std::move(message);
    last_diagnostic.location = location;
    last_diagnostic.token_location = token_location.value_or(location);
    last_diagnostic.block = current_block;
    if (handler != nullptr) {
      handler->on_diagnostic(last_diagnostic);
    }
    block_had_diagnostic = true;
  }

  bool append_token_byte(char c) {
    if (options.max_token_bytes != 0 &&
        lexeme.size() >= options.max_token_bytes) {
      if (!token_oversize) {
        token_oversize = true;
        diagnose(ErrorCode::TokenTooLong,
                 "lexical token exceeds ParserOptions::max_token_bytes",
                 token_start);
      }
      return false;
    }
    lexeme.push_back(c);
    return true;
  }

  void enter_data_recovery(SourceLocation location) {
    recover_to_next_data = true;
    has_pending_tag = false;
    pending_tag.clear();
    abort_loop(location);
  }

  void abort_loop(SourceLocation location) {
    if (!active_loop.has_value()) return;
    LoopContext loop = std::move(*active_loop);
    active_loop.reset();
    if (handler != nullptr) {
      handler->on_loop_end(LoopEndEvent{
          loop.index, loop.columns, loop.values, loop.records, false, location});
    }
  }

  void finish_loop(SourceLocation boundary) {
    if (!active_loop.has_value()) return;
    LoopContext loop = std::move(*active_loop);
    active_loop.reset();

    if (!loop.header_emitted) {
      if (loop.tags.empty()) {
        diagnose(ErrorCode::LoopWithoutTags,
                 "loop_ is not followed by any data name", boundary, loop.start);
        if (handler != nullptr) {
          handler->on_loop_end(LoopEndEvent{
              loop.index, 0, loop.values, loop.records, false, boundary});
        }
        return;
      }
      loop.columns = static_cast<std::uint32_t>(loop.tags.size());
      loop.header_emitted = true;
      if (handler != nullptr) {
        handler->on_loop_start(
            LoopStartEvent{loop.index, loop.start, loop.tags});
      }
    }

    const bool shape_valid =
        loop.columns != 0 && loop.values % loop.columns == 0;
    if (!shape_valid) {
      const SourceLocation issue_start =
          loop.partial_row_start.offset != 0 ? loop.partial_row_start
                                             : loop.start;
      diagnose(
          ErrorCode::LoopShape,
          "loop value count " + std::to_string(loop.values) +
              " is not divisible by column count " +
              std::to_string(loop.columns),
          boundary, issue_start);
    }

    if (handler != nullptr) {
      handler->on_loop_end(LoopEndEvent{loop.index, loop.columns, loop.values,
                                        loop.records, shape_valid, boundary});
    }
  }

  void finish_open_context(SourceLocation boundary) {
    if (has_pending_tag) {
      diagnose(ErrorCode::MissingValue,
               "data name has no value before the next structural token or EOF",
               boundary, pending_tag_location);
      has_pending_tag = false;
      pending_tag.clear();
    }
    finish_loop(boundary);
  }

  void note_tag_key(const std::string& key, SourceLocation location,
                    std::string_view raw_tag) {
    auto& scope = tag_scopes.back();
    if (!scope.insert(key).second) {
      diagnose(ErrorCode::DuplicateTag,
               "duplicate data name '" + std::string(raw_tag) +
                   "' in the current data block or save frame",
               location, location);
    }
  }

  void begin_data_block(const TokenView& token) {
    if (has_current_block && current_block_tag_count == 0) {
      ++counters.empty_data_blocks;
    }
    if (recover_to_next_data) {
      ++counters.recovered_data_blocks;
    }

    ++counters.data_blocks;
    has_current_block = true;
    current_block = token.text.size() > 5 ? std::string(token.text.substr(5))
                                          : std::string();
    current_block_tag_count = 0;
    block_had_diagnostic = false;
    recover_to_next_data = false;

    tag_scopes.clear();
    tag_scopes.emplace_back();
    frame_stack.clear();
    active_loop.reset();
    has_pending_tag = false;
    pending_tag.clear();

    if (handler != nullptr) {
      handler->on_data_block(DataBlockEvent{current_block, token.start});
    }
  }

  void handle_save_frame(const TokenView& token) {
    const std::string_view suffix = token.text.substr(5);
    if (suffix.empty()) {
      if (frame_stack.empty()) {
        diagnose(ErrorCode::UnexpectedStructuralToken,
                 "unexpected closing save_ frame without an open save frame",
                 token.start, token.start);
        return;
      }
      std::string name = frame_stack.back();
      frame_stack.pop_back();
      if (tag_scopes.size() > 1) {
        tag_scopes.pop_back();
      }
      ++counters.save_frames_closed;
      if (handler != nullptr) {
        handler->on_save_frame(SaveFrameEvent{name, token.start, true});
      }
      return;
    }

    std::string name(suffix);
    frame_stack.push_back(name);
    tag_scopes.emplace_back();
    ++counters.save_frames_opened;
    if (handler != nullptr) {
      handler->on_save_frame(
          SaveFrameEvent{frame_stack.back(), token.start, false});
    }
  }

  void begin_loop(const TokenView& token) {
    LoopContext loop;
    loop.index = ++counters.loops;
    loop.start = token.start;
    loop.tags.reserve(16);
    active_loop.emplace(std::move(loop));
  }

  void handle_tag(const TokenView& token) {
    if (has_pending_tag) {
      diagnose(ErrorCode::MissingValue,
               "data name was followed by another data name without a value",
               token.start, pending_tag_location);
      has_pending_tag = false;
      pending_tag.clear();
    }

    if (active_loop.has_value() && active_loop->header_emitted) {
      finish_loop(token.start);
    }

    const std::string key = lower_ascii(token.text);
    ++counters.tag_declarations;
    ++current_block_tag_count;

    if (active_loop.has_value() && !active_loop->header_emitted) {
      note_tag_key(key, token.start, token.text);
      active_loop->tags.emplace_back(token.text);
      ++counters.loop_tag_declarations;
      return;
    }

    note_tag_key(key, token.start, token.text);
    pending_tag = token.text;
    pending_tag_location = token.start;
    has_pending_tag = true;
  }

  void handle_value(const TokenView& token) {
    ValueSemantic semantic = ValueSemantic::Text;
    if (token.kind == TokenKind::Bare && token.text.size() == 1) {
      const char marker = token.text.front();
      if (marker == '.') semantic = ValueSemantic::Missing;
      if (marker == '?') semantic = ValueSemantic::Unknown;
    }

    if (has_pending_tag) {
      if (handler != nullptr) {
        handler->on_key_value(KeyValueEvent{pending_tag, token.text, semantic,
                                            pending_tag_location,
                                            token.start});
      }
      ++counters.key_values;
      has_pending_tag = false;
      pending_tag.clear();
      return;
    }

    if (active_loop.has_value()) {
      LoopContext& loop = *active_loop;
      if (!loop.header_emitted) {
        if (loop.tags.empty()) {
          diagnose(ErrorCode::LoopWithoutTags,
                   "loop_ received a value before any data name", token.start,
                   loop.start);
          active_loop.reset();
          return;
        }
        loop.columns = static_cast<std::uint32_t>(loop.tags.size());
        loop.header_emitted = true;
        if (handler != nullptr) {
          handler->on_loop_start(LoopStartEvent{loop.index, loop.start,
                                                 loop.tags});
        }
      }

      const std::uint64_t row_index = loop.records + 1;
      const std::uint32_t column_index = loop.next_column;
      if (column_index == 0) {
        loop.partial_row_start = token.start;
      }

      if (handler != nullptr) {
        handler->on_loop_cell(LoopCellEvent{loop.index, row_index,
                                             column_index, token.text, semantic,
                                             token.start});
      }
      ++counters.loop_cells;
      ++loop.values;
      ++loop.next_column;

      if (loop.next_column == loop.columns) {
        loop.next_column = 0;
        ++loop.records;
        ++counters.loop_records;
        if (handler != nullptr) {
          handler->on_loop_record(
              LoopRecordEvent{loop.index, loop.records, loop.columns});
        }
      }
      return;
    }

    diagnose(ErrorCode::OrphanItem,
             "value token is not associated with a data name or loop column",
             token.start, token.start);
  }

  void handle_keyword(const TokenView& token, KeywordKind keyword) {
    finish_open_context(token.start);
    switch (keyword) {
      case KeywordKind::Data:
        begin_data_block(token);
        break;
      case KeywordKind::Loop:
        begin_loop(token);
        break;
      case KeywordKind::Save:
        handle_save_frame(token);
        break;
      case KeywordKind::Stop:
      case KeywordKind::Global:
        break;
      case KeywordKind::None:
        break;
    }
  }

  void handle_token(const TokenView& token) {
    if (recover_to_next_data) {
      const bool is_data_header =
          token.kind == TokenKind::Bare &&
          classify_keyword(token.text) == KeywordKind::Data;
      if (!is_data_header) return;
    }

    if (token.kind == TokenKind::Bare && !token.text.empty() &&
        token.text.front() == '_') {
      handle_tag(token);
      return;
    }

    if (token.kind == TokenKind::Bare) {
      const KeywordKind keyword = classify_keyword(token.text);
      if (keyword != KeywordKind::None) {
        handle_keyword(token, keyword);
        return;
      }
    }

    handle_value(token);
  }

  void complete_bare_token() {
    if (token_oversize) {
      lexeme.clear();
      token_oversize = false;
      bare_cross_chunk = false;
      lex_mode = LexMode::Whitespace;
      return;
    }
    const TokenView token{lexeme, TokenKind::Bare, token_start};
    handle_token(token);
    lexeme.clear();
    token_oversize = false;
    bare_cross_chunk = false;
    lex_mode = LexMode::Whitespace;
  }

  void complete_quoted_token() {
    quote_pending_lookahead = false;
    quote_delimiter = 0;
    if (token_oversize) {
      lexeme.clear();
      token_oversize = false;
      lex_mode = LexMode::Whitespace;
      return;
    }
    const TokenView token{lexeme, TokenKind::Quoted, token_start};
    handle_token(token);
    lexeme.clear();
    token_oversize = false;
    lex_mode = LexMode::Whitespace;
  }

  void complete_text_token() {
    if (token_oversize) {
      lexeme.clear();
      token_oversize = false;
      lex_mode = LexMode::Whitespace;
      return;
    }
    const TokenView token{lexeme, TokenKind::Text, token_start};
    handle_token(token);
    lexeme.clear();
    token_oversize = false;
    text_on_opening_line = false;
    text_opening_has_content = false;
    lex_mode = LexMode::Whitespace;
  }

  void complete_comment() {
    if (!lexeme.empty() && lexeme.back() == '\r') {
      lexeme.pop_back();
    }
    ++counters.comments;
    if (options.emit_comments && handler != nullptr) {
      handler->on_comment(CommentEvent{lexeme, comment_start});
    }
    lexeme.clear();
    lex_mode = LexMode::Whitespace;
  }

  void scan_whitespace(ScanCursor& cursor) {
    while (!cursor.done()) {
      const char c = cursor.peek();
      if (is_blank(c)) {
        cursor.advance();
        continue;
      }

      const SourceLocation location = cursor.location();
      if (c == '#') {
        cursor.advance();
        lexeme.clear();
        token_oversize = false;
        comment_start = location;
        lex_mode = LexMode::Comment;
        scan_comment(cursor);
        return;
      }

      if (c == ';' && cursor.column == 1) {
        token_start = location;
        lexeme.clear();
        token_oversize = false;
        text_on_opening_line = true;
        text_opening_has_content = false;
        lex_mode = LexMode::Text;
        cursor.advance();
        scan_text(cursor);
        return;
      }

      if (c == '\'' || c == '"') {
        token_start = location;
        lexeme.clear();
        token_oversize = false;
        quote_delimiter = c;
        quote_pending_lookahead = false;
        lex_mode = LexMode::Quote;
        cursor.advance();
        scan_quote(cursor);
        return;
      }

      token_start = location;
      lexeme.clear();
      token_oversize = false;
      bare_cross_chunk = false;
      lex_mode = LexMode::Bare;
      scan_bare(cursor);
      return;
    }
  }

  void scan_bare(ScanCursor& cursor) {
    if (!bare_cross_chunk) {
      const char* token_begin = cursor.ptr;
      while (!cursor.done() && !is_blank(cursor.peek())) {
        ++cursor.ptr;
      }
      const std::size_t token_length =
          static_cast<std::size_t>(cursor.ptr - token_begin);
      cursor.offset += token_length;
      cursor.column += static_cast<std::uint32_t>(token_length);

      if (cursor.done()) {
        lexeme.assign(token_begin, token_length);
        bare_cross_chunk = true;
        return;
      }

      cursor.advance();
      const TokenView token{
          std::string_view(token_begin, token_length), TokenKind::Bare,
          token_start};
      handle_token(token);
      lexeme.clear();
      bare_cross_chunk = false;
      lex_mode = LexMode::Whitespace;
      return;
    }

    const char* continuation_begin = cursor.ptr;
    while (!cursor.done() && !is_blank(cursor.peek())) {
      ++cursor.ptr;
    }
    const std::size_t continuation_length =
        static_cast<std::size_t>(cursor.ptr - continuation_begin);
    cursor.offset += continuation_length;
    cursor.column += static_cast<std::uint32_t>(continuation_length);
    lexeme.append(continuation_begin, continuation_length);

    if (cursor.done()) {
      return;
    }

    cursor.advance();
    const TokenView token{lexeme, TokenKind::Bare, token_start};
    handle_token(token);
    lexeme.clear();
    bare_cross_chunk = false;
    lex_mode = LexMode::Whitespace;
  }

  void fail_unterminated_quote(ScanCursor& cursor) {
    const SourceLocation at_line_boundary = cursor.location();
    cursor.advance();
    ++counters.unclosed_quotes;
    diagnose(ErrorCode::UnclosedQuote,
             "unterminated quoted string reached a line boundary",
             at_line_boundary, token_start);
    enter_data_recovery(at_line_boundary);
    quote_pending_lookahead = false;
    quote_delimiter = 0;
    lexeme.clear();
    token_oversize = false;
    lex_mode = LexMode::Whitespace;
  }

  void scan_quote(ScanCursor& cursor) {
    if (quote_pending_lookahead) {
      quote_pending_lookahead = false;
      if (cursor.done()) {
        complete_quoted_token();
        return;
      }
      const char following = cursor.peek();
      if (is_blank(following)) {
        complete_quoted_token();
        return;
      }
      append_token_byte(quote_delimiter);
    }

    while (!cursor.done()) {
      const char c = cursor.peek();
      if (c == '\n' || c == '\r') {
        fail_unterminated_quote(cursor);
        return;
      }

      if (c == quote_delimiter) {
        cursor.advance();
        if (cursor.done()) {
          quote_pending_lookahead = true;
          return;
        }
        if (is_blank(cursor.peek())) {
          complete_quoted_token();
          return;
        }
        append_token_byte(quote_delimiter);
        continue;
      }

      append_token_byte(c);
      cursor.advance();
    }
  }

  void scan_comment(ScanCursor& cursor) {
    while (!cursor.done()) {
      const char c = cursor.peek();
      if (c == '\n') {
        cursor.advance();
        complete_comment();
        return;
      }
      append_token_byte(c);
      cursor.advance();
    }
  }

  void consume_opening_line_ending(ScanCursor& cursor, bool retain) {
    const char first = cursor.peek();
    if (retain) {
      append_token_byte(first);
    }
    cursor.advance();
    if (first == '\r' && !cursor.done() && cursor.peek() == '\n') {
      if (retain) {
        append_token_byte('\n');
      }
      cursor.advance();
    }
  }

  void scan_text(ScanCursor& cursor) {
    while (!cursor.done()) {
      const char c = cursor.peek();
      if (c == ';' && cursor.column == 1) {
        cursor.advance();
        complete_text_token();
        return;
      }

      if (text_on_opening_line) {
        if (c == '\n' || c == '\r') {
          consume_opening_line_ending(cursor, text_opening_has_content);
          text_on_opening_line = false;
        } else {
          text_opening_has_content = true;
          append_token_byte(c);
          cursor.advance();
        }
        continue;
      }

      append_token_byte(c);
      cursor.advance();
    }
  }

  void feed(std::string_view chunk) {
    if (finished) return;
    const char* begin = chunk.empty() ? "" : chunk.data();
    ScanCursor cursor{begin, begin + chunk.size(), position_offset,
                      position_line, position_column};

    while (!cursor.done()) {
      switch (lex_mode) {
        case LexMode::Whitespace:
          scan_whitespace(cursor);
          break;
        case LexMode::Bare:
          scan_bare(cursor);
          break;
        case LexMode::Quote:
          scan_quote(cursor);
          break;
        case LexMode::Comment:
          scan_comment(cursor);
          break;
        case LexMode::Text:
          scan_text(cursor);
          break;
      }
    }

    position_offset = cursor.offset;
    position_line = cursor.line;
    position_column = cursor.column;
    counters.input_bytes = position_offset;
  }

  void finish() {
    if (finished) return;

    if (lex_mode == LexMode::Bare) {
      complete_bare_token();
    } else if (lex_mode == LexMode::Comment) {
      complete_comment();
    } else if (lex_mode == LexMode::Quote) {
      if (quote_pending_lookahead) {
        complete_quoted_token();
      } else {
        ++counters.unclosed_quotes;
        diagnose(ErrorCode::UnclosedQuote,
                 "unterminated quoted string at end of input",
                 eof_location(), token_start);
        enter_data_recovery(eof_location());
        lexeme.clear();
        lex_mode = LexMode::Whitespace;
      }
    } else if (lex_mode == LexMode::Text) {
      ++counters.truncated_text_blocks;
      diagnose(ErrorCode::TruncatedTextBlock,
              "semicolon-delimited text block has no closing line",
              eof_location(), token_start);
      enter_data_recovery(eof_location());
      lexeme.clear();
      lex_mode = LexMode::Whitespace;
    }

    finish_open_context(eof_location());

    if (has_current_block && current_block_tag_count == 0) {
      ++counters.empty_data_blocks;
    }

    counters.input_bytes = position_offset;
    counters.empty_stream = position_offset == 0;
    counters.finished = true;
    finished = true;
    if (handler != nullptr) {
      handler->on_finish(counters);
    }
  }
};

Parser::Parser(StarEventHandler* handler) : Parser(handler, ParserOptions{}) {}

Parser::Parser(StarEventHandler* handler, ParserOptions options)
    : impl_(std::make_unique<Impl>(handler, std::move(options))) {}

Parser::~Parser() = default;

void Parser::set_handler(StarEventHandler* handler) noexcept {
  impl_->handler = handler;
}

void Parser::feed(std::string_view chunk) { impl_->feed(chunk); }

void Parser::finish() { impl_->finish(); }

const ParseCounters& Parser::counters() const noexcept {
  return impl_->counters;
}

const Diagnostic& Parser::last_diagnostic() const noexcept {
  return impl_->last_diagnostic;
}

}  // namespace pdbx::star
