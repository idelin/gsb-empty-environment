#include "pdbx/star/row_collector.hpp"
#include "pdbx/star/star_parser.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace pdbx::star;

namespace {

int g_failures = 0;

std::ostream& operator<<(std::ostream& out, ValueSemantic semantic) {
  return out << static_cast<int>(semantic);
}

std::ostream& operator<<(std::ostream& out, ErrorCode code) {
  return out << error_code_name(code);
}

#define CHECK(condition)                                                         \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__              \
                << " " << #condition << '\n';                                   \
      ++g_failures;                                                            \
    }                                                                           \
  } while (0)

#define CHECK_EQ(actual, expected)                                              \
  do {                                                                          \
    const auto check_actual = (actual);                                          \
    const auto check_expected = (expected);                                     \
    if (!(check_actual == check_expected)) {                                   \
      std::cerr << "CHECK_EQ failed: " << __FILE__ << ':' << __LINE__           \
                << " " << #actual << " == " << #expected << '\n';               \
      std::cerr << "  actual:   " << check_actual << '\n';                      \
      std::cerr << "  expected: " << check_expected << '\n';                    \
      ++g_failures;                                                            \
    }                                                                           \
  } while (0)

struct RecordedKey {
  std::string tag;
  std::string value;
  ValueSemantic semantic;
  SourceLocation tag_location;
  SourceLocation value_location;
};

struct RecordedRow {
  std::uint64_t loop_index;
  std::uint64_t row_index;
  std::vector<std::string> cells;
  std::vector<ValueSemantic> semantics;
};

struct RecordedLoopStart {
  std::uint64_t index;
  SourceLocation location;
  std::vector<std::string> tags;
};

struct RecordedDiagnostic {
  ErrorCode code;
  std::string code_name;
  std::string message;
  SourceLocation location;
  SourceLocation token_location;
  std::string block;
};

class RecordingHandler final : public StarEventHandler {
public:
  std::vector<std::string> data_blocks;
  std::vector<std::pair<std::string, SourceLocation>> save_frames;
  std::vector<std::pair<std::string, SourceLocation>> comments;
  std::vector<RecordedKey> keys;
  std::vector<RecordedLoopStart> loop_starts;
  std::vector<RecordedRow> rows;
  std::vector<LoopEndEvent> loop_ends;
  std::vector<RecordedDiagnostic> diagnostics;
  std::vector<ParseCounters> finishes;

  void on_data_block(const DataBlockEvent& event) override {
    data_blocks.emplace_back(event.name);
  }

  void on_save_frame(const SaveFrameEvent& event) override {
    save_frames.emplace_back(std::string(event.name), event.location);
  }

  void on_comment(const CommentEvent& event) override {
    comments.emplace_back(std::string(event.text), event.location);
  }

  void on_key_value(const KeyValueEvent& event) override {
    keys.push_back({std::string(event.tag), std::string(event.value),
                    event.semantic, event.tag_location,
                    event.value_location});
  }

  void on_loop_start(const LoopStartEvent& event) override {
    RecordedLoopStart recorded{event.loop_index, event.location, {}};
    recorded.tags.reserve(event.tags.size());
    for (const std::string& tag : event.tags) {
      recorded.tags.push_back(tag);
    }
    loop_starts.push_back(std::move(recorded));
    current_cells_.clear();
    current_semantics_.clear();
  }

  void on_loop_cell(const LoopCellEvent& event) override {
    current_cells_.emplace_back(event.value);
    current_semantics_.push_back(event.semantic);
  }

  void on_loop_record(const LoopRecordEvent& event) override {
    rows.push_back({event.loop_index, event.row_index, current_cells_,
                    current_semantics_});
    current_cells_.clear();
    current_semantics_.clear();
  }

  void on_loop_end(const LoopEndEvent& event) override {
    loop_ends.push_back(event);
    current_cells_.clear();
    current_semantics_.clear();
  }

  void on_diagnostic(const Diagnostic& diagnostic) override {
    diagnostics.push_back({diagnostic.code,
                           error_code_name(diagnostic.code),
                           diagnostic.message, diagnostic.location,
                           diagnostic.token_location, diagnostic.block});
  }

  void on_finish(const ParseCounters& counters) override {
    finishes.push_back(counters);
  }

private:
  std::vector<std::string> current_cells_;
  std::vector<ValueSemantic> current_semantics_;
};

struct RunResult {
  RecordingHandler handler;
  ParseCounters counters;
};

RunResult run_input(std::string_view input, std::size_t chunk_size) {
  RunResult result;
  Parser parser(&result.handler);
  if (chunk_size == 0 || chunk_size >= input.size()) {
    parser.feed(input);
  } else {
    for (std::size_t offset = 0; offset < input.size(); offset += chunk_size) {
      const std::size_t length =
          std::min(chunk_size, input.size() - offset);
      parser.feed(input.substr(offset, length));
    }
  }
  parser.finish();
  result.counters = parser.counters();
  return result;
}

std::string escape_text(std::string_view value) {
  std::string result;
  result.reserve(value.size() + 8);
  for (char raw : value) {
    const unsigned char c = static_cast<unsigned char>(raw);
    switch (c) {
      case '\\': result += "\\\\"; break;
      case '"': result += "\\\""; break;
      case '\n': result += "\\n"; break;
      case '\r': result += "\\r"; break;
      case '\t': result += "\\t"; break;
      default:
        if (c < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\x%02x", c);
          result += buffer;
        } else {
          result.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return result;
}

std::string location_text(const SourceLocation& location) {
  std::ostringstream out;
  out << location.line << ':' << location.column << '@' << location.offset;
  return out.str();
}

std::string transcript(const RecordingHandler& handler,
                       const ParseCounters& counters) {
  std::ostringstream out;
  out << "COUNTERS " << counters.input_bytes << ' ' << counters.data_blocks
      << ' ' << counters.empty_data_blocks << ' '
      << counters.save_frames_opened << ' ' << counters.save_frames_closed
      << ' ' << counters.comments << ' ' << counters.tag_declarations << ' '
      << counters.key_values << ' ' << counters.loops << ' '
      << counters.loop_tag_declarations << ' ' << counters.loop_cells << ' '
      << counters.loop_records << ' ' << counters.diagnostics << ' '
      << counters.recovered_data_blocks << ' ' << counters.unclosed_quotes
      << ' ' << counters.truncated_text_blocks << ' '
      << counters.empty_stream << '\n';

  for (const std::string& block : handler.data_blocks) {
    out << "BLOCK " << escape_text(block) << '\n';
  }
  for (const auto& [name, location] : handler.save_frames) {
    out << "SAVE " << escape_text(name) << ' ' << location_text(location)
        << '\n';
  }
  for (const auto& [text, location] : handler.comments) {
    out << "COMMENT " << escape_text(text) << ' ' << location_text(location)
        << '\n';
  }
  for (const RecordedKey& key : handler.keys) {
    out << "KEY " << escape_text(key.tag) << ' ' << escape_text(key.value)
        << ' ' << static_cast<int>(key.semantic) << ' '
        << location_text(key.tag_location) << ' '
        << location_text(key.value_location) << '\n';
  }
  for (const RecordedLoopStart& start : handler.loop_starts) {
    out << "LOOP_START " << start.index << ' '
        << location_text(start.location) << " TAGS";
    for (const std::string& tag : start.tags) {
      out << ' ' << escape_text(tag);
    }
    out << '\n';
  }
  for (const RecordedRow& row : handler.rows) {
    out << "ROW " << row.loop_index << ' ' << row.row_index << " CELLS";
    for (std::size_t i = 0; i < row.cells.size(); ++i) {
      out << ' ' << escape_text(row.cells[i]) << '#'
          << static_cast<int>(row.semantics[i]);
    }
    out << '\n';
  }
  for (const LoopEndEvent& end : handler.loop_ends) {
    out << "LOOP_END " << end.loop_index << ' ' << end.column_count << ' '
        << end.value_count << ' ' << end.complete_records << ' '
        << end.shape_valid << ' ' << location_text(end.location) << '\n';
  }
  for (const RecordedDiagnostic& diagnostic : handler.diagnostics) {
    out << "DIAG " << diagnostic.code_name << ' '
        << escape_text(diagnostic.message) << ' '
        << location_text(diagnostic.location) << ' '
        << location_text(diagnostic.token_location) << ' '
        << escape_text(diagnostic.block) << '\n';
  }
  return out.str();
}

void check_split_equivalence(std::string_view input, const char* label) {
  RunResult whole = run_input(input, 0);
  const std::string expected = transcript(whole.handler, whole.counters);

  for (std::size_t cut = 0; cut <= input.size(); ++cut) {
    RecordingHandler handler;
    Parser parser(&handler);
    parser.feed(input.substr(0, cut));
    parser.feed(input.substr(cut));
    parser.finish();
    const std::string actual = transcript(handler, parser.counters());
    if (actual != expected) {
      std::cerr << "split equivalence failed for " << label << " at cut "
                << cut << '\n';
      const std::string expected_prefix = expected.substr(0, 1200);
      const std::string actual_prefix = actual.substr(0, 1200);
      std::cerr << "expected:\n" << expected_prefix << "\nactual:\n"
                << actual_prefix << '\n';
      ++g_failures;
      return;
    }
  }

  const std::size_t chunks[] = {1, 2, 3, 4, 7, 13, 64, 257};
  for (std::size_t chunk : chunks) {
    RunResult run = run_input(input, chunk);
    const std::string actual = transcript(run.handler, run.counters);
    if (actual != expected) {
      std::cerr << "chunk equivalence failed for " << label << " size "
                << chunk << '\n';
      ++g_failures;
      return;
    }
  }
}

void test_empty_and_headers() {
  {
    RecordingHandler handler;
    Parser parser(&handler);
    parser.finish();
    CHECK(parser.counters().empty_stream);
    CHECK_EQ(parser.counters().data_blocks, 0ULL);
    CHECK(handler.diagnostics.empty());
    CHECK_EQ(handler.finishes.size(), 1ULL);
  }

  {
    const std::string input = "\n\t# only a comment\r\n   \n";
    RunResult run = run_input(input, 7);
    CHECK(!run.counters.empty_stream);
    CHECK_EQ(run.counters.data_blocks, 0ULL);
    CHECK_EQ(run.handler.comments.size(), 1ULL);
    CHECK(run.handler.diagnostics.empty());
  }

  {
    const std::string input = "data_first\nDATA_SECOND\n";
    RunResult run = run_input(input, 3);
    CHECK_EQ(run.handler.data_blocks.size(), 2ULL);
    CHECK_EQ(run.handler.data_blocks[0], "first");
    CHECK_EQ(run.handler.data_blocks[1], "SECOND");
    CHECK_EQ(run.counters.empty_data_blocks, 2ULL);
    CHECK(run.handler.diagnostics.empty());
  }
}

void test_key_values_semantics_and_quotes() {
  const std::string input =
      "DATA_TYPES\n"
      "# leading comment\n"
      "_text.plain hello\n"
      "_text.spaced 'Hello, world'\n"
      "_text.single_embed 'it's'\n"
      "_text.double_embed \"a\"b\"\n"
      "_text.missing .\n"
      "_text.unknown ?\n";
  RunResult run = run_input(input, 11);
  CHECK(run.handler.diagnostics.empty());
  CHECK_EQ(run.handler.keys.size(), 6ULL);
  CHECK_EQ(run.handler.keys[0].tag, "_text.plain");
  CHECK_EQ(run.handler.keys[0].value, "hello");
  CHECK_EQ(run.handler.keys[0].semantic, ValueSemantic::Text);
  CHECK_EQ(run.handler.keys[1].value, "Hello, world");
  CHECK_EQ(run.handler.keys[2].value, "it's");
  CHECK_EQ(run.handler.keys[3].value, "a\"b");
  CHECK_EQ(run.handler.keys[4].value, ".");
  CHECK_EQ(run.handler.keys[4].semantic, ValueSemantic::Missing);
  CHECK_EQ(run.handler.keys[5].value, "?");
  CHECK_EQ(run.handler.keys[5].semantic, ValueSemantic::Unknown);
  CHECK_EQ(run.handler.comments.size(), 1ULL);
  CHECK_EQ(run.handler.comments[0].first, " leading comment");
  check_split_equivalence(input, "key-values-quotes");
}

void test_semicolon_text() {
  const std::string input =
      "data_text\n"
      "_description\n"
      ";\n"
      "line one\n"
      "  keep leading spaces\n"
      "line two\n"
      ";\n"
      "_after value\n"
      "_inline_opening\n"
      ";hello on opening line\n"
      "second line\n"
      ";\n";
  RunResult run = run_input(input, 5);
  CHECK(run.handler.diagnostics.empty());
  CHECK_EQ(run.handler.keys.size(), 3ULL);
  CHECK_EQ(run.handler.keys[0].value,
           "line one\n  keep leading spaces\nline two\n");
  CHECK_EQ(run.handler.keys[1].value, "value");
  CHECK_EQ(run.handler.keys[2].value, "hello on opening line\nsecond line\n");
  check_split_equivalence(input, "semicolon-text");
}

void test_loop_and_duplicates() {
  const std::string input =
      "DATA_LOOP\n"
      "_FOO.BAR 1\n"
      "LOOP_\n"
      "_Foo.Bar\n"
      "_Baz\n"
      "1 alpha\n"
      "2 'beta value'\n"
      "3 .\n"
      "4 ?\n"
      "SAVE_FRAME\n"
      "_frame.tag x\n"
      "save_\n";
  RunResult run = run_input(input, 9);
  CHECK_EQ(run.handler.rows.size(), 4ULL);
  CHECK_EQ(run.handler.rows[0].cells[0], "1");
  CHECK_EQ(run.handler.rows[0].cells[1], "alpha");
  CHECK_EQ(run.handler.rows[1].cells[1], "beta value");
  CHECK_EQ(run.handler.rows[2].semantics[1], ValueSemantic::Missing);
  CHECK_EQ(run.handler.rows[3].semantics[1], ValueSemantic::Unknown);
  CHECK_EQ(run.handler.loop_starts.size(), 1ULL);
  CHECK_EQ(run.handler.loop_starts[0].tags.size(), 2ULL);
  CHECK_EQ(run.handler.diagnostics.size(), 1ULL);
  CHECK_EQ(run.handler.diagnostics[0].code, ErrorCode::DuplicateTag);
  CHECK_EQ(run.handler.save_frames.size(), 2ULL);
  CHECK_EQ(run.handler.save_frames[0].first, "FRAME");
  CHECK_EQ(run.handler.save_frames[1].first, "FRAME");
  CHECK(run.handler.save_frames[0].second.line <=
        run.handler.save_frames[1].second.line);
  check_split_equivalence(input, "loop-duplicate-save");
}

void test_loop_shape_and_recovery() {
  const std::string shape_input =
      "data_shape\n"
      "loop_\n"
      "_a\n"
      "_b\n"
      "1 2 3\n"
      "4 5\n";
  RunResult shape = run_input(shape_input, 3);
  CHECK_EQ(shape.handler.rows.size(), 2ULL);
  CHECK_EQ(shape.handler.diagnostics.size(), 1ULL);
  CHECK_EQ(shape.handler.diagnostics[0].code, ErrorCode::LoopShape);
  CHECK_EQ(shape.handler.loop_ends.size(), 1ULL);
  CHECK(!shape.handler.loop_ends[0].shape_valid);
  CHECK_EQ(shape.handler.loop_ends[0].value_count, 5ULL);
  CHECK_EQ(shape.handler.loop_ends[0].complete_records, 2ULL);
  CHECK(shape.handler.diagnostics[0].location.line == 7);
  CHECK(shape.handler.diagnostics[0].location.offset > 0);
  check_split_equivalence(shape_input, "loop-shape");

  const std::string recovery_input =
      "data_bad\n"
      "_bad 'unterminated\n"
      "data_good\n"
      "_good ok\n";
  RunResult recovery = run_input(recovery_input, 2);
  CHECK_EQ(recovery.handler.data_blocks.size(), 2ULL);
  CHECK_EQ(recovery.handler.data_blocks[1], "good");
  CHECK_EQ(recovery.handler.keys.size(), 1ULL);
  CHECK_EQ(recovery.handler.keys[0].tag, "_good");
  CHECK_EQ(recovery.handler.keys[0].value, "ok");
  CHECK_EQ(recovery.handler.diagnostics.size(), 1ULL);
  CHECK_EQ(recovery.handler.diagnostics[0].code, ErrorCode::UnclosedQuote);
  CHECK_EQ(recovery.handler.diagnostics[0].token_location.line, 2);
  CHECK_EQ(recovery.handler.diagnostics[0].token_location.column, 6);
  CHECK_EQ(recovery.counters.recovered_data_blocks, 1ULL);
  check_split_equivalence(recovery_input, "quote-recovery");
}

void test_truncated_text_and_eof_quote() {
  const std::string text_input =
      "data_text\n"
      "_description\n"
      ";\n"
      "line one\n"
      "line two";
  RunResult text = run_input(text_input, 4);
  CHECK_EQ(text.handler.diagnostics.size(), 1ULL);
  CHECK_EQ(text.handler.diagnostics[0].code,
           ErrorCode::TruncatedTextBlock);
  CHECK_EQ(text.counters.truncated_text_blocks, 1ULL);
  CHECK_EQ(text.handler.keys.size(), 0ULL);
  CHECK_EQ(text.handler.diagnostics[0].token_location.line, 3);
  check_split_equivalence(text_input, "truncated-text");

  const std::string quote_input = "data_q\n_a 'abc";
  RunResult quote = run_input(quote_input, 2);
  CHECK_EQ(quote.handler.diagnostics.size(), 1ULL);
  CHECK_EQ(quote.handler.diagnostics[0].code, ErrorCode::UnclosedQuote);
  CHECK_EQ(quote.handler.diagnostics[0].token_location.column, 4);
  CHECK_EQ(quote.counters.unclosed_quotes, 1ULL);
  check_split_equivalence(quote_input, "eof-unclosed-quote");
}

void test_orphan_item() {
  const std::string input = "data_orphan\nlonely-value\n_tag paired\n";
  RunResult run = run_input(input, 6);
  CHECK_EQ(run.handler.diagnostics.size(), 1ULL);
  CHECK_EQ(run.handler.diagnostics[0].code, ErrorCode::OrphanItem);
  CHECK_EQ(run.handler.keys.size(), 1ULL);
  CHECK_EQ(run.handler.keys[0].tag, "_tag");
  CHECK_EQ(run.handler.keys[0].value, "paired");
  check_split_equivalence(input, "orphan");
}

void test_million_rows_streaming() {
  const std::string header =
      "data_million\nLOOP_\n_atom.id\n_atom.x\n_atom.y\n_atom.z\n";
  RowCollector collector([](const LoopRowEvent& row) {
    if (row.row_index == 1) {
      CHECK_EQ(row.cells[0].text, "1");
      CHECK_EQ(row.cells.size(), 4U);
    }
    if (row.row_index == 1000000) {
      CHECK_EQ(row.cells[0].text, "1000000");
      CHECK_EQ(row.cells[3].text, "9999.000");
    }
  });
  Parser parser(&collector);
  parser.feed(header);

  std::string chunk;
  chunk.reserve(64U * 1024U);
  std::uint64_t rows_emitted = 0;
  RowCollector counting_collector([&](const LoopRowEvent&) { ++rows_emitted; });
  Parser counting_parser(&counting_collector);
  counting_parser.feed(header);

  for (std::uint64_t i = 1; i <= 1000000; ++i) {
    chunk += std::to_string(i);
    chunk += " 1.000 2.000 9999.000\n";
    if (chunk.size() >= 32U * 1024U) {
      parser.feed(chunk);
      counting_parser.feed(chunk);
      chunk.clear();
    }
  }
  if (!chunk.empty()) {
    parser.feed(chunk);
    counting_parser.feed(chunk);
  }
  parser.finish();
  counting_parser.finish();
  CHECK_EQ(rows_emitted, 1000000ULL);
  CHECK_EQ(counting_parser.counters().loop_records, 1000000ULL);
  CHECK_EQ(counting_parser.counters().loop_cells, 4000000ULL);
  CHECK_EQ(counting_parser.counters().diagnostics, 0ULL);
  CHECK_EQ(parser.counters().loop_records, 1000000ULL);
}

}  // namespace

int main() {
  test_empty_and_headers();
  test_key_values_semantics_and_quotes();
  test_semicolon_text();
  test_loop_and_duplicates();
  test_loop_shape_and_recovery();
  test_truncated_text_and_eof_quote();
  test_orphan_item();
  test_million_rows_streaming();

  if (g_failures == 0) {
    std::cout << "star_parser tests passed\n";
    return 0;
  }
  std::cerr << g_failures << " test check(s) failed\n";
  return 1;
}
