#include "mcap_fixture.hpp"

#include "mcap_stream/mcap_stream.hpp"

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace mcap_stream;
using namespace mcap_test;

namespace {

std::string hex_bytes(const std::uint8_t* data, std::size_t size) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(size * 2);
  for (std::size_t i = 0; i < size; ++i) {
    result.push_back(digits[data[i] >> 4]);
    result.push_back(digits[data[i] & 0x0F]);
  }
  return result;
}

std::string hex_text(const std::string& value) {
  return hex_bytes(reinterpret_cast<const std::uint8_t*>(value.data()),
                    value.size());
}

class TraceHandler final : public EventHandler {
 public:
  std::string trace;
  std::size_t magic_count = 0;
  std::size_t header_count = 0;
  std::size_t schema_count = 0;
  std::size_t channel_count = 0;
  std::size_t message_count = 0;
  std::size_t attachment_count = 0;
  std::size_t statistics_count = 0;
  std::size_t summary_offset_count = 0;
  std::size_t summary_count = 0;
  std::size_t data_end_count = 0;
  std::size_t footer_count = 0;
  std::size_t chunk_begin_count = 0;
  std::size_t chunk_end_count = 0;
  std::vector<UnknownRecordEvent> unknown_events;
  std::vector<std::uint64_t> message_times;

  void line(std::string_view value) {
    trace.append(value.data(), value.size());
    trace.push_back('\n');
  }

  void on_magic(const MagicEvent& event) override {
    ++magic_count;
    line("MAGIC trailing=" + std::to_string(event.trailing) +
         " offset=" + std::to_string(event.offset));
  }

  void on_header(const HeaderEvent& event) override {
    ++header_count;
    line("HEADER offset=" + std::to_string(event.offset) +
         " profile=" + hex_text(event.profile) +
         " library=" + hex_text(event.library));
  }

  void on_schema(const SchemaEvent& event) override {
    ++schema_count;
    line("SCHEMA offset=" + std::to_string(event.offset) +
         " id=" + std::to_string(event.id) +
         " name=" + hex_text(event.name) +
         " encoding=" + hex_text(event.encoding) +
         " data=" + hex_bytes(event.data.data(), event.data.size()));
  }

  void on_channel(const ChannelEvent& event) override {
    ++channel_count;
    std::string metadata;
    for (const auto& entry : event.metadata) {
      metadata += hex_text(entry.key);
      metadata.push_back('=');
      metadata += hex_text(entry.value);
      metadata.push_back(',');
    }
    line("CHANNEL offset=" + std::to_string(event.offset) +
         " id=" + std::to_string(event.id) +
         " schema_id=" + std::to_string(event.schema_id) +
         " topic=" + hex_text(event.topic) +
         " encoding=" + hex_text(event.message_encoding) +
         " metadata=" + metadata);
  }

  void on_message(const MessageEvent& event) override {
    ++message_count;
    message_times.push_back(event.log_time);
    line("MESSAGE offset=" + std::to_string(event.offset) +
         " chunk_offset=" + std::to_string(event.chunk_offset) +
         " inside_chunk=" + std::to_string(event.inside_chunk) +
         " channel_id=" + std::to_string(event.channel_id) +
         " sequence=" + std::to_string(event.sequence) +
         " log_time=" + std::to_string(event.log_time) +
         " publish_time=" + std::to_string(event.publish_time) +
         " data=" + hex_bytes(event.data.data(), event.data.size()));
  }

  void on_attachment(const AttachmentEvent& event) override {
    ++attachment_count;
    line("ATTACHMENT offset=" + std::to_string(event.offset) +
         " log_time=" + std::to_string(event.log_time) +
         " create_time=" + std::to_string(event.create_time) +
         " name=" + hex_text(event.name) +
         " media_type=" + hex_text(event.media_type) +
         " data=" + hex_bytes(event.data.data(), event.data.size()));
  }

  void on_statistics(const StatisticsEvent& event) override {
    ++statistics_count;
    std::string counts;
    for (const auto& [channel_id, count] : event.channel_message_counts) {
      counts += std::to_string(channel_id);
      counts += ':';
      counts += std::to_string(count);
      counts.push_back(',');
    }
    line("STATISTICS offset=" + std::to_string(event.offset) +
         " message_count=" + std::to_string(event.message_count) +
         " schema_count=" + std::to_string(event.schema_count) +
         " channel_count=" + std::to_string(event.channel_count) +
         " attachment_count=" + std::to_string(event.attachment_count) +
         " metadata_count=" + std::to_string(event.metadata_count) +
         " chunk_count=" + std::to_string(event.chunk_count) +
         " start=" + std::to_string(event.message_start_time) +
         " end=" + std::to_string(event.message_end_time) +
         " channel_counts=" + counts);
  }

  void on_summary_offset(const SummaryOffsetEvent& event) override {
    ++summary_offset_count;
    line("SUMMARY_OFFSET offset=" + std::to_string(event.offset) +
         " group_opcode=" + std::to_string(event.group_opcode) +
         " group_start=" + std::to_string(event.group_start) +
         " group_length=" + std::to_string(event.group_length));
  }

  void on_summary(const SummaryEvent& event) override {
    ++summary_count;
    line("SUMMARY offset=" + std::to_string(event.offset) +
         " has_statistics=" + std::to_string(event.statistics.has_value()) +
         " has_offset=" + std::to_string(event.summary_offset.has_value()));
  }

  void on_data_end(const DataEndEvent& event) override {
    ++data_end_count;
    line("DATA_END offset=" + std::to_string(event.offset) +
         " crc=" + std::to_string(event.data_section_crc));
  }

  void on_footer(const FooterEvent& event) override {
    ++footer_count;
    line("FOOTER offset=" + std::to_string(event.offset) +
         " summary_start=" + std::to_string(event.summary_start) +
         " summary_offset_start=" +
         std::to_string(event.summary_offset_start) +
         " crc=" + std::to_string(event.summary_crc));
  }

  void on_chunk_begin(const ChunkEvent& event) override {
    ++chunk_begin_count;
    line("CHUNK_BEGIN offset=" + std::to_string(event.offset) +
         " start=" + std::to_string(event.message_start_time) +
         " end=" + std::to_string(event.message_end_time) +
         " uncompressed_size=" + std::to_string(event.uncompressed_size) +
         " compressed_size=" + std::to_string(event.compressed_size) +
         " expected_crc=" + std::to_string(event.expected_crc) +
         " compression=" + hex_text(event.compression) +
         " payload_offset=" + std::to_string(event.payload_offset) +
         " payload_size=" + std::to_string(event.payload_size));
  }

  void on_chunk_end(const ChunkEvent& event) override {
    ++chunk_end_count;
    line("CHUNK_END offset=" + std::to_string(event.offset) +
         " actual_crc=" + std::to_string(event.actual_crc));
  }

  void on_unknown_record(const UnknownRecordEvent& event) override {
    unknown_events.push_back(event);
    line("UNKNOWN opcode=" + std::to_string(event.opcode) +
         " offset=" + std::to_string(event.offset) +
         " length=" + std::to_string(event.length));
  }
};

struct RunOutput {
  bool ok = false;
  ErrorDetail error;
  std::string trace;
  std::size_t committed_channels = 0;
  std::size_t messages = 0;
  std::size_t chunk_ends = 0;
  std::vector<std::uint64_t> times;
  std::vector<UnknownRecordEvent> unknowns;
};

RunOutput finish_run(TraceHandler& handler, Parser& parser, Status status) {
  if (status.ok()) {
    status = parser.finish();
  }
  return RunOutput{status.ok(), status.error(), handler.trace,
                  parser.committed_channel_count(), handler.message_count,
                  handler.chunk_end_count, handler.message_times,
                  handler.unknown_events};
}

RunOutput run_whole(const std::vector<std::uint8_t>& data,
                    const Options& options = {}) {
  TraceHandler handler;
  Parser parser(handler, options);
  return finish_run(handler, parser, parser.feed(data));
}

RunOutput run_bytewise(const std::vector<std::uint8_t>& data,
                       const Options& options = {}) {
  TraceHandler handler;
  Parser parser(handler, options);
  Status status = Status::success();
  for (std::size_t i = 0; i < data.size() && status.ok(); ++i) {
    status = parser.feed(data.data() + i, 1);
  }
  return finish_run(handler, parser, status);
}

RunOutput run_fixed_chunks(const std::vector<std::uint8_t>& data,
                           std::size_t chunk_size,
                           const Options& options = {}) {
  TraceHandler handler;
  Parser parser(handler, options);
  Status status = Status::success();
  for (std::size_t offset = 0; offset < data.size() && status.ok();
       offset += chunk_size) {
    const std::size_t size = std::min(chunk_size, data.size() - offset);
    status = parser.feed(data.data() + offset, size);
  }
  return finish_run(handler, parser, status);
}

RunOutput run_two_chunks(const std::vector<std::uint8_t>& data,
                         std::size_t cut, const Options& options = {}) {
  TraceHandler handler;
  Parser parser(handler, options);
  Status status = parser.feed(data.data(), cut);
  if (status.ok()) {
    status = parser.feed(data.data() + cut, data.size() - cut);
  }
  return finish_run(handler, parser, status);
}

RunOutput run_random_chunks(const std::vector<std::uint8_t>& data,
                            std::uint64_t seed,
                            const Options& options = {}) {
  TraceHandler handler;
  Parser parser(handler, options);
  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<std::size_t> size_distribution(1, 128);
  Status status = Status::success();
  std::size_t offset = 0;
  while (offset < data.size() && status.ok()) {
    std::size_t size = size_distribution(rng);
    size = std::min(size, data.size() - offset);
    status = parser.feed(data.data() + offset, size);
    offset += size;
  }
  return finish_run(handler, parser, status);
}

bool traces_equal(const RunOutput& expected, const RunOutput& actual,
                  const std::string& mode) {
  if (expected.trace == actual.trace) {
    return true;
  }
  std::cerr << "Trace mismatch in mode " << mode << '\n';
  const std::size_t common = std::min(expected.trace.size(), actual.trace.size());
  std::size_t first = 0;
  while (first < common && expected.trace[first] == actual.trace[first]) {
    ++first;
  }
  std::cerr << "first difference at trace byte " << first << '\n';
  std::cerr << "expected: "
            << expected.trace.substr(first > 160 ? first - 160 : 0, 320)
            << '\n';
  std::cerr << "actual:   "
            << actual.trace.substr(first > 160 ? first - 160 : 0, 320)
            << '\n';
  return false;
}

#define REQUIRE(condition)                                                       \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << "REQUIRE failed: " #condition " at " << __FILE__ << ':'       \
                << __LINE__ << '\n';                                            \
      return false;                                                             \
    }                                                                           \
  } while (0)

bool test_complex_equivalence() {
  const ComplexFixture fixture = make_complex_fixture();
  const RunOutput whole = run_whole(fixture.bytes);
  if (!whole.ok) {
    std::cerr << "whole fixture failed: " << error_kind_name(whole.error.kind)
              << " offset=" << whole.error.offset << ' '
              << whole.error.message << '\n';
    return false;
  }

  const RunOutput bytewise = run_bytewise(fixture.bytes);
  REQUIRE(bytewise.ok);
  REQUIRE(traces_equal(whole, bytewise, "bytewise"));

  REQUIRE(whole.messages == 6);
  REQUIRE(whole.chunk_ends == 1);
  REQUIRE(whole.committed_channels == 2);
  const std::vector<std::uint64_t> expected_times = {
      1'000'000, 3'000'000, 3'001'000,
      3'002'000, 3'003'000, 3'004'000};
  REQUIRE(whole.times == expected_times);
  REQUIRE(whole.unknowns.size() == 2);
  REQUIRE(whole.unknowns.front().opcode == 0x7E);
  REQUIRE(whole.unknowns.back().opcode == 0xD7);
  REQUIRE(whole.unknowns.back().offset == fixture.unknown_extension.start);

  for (std::size_t chunk_size = 2; chunk_size <= 128; ++chunk_size) {
    const RunOutput sliced = run_fixed_chunks(fixture.bytes, chunk_size);
    REQUIRE(sliced.ok);
    REQUIRE(traces_equal(whole, sliced, "fixed-" + std::to_string(chunk_size)));
  }

  for (std::size_t cut = 1; cut < fixture.bytes.size(); ++cut) {
    const RunOutput sliced = run_two_chunks(fixture.bytes, cut);
    REQUIRE(sliced.ok);
    REQUIRE(traces_equal(whole, sliced, "cut-" + std::to_string(cut)));
  }

  for (std::uint64_t seed = 1; seed <= 256; ++seed) {
    const RunOutput sliced = run_random_chunks(fixture.bytes, seed);
    REQUIRE(sliced.ok);
    REQUIRE(traces_equal(whole, sliced, "random-" + std::to_string(seed)));
  }
  return true;
}

bool test_magic_tampering() {
  const ComplexFixture fixture = make_complex_fixture();

  for (std::size_t index = 0; index < kMagicSize; ++index) {
    std::vector<std::uint8_t> mutated = fixture.bytes;
    mutated[index] = static_cast<std::uint8_t>(mutated[index] ^ 0xFFU);

    const RunOutput whole = run_whole(mutated);
    REQUIRE(!whole.ok);
    REQUIRE(whole.error.kind == ErrorKind::MagicMismatch);
    REQUIRE(whole.error.offset == index);

    const RunOutput bytewise = run_bytewise(mutated);
    REQUIRE(!bytewise.ok);
    REQUIRE(bytewise.error.kind == ErrorKind::MagicMismatch);
    REQUIRE(bytewise.error.offset == index);
  }

  for (std::size_t index = 0; index < kMagicSize; ++index) {
    const std::size_t absolute = fixture.bytes.size() - kMagicSize + index;
    std::vector<std::uint8_t> mutated = fixture.bytes;
    mutated[absolute] = static_cast<std::uint8_t>(mutated[absolute] ^ 0xFFU);

    const RunOutput whole = run_whole(mutated);
    REQUIRE(!whole.ok);
    REQUIRE(whole.error.kind == ErrorKind::TrailingMagicMismatch);
    REQUIRE(whole.error.offset == absolute);

    const RunOutput bytewise = run_bytewise(mutated);
    REQUIRE(!bytewise.ok);
    REQUIRE(bytewise.error.kind == ErrorKind::TrailingMagicMismatch);
    REQUIRE(bytewise.error.offset == absolute);
  }
  return true;
}

bool test_inner_length_overflow() {
  ByteWriter bad_inner;
  bad_inner.u8(static_cast<std::uint8_t>(Opcode::Message));
  bad_inner.u64(std::numeric_limits<std::uint64_t>::max());
  bad_inner.raw("four", 4);

  const ChunkFixture chunk = make_chunk_with_records(bad_inner);
  const RunOutput whole = run_whole(chunk.file);
  REQUIRE(!whole.ok);
  REQUIRE(whole.error.kind == ErrorKind::InnerRecordOverflow);
  REQUIRE(whole.error.offset == chunk.payload_offset);
  REQUIRE(whole.error.length_offset == chunk.payload_offset + 1);
  REQUIRE(whole.error.opcode == static_cast<std::uint8_t>(Opcode::Chunk));
  REQUIRE(whole.error.inner_opcode ==
          static_cast<std::uint8_t>(Opcode::Message));
  REQUIRE(whole.error.expected == 4);
  REQUIRE(whole.error.actual == std::numeric_limits<std::uint64_t>::max());

  const RunOutput bytewise = run_bytewise(chunk.file);
  REQUIRE(!bytewise.ok);
  REQUIRE(bytewise.error.kind == ErrorKind::InnerRecordOverflow);
  REQUIRE(bytewise.error.offset == chunk.payload_offset);
  REQUIRE(bytewise.error.inner_opcode ==
          static_cast<std::uint8_t>(Opcode::Message));
  return true;
}

bool test_crc_mismatch_rollback() {
  ByteWriter inner;
  append_record(inner, static_cast<std::uint8_t>(Opcode::Schema),
                schema_body(42, "crc/schema", "protobuf", "abc"));
  append_record(inner, static_cast<std::uint8_t>(Opcode::Channel),
                channel_body(42, 42, "/crc/channel", "bytes"));
  append_record(inner, static_cast<std::uint8_t>(Opcode::Message),
                message_body(42, 7, 10, 11, "crc-payload"));

  const ChunkFixture good = make_chunk_with_records(inner);
  const RunOutput valid = run_whole(good.file);
  REQUIRE(valid.ok);
  REQUIRE(valid.committed_channels == 1);

  std::vector<std::uint8_t> corrupted = good.file;
  const std::size_t corrupt_index =
      static_cast<std::size_t>(good.payload_offset + good.payload_size - 1);
  corrupted[corrupt_index] ^= 0x01U;

  const RunOutput bad = run_whole(corrupted);
  REQUIRE(!bad.ok);
  REQUIRE(bad.error.kind == ErrorKind::CrcMismatch);
  REQUIRE(bad.error.offset == good.record.start);
  REQUIRE(bad.error.length_offset == good.crc_offset);
  REQUIRE(bad.error.opcode == static_cast<std::uint8_t>(Opcode::Chunk));
  REQUIRE(bad.error.expected == good.crc);
  REQUIRE(bad.error.actual != good.crc);
  REQUIRE(bad.committed_channels == 0);

  const RunOutput bytewise = run_bytewise(corrupted);
  REQUIRE(!bytewise.ok);
  REQUIRE(bytewise.error.kind == ErrorKind::CrcMismatch);
  REQUIRE(bytewise.error.offset == good.record.start);
  REQUIRE(bytewise.committed_channels == 0);

  const ChunkFixture override_crc =
      make_chunk_with_records(inner, 1000, 1003, "", 123456789U, true);
  const RunOutput overridden = run_whole(override_crc.file);
  REQUIRE(!overridden.ok);
  REQUIRE(overridden.error.kind == ErrorKind::CrcMismatch);
  REQUIRE(overridden.error.expected == 123456789U);
  REQUIRE(overridden.error.actual == crc32_ieee(inner.bytes));
  return true;
}

bool test_unregistered_channel() {
  std::vector<std::uint8_t> file;
  append_magic(file);
  append_record(file, static_cast<std::uint8_t>(Opcode::Header),
                header_body());
  const RecordOffsets message = append_record(
      file, static_cast<std::uint8_t>(Opcode::Message),
      message_body(77, 1, 1, 1, "missing-channel"));
  ByteWriter data_end;
  data_end.u32(0);
  append_record(file, static_cast<std::uint8_t>(Opcode::DataEnd), data_end);
  ByteWriter footer;
  footer.u64(0);
  footer.u64(0);
  footer.u32(0);
  append_record(file, static_cast<std::uint8_t>(Opcode::Footer), footer);
  append_magic(file);

  const RunOutput whole = run_whole(file);
  REQUIRE(!whole.ok);
  REQUIRE(whole.error.kind == ErrorKind::UnregisteredChannel);
  REQUIRE(whole.error.offset == message.start);
  REQUIRE(whole.error.length_offset == message.body);
  REQUIRE(whole.error.opcode == static_cast<std::uint8_t>(Opcode::Message));
  REQUIRE(whole.error.actual == 77);

  const RunOutput bytewise = run_bytewise(file);
  REQUIRE(!bytewise.ok);
  REQUIRE(bytewise.error.kind == ErrorKind::UnregisteredChannel);
  REQUIRE(bytewise.error.offset == message.start);

  ByteWriter inner;
  append_record(inner, static_cast<std::uint8_t>(Opcode::Message),
                message_body(99, 1, 1, 1, "chunk-missing"));
  const ChunkFixture chunk = make_chunk_with_records(inner);
  const RunOutput chunk_run = run_whole(chunk.file);
  REQUIRE(!chunk_run.ok);
  REQUIRE(chunk_run.error.kind == ErrorKind::UnregisteredChannel);
  REQUIRE(chunk_run.error.offset == chunk.payload_offset);
  REQUIRE(chunk_run.error.length_offset == chunk.payload_offset + 9);
  REQUIRE(chunk_run.error.opcode == static_cast<std::uint8_t>(Opcode::Chunk));
  REQUIRE(chunk_run.error.inner_opcode ==
          static_cast<std::uint8_t>(Opcode::Message));
  REQUIRE(chunk_run.error.actual == 99);
  REQUIRE(chunk_run.committed_channels == 0);
  return true;
}

bool test_truncation_and_random_prefixes() {
  const ComplexFixture fixture = make_complex_fixture();
  for (std::size_t cut = 0; cut < fixture.bytes.size(); ++cut) {
    std::vector<std::uint8_t> prefix(fixture.bytes.begin(),
                                     fixture.bytes.begin() + cut);
    const RunOutput output = run_bytewise(prefix);
    if (output.ok) {
      REQUIRE(cut == fixture.bytes.size());
      continue;
    }
    const ErrorKind kind = output.error.kind;
    REQUIRE(kind == ErrorKind::TruncatedStream ||
            kind == ErrorKind::RecordHeaderTruncated ||
            kind == ErrorKind::RecordBodyTooShort ||
            kind == ErrorKind::RecordLengthOverflow ||
            kind == ErrorKind::InnerRecordOverflow ||
            kind == ErrorKind::MagicMismatch ||
            kind == ErrorKind::TrailingMagicMismatch);
  }
  return true;
}

}  // namespace

int main() {
  struct TestCase {
    const char* name;
    bool (*function)();
  };
  const TestCase tests[] = {
      {"complex-equivalence", test_complex_equivalence},
      {"magic-tampering", test_magic_tampering},
      {"inner-length-overflow", test_inner_length_overflow},
      {"crc-mismatch-rollback", test_crc_mismatch_rollback},
      {"unregistered-channel", test_unregistered_channel},
      {"truncation-prefixes", test_truncation_and_random_prefixes},
  };

  int failures = 0;
  for (const TestCase& test : tests) {
    std::cout << "[ RUN      ] " << test.name << '\n';
    if (test.function()) {
      std::cout << "[ PASS     ] " << test.name << '\n';
    } else {
      std::cerr << "[ FAIL     ] " << test.name << '\n';
      ++failures;
    }
  }
  if (failures == 0) {
    std::cout << "All " << std::size(tests) << " test groups passed\n";
    return 0;
  }
  std::cerr << failures << " test group(s) failed\n";
  return 1;
}
