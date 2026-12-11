#include "hessian2/stream.hpp"

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace hessian2;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
  do {                                                                                            \
    if (!(condition)) {                                                                           \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #condition);      \
      ++g_failures;                                                                               \
    }                                                                                              \
  } while (0)

#define CHECK_EQ(actual, expected)                                                                \
  do {                                                                                            \
    auto actual_value = (actual);                                                                  \
    auto expected_value = (expected);                                                              \
    if (!(actual_value == expected_value)) {                                                       \
      std::fprintf(stderr, "CHECK_EQ failed at %s:%d: %s != %s\n", __FILE__, __LINE__, #actual,  \
                    #expected);                                                                    \
      ++g_failures;                                                                               \
    }                                                                                              \
  } while (0)

std::span<const std::byte> bytes_span(const std::vector<std::uint8_t>& data) {
  return std::span<const std::byte>(reinterpret_cast<const std::byte*>(data.data()),
                                   data.size());
}

struct Writer {
  std::vector<std::uint8_t> out;

  void u8(std::uint8_t value) { out.push_back(value); }

  void raw(const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), p, p + size);
  }

  void text(std::string_view value) { raw(value.data(), value.size()); }

  void be16(std::uint16_t value) {
    u8(static_cast<std::uint8_t>(value >> 8));
    u8(static_cast<std::uint8_t>(value & 0xFF));
  }

  void be32(std::uint32_t value) {
    u8(static_cast<std::uint8_t>(value >> 24));
    u8(static_cast<std::uint8_t>(value >> 16));
    u8(static_cast<std::uint8_t>(value >> 8));
    u8(static_cast<std::uint8_t>(value & 0xFF));
  }

  void be64(std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      u8(static_cast<std::uint8_t>((value >> shift) & 0xFF));
    }
  }

  void write_int(std::int32_t value) {
    if (value >= -16 && value <= 47) {
      u8(static_cast<std::uint8_t>(0x90 + value));
    } else if (value >= -2048 && value <= 2047) {
      u8(static_cast<std::uint8_t>(0xC8 + (value >> 8)));
      u8(static_cast<std::uint8_t>(value & 0xFF));
    } else if (value >= -262144 && value <= 262143) {
      u8(static_cast<std::uint8_t>(0xD4 + (value >> 16)));
      u8(static_cast<std::uint8_t>((value >> 8) & 0xFF));
      u8(static_cast<std::uint8_t>(value & 0xFF));
    } else {
      u8('I');
      be32(static_cast<std::uint32_t>(value));
    }
  }

  void write_long(std::int64_t value) {
    if (value >= -8 && value <= 15) {
      u8(static_cast<std::uint8_t>(0xE0 + value));
    } else if (value >= -2048 && value <= 2047) {
      u8(static_cast<std::uint8_t>(0xF8 + (value >> 8)));
      u8(static_cast<std::uint8_t>(value & 0xFF));
    } else if (value >= -262144 && value <= 262143) {
      u8(static_cast<std::uint8_t>(0x3C + (value >> 16)));
      u8(static_cast<std::uint8_t>((value >> 8) & 0xFF));
      u8(static_cast<std::uint8_t>(value & 0xFF));
    } else if (value >= std::numeric_limits<std::int32_t>::min() &&
               value <= std::numeric_limits<std::int32_t>::max()) {
      u8(0x59);
      be32(static_cast<std::uint32_t>(static_cast<std::int32_t>(value)));
    } else {
      u8('L');
      be64(static_cast<std::uint64_t>(value));
    }
  }

  void write_string_compact(std::string_view value) {
    const std::size_t length = value.size();
    if (length <= 0x1F) {
      u8(static_cast<std::uint8_t>(length));
    } else {
      u8(static_cast<std::uint8_t>(0x30 | ((length >> 8) & 0x03)));
      u8(static_cast<std::uint8_t>(length & 0xFF));
    }
    text(value);
  }

  void write_binary_compact(const std::vector<std::uint8_t>& value) {
    if (value.size() <= 0x0F) {
      u8(static_cast<std::uint8_t>(0x20 + value.size()));
    } else {
      u8(static_cast<std::uint8_t>(0x34 | ((value.size() >> 8) & 0x03)));
      u8(static_cast<std::uint8_t>(value.size() & 0xFF));
    }
    raw(value.data(), value.size());
  }

  void write_ref(std::uint32_t index) {
    u8('Q');
    write_int(static_cast<std::int32_t>(index));
  }
};

struct Part {
  std::string bytes;
  std::uint32_t units;
};

std::vector<Part> utf8_parts(std::string_view value) {
  std::vector<Part> parts;
  std::size_t i = 0;
  while (i < value.size()) {
    const auto byte = static_cast<std::uint8_t>(value[i]);
    std::size_t length = 1;
    std::uint32_t codepoint = byte;
    if (byte < 0x80) {
      length = 1;
    } else if ((byte & 0xE0) == 0xC0) {
      length = 2;
      codepoint = byte & 0x1F;
    } else if ((byte & 0xF0) == 0xE0) {
      length = 3;
      codepoint = byte & 0x0F;
    } else if ((byte & 0xF8) == 0xF0) {
      length = 4;
      codepoint = byte & 0x07;
    } else {
      std::fprintf(stderr, "invalid test UTF-8 at %zu\n", i);
      std::abort();
    }
    for (std::size_t j = 1; j < length; ++j) {
      codepoint = (codepoint << 6) | (static_cast<std::uint8_t>(value[i + j]) & 0x3F);
    }
    parts.push_back({std::string(value.substr(i, length)), codepoint <= 0xFFFF ? 1U : 2U});
    i += length;
  }
  return parts;
}

void write_chunked_string(Writer& writer, std::string_view value, std::uint32_t max_units) {
  const std::vector<Part> parts = utf8_parts(value);
  std::vector<std::vector<Part>> groups;
  std::vector<Part> current;
  std::uint32_t current_units = 0;
  for (const Part& part : parts) {
    if (!current.empty() && current_units + part.units > max_units) {
      groups.push_back(std::move(current));
      current.clear();
      current_units = 0;
    }
    current.push_back(part);
    current_units += part.units;
  }
  if (!current.empty()) groups.push_back(std::move(current));

  for (std::size_t group = 0; group < groups.size(); ++group) {
    std::string data;
    std::uint32_t units = 0;
    for (const Part& part : groups[group]) {
      data += part.bytes;
      units += part.units;
    }
    writer.u8(group + 1 == groups.size() ? 'S' : 'R');
    writer.be16(static_cast<std::uint16_t>(units));
    writer.text(data);
  }
}

void write_chunked_binary(Writer& writer, const std::vector<std::uint8_t>& value,
                          std::size_t chunk_size) {
  for (std::size_t offset = 0; offset < value.size(); offset += chunk_size) {
    const std::size_t length = std::min(chunk_size, value.size() - offset);
    const bool final_chunk = offset + length == value.size();
    writer.u8(final_chunk ? 'B' : 'A');
    writer.be16(static_cast<std::uint16_t>(length));
    writer.raw(value.data() + offset, length);
  }
}

struct RecordedEvent {
  EventKind kind = EventKind::Null;
  std::uint64_t start = 0;
  std::uint64_t end = 0;
  std::uint64_t data_offset = 0;
  std::uint32_t class_id = 0;
  std::uint32_t ref_id = 0;
  std::uint32_t length = 0;
  std::uint32_t chunk_index = 0;
  std::int64_t integer = 0;
  double real = 0.0;
  bool flag = false;
  bool variable = false;
  bool final_chunk = false;
  std::string text;
  std::vector<std::uint8_t> data;
  std::vector<std::string> fields;
};

struct TraceSink : EventSink {
  std::vector<RecordedEvent> events;

  void on_event(const Event& event) override {
    RecordedEvent record;
    record.kind = event.kind;
    record.start = event.start;
    record.end = event.end;
    record.data_offset = event.data_offset;
    record.class_id = event.class_id;
    record.ref_id = event.ref_id;
    record.length = event.length;
    record.chunk_index = event.chunk_index;
    record.integer = event.integer;
    record.real = event.real;
    record.flag = event.flag;
    record.variable = event.variable;
    record.final_chunk = event.final_chunk;
    record.text = std::string(event.text);
    record.data.reserve(event.data.size());
    for (const std::byte value : event.data) {
      record.data.push_back(static_cast<std::uint8_t>(value));
    }
    record.fields.reserve(event.field_names.size());
    for (std::string_view name : event.field_names) record.fields.emplace_back(name);
    events.push_back(std::move(record));
  }
};

bool same_double(double left, double right) {
  return std::bit_cast<std::uint64_t>(left) == std::bit_cast<std::uint64_t>(right);
}

bool same_record(const RecordedEvent& left, const RecordedEvent& right) {
  return left.kind == right.kind && left.start == right.start && left.end == right.end &&
         left.data_offset == right.data_offset && left.class_id == right.class_id &&
         left.ref_id == right.ref_id && left.length == right.length &&
         left.chunk_index == right.chunk_index && left.integer == right.integer &&
         same_double(left.real, right.real) && left.flag == right.flag &&
         left.variable == right.variable && left.final_chunk == right.final_chunk &&
         left.text == right.text && left.data == right.data && left.fields == right.fields;
}

void print_trace(const std::vector<RecordedEvent>& trace) {
  for (const RecordedEvent& event : trace) {
    std::fprintf(stderr, "  %s @%llu..%llu", event_kind_name(event.kind),
                 static_cast<unsigned long long>(event.start),
                 static_cast<unsigned long long>(event.end));
    if (!event.text.empty()) std::fprintf(stderr, " text=%s", event.text.c_str());
    if (!event.data.empty()) std::fprintf(stderr, " bytes=%zu", event.data.size());
    std::fputc('\n', stderr);
  }
}

std::vector<RecordedEvent> trace_whole(const std::vector<std::uint8_t>& input,
                                       const Options& options = {}) {
  TraceSink sink;
  StreamParser parser(sink, options);
  const FeedStatus feed_status = parser.feed(bytes_span(input));
  if (feed_status == FeedStatus::Error || !parser.finish()) {
    const Error& error = parser.error();
    std::fprintf(stderr, "whole parse failed: %s @%llu: %s\n",
                 error_code_name(error.code),
                 static_cast<unsigned long long>(error.offset), error.message.c_str());
    print_trace(sink.events);
    std::abort();
  }
  return std::move(sink.events);
}

std::vector<RecordedEvent> trace_bytewise(const std::vector<std::uint8_t>& input,
                                          const Options& options = {}) {
  TraceSink sink;
  StreamParser parser(sink, options);
  for (std::uint8_t byte : input) {
    const std::byte value = static_cast<std::byte>(byte);
    if (parser.feed(&value, 1) == FeedStatus::Error) {
      const Error& error = parser.error();
      std::fprintf(stderr, "bytewise feed failed: %s @%llu: %s\n",
                  error_code_name(error.code),
                  static_cast<unsigned long long>(error.offset), error.message.c_str());
      print_trace(sink.events);
      std::abort();
    }
  }
  if (!parser.finish()) {
    const Error& error = parser.error();
    std::fprintf(stderr, "bytewise finish failed: %s @%llu: %s\n",
                 error_code_name(error.code),
                 static_cast<unsigned long long>(error.offset), error.message.c_str());
    print_trace(sink.events);
    std::abort();
  }
  return std::move(sink.events);
}

std::vector<RecordedEvent> trace_chunked(const std::vector<std::uint8_t>& input,
                                         const std::vector<std::size_t>& sizes,
                                         const Options& options = {}) {
  TraceSink sink;
  StreamParser parser(sink, options);
  std::size_t offset = 0;
  std::size_t size_index = 0;
  while (offset < input.size()) {
    const std::size_t chunk = std::min(sizes[size_index % sizes.size()], input.size() - offset);
    const std::byte* data = reinterpret_cast<const std::byte*>(input.data() + offset);
    if (parser.feed(data, chunk) == FeedStatus::Error) {
      const Error& error = parser.error();
      std::fprintf(stderr, "chunked feed failed at %zu: %s @%llu: %s\n", offset,
                  error_code_name(error.code),
                  static_cast<unsigned long long>(error.offset), error.message.c_str());
      std::abort();
    }
    offset += chunk;
    ++size_index;
  }
  if (!parser.finish()) {
    const Error& error = parser.error();
    std::fprintf(stderr, "chunked finish failed: %s @%llu: %s\n",
                 error_code_name(error.code),
                 static_cast<unsigned long long>(error.offset), error.message.c_str());
    std::abort();
  }
  return std::move(sink.events);
}

void assert_traces_equal(const std::vector<RecordedEvent>& expected,
                         const std::vector<RecordedEvent>& actual,
                         const char* label) {
  if (expected.size() != actual.size()) {
    std::fprintf(stderr, "trace size mismatch for %s: expected %zu actual %zu\n", label,
                 expected.size(), actual.size());
    print_trace(expected);
    std::fprintf(stderr, "--- actual ---\n");
    print_trace(actual);
    ++g_failures;
    return;
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (!same_record(expected[i], actual[i])) {
      std::fprintf(stderr, "trace mismatch for %s at event %zu\n", label, i);
      std::fprintf(stderr, "expected: ");
      print_trace({expected[i]});
      std::fprintf(stderr, "actual:   ");
      print_trace({actual[i]});
      ++g_failures;
      return;
    }
  }
}

Error parse_expect_error(const std::vector<std::uint8_t>& input,
                         const Options& options = {}) {
  TraceSink sink;
  StreamParser parser(sink, options);
  parser.feed(bytes_span(input));
  if (!parser.failed()) parser.finish();
  return parser.error();
}

void test_scalar_wire_vectors() {
  struct Case {
    std::vector<std::uint8_t> bytes;
    EventKind kind;
    std::int64_t integer = 0;
    double real = 0.0;
    bool compare_real = false;
    std::string text{};
  };

  std::vector<Case> cases = {
      {{'N'}, EventKind::Null},
      {{'T'}, EventKind::True},
      {{'F'}, EventKind::False},
      {{0x90}, EventKind::Int, 0},
      {{0x80}, EventKind::Int, -16},
      {{0xBF}, EventKind::Int, 47},
      {{0xC7, 0xEF}, EventKind::Int, -17},
      {{0xC0, 0x00}, EventKind::Int, -2048},
      {{0xCF, 0xFF}, EventKind::Int, 2047},
      {{0xD0, 0x00, 0x00}, EventKind::Int, -262144},
      {{0xD7, 0xFF, 0xFF}, EventKind::Int, 262143},
      {{'I', 0x00, 0x00, 0x00, 0x2C}, EventKind::Int, 44},
      {{0xE0}, EventKind::Long, 0},
      {{0xD8}, EventKind::Long, -8},
      {{0xEF}, EventKind::Long, 15},
      {{0xF0, 0x00}, EventKind::Long, -2048},
      {{0xFF, 0xFF}, EventKind::Long, 2047},
      {{0x38, 0x00, 0x00}, EventKind::Long, -262144},
      {{0x3F, 0xFF, 0xFF}, EventKind::Long, 262143},
      {{0x59, 0xFF, 0xFF, 0xFF, 0xFF}, EventKind::Long, -1},
      {{'L', 0x00, 0x00, 0x01, 0x1F, 0x71, 0xFB, 0x04, 0xCB}, EventKind::Long,
       1234567890123LL},
      {{0x5B}, EventKind::Double, 0, 0.0, true},
      {{0x5C}, EventKind::Double, 0, 1.0, true},
      {{0x5D, 0xFF}, EventKind::Double, 0, -1.0, true},
      {{0x5E, 0x00, 0xFF}, EventKind::Double, 0, 255.0, true},
      {{0x5F, 0x00, 0x09, 0xC4}, EventKind::Double, 0, 2.5, true},
      {{0x03, 0xE8, 0xB7, 0xAF}, EventKind::String, 0, 0.0, false, "路"},
      {{0x23, 0x01, 0x02, 0x03}, EventKind::Binary},
      {{0x37, 0xFF}, EventKind::Binary},  // length 1023 with absent data is tested below?
  };

  for (const Case& test_case : cases) {
    if (test_case.bytes.size() == 2 && test_case.bytes[0] == 0x37) continue;
    TraceSink sink;
    StreamParser parser(sink);
    const bool ok = parser.feed(bytes_span(test_case.bytes)) == FeedStatus::Ok &&
                    parser.finish();
    if (!ok) {
      CHECK(false);
      std::fprintf(stderr, "scalar case failed for bytes:");
      for (auto b : test_case.bytes) std::fprintf(stderr, " %02x", b);
      std::fprintf(stderr, " -> %s @%llu\n", error_code_name(parser.error().code),
                   (unsigned long long)parser.error().offset);
      continue;
    }
    CHECK_EQ(sink.events.size(), 1U);
    if (!sink.events.empty()) {
      const RecordedEvent& event = sink.events[0];
      CHECK_EQ(event.kind, test_case.kind);
      CHECK_EQ(event.start, 0ULL);
      CHECK_EQ(event.end, static_cast<std::uint64_t>(test_case.bytes.size()));
      if (test_case.kind == EventKind::Int || test_case.kind == EventKind::Long ||
          test_case.kind == EventKind::Date) {
        if (event.integer != test_case.integer) {
          std::fprintf(stderr, "integer mismatch for bytes:");
          for (std::uint8_t byte : test_case.bytes) std::fprintf(stderr, " %02x", byte);
          std::fprintf(stderr, " expected %lld actual %lld\n",
                       static_cast<long long>(test_case.integer),
                       static_cast<long long>(event.integer));
          ++g_failures;
        }
      }
      if (test_case.compare_real) CHECK(same_double(event.real, test_case.real));
      if (!test_case.text.empty()) CHECK_EQ(event.text, test_case.text);
    }
  }

  std::vector<std::uint8_t> long_string(2 + 1023, 0x61);
  long_string[0] = 0x33;
  long_string[1] = 0xFF;
  TraceSink sink;
  StreamParser parser(sink);
  CHECK(parser.feed(bytes_span(long_string)) == FeedStatus::Ok);
  CHECK(parser.finish());
  CHECK_EQ(sink.events.size(), 1U);
  CHECK_EQ(sink.events[0].kind, EventKind::String);
  CHECK_EQ(sink.events[0].data.size(), 1023U);

  Writer double_writer;
  double_writer.u8('D');
  double_writer.be64(std::bit_cast<std::uint64_t>(3.141592653589793));
  TraceSink double_sink;
  StreamParser double_parser(double_sink);
  CHECK(double_parser.feed(bytes_span(double_writer.out)) == FeedStatus::Ok);
  CHECK(double_parser.finish());
  CHECK_EQ(double_sink.events.size(), 1U);
  CHECK(same_double(double_sink.events[0].real, 3.141592653589793));
}

void test_chunk_boundaries() {
  {
    Writer writer;
    writer.u8('S');
    writer.be16(5);
    writer.text("hello");
    const auto trace = trace_whole(writer.out);
    CHECK_EQ(trace.size(), 1U);
    CHECK_EQ(trace[0].kind, EventKind::StringChunk);
    CHECK_EQ(trace[0].length, 5U);
    CHECK(trace[0].final_chunk);
    CHECK_EQ(trace[0].data_offset, 3ULL);
    CHECK_EQ(trace[0].data, std::vector<std::uint8_t>({'h', 'e', 'l', 'l', 'o'}));
    assert_traces_equal(trace, trace_bytewise(writer.out), "single S bytewise");
  }

  {
    Writer writer;
    writer.u8('R');
    writer.be16(1);
    writer.text("\xC3\xA9");  // U+00E9: one UTF-16 code unit, two UTF-8 bytes.
    writer.u8('S');
    writer.be16(1);
    writer.text("a");
    const auto whole = trace_whole(writer.out);
    const auto bytewise = trace_bytewise(writer.out);
    assert_traces_equal(whole, bytewise, "R/S multibyte bytewise");
    CHECK_EQ(whole.size(), 2U);
    CHECK(!whole[0].final_chunk);
    CHECK_EQ(whole[0].length, 1U);
    const std::vector<std::uint8_t> expected_utf8 = {0xC3, 0xA9};
    CHECK_EQ(whole[0].data, expected_utf8);
    CHECK(whole[1].final_chunk);
  }

  {
    Writer writer;
    writer.u8('S');
    writer.be16(2);
    writer.text("\xF0\x9F\x98\x80");  // U+1F600: two UTF-16 code units.
    const auto trace = trace_whole(writer.out);
    CHECK_EQ(trace.size(), 1U);
    CHECK_EQ(trace[0].length, 2U);
    CHECK_EQ(trace[0].data.size(), 4U);
    assert_traces_equal(trace, trace_bytewise(writer.out), "emoji S bytewise");
  }

  {
    Writer writer;
    writer.u8('A');
    writer.be16(3);
    writer.text("abc");
    writer.u8('B');
    writer.be16(2);
    writer.text("de");
    const auto whole = trace_whole(writer.out);
    const auto bytewise = trace_bytewise(writer.out);
    assert_traces_equal(whole, bytewise, "A/B bytewise");
    CHECK_EQ(whole.size(), 2U);
    CHECK_EQ(whole[0].kind, EventKind::BinaryChunk);
    CHECK(!whole[0].final_chunk);
    CHECK(whole[1].final_chunk);
    const std::vector<std::uint8_t> expected_de = {'d', 'e'};
    CHECK_EQ(whole[1].data, expected_de);
  }
}

void test_zero_length_containers() {
  {
    const std::vector<std::uint8_t> input = {0x78};
    const auto whole = trace_whole(input);
    const auto bytewise = trace_bytewise(input);
    assert_traces_equal(whole, bytewise, "empty fixed untyped list");
    CHECK_EQ(whole.size(), 2U);
    CHECK_EQ(whole[0].kind, EventKind::ListBegin);
    CHECK_EQ(whole[0].length, 0U);
    CHECK_EQ(whole[1].kind, EventKind::ListEnd);
    CHECK_EQ(whole[1].start, 1ULL);
    CHECK_EQ(whole[1].end, 1ULL);
  }

  {
    Writer writer;
    writer.u8(0x70);
    writer.write_string_compact("Empty");
    const auto whole = trace_whole(writer.out);
    assert_traces_equal(whole, trace_bytewise(writer.out), "empty typed direct list");
    CHECK_EQ(whole.size(), 2U);
    CHECK_EQ(whole[0].kind, EventKind::ListBegin);
    CHECK_EQ(whole[0].variable, false);
    CHECK_EQ(whole[0].text, "Empty");
    CHECK_EQ(whole[1].kind, EventKind::ListEnd);
  }

  {
    Writer writer;
    writer.u8('V');
    writer.write_string_compact("Empty");
    writer.write_int(0);
    const auto whole = trace_whole(writer.out);
    assert_traces_equal(whole, trace_bytewise(writer.out), "empty V fixed list");
    CHECK_EQ(whole.size(), 2U);
    CHECK_EQ(whole[0].kind, EventKind::ListBegin);
    CHECK_EQ(whole[0].length, 0U);
    CHECK_EQ(whole[1].kind, EventKind::ListEnd);
  }

  {
    Writer writer;
    writer.u8('C');
    writer.write_string_compact("EmptyObject");
    writer.write_int(0);
    writer.u8(0x60);
    const auto whole = trace_whole(writer.out);
    assert_traces_equal(whole, trace_bytewise(writer.out), "zero-field compact object");
    CHECK_EQ(whole.size(), 3U);
    CHECK_EQ(whole[0].kind, EventKind::ClassDefinition);
    CHECK_EQ(whole[0].length, 0U);
    CHECK_EQ(whole[1].kind, EventKind::ObjectBegin);
    CHECK_EQ(whole[1].class_id, 0U);
    CHECK_EQ(whole[1].length, 0U);
    CHECK_EQ(whole[2].kind, EventKind::ObjectEnd);
    CHECK_EQ(whole[2].ref_id, whole[1].ref_id);
  }

  {
    Writer writer;
    writer.u8('C');
    writer.write_string_compact("EmptyObject");
    writer.write_int(0);
    writer.u8('O');
    writer.write_int(0);
    const auto whole = trace_whole(writer.out);
    assert_traces_equal(whole, trace_bytewise(writer.out), "zero-field O object");
    CHECK_EQ(whole.size(), 3U);
    CHECK_EQ(whole[1].kind, EventKind::ObjectBegin);
    CHECK_EQ(whole[2].kind, EventKind::ObjectEnd);
  }
}

std::vector<std::uint8_t> build_complex_stream() {
  Writer writer;

  writer.u8(0x57);  // Root variable untyped list: reference 0.

  // Every compact scalar family, as root children.
  writer.write_int(-16);
  writer.write_int(47);
  writer.write_int(-17);
  writer.write_int(2047);
  writer.write_int(-262144);
  writer.write_int(262143);
  writer.write_int(2147483647);
  writer.write_long(-8);
  writer.write_long(15);
  writer.write_long(-2048);
  writer.write_long(2047);
  writer.write_long(-262144);
  writer.write_long(262143);
  writer.write_long(2147483648LL);
  writer.u8(0x5B);
  writer.u8(0x5F);  // compact double mill: 2500 / 1000 = 2.5
  writer.u8(0x00);
  writer.u8(0x09);
  writer.u8(0xC4);
  writer.u8('J'); writer.be64(1267862431000ULL);
  writer.write_string_compact("compact-ascii");
  writer.write_string_compact("路由");
  write_chunked_string(writer, "Hello 路由π😀 end", 3);
  writer.write_binary_compact({0x00, 0x01, 0x02, 0xFF});
  write_chunked_binary(writer, {10, 20, 30, 40, 50, 60, 70, 80}, 3);

  // Child fixed untyped list with two ints: reference 1.
  writer.u8(0x7A);  // tag 0x78 + length 2.
  writer.write_int(1);
  writer.write_int(2);
  writer.write_ref(1);  // Back-reference to that list.

  // Typed variable map: reference 2.
  writer.u8('M');
  writer.write_string_compact("feature.Map");
  writer.write_string_compact("alpha");
  writer.write_int(123);
  writer.write_string_compact("beta");
  writer.u8(0x5C);  // 1.0
  writer.u8('Z');

  // Class definition id 0, followed by compact object class ref 0: object ref 3.
  writer.u8('C');
  writer.write_string_compact("Route");
  writer.write_int(3);
  writer.write_string_compact("id");
  writer.write_string_compact("tags");
  writer.write_string_compact("score");
  writer.u8(0x60);
  writer.write_long(42);
  write_chunked_string(writer, "route-π-😀", 2);
  writer.u8(0x5D); writer.u8(0x2A);  // double 42.0

  // Second instance of class 0 via O + class integer: object ref 4.
  writer.u8('O');
  writer.write_int(0);
  writer.write_long(43);
  writer.write_string_compact("ok");
  writer.u8(0x5B);

  writer.write_ref(3);  // Reference first Route object.

  // Self-referential variable list: reference 5; its first child is Q 5.
  writer.u8(0x57);
  writer.write_ref(5);
  writer.u8('Z');
  writer.write_ref(5);

  writer.u8('Z');  // Close root list.
  return std::move(writer.out);
}

void test_complex_fragment_equivalence() {
  const std::vector<std::uint8_t> input = build_complex_stream();
  const auto whole = trace_whole(input);
  const auto bytewise = trace_bytewise(input);
  assert_traces_equal(whole, bytewise, "complex bytewise");

  const std::vector<std::size_t> fixed_sizes = {1, 2, 3, 5, 7, 13, 64, 127};
  assert_traces_equal(whole, trace_chunked(input, fixed_sizes), "complex fixed chunks");

  std::mt19937 rng(20261211);
  for (int seed = 0; seed < 32; ++seed) {
    std::vector<std::size_t> sizes;
    for (int i = 0; i < 16; ++i) sizes.push_back(1 + rng() % 129);
    const auto chunked = trace_chunked(input, sizes);
    char label[64];
    std::snprintf(label, sizeof(label), "random chunks seed %d", seed);
    assert_traces_equal(whole, chunked, label);
  }

  // Every possible one-byte cut must preserve offsets and values.
  for (std::size_t cut = 1; cut < input.size(); ++cut) {
    std::vector<std::size_t> sizes = {cut, input.size() - cut};
    const auto cut_trace = trace_chunked(input, sizes);
    assert_traces_equal(whole, cut_trace, "two-chunk cut");
    if (g_failures > 10) break;
  }

  CHECK(whole.size() > 50U);
  bool saw_class = false, saw_object = false, saw_ref = false, saw_chunks = false;
  for (const RecordedEvent& event : whole) {
    saw_class |= event.kind == EventKind::ClassDefinition;
    saw_object |= event.kind == EventKind::ObjectBegin;
    saw_ref |= event.kind == EventKind::Reference;
    saw_chunks |= event.kind == EventKind::StringChunk || event.kind == EventKind::BinaryChunk;
  }
  CHECK(saw_class);
  CHECK(saw_object);
  CHECK(saw_ref);
  CHECK(saw_chunks);
}

void test_error_reports() {
  struct ErrorCase {
    std::vector<std::uint8_t> bytes;
    ErrorCode code;
    std::uint64_t offset;
    Options options{};
  };

  Options low_depth;
  low_depth.max_depth = 4;
  std::vector<std::uint8_t> deep;
  for (int i = 0; i < 10; ++i) deep.push_back(0x57);

  std::vector<ErrorCase> cases = {
      {{0x40}, ErrorCode::IllegalTag, 0},
      {{'Z'}, ErrorCode::UnexpectedEndMarker, 0},
      {{'Q', 0x91}, ErrorCode::ReferenceOutOfRange, 0},
      {{'O', 0x90}, ErrorCode::ClassReferenceOutOfRange, 0},
      {{0x60}, ErrorCode::ClassReferenceOutOfRange, 0},
      {{0x02, 0xFF, 0xFE}, ErrorCode::InvalidUtf8, 1},
      {{'R', 0x00, 0x05, 'h', 'e', 'l', 'l', 'o'}, ErrorCode::UnterminatedChunk, 0},
      {{'A', 0x00, 0x03, 'a', 'b', 'c'}, ErrorCode::UnterminatedChunk, 0},
      {{'I', 0x00, 0x00}, ErrorCode::Truncated, 3},
      {{'S', 0x00, 0x05, 'a', 'b'}, ErrorCode::Truncated, 5},
      {{'R', 0x00, 0x00, 'N'}, ErrorCode::InvalidChunkSequence, 3},
      {{'M', 0x01, 't', 0x01, 'k', 'Z'}, ErrorCode::InvalidEncoding, 5},
      {deep, ErrorCode::NestingLimit, 4, low_depth},
  };

  for (const ErrorCase& test_case : cases) {
    const Error error = parse_expect_error(test_case.bytes, test_case.options);
    CHECK(error.code != ErrorCode::Ok);
    if (error.code != test_case.code) {
      std::fprintf(stderr, "error code mismatch: expected %s got %s (%s @%llu)\n",
                  error_code_name(test_case.code), error_code_name(error.code),
                  error.message.c_str(),
                  static_cast<unsigned long long>(error.offset));
      ++g_failures;
    }
    if (error.offset != test_case.offset) {
      std::fprintf(stderr, "error offset mismatch: expected %llu got %llu code=%s message=%s\n",
                   static_cast<unsigned long long>(test_case.offset),
                   static_cast<unsigned long long>(error.offset),
                   error_code_name(error.code), error.message.c_str());
      ++g_failures;
    }
  }
}

void test_prefixes_are_safe() {
  const std::vector<std::uint8_t> input = build_complex_stream();
  for (std::size_t length = 1; length < input.size(); ++length) {
    std::vector<std::uint8_t> prefix(input.begin(), input.begin() + length);
    TraceSink sink;
    StreamParser parser(sink);
    for (std::uint8_t byte : prefix) {
      const std::byte value = static_cast<std::byte>(byte);
      parser.feed(&value, 1);
    }
    parser.finish();
    if (!parser.failed()) {
      std::fprintf(stderr, "prefix %zu unexpectedly parsed as complete\n", length);
      ++g_failures;
    } else if (parser.error().offset > length) {
      std::fprintf(stderr, "error offset %llu beyond prefix %zu\n",
                   static_cast<unsigned long long>(parser.error().offset), length);
      ++g_failures;
    }
  }
}

}  // namespace

int main() {
  test_scalar_wire_vectors();
  test_chunk_boundaries();
  test_zero_length_containers();
  test_complex_fragment_equivalence();
  test_error_reports();
  test_prefixes_are_safe();

  if (g_failures == 0) {
    std::printf("hessian2 tests passed\n");
    return 0;
  }
  std::fprintf(stderr, "hessian2 tests failed: %d check failures\n", g_failures);
  return 1;
}
