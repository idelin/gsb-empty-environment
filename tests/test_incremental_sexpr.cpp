#include "gsb/sexpr.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

using gsb::sexpr::Event;
using gsb::sexpr::EventKind;
using gsb::sexpr::EventCollector;
using gsb::sexpr::IncrementalParser;
using gsb::sexpr::ParseError;
using gsb::sexpr::SourcePosition;

#define EXPECT_TRUE(condition)                                                                  \
  do {                                                                                         \
    if (!(condition)) {                                                                        \
      std::fprintf(stderr, "EXPECT_TRUE failed: %s at %s:%d\n", #condition, __FILE__,        \
                    __LINE__);                                                                 \
      return 1;                                                                                \
    }                                                                                          \
  } while (0)

struct Record {
  EventKind kind;
  std::uint64_t begin_offset;
  std::uint64_t end_offset;
  std::uint32_t begin_line;
  std::uint32_t begin_column;
  std::uint32_t end_line;
  std::uint32_t end_column;
  std::string text;
  std::string value;
};

struct Outcome {
  std::vector<Record> events;
  ParseError error;
};

Record toRecord(const Event& event) {
  return {event.kind,
          event.span.begin.offset,
          event.span.end.offset,
          event.span.begin.line,
          event.span.begin.column,
          event.span.end.line,
          event.span.end.column,
          event.text,
          event.value};
}

std::vector<Record> toRecords(const std::vector<Event>& events) {
  std::vector<Record> records;
  records.reserve(events.size());
  for (const Event& event : events) {
    records.push_back(toRecord(event));
  }
  return records;
}

Outcome runChunks(const std::vector<std::string_view>& chunks) {
  EventCollector sink;
  IncrementalParser parser;
  for (std::string_view chunk : chunks) {
    ParseError error = parser.feed(chunk, sink);
    if (error) {
      return {toRecords(sink.events), error};
    }
  }
  ParseError error = parser.finish(sink);
  return {toRecords(sink.events), error};
}

Outcome runWhole(std::string_view input) {
  return runChunks({input});
}

Outcome runBytewise(const std::string& input) {
  std::vector<std::string_view> chunks;
  chunks.reserve(input.size());
  for (std::size_t index = 0; index < input.size(); ++index) {
    chunks.emplace_back(input.data() + index, 1);
  }
  return runChunks(chunks);
}

Outcome runAtCut(const std::string& input, std::size_t cut) {
  return runChunks({std::string_view(input.data(), cut),
                    std::string_view(input.data() + cut, input.size() - cut)});
}

bool sameRecord(const Record& left, const Record& right) {
  return left.kind == right.kind &&
         left.begin_offset == right.begin_offset &&
         left.end_offset == right.end_offset &&
         left.begin_line == right.begin_line &&
         left.begin_column == right.begin_column &&
         left.end_line == right.end_line &&
         left.end_column == right.end_column &&
         left.text == right.text && left.value == right.value;
}

bool sameOutcome(const Outcome& left, const Outcome& right) {
  if (left.events.size() != right.events.size()) {
    std::fprintf(stderr, "event count differs: %zu vs %zu\n",
                 left.events.size(), right.events.size());
    return false;
  }
  for (std::size_t index = 0; index < left.events.size(); ++index) {
    if (!sameRecord(left.events[index], right.events[index])) {
      const Record& a = left.events[index];
      const Record& b = right.events[index];
      std::fprintf(stderr,
                   "record %zu differs:\n"
                   "  left  kind=%u span=[%llu,%llu) pos=(%u:%u)-(%u:%u) text=%s value=%s\n"
                   "  right kind=%u span=[%llu,%llu) pos=(%u:%u)-(%u:%u) text=%s value=%s\n",
                   index, static_cast<unsigned>(a.kind),
                   static_cast<unsigned long long>(a.begin_offset),
                   static_cast<unsigned long long>(a.end_offset),
                   a.begin_line, a.begin_column, a.end_line, a.end_column,
                   a.text.c_str(), a.value.c_str(),
                   static_cast<unsigned>(b.kind),
                   static_cast<unsigned long long>(b.begin_offset),
                   static_cast<unsigned long long>(b.end_offset),
                   b.begin_line, b.begin_column, b.end_line, b.end_column,
                   b.text.c_str(), b.value.c_str());
      return false;
    }
  }

  if (left.error.kind != right.error.kind) {
    std::fprintf(stderr, "error kind differs: %u vs %u\n",
                 static_cast<unsigned>(left.error.kind),
                 static_cast<unsigned>(right.error.kind));
    return false;
  }
  if (left.error.kind != gsb::sexpr::ErrorKind::None) {
    if (left.error.span.begin.offset != right.error.span.begin.offset ||
        left.error.span.end.offset != right.error.span.end.offset ||
        left.error.span.begin.line != right.error.span.begin.line ||
        left.error.span.begin.column != right.error.span.begin.column ||
        left.error.span.end.line != right.error.span.end.line ||
        left.error.span.end.column != right.error.span.end.column) {
      std::fprintf(stderr, "error span differs\n");
      return false;
    }
  }
  return true;
}

std::uint64_t nextRandom(std::uint64_t& state) {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

std::string randomInput(std::uint64_t& state, std::size_t length) {
  static const char alphabet[] =
      "() .;#\"\\|xunU0123456789abcdefABCDEFntrv0 \t\n"
      "\xC3\xA9\xE4\xB8\xAD";
  constexpr std::size_t alphabet_size = sizeof(alphabet) - 1;
  std::string result;
  result.resize(length);
  for (char& byte : result) {
    byte = alphabet[nextRandom(state) % alphabet_size];
  }
  return result;
}

int testBasicLocations() {
  const std::string input = "(a . b)\n";
  const Outcome outcome = runWhole(input);
  EXPECT_TRUE(!outcome.error);
  EXPECT_TRUE(outcome.events.size() == 5);

  const Record expected[] = {
      {EventKind::ListStart, 0, 1, 1, 1, 1, 2, "(", "("},
      {EventKind::Atom, 1, 2, 1, 2, 1, 3, "a", "a"},
      {EventKind::Dot, 3, 4, 1, 4, 1, 5, ".", "."},
      {EventKind::Atom, 5, 6, 1, 6, 1, 7, "b", "b"},
      {EventKind::ListEnd, 6, 7, 1, 7, 1, 8, ")", ")"},
  };
  for (std::size_t index = 0; index < outcome.events.size(); ++index) {
    EXPECT_TRUE(sameRecord(outcome.events[index], expected[index]));
  }
  EXPECT_TRUE(runBytewise(input).events.size() == 5);
  EXPECT_TRUE(sameOutcome(outcome, runBytewise(input)));
  return 0;
}

int testStringEscapes() {
  const std::string source = R"("A\n\x41\x42\u0042\U00000043\"")";
  const std::string expected_value = std::string("A\nABBC\"");
  const Outcome outcome = runWhole(source);
  EXPECT_TRUE(!outcome.error);
  EXPECT_TRUE(outcome.events.size() == 1);
  const Record& event = outcome.events.front();
  EXPECT_TRUE(event.kind == EventKind::String);
  EXPECT_TRUE(event.begin_offset == 0);
  EXPECT_TRUE(event.end_offset == source.size());
  EXPECT_TRUE(event.text == source);
  EXPECT_TRUE(event.value == expected_value);
  EXPECT_TRUE(event.begin_line == 1 && event.begin_column == 1);
  EXPECT_TRUE(event.end_line == 1 && event.end_column == source.size() + 1);
  EXPECT_TRUE(sameOutcome(outcome, runBytewise(source)));

  const std::string split_source = "\"\\x41\"";
  const Outcome whole = runWhole(split_source);
  EXPECT_TRUE(!whole.error);
  EXPECT_TRUE(whole.events.front().value == std::string("A"));
  EXPECT_TRUE(sameOutcome(whole, runBytewise(split_source)));
  const std::string hex_first = "\"\\x4";
  const std::string hex_second = "1\"";
  const Outcome hex_split = runChunks({hex_first, hex_second});
  EXPECT_TRUE(sameOutcome(whole, hex_split));

  const std::string multiline = R"("line1
line2")";
  const Outcome multiline_outcome = runWhole(multiline);
  EXPECT_TRUE(!multiline_outcome.error);
  EXPECT_TRUE(multiline_outcome.events.size() == 1);
  const Record& multiline_event = multiline_outcome.events.front();
  EXPECT_TRUE(multiline_event.value == std::string("line1\nline2"));
  EXPECT_TRUE(multiline_event.begin_offset == 0);
  EXPECT_TRUE(multiline_event.end_offset == multiline.size());
  EXPECT_TRUE(multiline_event.begin_line == 1);
  EXPECT_TRUE(multiline_event.begin_column == 1);
  EXPECT_TRUE(multiline_event.end_line == 2);
  EXPECT_TRUE(multiline_event.end_column == 7);
  EXPECT_TRUE(sameOutcome(multiline_outcome, runBytewise(multiline)));
  for (std::size_t cut = 1; cut < multiline.size(); ++cut) {
    EXPECT_TRUE(sameOutcome(multiline_outcome, runAtCut(multiline, cut)));
  }
  return 0;
}

int testCommentsAndUtf8() {
  const std::string source =
      "; line comment with ( fake ) and \" quote\n"
      "(alpha) #| outer #| nested |# inside ( ) \" ; |#\n"
      "(pair . \"café-中-\\x28\")\n";
  const Outcome whole = runWhole(source);
  EXPECT_TRUE(!whole.error);
  EXPECT_TRUE(whole.events.size() == 8);
  EXPECT_TRUE(whole.events[0].kind == EventKind::ListStart);
  EXPECT_TRUE(whole.events[1].kind == EventKind::Atom);
  EXPECT_TRUE(whole.events[1].text == "alpha");
  EXPECT_TRUE(whole.events[2].kind == EventKind::ListEnd);
  EXPECT_TRUE(whole.events[3].kind == EventKind::ListStart);
  EXPECT_TRUE(whole.events[4].kind == EventKind::Atom);
  EXPECT_TRUE(whole.events[4].text == "pair");
  EXPECT_TRUE(whole.events[5].kind == EventKind::Dot);
  EXPECT_TRUE(whole.events[6].kind == EventKind::String);
  EXPECT_TRUE(whole.events[6].value == "café-中-(");
  EXPECT_TRUE(whole.events[7].kind == EventKind::ListEnd);
  EXPECT_TRUE(sameOutcome(whole, runBytewise(source)));

  for (std::size_t cut = 1; cut < source.size(); ++cut) {
    EXPECT_TRUE(sameOutcome(whole, runAtCut(source, cut)));
  }
  return 0;
}

int testEveryBoundaryOfRichSamples() {
  const std::vector<std::string> samples = {
      "(a . b)",
      R"("split-\\-escape-\x41-\u0042")",
      "#|a #|b|# c|#(done)",
      ";semicolon\n(;nested;)\n",
      "symbol!@#$%^&*_-+={}[]|~` and #t #\\A foo.bar ..",
      "\xC3\xA9\xE4\xB8\xAD(utf8-atom-\xE2\x82\xAC)",
  };
  for (const std::string& sample : samples) {
    const Outcome whole = runWhole(sample);
    EXPECT_TRUE(sameOutcome(whole, runBytewise(sample)));
    for (std::size_t cut = 1; cut < sample.size(); ++cut) {
      EXPECT_TRUE(sameOutcome(whole, runAtCut(sample, cut)));
    }
  }
  return 0;
}

int testRandomSplitEquivalence() {
  std::uint64_t rng = 0x123456789ABCDEF0ULL;
  for (int iteration = 0; iteration < 2000; ++iteration) {
    const std::size_t length = 1 + nextRandom(rng) % 260;
    const std::string input = randomInput(rng, length);
    const Outcome whole = runWhole(input);
    const Outcome bytewise = runBytewise(input);
    EXPECT_TRUE(sameOutcome(whole, bytewise));

    for (int partition = 0; partition < 8; ++partition) {
      std::vector<std::string_view> chunks;
      std::size_t cursor = 0;
      const std::size_t chunk_count = 1 + nextRandom(rng) % 14;
      for (std::size_t part = 0; part < chunk_count && cursor < input.size();
           ++part) {
        std::size_t remaining = input.size() - cursor;
        std::size_t width = 1 + nextRandom(rng) % remaining;
        chunks.emplace_back(input.data() + cursor, width);
        cursor += width;
      }
      if (cursor < input.size()) {
        chunks.emplace_back(input.data() + cursor, input.size() - cursor);
      }
      const Outcome chunked = runChunks(chunks);
      EXPECT_TRUE(sameOutcome(whole, chunked));
    }
  }
  return 0;
}

int testDepthLimits() {
  {
    std::string input(gsb::sexpr::kMaxNestingDepth, '(');
    input.append(gsb::sexpr::kMaxNestingDepth, ')');
    const Outcome outcome = runWhole(input);
    EXPECT_TRUE(!outcome.error);
    EXPECT_TRUE(outcome.events.size() == 512);
    EXPECT_TRUE(outcome.events.front().kind == EventKind::ListStart);
    EXPECT_TRUE(outcome.events.back().kind == EventKind::ListEnd);
    EXPECT_TRUE(sameOutcome(outcome, runBytewise(input)));
  }
  {
    std::string input(gsb::sexpr::kMaxNestingDepth + 1, '(');
    const Outcome outcome = runWhole(input);
    EXPECT_TRUE(outcome.error.kind == gsb::sexpr::ErrorKind::DepthLimit);
    EXPECT_TRUE(outcome.error.span.begin.offset == 256);
    EXPECT_TRUE(outcome.error.span.end.offset == 257);
    EXPECT_TRUE(outcome.events.size() == 256);
    EXPECT_TRUE(sameOutcome(outcome, runBytewise(input)));
  }
  {
    std::string input;
    for (std::size_t index = 0; index < gsb::sexpr::kMaxNestingDepth; ++index) {
      input += "#|";
    }
    for (std::size_t index = 0; index < gsb::sexpr::kMaxNestingDepth; ++index) {
      input += "|#";
    }
    const Outcome outcome = runWhole(input);
    EXPECT_TRUE(!outcome.error);
    EXPECT_TRUE(outcome.events.empty());
    EXPECT_TRUE(sameOutcome(outcome, runBytewise(input)));
  }
  {
    std::string input;
    for (std::size_t index = 0; index < gsb::sexpr::kMaxNestingDepth + 1; ++index) {
      input += "#|";
    }
    const Outcome outcome = runWhole(input);
    EXPECT_TRUE(outcome.error.kind == gsb::sexpr::ErrorKind::DepthLimit);
    EXPECT_TRUE(outcome.error.span.begin.offset == 512);
    EXPECT_TRUE(outcome.error.span.end.offset == 514);
    EXPECT_TRUE(sameOutcome(outcome, runBytewise(input)));
  }
  return 0;
}

int testUnexpectedCloseAndCallback() {
  {
    const Outcome outcome = runWhole("(a))");
    EXPECT_TRUE(outcome.error.kind == gsb::sexpr::ErrorKind::UnbalancedListEnd);
    EXPECT_TRUE(outcome.error.span.begin.offset == 3);
    EXPECT_TRUE(outcome.events.size() == 3);
    EXPECT_TRUE(sameOutcome(outcome, runBytewise("(a))")));
  }
  {
    std::vector<EventKind> kinds;
    auto sink = gsb::sexpr::makeEventSink(
        [&](const gsb::sexpr::EventView& event) { kinds.push_back(event.kind); });
    IncrementalParser parser;
    EXPECT_TRUE(!parser.feed("(a . b)", sink));
    EXPECT_TRUE(!parser.finish(sink));
    EXPECT_TRUE(kinds.size() == 5);
    EXPECT_TRUE(kinds[0] == EventKind::ListStart);
    EXPECT_TRUE(kinds[2] == EventKind::Dot);
    EXPECT_TRUE(kinds[4] == EventKind::ListEnd);
  }
  {
    const auto result = gsb::sexpr::parseAll("(ok \"x\")");
    EXPECT_TRUE(!result.error);
    EXPECT_TRUE(result.events.size() == 4);
    EXPECT_TRUE(result.events[2].value == "x");
  }
  return 0;
}

int testCoreStateSize() {
  static_assert(sizeof(IncrementalParser) <= 64U * 1024U);
  IncrementalParser parser;
  EXPECT_TRUE(sizeof(parser) <= 64U * 1024U);
  EXPECT_TRUE(parser.listDepth() == 0);
  EXPECT_TRUE(parser.blockCommentDepth() == 0);
  return 0;
}

}  // namespace

int main() {
  if (int result = testBasicLocations(); result != 0) return result;
  if (int result = testStringEscapes(); result != 0) return result;
  if (int result = testCommentsAndUtf8(); result != 0) return result;
  if (int result = testEveryBoundaryOfRichSamples(); result != 0) return result;
  if (int result = testRandomSplitEquivalence(); result != 0) return result;
  if (int result = testDepthLimits(); result != 0) return result;
  if (int result = testUnexpectedCloseAndCallback(); result != 0) return result;
  if (int result = testCoreStateSize(); result != 0) return result;
  std::printf("all incremental sexpr tests passed\n");
  return 0;
}
