#include "arrow_ipc/stream_parser.hpp"
#include "arrow_fixture_writer.hpp"
#include "arrow_metadata.hpp"

#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace gsb::arrow_ipc::test {

namespace {

using RecordedBatch = RecordingSink::RecordedBatch;

struct TestFailure : std::runtime_error {
  explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

#define REQUIRE(condition)                                                         \
  do {                                                                             \
    if (!(condition)) {                                                            \
      throw TestFailure(std::string("REQUIRE failed: ") + #condition + " at " +    \
                         __FILE__ + ":" + std::to_string(__LINE__));               \
    }                                                                              \
  } while (0)

#define REQUIRE_EQ(actual, expected)                                               \
  do {                                                                             \
    const auto& actual_value = (actual);                                           \
    const auto& expected_value = (expected);                                       \
    if (!(actual_value == expected_value)) {                                      \
      throw TestFailure(std::string("REQUIRE_EQ failed: ") + #actual + " == " +     \
                         #expected + " at " + __FILE__ + ":" +                       \
                         std::to_string(__LINE__));                                \
    }                                                                              \
  } while (0)

std::span<const std::byte> as_bytes(const std::vector<std::uint8_t>& bytes) {
  return std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(bytes.data()), bytes.size());
}

std::vector<std::uint8_t> le_i32(std::initializer_list<std::int32_t> values) {
  std::vector<std::uint8_t> result;
  result.reserve(values.size() * 4);
  for (std::int32_t value : values) {
    const auto raw = static_cast<std::uint32_t>(value);
    for (int i = 0; i < 4; ++i) {
      result.push_back(static_cast<std::uint8_t>((raw >> (8 * i)) & 0xffU));
    }
  }
  return result;
}

std::vector<std::uint8_t> le_i64(std::initializer_list<std::int64_t> values) {
  std::vector<std::uint8_t> result;
  result.reserve(values.size() * 8);
  for (std::int64_t value : values) {
    const auto raw = static_cast<std::uint64_t>(value);
    for (int i = 0; i < 8; ++i) {
      result.push_back(static_cast<std::uint8_t>((raw >> (8 * i)) & 0xffU));
    }
  }
  return result;
}

struct StringParts {
  std::vector<std::uint8_t> offsets;
  std::vector<std::uint8_t> values;
};

StringParts encode_strings(const std::vector<std::string>& values) {
  StringParts result;
  std::uint32_t offset = 0;
  auto append_offset = [&](std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      result.offsets.push_back(
          static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
  };
  append_offset(0);
  for (const std::string& value : values) {
    result.values.insert(result.values.end(), value.data(),
                         value.data() + value.size());
    offset += static_cast<std::uint32_t>(value.size());
    append_offset(offset);
  }
  return result;
}

std::string dictionary_string(const DictionarySnapshot& dictionary,
                              std::int64_t index) {
  REQUIRE(dictionary.offset_width == 4);
  const auto* offset_bytes =
      reinterpret_cast<const std::uint8_t*>(dictionary.offsets.data());
  const std::size_t offset_position = static_cast<std::size_t>(index) * 4;
  const std::uint32_t start =
      static_cast<std::uint32_t>(offset_bytes[offset_position]) |
      (static_cast<std::uint32_t>(offset_bytes[offset_position + 1]) << 8) |
      (static_cast<std::uint32_t>(offset_bytes[offset_position + 2]) << 16) |
      (static_cast<std::uint32_t>(offset_bytes[offset_position + 3]) << 24);
  const std::size_t next_position = offset_position + 4;
  const std::uint32_t end =
      static_cast<std::uint32_t>(offset_bytes[next_position]) |
      (static_cast<std::uint32_t>(offset_bytes[next_position + 1]) << 8) |
      (static_cast<std::uint32_t>(offset_bytes[next_position + 2]) << 16) |
      (static_cast<std::uint32_t>(offset_bytes[next_position + 3]) << 24);
  return std::string(
      reinterpret_cast<const char*>(dictionary.values.data()) + start,
      static_cast<std::size_t>(end - start));
}

class OrderRecordingSink final : public RecordingSink {
public:
  std::vector<std::string> order;

  void on_schema(const SchemaInfo& schema) override {
    order.emplace_back("schema");
    RecordingSink::on_schema(schema);
  }
  void on_record_batch(const RecordBatchInfo& batch) override {
    order.emplace_back("record_batch");
    RecordingSink::on_record_batch(batch);
  }
  void on_dictionary_batch(const DictionaryEvent& dictionary) override {
    order.emplace_back("dictionary_batch");
    RecordingSink::on_dictionary_batch(dictionary);
  }
  void on_stream_end(const StreamEndInfo& end) override {
    order.emplace_back("stream_end");
    RecordingSink::on_stream_end(end);
  }
};

struct RunResult {
  bool ok = false;
  OrderRecordingSink sink;
  ParseError error;
};

RunResult run_stream(const std::vector<std::uint8_t>& bytes, int strategy,
                     std::uint64_t seed = 1, bool use_feed_byte = false,
                     ParserOptions options = {}) {
  RunResult result;
  StreamParser parser(&result.sink, options);

  bool feed_ok = true;
  if (use_feed_byte) {
    for (std::uint8_t value : bytes) {
      if (!parser.feed_byte(static_cast<std::byte>(value))) {
        feed_ok = false;
        result.error = parser.error();
        break;
      }
    }
  } else if (strategy < 0) {
    if (!parser.feed(as_bytes(bytes))) {
      feed_ok = false;
      result.error = parser.error();
    }
  } else {
    const std::vector<std::vector<std::byte>> chunks =
        split_stream(bytes, strategy, seed);
    for (const auto& chunk : chunks) {
      if (!parser.feed(chunk)) {
        feed_ok = false;
        result.error = parser.error();
        break;
      }
    }
  }

  if (feed_ok && !parser.finish()) {
    feed_ok = false;
    result.error = parser.error();
  }
  result.ok = feed_ok;
  return result;
}

std::string schema_key(const SchemaInfo& schema) {
  std::string key;
  for (const FieldSchema& field : schema.fields) {
    key += field.name;
    key += "|";
    key += std::to_string(static_cast<int>(field.type.kind));
    key += ":";
    key += std::to_string(field.type.bit_width);
    key += ":";
    key += field.nullable ? "n" : "x";
    key += "|dict=";
    if (field.dictionary_id.has_value()) {
      key += std::to_string(*field.dictionary_id);
      key += ":";
      key += std::to_string(field.dictionary_index_type.bit_width);
    } else {
      key += "-";
    }
    key += "|children=" + std::to_string(field.children.size()) + ";";
    key += schema_key(SchemaInfo{0, 0, 0, 0, field.children});
  }
  return key;
}

void compare_batch(const RecordedBatch& expected, const RecordedBatch& actual) {
  const RecordBatchInfo& a = expected.batch;
  const RecordBatchInfo& b = actual.batch;
  REQUIRE_EQ(b.frame_offset, a.frame_offset);
  REQUIRE_EQ(b.metadata_offset, a.metadata_offset);
  REQUIRE_EQ(b.body_offset, a.body_offset);
  REQUIRE_EQ(b.body_length, a.body_length);
  REQUIRE_EQ(b.row_count, a.row_count);
  REQUIRE_EQ(b.nodes.size(), a.nodes.size());
  for (std::size_t i = 0; i < a.nodes.size(); ++i) {
    REQUIRE_EQ(b.nodes[i].length, a.nodes[i].length);
    REQUIRE_EQ(b.nodes[i].null_count, a.nodes[i].null_count);
  }
  REQUIRE_EQ(b.buffers.size(), a.buffers.size());
  REQUIRE_EQ(b.buffer_views.size(), a.buffer_views.size());
  REQUIRE_EQ(actual.body_copy, expected.body_copy);
  for (std::size_t i = 0; i < a.buffer_views.size(); ++i) {
    const BufferView& x = a.buffer_views[i];
    const BufferView& y = b.buffer_views[i];
    REQUIRE_EQ(y.index, x.index);
    REQUIRE_EQ(y.body_offset, x.body_offset);
    REQUIRE_EQ(y.stream_offset, x.stream_offset);
    REQUIRE_EQ(y.length, x.length);
    REQUIRE_EQ(actual.buffer_copies[i], expected.buffer_copies[i]);
  }
}

void compare_logs(const RecordingSink& expected,
                  const RecordingSink& actual) {
  REQUIRE_EQ(actual.schemas.size(), expected.schemas.size());
  for (std::size_t i = 0; i < expected.schemas.size(); ++i) {
    REQUIRE_EQ(schema_key(actual.schemas[i].schema),
               schema_key(expected.schemas[i].schema));
  }
  REQUIRE_EQ(actual.batches.size(), expected.batches.size());
  for (std::size_t i = 0; i < expected.batches.size(); ++i) {
    compare_batch(expected.batches[i], actual.batches[i]);
  }
  REQUIRE_EQ(actual.dictionaries.size(), expected.dictionaries.size());
  for (std::size_t i = 0; i < expected.dictionaries.size(); ++i) {
    const DictionaryEvent& a = expected.dictionaries[i].event;
    const DictionaryEvent& b = actual.dictionaries[i].event;
    REQUIRE_EQ(b.id, a.id);
    REQUIRE_EQ(b.is_delta, a.is_delta);
    RecordedBatch expected_batch;
    expected_batch.batch = a.batch;
    expected_batch.body_copy = expected.dictionaries[i].body_copy;
    expected_batch.buffer_copies = expected.dictionaries[i].buffer_copies;
    RecordedBatch actual_batch;
    actual_batch.batch = b.batch;
    actual_batch.body_copy = actual.dictionaries[i].body_copy;
    actual_batch.buffer_copies = actual.dictionaries[i].buffer_copies;
    compare_batch(expected_batch, actual_batch);
  }
  REQUIRE_EQ(actual.ends.size(), expected.ends.size());
  for (std::size_t i = 0; i < expected.ends.size(); ++i) {
    REQUIRE_EQ(actual.ends[i].end.offset, expected.ends[i].end.offset);
  }
}

ArrowStreamWriter make_rich_writer() {
  ArrowStreamWriter writer;
  const std::vector<FieldSpec> schema = {
      {"row_id", ArrowType::Int64, true},
      {"city", ArrowType::Utf8, true, std::optional<std::int64_t>{7}, false, 32,
       true},
      {"name", ArrowType::Utf8, true},
  };
  writer.write_schema(schema);

  const StringParts cities0 = encode_strings({"Beijing", "Shanghai"});
  BatchSpec dictionary0;
  dictionary0.row_count = 2;
  dictionary0.nodes = {{2, 0}};
  dictionary0.buffers = {{}, cities0.offsets, cities0.values};
  writer.write_dictionary_batch(7, false, dictionary0);

  const StringParts names0 = encode_strings({"alpha", "beta", "gamma"});
  BatchSpec batch0;
  batch0.row_count = 3;
  batch0.nodes = {{3, 0}, {3, 0}, {3, 0}};
  batch0.buffers = {
      {}, le_i64({10, 20, 30}),
      {}, le_i32({0, 1, 0}),
      {}, names0.offsets, names0.values};
  writer.write_record_batch(batch0);

  const StringParts cities1 = encode_strings({"Shenzhen", "Guangzhou"});
  BatchSpec dictionary1;
  dictionary1.row_count = 2;
  dictionary1.nodes = {{2, 0}};
  dictionary1.buffers = {{}, cities1.offsets, cities1.values};
  writer.write_dictionary_batch(7, true, dictionary1);

  const StringParts names1 = encode_strings({"delta-one", "delta-two", "delta-three"});
  BatchSpec batch1;
  batch1.row_count = 3;
  batch1.nodes = {{3, 0}, {3, 0}, {3, 0}};
  batch1.buffers = {
      {}, le_i64({31, 41, 51}),
      {}, le_i32({2, 3, 0}),
      {}, names1.offsets, names1.values};
  writer.write_record_batch(batch1);

  const StringParts cities2 = encode_strings({"Tokyo", "Osaka"});
  BatchSpec dictionary2;
  dictionary2.row_count = 2;
  dictionary2.nodes = {{2, 0}};
  dictionary2.buffers = {{}, cities2.offsets, cities2.values};
  writer.write_dictionary_batch(7, false, dictionary2);

  const StringParts names2 = encode_strings({"reset-a", "reset-b"});
  BatchSpec batch2;
  batch2.row_count = 2;
  batch2.nodes = {{2, 0}, {2, 0}, {2, 0}};
  batch2.buffers = {
      {}, le_i64({61, 71}),
      {}, le_i32({0, 1}),
      {}, names2.offsets, names2.values};
  writer.write_record_batch(batch2);

  writer.write_end();
  return writer;
}

ArrowStreamWriter make_simple_writer() {
  ArrowStreamWriter writer;
  writer.write_schema({{"id", ArrowType::Int64, true}});
  BatchSpec batch;
  batch.row_count = 4;
  batch.nodes = {{4, 0}};
  batch.buffers = {{}, le_i64({1, 2, 3, 4})};
  writer.write_record_batch(batch);
  writer.write_end();
  return writer;
}

void put_u64_le(std::vector<std::uint8_t>& bytes, std::size_t position,
                std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    bytes[position + i] =
        static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU);
  }
}

void test_eos_marker() {
  const std::vector<std::uint8_t> eos = {0xff, 0xff, 0xff, 0xff,
                                        0x00, 0x00, 0x00, 0x00};
  RunResult result = run_stream(eos, -1);
  REQUIRE(result.ok);
  REQUIRE_EQ(result.sink.ends.size(), 1U);
  REQUIRE_EQ(result.sink.ends[0].end.offset, 0U);

  const ArrowStreamWriter writer = make_simple_writer();
  RunResult full = run_stream(writer.bytes(), -1);
  REQUIRE(full.ok);
  REQUIRE_EQ(full.sink.ends.size(), 1U);
  REQUIRE_EQ(full.sink.ends[0].end.offset, writer.end_offset());
}

void test_rich_stream_split_equivalence() {
  const ArrowStreamWriter writer = make_rich_writer();
  const RunResult baseline = run_stream(writer.bytes(), -1);
  REQUIRE(baseline.ok);

  REQUIRE_EQ(baseline.sink.schemas.size(), 1U);
  const SchemaInfo& schema = baseline.sink.schemas[0].schema;
  REQUIRE_EQ(schema.fields.size(), 3U);
  REQUIRE_EQ(schema.fields[0].name, std::string("row_id"));
  REQUIRE_EQ(schema.fields[1].name, std::string("city"));
  REQUIRE(schema.fields[1].dictionary_id.has_value());
  REQUIRE_EQ(*schema.fields[1].dictionary_id, 7);
  REQUIRE_EQ(schema.fields[1].type.kind, TypeKind::utf8);
  REQUIRE_EQ(schema.fields[1].dictionary_index_type.bit_width, 32);

  REQUIRE_EQ(baseline.sink.dictionaries.size(), 3U);
  REQUIRE_EQ(baseline.sink.batches.size(), 3U);
  REQUIRE_EQ(baseline.sink.ends.size(), 1U);
  REQUIRE_EQ(baseline.sink.order,
             (std::vector<std::string>{"schema", "dictionary_batch",
                                       "record_batch",
                                       "dictionary_batch", "record_batch",
                                       "dictionary_batch", "record_batch",
                                       "stream_end"}));

  const auto& frames = writer.frames();
  REQUIRE_EQ(baseline.sink.schemas[0].schema.frame_offset,
             frames[0].frame_offset);
  REQUIRE_EQ(baseline.sink.schemas[0].schema.metadata_offset,
             frames[0].metadata_offset);

  const std::size_t dict_frame_indices[3] = {1, 3, 5};
  const std::size_t batch_frame_indices[3] = {2, 4, 6};
  for (std::size_t i = 0; i < 3; ++i) {
    const RecordBatchInfo& dict_batch =
        baseline.sink.dictionaries[i].event.batch;
    REQUIRE_EQ(dict_batch.frame_offset,
               frames[dict_frame_indices[i]].frame_offset);
    REQUIRE_EQ(dict_batch.metadata_offset,
               frames[dict_frame_indices[i]].metadata_offset);
    REQUIRE_EQ(dict_batch.body_offset,
               frames[dict_frame_indices[i]].body_offset);
    for (const BufferView& view : dict_batch.buffer_views) {
      REQUIRE_EQ(view.stream_offset, dict_batch.body_offset + view.body_offset);
    }

    const RecordBatchInfo& record_batch = baseline.sink.batches[i].batch;
    REQUIRE_EQ(record_batch.frame_offset,
               frames[batch_frame_indices[i]].frame_offset);
    REQUIRE_EQ(record_batch.body_offset,
               frames[batch_frame_indices[i]].body_offset);
    for (const BufferView& view : record_batch.buffer_views) {
      REQUIRE_EQ(view.stream_offset,
                 record_batch.body_offset + view.body_offset);
    }
  }

  const RunResult byte_api = run_stream(writer.bytes(), -1, 0, true);
  REQUIRE(byte_api.ok);
  REQUIRE_EQ(byte_api.sink.order, baseline.sink.order);
  compare_logs(baseline.sink, byte_api.sink);

  for (int strategy = 0; strategy <= 4; ++strategy) {
    const std::vector<std::uint64_t> seeds =
        strategy == 3 ? std::vector<std::uint64_t>{1, 2, 3, 4, 5, 99}
                      : std::vector<std::uint64_t>{1};
    for (std::uint64_t seed : seeds) {
      RunResult split = run_stream(writer.bytes(), strategy, seed);
      REQUIRE(split.ok);
      REQUIRE_EQ(split.sink.order, baseline.sink.order);
      compare_logs(baseline.sink, split.sink);
    }
  }
}

class DictionaryInspectSink final : public EventSink {
public:
  StreamParser* parser = nullptr;
  std::vector<std::pair<std::int64_t, DictionarySnapshot>> snapshots;

  void on_dictionary_batch(const DictionaryEvent& event) override {
    const DictionarySnapshot* current = parser->dictionaries().find(event.id);
    REQUIRE(current != nullptr);
    snapshots.emplace_back(event.id, *current);
  }
};

void test_dictionary_reset_and_delta_state() {
  const ArrowStreamWriter writer = make_rich_writer();
  DictionaryInspectSink sink;
  StreamParser parser(&sink);
  sink.parser = &parser;
  REQUIRE(parser.feed(as_bytes(writer.bytes())));
  REQUIRE(parser.finish());

  REQUIRE_EQ(sink.snapshots.size(), 3U);
  REQUIRE_EQ(sink.snapshots[0].first, 7);
  REQUIRE_EQ(sink.snapshots[0].second.length, 2);
  REQUIRE_EQ(dictionary_string(sink.snapshots[0].second, 0),
             std::string("Beijing"));
  REQUIRE_EQ(dictionary_string(sink.snapshots[0].second, 1),
             std::string("Shanghai"));

  REQUIRE_EQ(sink.snapshots[1].second.length, 4);
  REQUIRE_EQ(sink.snapshots[1].second.update_count, 2ULL);
  REQUIRE_EQ(dictionary_string(sink.snapshots[1].second, 2),
             std::string("Shenzhen"));
  REQUIRE_EQ(dictionary_string(sink.snapshots[1].second, 3),
             std::string("Guangzhou"));

  REQUIRE_EQ(sink.snapshots[2].second.length, 2);
  REQUIRE_EQ(sink.snapshots[2].second.update_count, 1ULL);
  REQUIRE_EQ(dictionary_string(sink.snapshots[2].second, 0),
             std::string("Tokyo"));
  REQUIRE_EQ(dictionary_string(sink.snapshots[2].second, 1),
             std::string("Osaka"));

  const DictionarySnapshot* final_dictionary = parser.dictionaries().find(7);
  REQUIRE(final_dictionary != nullptr);
  REQUIRE_EQ(final_dictionary->length, 2);
  REQUIRE_EQ(final_dictionary->values.size(), 10U);
}

void test_frame_violations_and_offsets() {
  const ArrowStreamWriter writer = make_simple_writer();
  const std::vector<std::uint8_t>& bytes = writer.bytes();
  const auto& schema_frame = writer.frames()[0];
  const auto& batch_frame = writer.frames()[1];

  {
    std::vector<std::uint8_t> bad = bytes;
    bad[0] = 0x00;
    RunResult result = run_stream(bad, -1);
    REQUIRE(!result.ok);
    REQUIRE_EQ(result.error.code, ErrorCode::bad_continuation);
    REQUIRE_EQ(result.error.offset, 0U);
  }

  {
    std::vector<std::uint8_t> bad = bytes;
    bad[schema_frame.frame_offset + 7] = 0x80;
    RunResult result = run_stream(bad, -1);
    REQUIRE(!result.ok);
    REQUIRE_EQ(result.error.code, ErrorCode::invalid_metadata_length);
    REQUIRE_EQ(result.error.offset, schema_frame.frame_offset + 4);
  }

  {
    const std::vector<std::uint8_t> prefix(bytes.begin(), bytes.begin() + 3);
    RunResult result = run_stream(prefix, -1);
    REQUIRE(!result.ok);
    REQUIRE_EQ(result.error.code, ErrorCode::truncated_header);
    REQUIRE_EQ(result.error.offset, 3U);
  }

  {
    const std::size_t cut =
        static_cast<std::size_t>(schema_frame.metadata_offset) +
        schema_frame.metadata_length / 2;
    const std::vector<std::uint8_t> prefix(bytes.begin(), bytes.begin() + cut);
    RunResult result = run_stream(prefix, -1);
    REQUIRE(!result.ok);
    REQUIRE_EQ(result.error.code, ErrorCode::truncated_metadata);
    REQUIRE_EQ(result.error.offset, static_cast<std::uint64_t>(cut));
  }

  if (schema_frame.metadata_padding > 0) {
    {
      const std::uint64_t pad_offset =
          schema_frame.metadata_offset + schema_frame.metadata_length;
      std::vector<std::uint8_t> bad = bytes;
      bad[static_cast<std::size_t>(pad_offset)] = 0x01;
      RunResult result = run_stream(bad, -1);
      REQUIRE(!result.ok);
      REQUIRE_EQ(result.error.code, ErrorCode::invalid_alignment_padding);
      REQUIRE_EQ(result.error.offset, pad_offset);
    }

    {
      const std::size_t cut =
          static_cast<std::size_t>(schema_frame.metadata_offset +
                                    schema_frame.metadata_length) +
          static_cast<std::size_t>(schema_frame.metadata_padding) - 1;
      const std::vector<std::uint8_t> prefix(bytes.begin(), bytes.begin() + cut);
      RunResult result = run_stream(prefix, -1);
      REQUIRE(!result.ok);
      REQUIRE_EQ(result.error.code,
                 ErrorCode::truncated_alignment_padding);
      REQUIRE_EQ(result.error.offset, static_cast<std::uint64_t>(cut));
    }
  }

  {
    const std::size_t cut =
        static_cast<std::size_t>(batch_frame.body_offset) +
        static_cast<std::size_t>(batch_frame.body_length / 2);
    const std::vector<std::uint8_t> prefix(bytes.begin(), bytes.begin() + cut);
    RunResult result = run_stream(prefix, -1);
    REQUIRE(!result.ok);
    REQUIRE_EQ(result.error.code, ErrorCode::truncated_body);
    REQUIRE_EQ(result.error.offset, static_cast<std::uint64_t>(cut));
  }

  {
    const std::vector<std::uint8_t> metadata(
        bytes.begin() + static_cast<std::ptrdiff_t>(batch_frame.metadata_offset),
        bytes.begin() +
            static_cast<std::ptrdiff_t>(batch_frame.metadata_offset +
                                        batch_frame.metadata_length));
    const detail::MessageMetadata parsed =
        detail::parse_message_metadata(as_bytes(metadata),
                                       batch_frame.metadata_offset);
    REQUIRE_EQ(parsed.batch.buffer_offsets.size(), 2U);
    const std::uint64_t descriptor_offset =
        parsed.batch.buffer_offsets.back();

    std::vector<std::uint8_t> bad = bytes;
    put_u64_le(bad, static_cast<std::size_t>(descriptor_offset + 8),
               batch_frame.body_length + 16);
    RunResult result = run_stream(bad, -1);
    REQUIRE(!result.ok);
    REQUIRE_EQ(result.error.code, ErrorCode::buffer_out_of_range);
    REQUIRE_EQ(result.error.offset, descriptor_offset);

    for (int strategy = 0; strategy <= 3; ++strategy) {
      RunResult split_result = run_stream(bad, strategy, 7);
      REQUIRE(!split_result.ok);
      REQUIRE_EQ(split_result.error.code, ErrorCode::buffer_out_of_range);
      REQUIRE_EQ(split_result.error.offset, descriptor_offset);
    }
  }
}

void test_undeclared_dictionary() {
  ArrowStreamWriter writer;
  writer.write_schema({{"value", ArrowType::Int32, true}});
  BatchSpec dictionary_batch;
  dictionary_batch.row_count = 0;
  writer.write_dictionary_batch(9, false, dictionary_batch);
  writer.write_end();

  const auto& dictionary_frame = writer.frames()[1];
  const std::vector<std::uint8_t> metadata(
      writer.bytes().begin() +
          static_cast<std::ptrdiff_t>(dictionary_frame.metadata_offset),
      writer.bytes().begin() +
          static_cast<std::ptrdiff_t>(dictionary_frame.metadata_offset +
                                      dictionary_frame.metadata_length));
  const detail::MessageMetadata parsed =
      detail::parse_message_metadata(as_bytes(metadata),
                                     dictionary_frame.metadata_offset);
  REQUIRE(parsed.dictionary_id_offset != 0);

  RunResult result = run_stream(writer.bytes(), -1);
  REQUIRE(!result.ok);
  REQUIRE_EQ(result.error.code, ErrorCode::undeclared_dictionary);
  REQUIRE_EQ(result.error.offset, parsed.dictionary_id_offset);

  RunResult byte_result = run_stream(writer.bytes(), -1, 0, true);
  REQUIRE(!byte_result.ok);
  REQUIRE_EQ(byte_result.error.code, ErrorCode::undeclared_dictionary);
  REQUIRE_EQ(byte_result.error.offset, parsed.dictionary_id_offset);
}

void test_bad_flatbuffer_root() {
  const ArrowStreamWriter writer = make_simple_writer();
  const auto& schema_frame = writer.frames()[0];
  std::vector<std::uint8_t> bad = writer.bytes();
  bad[static_cast<std::size_t>(schema_frame.metadata_offset)] = 0xff;
  RunResult result = run_stream(bad, -1);
  REQUIRE(!result.ok);
  REQUIRE_EQ(result.error.code, ErrorCode::bad_flatbuffer);
  REQUIRE_EQ(result.error.offset, schema_frame.metadata_offset);
}

void test_explicit_alignment_padding() {
  const ArrowStreamWriter* chosen_writer = nullptr;
  ArrowStreamWriter writer_storage;
  for (std::size_t name_length = 0; name_length < 64; ++name_length) {
    ArrowStreamWriter candidate;
    candidate.write_schema(
        {{std::string(name_length, 'z'), ArrowType::Int8, true}});
    candidate.write_end();
    if (candidate.frames()[0].metadata_padding > 0) {
      writer_storage = std::move(candidate);
      chosen_writer = &writer_storage;
      break;
    }
  }
  REQUIRE(chosen_writer != nullptr);

  const ArrowStreamWriter& writer = *chosen_writer;
  const auto& frame = writer.frames()[0];
  REQUIRE(frame.metadata_padding > 0);
  const std::uint64_t padding_offset =
      frame.metadata_offset + frame.metadata_length;

  RunResult whole = run_stream(writer.bytes(), -1);
  REQUIRE(whole.ok);
  REQUIRE_EQ(whole.sink.schemas.size(), 1U);
  REQUIRE_EQ(whole.sink.schemas[0].schema.frame_offset, frame.frame_offset);

  RunResult byte_split = run_stream(writer.bytes(), -1, 0, true);
  REQUIRE(byte_split.ok);
  REQUIRE_EQ(byte_split.sink.order, whole.sink.order);

  std::vector<std::uint8_t> bad_padding = writer.bytes();
  bad_padding[static_cast<std::size_t>(padding_offset)] = 0x01;
  RunResult bad = run_stream(bad_padding, 0);
  REQUIRE(!bad.ok);
  REQUIRE_EQ(bad.error.code, ErrorCode::invalid_alignment_padding);
  REQUIRE_EQ(bad.error.offset, padding_offset);

  const std::size_t cut = static_cast<std::size_t>(
      frame.metadata_offset + frame.metadata_length +
      frame.metadata_padding - 1);
  const std::vector<std::uint8_t> truncated(writer.bytes().begin(),
                                             writer.bytes().begin() + cut);
  RunResult truncated_result = run_stream(truncated, 1);
  REQUIRE(!truncated_result.ok);
  REQUIRE_EQ(truncated_result.error.code,
             ErrorCode::truncated_alignment_padding);
  REQUIRE_EQ(truncated_result.error.offset, static_cast<std::uint64_t>(cut));
}

void test_empty_chunks_do_not_change_result() {
  const ArrowStreamWriter writer = make_rich_writer();
  RecordingSink sink;
  StreamParser parser(&sink);
  REQUIRE(parser.feed({}));
  for (std::uint8_t value : writer.bytes()) {
    REQUIRE(parser.feed_byte(static_cast<std::byte>(value)));
    REQUIRE(parser.feed({}));
  }
  REQUIRE(parser.finish());
  REQUIRE_EQ(sink.schemas.size(), 1U);
  REQUIRE_EQ(sink.dictionaries.size(), 3U);
  REQUIRE_EQ(sink.batches.size(), 3U);
  REQUIRE_EQ(sink.ends.size(), 1U);
}

}  // namespace

}  // namespace gsb::arrow_ipc::test

int main() {
  using TestFunction = void (*)();
  const std::vector<std::pair<std::string, TestFunction>> tests = {
      {"eos_marker", gsb::arrow_ipc::test::test_eos_marker},
      {"rich_stream_split_equivalence",
       gsb::arrow_ipc::test::test_rich_stream_split_equivalence},
      {"dictionary_reset_and_delta_state",
       gsb::arrow_ipc::test::test_dictionary_reset_and_delta_state},
      {"frame_violations_and_offsets",
       gsb::arrow_ipc::test::test_frame_violations_and_offsets},
      {"undeclared_dictionary",
       gsb::arrow_ipc::test::test_undeclared_dictionary},
      {"bad_flatbuffer_root",
       gsb::arrow_ipc::test::test_bad_flatbuffer_root},
      {"explicit_alignment_padding",
       gsb::arrow_ipc::test::test_explicit_alignment_padding},
      {"empty_chunks_do_not_change_result",
       gsb::arrow_ipc::test::test_empty_chunks_do_not_change_result},
  };

  int failures = 0;
  for (const auto& [name, function] : tests) {
    try {
      function();
      std::cout << "PASS " << name << '\n';
    } catch (const std::exception& error) {
      ++failures;
      std::cerr << "FAIL " << name << ": " << error.what() << '\n';
    }
  }

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "All " << tests.size() << " tests passed\n";
  return 0;
}
