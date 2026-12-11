#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace pdbx::star {

enum class ValueSemantic : std::uint8_t {
  Text,
  Missing,
  Unknown
};

enum class ErrorCode : std::uint16_t {
  None = 0,
  OrphanItem,
  MissingValue,
  DuplicateTag,
  LoopShape,
  LoopWithoutTags,
  UnclosedQuote,
  TruncatedTextBlock,
  InvalidTextDelimiter,
  TokenTooLong,
  UnexpectedStructuralToken
};

struct SourceLocation {
  std::uint64_t line = 1;
  std::uint64_t column = 1;
  std::uint64_t offset = 0;
};

struct Diagnostic {
  ErrorCode code = ErrorCode::None;
  std::string message;
  SourceLocation location;
  SourceLocation token_location;
  std::string block;
};

struct ParseCounters {
  std::uint64_t input_bytes = 0;
  std::uint64_t data_blocks = 0;
  std::uint64_t empty_data_blocks = 0;
  std::uint64_t save_frames_opened = 0;
  std::uint64_t save_frames_closed = 0;
  std::uint64_t comments = 0;
  std::uint64_t tag_declarations = 0;
  std::uint64_t key_values = 0;
  std::uint64_t loops = 0;
  std::uint64_t loop_tag_declarations = 0;
  std::uint64_t loop_cells = 0;
  std::uint64_t loop_records = 0;
  std::uint64_t diagnostics = 0;
  std::uint64_t recovered_data_blocks = 0;
  std::uint64_t unclosed_quotes = 0;
  std::uint64_t truncated_text_blocks = 0;
  bool empty_stream = true;
  bool finished = false;
};

struct DataBlockEvent {
  std::string_view name;
  SourceLocation location;
};

struct SaveFrameEvent {
  std::string_view name;
  SourceLocation location;
  bool closing;
};

struct CommentEvent {
  std::string_view text;
  SourceLocation location;
};

struct KeyValueEvent {
  std::string_view tag;
  std::string_view value;
  ValueSemantic semantic;
  SourceLocation tag_location;
  SourceLocation value_location;
};

struct LoopStartEvent {
  std::uint64_t loop_index;
  SourceLocation location;
  std::span<const std::string> tags;
};

struct LoopCellEvent {
  std::uint64_t loop_index;
  std::uint64_t row_index;
  std::uint32_t column_index;
  std::string_view value;
  ValueSemantic semantic;
  SourceLocation location;
};

struct LoopRecordEvent {
  std::uint64_t loop_index;
  std::uint64_t row_index;
  std::uint32_t column_count;
};

struct LoopEndEvent {
  std::uint64_t loop_index;
  std::uint32_t column_count;
  std::uint64_t value_count;
  std::uint64_t complete_records;
  bool shape_valid;
  SourceLocation location;
};

class StarEventHandler {
public:
  virtual ~StarEventHandler();

  virtual void on_data_block(const DataBlockEvent& event) { (void)event; }
  virtual void on_save_frame(const SaveFrameEvent& event) { (void)event; }
  virtual void on_comment(const CommentEvent& event) { (void)event; }
  virtual void on_key_value(const KeyValueEvent& event) { (void)event; }
  virtual void on_loop_start(const LoopStartEvent& event) { (void)event; }
  virtual void on_loop_cell(const LoopCellEvent& event) { (void)event; }
  virtual void on_loop_record(const LoopRecordEvent& event) { (void)event; }
  virtual void on_loop_end(const LoopEndEvent& event) { (void)event; }
  virtual void on_diagnostic(const Diagnostic& diagnostic) { (void)diagnostic; }
  virtual void on_finish(const ParseCounters& counters) { (void)counters; }
};

struct ParserOptions {
  std::size_t max_token_bytes = 2U * 1024U * 1024U;
  bool emit_comments = true;
};

class Parser {
public:
  explicit Parser(StarEventHandler* handler = nullptr);
  Parser(StarEventHandler* handler, ParserOptions options);
  ~Parser();

  Parser(const Parser&) = delete;
  Parser& operator=(const Parser&) = delete;

  void set_handler(StarEventHandler* handler) noexcept;
  void feed(std::string_view chunk);
  void finish();

  const ParseCounters& counters() const noexcept;
  const Diagnostic& last_diagnostic() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

const char* error_code_name(ErrorCode code) noexcept;
ValueSemantic special_value_semantic(std::string_view token) noexcept;

}  // namespace pdbx::star
