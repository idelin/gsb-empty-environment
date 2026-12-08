#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(GSB_SEXPR_MODULE_INTERFACE)
#define GSB_SEXPR_EXPORT export
#else
#define GSB_SEXPR_EXPORT
#endif

GSB_SEXPR_EXPORT namespace gsb::sexpr {

inline constexpr std::size_t kMaxNestingDepth = 256;

enum class EventKind : std::uint8_t {
  ListStart,
  ListEnd,
  Atom,
  Dot,
  String
};

enum class ErrorKind : std::uint8_t {
  None,
  FeedAfterFinish,
  DepthLimit,
  UnbalancedListEnd,
  UnterminatedString,
  UnterminatedEscape,
  InvalidEscape,
  UnterminatedBlockComment
};

struct SourcePosition {
  std::uint64_t offset = 0;
  std::uint32_t line = 1;
  std::uint32_t column = 1;
};

struct SourceSpan {
  SourcePosition begin;
  SourcePosition end;
};

struct EventView {
  EventKind kind = EventKind::Atom;
  SourceSpan span{};
  std::string_view text;
  std::string_view value;
};

struct Event {
  EventKind kind = EventKind::Atom;
  SourceSpan span{};
  std::string text;
  std::string value;
};

struct ParseError {
  ErrorKind kind = ErrorKind::None;
  SourceSpan span{};
  std::string message;

  [[nodiscard]] explicit operator bool() const noexcept {
    return kind != ErrorKind::None;
  }
};

struct ParseResult {
  std::vector<Event> events;
  ParseError error;
};

class EventSink {
public:
  virtual ~EventSink() = default;

  EventSink() = default;
  EventSink(const EventSink&) = default;
  EventSink(EventSink&&) = default;
  EventSink& operator=(const EventSink&) = default;
  EventSink& operator=(EventSink&&) = default;

  virtual void onEvent(const EventView& event) = 0;
};

class EventCollector final : public EventSink {
public:
  std::vector<Event> events;

  void onEvent(const EventView& event) override {
    Event owned;
    owned.kind = event.kind;
    owned.span = event.span;
    owned.text.assign(event.text);
    owned.value.assign(event.value);
    events.push_back(std::move(owned));
  }
};

template <typename Callback>
class LambdaEventSink final : public EventSink {
public:
  explicit LambdaEventSink(Callback callback) : callback_(std::move(callback)) {}

  void onEvent(const EventView& event) override {
    callback_(event);
  }

private:
  Callback callback_;
};

template <typename Callback>
LambdaEventSink<std::decay_t<Callback>> makeEventSink(Callback&& callback) {
  return LambdaEventSink<std::decay_t<Callback>>(
      std::forward<Callback>(callback));
}

class IncrementalParser {
public:
  IncrementalParser() noexcept = default;

  void reset() noexcept {
    position_ = SourcePosition{};
    mode_ = Mode::Normal;
    string_mode_ = StringMode::Body;
    list_depth_ = 0;
    comment_depth_ = 0;
    list_open_positions_.fill(SourcePosition{});
    token_start_ = SourcePosition{};
    pending_start_ = SourcePosition{};
    pending_end_ = SourcePosition{};
    comment_start_ = SourcePosition{};
    string_start_ = SourcePosition{};
    atom_buffer_.clear();
    raw_string_buffer_.clear();
    decoded_string_buffer_.clear();
    escape_value_ = 0;
    escape_digit_count_ = 0;
    unicode_digits_left_ = 0;
    error_ = ParseError{};
    finished_ = false;
  }

  [[nodiscard]] ParseError feed(std::string_view chunk, EventSink& sink) {
    if (error_) {
      return error_;
    }
    if (finished_) {
      return fail(ErrorKind::FeedAfterFinish, SourceSpan{position_, position_},
                  "feed after finish");
    }

    for (std::size_t index = 0; index < chunk.size(); ++index) {
      const auto byte = static_cast<unsigned char>(chunk[index]);
      const SourcePosition here = position_;
      advancePosition(byte);
      if (ParseError error = processByte(byte, here, sink); error) {
        return error;
      }
    }
    return ParseError{};
  }

  [[nodiscard]] ParseError finish(EventSink& sink) {
    if (error_) {
      return error_;
    }
    if (finished_) {
      return ParseError{};
    }

    if (ParseError error = flushPending(sink); error) {
      return error;
    }
    finished_ = true;
    return ParseError{};
  }

  [[nodiscard]] const ParseError& error() const noexcept {
    return error_;
  }
  [[nodiscard]] bool finished() const noexcept {
    return finished_;
  }
  [[nodiscard]] std::size_t listDepth() const noexcept {
    return list_depth_;
  }
  [[nodiscard]] std::size_t blockCommentDepth() const noexcept {
    return comment_depth_;
  }
  [[nodiscard]] const SourcePosition& position() const noexcept {
    return position_;
  }

private:
  enum class Mode : std::uint8_t {
    Normal,
    Atom,
    DotPending,
    HashPending,
    LineComment,
    BlockComment,
    BlockHashPending,
    BlockBarPending,
    String
  };

  enum class StringMode : std::uint8_t {
    Body,
    Escape,
    Hex,
    Unicode4,
    Unicode8
  };

  static constexpr bool isWhitespace(unsigned char byte) noexcept {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r' ||
           byte == '\v' || byte == '\f';
  }

  static constexpr bool isAtomTerminator(unsigned char byte) noexcept {
    return isWhitespace(byte) || byte == '(' || byte == ')' ||
           byte == '"' || byte == ';';
  }

  static constexpr bool canContinueDotAtom(unsigned char byte) noexcept {
    return !isWhitespace(byte) && byte != '(' && byte != ')' &&
           byte != '"' && byte != ';' && byte != '#';
  }

  static constexpr bool isHexDigit(unsigned char byte) noexcept {
    return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
           (byte >= 'A' && byte <= 'F');
  }

  static constexpr int hexDigitValue(unsigned char byte) noexcept {
    if (byte >= '0' && byte <= '9') {
      return byte - '0';
    }
    if (byte >= 'a' && byte <= 'f') {
      return byte - 'a' + 10;
    }
    if (byte >= 'A' && byte <= 'F') {
      return byte - 'A' + 10;
    }
    return -1;
  }

  void advancePosition(unsigned char byte) noexcept {
    ++position_.offset;
    if (byte == '\n') {
      ++position_.line;
      position_.column = 1;
    } else {
      ++position_.column;
    }
  }

  static void emitEvent(EventSink& sink, EventKind kind, SourceSpan span,
                        std::string_view text,
                        std::string_view value) {
    EventView event;
    event.kind = kind;
    event.span = span;
    event.text = text;
    event.value = value;
    sink.onEvent(event);
  }

  ParseError fail(ErrorKind kind, SourceSpan span, std::string message) {
    error_.kind = kind;
    error_.span = span;
    error_.message = std::move(message);
    return error_;
  }

  ParseError processByte(unsigned char byte, SourcePosition here,
                        EventSink& sink) {
    switch (mode_) {
    case Mode::Normal:
      return handleNormal(byte, here, sink);
    case Mode::Atom:
      return handleAtom(byte, here, sink);
    case Mode::DotPending:
      return handleDotPending(byte, here, sink);
    case Mode::HashPending:
      return handleHashPending(byte, here, sink);
    case Mode::LineComment:
      return handleLineComment(byte);
    case Mode::BlockComment:
      return handleBlockComment(byte, here);
    case Mode::BlockHashPending:
      return handleBlockHashPending(byte, here);
    case Mode::BlockBarPending:
      return handleBlockBarPending(byte, here);
    case Mode::String:
      return handleString(byte, here, sink);
    }
    return ParseError{};
  }

  ParseError handleNormal(unsigned char byte, SourcePosition here,
                          EventSink& sink) {
    if (isWhitespace(byte)) {
      return ParseError{};
    }

    switch (byte) {
    case '(': {
      if (list_depth_ == kMaxNestingDepth) {
        return fail(ErrorKind::DepthLimit, SourceSpan{here, position_},
                    "parenthesis nesting depth exceeds 256");
      }
      list_open_positions_[list_depth_] = here;
      ++list_depth_;
      emitEvent(sink, EventKind::ListStart, SourceSpan{here, position_}, "(",
                "(");
      return ParseError{};
    }
    case ')': {
      if (list_depth_ == 0) {
        return fail(ErrorKind::UnbalancedListEnd, SourceSpan{here, position_},
                    "unexpected closing parenthesis");
      }
      --list_depth_;
      emitEvent(sink, EventKind::ListEnd, SourceSpan{here, position_}, ")",
                ")");
      return ParseError{};
    }
    case ';':
      mode_ = Mode::LineComment;
      return ParseError{};
    case '"':
      beginString(here);
      return ParseError{};
    case '#':
      token_start_ = here;
      pending_start_ = here;
      atom_buffer_.clear();
      atom_buffer_.push_back('#');
      mode_ = Mode::HashPending;
      return ParseError{};
    case '.':
      token_start_ = here;
      pending_start_ = here;
      pending_end_ = position_;
      mode_ = Mode::DotPending;
      return ParseError{};
    default:
      token_start_ = here;
      atom_buffer_.clear();
      atom_buffer_.push_back(static_cast<char>(byte));
      mode_ = Mode::Atom;
      return ParseError{};
    }
  }

  ParseError handleAtom(unsigned char byte, SourcePosition here,
                        EventSink& sink) {
    if (!isAtomTerminator(byte)) {
      atom_buffer_.push_back(static_cast<char>(byte));
      return ParseError{};
    }

    const SourceSpan span{token_start_, here};
    emitEvent(sink, EventKind::Atom, span, atom_buffer_, atom_buffer_);
    atom_buffer_.clear();
    mode_ = Mode::Normal;
    return handleNormal(byte, here, sink);
  }

  ParseError handleDotPending(unsigned char byte, SourcePosition here,
                             EventSink& sink) {
    if (canContinueDotAtom(byte)) {
      atom_buffer_.clear();
      atom_buffer_.push_back('.');
      atom_buffer_.push_back(static_cast<char>(byte));
      token_start_ = pending_start_;
      mode_ = Mode::Atom;
      return ParseError{};
    }

    const SourceSpan dot_span{pending_start_, pending_end_};
    emitEvent(sink, EventKind::Dot, dot_span, ".", ".");
    mode_ = Mode::Normal;
    return handleNormal(byte, here, sink);
  }

  ParseError handleHashPending(unsigned char byte, SourcePosition here,
                               EventSink& sink) {
    if (byte == '|') {
      if (comment_depth_ == kMaxNestingDepth) {
        return fail(ErrorKind::DepthLimit,
                    SourceSpan{pending_start_, position_},
                    "block comment nesting depth exceeds 256");
      }
      comment_start_ = pending_start_;
      ++comment_depth_;
      mode_ = Mode::BlockComment;
      return ParseError{};
    }

    token_start_ = pending_start_;
    atom_buffer_.clear();
    atom_buffer_.push_back('#');
    mode_ = Mode::Atom;
    return handleAtom(byte, here, sink);
  }

  ParseError handleLineComment(unsigned char byte) noexcept {
    if (byte == '\n') {
      mode_ = Mode::Normal;
    }
    return ParseError{};
  }

  ParseError handleBlockComment(unsigned char byte, SourcePosition here) {
    if (byte == '#') {
      pending_start_ = here;
      mode_ = Mode::BlockHashPending;
    } else if (byte == '|') {
      pending_start_ = here;
      mode_ = Mode::BlockBarPending;
    }
    return ParseError{};
  }

  ParseError handleBlockHashPending(unsigned char byte, SourcePosition here) {
    if (byte == '|') {
      if (comment_depth_ == kMaxNestingDepth) {
        return fail(ErrorKind::DepthLimit,
                    SourceSpan{pending_start_, position_},
                    "block comment nesting depth exceeds 256");
      }
      ++comment_depth_;
      mode_ = Mode::BlockComment;
      return ParseError{};
    }
    mode_ = Mode::BlockComment;
    return handleBlockComment(byte, here);
  }

  ParseError handleBlockBarPending(unsigned char byte, SourcePosition here) {
    if (byte == '#') {
      if (comment_depth_ == 0) {
        return fail(ErrorKind::UnterminatedBlockComment,
                    SourceSpan{pending_start_, position_},
                    "block comment closing delimiter without opening");
      }
      --comment_depth_;
      mode_ = comment_depth_ == 0 ? Mode::Normal : Mode::BlockComment;
      return ParseError{};
    }
    mode_ = Mode::BlockComment;
    return handleBlockComment(byte, here);
  }

  void beginString(SourcePosition start) {
    mode_ = Mode::String;
    string_mode_ = StringMode::Body;
    string_start_ = start;
    escape_start_ = start;
    raw_string_buffer_.clear();
    decoded_string_buffer_.clear();
    escape_value_ = 0;
    escape_digit_count_ = 0;
    unicode_digits_left_ = 0;
    raw_string_buffer_.push_back('"');
  }

  ParseError handleString(unsigned char byte, SourcePosition here,
                         EventSink& sink) {
    raw_string_buffer_.push_back(static_cast<char>(byte));
    switch (string_mode_) {
    case StringMode::Body:
      return handleStringBody(byte, here, sink);
    case StringMode::Escape:
      return handleStringEscape(byte);
    case StringMode::Hex:
      return handleStringHex(byte, here, sink);
    case StringMode::Unicode4:
    case StringMode::Unicode8:
      return handleStringUnicode(byte);
    }
    return ParseError{};
  }

  ParseError handleStringBody(unsigned char byte, SourcePosition here,
                              EventSink& sink) {
    if (byte == '"') {
      const SourceSpan span{string_start_, position_};
      emitEvent(sink, EventKind::String, span, raw_string_buffer_,
                decoded_string_buffer_);
      raw_string_buffer_.clear();
      decoded_string_buffer_.clear();
      string_mode_ = StringMode::Body;
      mode_ = Mode::Normal;
      return ParseError{};
    }
    if (byte == '\\') {
      escape_start_ = here;
      string_mode_ = StringMode::Escape;
      return ParseError{};
    }
    decoded_string_buffer_.push_back(static_cast<char>(byte));
    return ParseError{};
  }

  ParseError handleStringEscape(unsigned char byte) {
    switch (byte) {
    case 'n':
      decoded_string_buffer_.push_back('\n');
      break;
    case 'r':
      decoded_string_buffer_.push_back('\r');
      break;
    case 't':
      decoded_string_buffer_.push_back('\t');
      break;
    case 'b':
      decoded_string_buffer_.push_back('\b');
      break;
    case 'f':
      decoded_string_buffer_.push_back('\f');
      break;
    case 'a':
      decoded_string_buffer_.push_back('\a');
      break;
    case 'v':
      decoded_string_buffer_.push_back('\v');
      break;
    case '0':
      decoded_string_buffer_.push_back('\0');
      break;
    case '\\':
      decoded_string_buffer_.push_back('\\');
      break;
    case '"':
      decoded_string_buffer_.push_back('"');
      break;
    case '\'':
      decoded_string_buffer_.push_back('\'');
      break;
    case '?':
      decoded_string_buffer_.push_back('?');
      break;
    case 'x':
      string_mode_ = StringMode::Hex;
      escape_value_ = 0;
      escape_digit_count_ = 0;
      return ParseError{};
    case 'u':
      string_mode_ = StringMode::Unicode4;
      escape_value_ = 0;
      unicode_digits_left_ = 4;
      return ParseError{};
    case 'U':
      string_mode_ = StringMode::Unicode8;
      escape_value_ = 0;
      unicode_digits_left_ = 8;
      return ParseError{};
    case '\n':
    case '\r':
      break;
    default:
      decoded_string_buffer_.push_back(static_cast<char>(byte));
      break;
    }
    string_mode_ = StringMode::Body;
    return ParseError{};
  }

  ParseError handleStringHex(unsigned char byte, SourcePosition here,
                             EventSink& sink) {
    const int digit = hexDigitValue(byte);
    if (digit >= 0) {
      escape_value_ = (escape_value_ << 4) | static_cast<std::uint32_t>(digit);
      ++escape_digit_count_;
      if (escape_digit_count_ == 2) {
        decoded_string_buffer_.push_back(
            static_cast<char>(escape_value_ & 0xFFU));
        string_mode_ = StringMode::Body;
      }
      return ParseError{};
    }

    if (escape_digit_count_ == 0) {
      return fail(ErrorKind::InvalidEscape,
                  SourceSpan{escape_start_, position_},
                  "invalid hexadecimal escape");
    }

    decoded_string_buffer_.push_back(
        static_cast<char>(escape_value_ & 0xFFU));
    string_mode_ = StringMode::Body;
    return handleStringBody(byte, here, sink);
  }

  ParseError handleStringUnicode(unsigned char byte) {
    const int digit = hexDigitValue(byte);
    if (digit < 0) {
      return fail(ErrorKind::InvalidEscape,
                  SourceSpan{escape_start_, position_},
                  "invalid Unicode escape");
    }

    escape_value_ = (escape_value_ << 4) | static_cast<std::uint32_t>(digit);
    --unicode_digits_left_;
    if (unicode_digits_left_ != 0) {
      return ParseError{};
    }

    if (!appendUtf8(escape_value_)) {
      return fail(ErrorKind::InvalidEscape,
                  SourceSpan{escape_start_, position_},
                  "Unicode escape code point is out of range");
    }
    string_mode_ = StringMode::Body;
    return ParseError{};
  }

  bool appendUtf8(std::uint32_t code_point) {
    if (code_point <= 0x7FU) {
      decoded_string_buffer_.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
      decoded_string_buffer_.push_back(
          static_cast<char>(0xC0U | (code_point >> 6)));
      decoded_string_buffer_.push_back(
          static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
      decoded_string_buffer_.push_back(
          static_cast<char>(0xE0U | (code_point >> 12)));
      decoded_string_buffer_.push_back(
          static_cast<char>(0x80U | ((code_point >> 6) & 0x3FU)));
      decoded_string_buffer_.push_back(
          static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0x10FFFFU) {
      decoded_string_buffer_.push_back(
          static_cast<char>(0xF0U | (code_point >> 18)));
      decoded_string_buffer_.push_back(
          static_cast<char>(0x80U | ((code_point >> 12) & 0x3FU)));
      decoded_string_buffer_.push_back(
          static_cast<char>(0x80U | ((code_point >> 6) & 0x3FU)));
      decoded_string_buffer_.push_back(
          static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else {
      return false;
    }
    return true;
  }

  ParseError flushPending(EventSink& sink) {
    switch (mode_) {
    case Mode::Normal:
    case Mode::LineComment:
      return ParseError{};
    case Mode::Atom: {
      const SourceSpan span{token_start_, position_};
      emitEvent(sink, EventKind::Atom, span, atom_buffer_, atom_buffer_);
      atom_buffer_.clear();
      mode_ = Mode::Normal;
      return ParseError{};
    }
    case Mode::DotPending:
      emitEvent(sink, EventKind::Dot,
                SourceSpan{pending_start_, pending_end_}, ".", ".");
      mode_ = Mode::Normal;
      return ParseError{};
    case Mode::HashPending:
      emitEvent(sink, EventKind::Atom,
                SourceSpan{pending_start_, position_}, "#", "#");
      mode_ = Mode::Normal;
      return ParseError{};
    case Mode::String: {
      const ErrorKind kind = string_mode_ == StringMode::Body
                                 ? ErrorKind::UnterminatedString
                                 : ErrorKind::UnterminatedEscape;
      return fail(kind, SourceSpan{string_start_, position_},
                  "unterminated escaped string");
    }
    case Mode::BlockComment:
    case Mode::BlockHashPending:
    case Mode::BlockBarPending:
      return fail(ErrorKind::UnterminatedBlockComment,
                  SourceSpan{comment_start_, position_},
                  "unterminated nested block comment");
    }
    return ParseError{};
  }

  SourcePosition position_{};
  Mode mode_ = Mode::Normal;
  StringMode string_mode_ = StringMode::Body;
  std::uint16_t list_depth_ = 0;
  std::uint16_t comment_depth_ = 0;
  std::array<SourcePosition, kMaxNestingDepth> list_open_positions_{};
  SourcePosition token_start_{};
  SourcePosition pending_start_{};
  SourcePosition pending_end_{};
  SourcePosition comment_start_{};
  SourcePosition string_start_{};
  SourcePosition escape_start_{};
  std::string atom_buffer_;
  std::string raw_string_buffer_;
  std::string decoded_string_buffer_;
  std::uint32_t escape_value_ = 0;
  std::uint8_t escape_digit_count_ = 0;
  std::uint8_t unicode_digits_left_ = 0;
  ParseError error_;
  bool finished_ = false;
};

[[nodiscard]] inline ParseResult parseAll(std::string_view input) {
  EventCollector collector;
  IncrementalParser parser;
  ParseError error = parser.feed(input, collector);
  if (!error) {
    error = parser.finish(collector);
  }
  return ParseResult{std::move(collector.events), std::move(error)};
}

}  // namespace gsb::sexpr
