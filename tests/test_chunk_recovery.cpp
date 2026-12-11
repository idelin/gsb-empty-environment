#include "amf_encoder.hpp"

#include "amf3/audit.hpp"
#include "amf3/json.hpp"

#include <random>
#include <sstream>

using namespace amf3;
using namespace amf3_test;

namespace {

std::vector<std::vector<std::uint8_t>> split_sizes(const std::vector<std::uint8_t>& data,
                                                   std::size_t chunk_size) {
  std::vector<std::vector<std::uint8_t>> chunks;
  for (std::size_t offset = 0; offset < data.size(); offset += chunk_size) {
    const std::size_t length = std::min(chunk_size, data.size() - offset);
    chunks.emplace_back(data.begin() + static_cast<long>(offset),
                        data.begin() + static_cast<long>(offset + length));
  }
  return chunks;
}

std::vector<std::vector<std::uint8_t>> random_split(const std::vector<std::uint8_t>& data,
                                                     std::mt19937& rng) {
  std::vector<std::vector<std::uint8_t>> chunks;
  std::size_t offset = 0;
  while (offset < data.size()) {
    const std::size_t max_take = std::min<std::size_t>(37, data.size() - offset);
    std::uniform_int_distribution<std::size_t> dist(1, max_take);
    const std::size_t take = dist(rng);
    chunks.emplace_back(data.begin() + static_cast<long>(offset),
                        data.begin() + static_cast<long>(offset + take));
    offset += take;
  }
  return chunks;
}

std::string trace_of(const std::vector<std::uint8_t>& data) {
  std::ostringstream out;
  TraceVisitor visitor(out);
  SpanSource source(data);
  decode_source(source, visitor);
  return out.str();
}

std::string trace_of_chunks(const std::vector<std::vector<std::uint8_t>>& chunks) {
  std::ostringstream out;
  TraceVisitor visitor(out);
  ChunkVectorSource source(chunks);
  decode_source(source, visitor);
  return out.str();
}

void emit_member_chain(AmfEncoder& encoder, int depth,
                       std::vector<std::uint64_t>* markers) {
  if (markers != nullptr) markers->push_back(encoder.bytes().size());
  encoder.object_header(1, false, false);
  encoder.object_class("");
  encoder.object_member_name("c");
  if (depth == 1) encoder.null_value();
  else emit_member_chain(encoder, depth - 1, markers);
}

/// Rich multi-construct fixture covering every decoder path in one stream.
std::vector<std::uint8_t> build_grand_fixture() {
  AmfEncoder e;

  // Message 0: rich dynamic typed object.
  e.object_header(3, true, false);
  e.object_class("audit.Event");
  e.object_member_name("id");
  e.object_member_name("tags");
  e.object_member_name("payload");
  e.integer_signed(123456);

  // tags: sparse array { "kind" -> "signal", 7 -> ... } with string key.
  e.array_begin(0);
  e.array_key("kind");
  e.marker(Marker::String);
  e.string_inline("signal");
  e.array_key("score");
  e.integer_signed(-9);
  e.array_end_sparse();

  // payload: 64 deterministic bytes.
  std::vector<std::uint8_t> bytes(64);
  for (std::size_t i = 0; i < bytes.size(); ++i)
    bytes[i] = static_cast<std::uint8_t>(i * 17 + 3);
  e.byte_array_inline(bytes);

  // dynamic: trace -> double vector.
  e.string_inline("trace");
  e.vector_double_begin(3);
  e.be64(1.5);
  e.be64(-2.25);
  e.be64(0.0);

  // dynamic: meta -> dictionary with one string/int entry.
  e.string_inline("meta");
  e.dictionary_begin(1, false);
  e.marker(Marker::String);
  e.string_inline("level");
  e.integer_signed(3);

  e.object_dynamic_end();

  // Message 1: large int vector (bulk scalar path).
  e.vector_int_begin(1000, true);
  for (std::int32_t i = 0; i < 1000; ++i) e.vector_int_element(i - 500);

  // Message 2: sparse array with a boolean dense tail and nested nulls.
  e.array_begin(2);
  e.array_key("flag");
  e.bool_value(true);
  e.array_end_sparse();
  e.null_value();
  e.bool_value(false);

  return e.take();
}

}  // namespace

AMF3_TEST_CASE(arbitrary_chunking_is_equivalent_to_whole_segment) {
  const std::vector<std::uint8_t> fixture = build_grand_fixture();
  const DecodeResult whole = decode_buffer(fixture);
  AMF3_CHECK(whole.ok());
  AMF3_CHECK_EQ(whole.messages.size(), 3u);
  const std::string whole_json = render_json(whole);
  const std::string whole_trace = trace_of(fixture);

  // Every fixed chunk size from 1 to 64.
  for (std::size_t chunk_size = 1; chunk_size <= 64; ++chunk_size) {
    std::vector<std::vector<std::uint8_t>> chunks = split_sizes(fixture, chunk_size);
    DecodeResult chunked = decode_chunks(chunks);
    AMF3_CHECK(chunked.ok());
    AMF3_CHECK_EQ(chunked.messages.size(), whole.messages.size());
    AMF3_CHECK(render_json(chunked) == whole_json);
    if (chunk_size == 1 || chunk_size == 7 || chunk_size == 64) {
      AMF3_CHECK(trace_of_chunks(chunks) == whole_trace);
    }
  }

  // Deterministic random sharding.
  std::mt19937 rng(0x414d4633u);
  for (int iteration = 0; iteration < 64; ++iteration) {
    std::vector<std::vector<std::uint8_t>> chunks = random_split(fixture, rng);
    DecodeResult chunked = decode_chunks(chunks);
    AMF3_CHECK(chunked.ok());
    AMF3_CHECK(render_json(chunked) == whole_json);
  }

  // Chunked resilient path on a valid stream agrees with strict decoding.
  std::vector<std::vector<std::uint8_t>> one_byte = split_sizes(fixture, 1);
  DecodeResult resilient_chunked = decode_chunks_resilient(one_byte);
  AMF3_CHECK(resilient_chunked.ok());
  AMF3_CHECK_EQ(resilient_chunked.messages.size(), 3u);
}

AMF3_TEST_CASE(prefix_truncation_of_every_cut_is_reported) {
  const std::vector<std::uint8_t> fixture = build_grand_fixture();
  // The complete fixture is a sequence of 3 messages; cutting inside the first
  // message must yield TruncatedMessage at the cut offset. Cuts exactly at
  // message boundaries decode the preceding messages successfully instead.
  // Here we test the single rich first message in isolation.
  AmfEncoder single;
  single.object_header(2, false, false);
  single.object_class("Cut");
  single.object_member_name("a");
  single.object_member_name("b");
  single.integer_signed(1);
  // Second sealed member is a sparse-empty array with one dense boolean.
  single.array_begin(1);
  single.array_end_sparse();
  single.bool_value(true);
  const std::vector<std::uint8_t> message = single.bytes();
  AMF3_CHECK(decode_buffer(message).ok());

  for (std::uint64_t cut = 1; cut < message.size(); ++cut) {
    std::vector<std::uint8_t> prefix(message.begin(),
                                    message.begin() + static_cast<long>(cut));
    DecodeResult result = decode_buffer(prefix);
    AMF3_CHECK(!result.ok());
    AMF3_CHECK(result.error->code == ErrorCode::TruncatedMessage);
    AMF3_CHECK_EQ(result.error->offset, cut);
  }
  DecodeResult empty = decode_buffer(std::span<const std::uint8_t>{});
  AMF3_CHECK(empty.error->code == ErrorCode::EmptyStream);
}

AMF3_TEST_CASE(recovery_after_illegal_marker_continues_next_message) {
  AmfEncoder stream;
  stream.null_value();                 // message 0: offset 0, byte 0x01
  stream.append_bytes({0xFE});         // illegal marker at offset 1
  stream.integer_signed(42);           // recovered message at offset 2..3
  const std::vector<std::uint8_t> data = stream.bytes();
  AMF3_CHECK_EQ(data.size(), 4u);

  DecodeResult strict = decode_buffer(data);
  AMF3_CHECK_EQ(strict.messages.size(), 1u);
  AMF3_CHECK(strict.error->code == ErrorCode::IllegalMarker);
  AMF3_CHECK_EQ(strict.error->offset, 1ull);

  DecodeResult recovered = decode_buffer_resilient(data);
  AMF3_CHECK_EQ(recovered.diagnostics.size(), 1u);
  AMF3_CHECK(recovered.diagnostics[0].code == ErrorCode::IllegalMarker);
  AMF3_CHECK_EQ(recovered.diagnostics[0].offset, 1ull);
  AMF3_CHECK_EQ(recovered.recoveries.size(), 1u);
  AMF3_CHECK_EQ(recovered.recoveries[0].resume_offset, 2ull);
  AMF3_CHECK_EQ(recovered.messages.size(), 2u);
  AMF3_CHECK(recovered.messages[1].root.as_integer().signed_value == 42);
  AMF3_CHECK_EQ(recovered.messages[1].end_offset, 4ull);

  // Same result through arbitrary chunking.
  std::vector<std::vector<std::uint8_t>> chunks = split_sizes(data, 1);
  DecodeResult chunked = decode_chunks_resilient(chunks);
  AMF3_CHECK_EQ(chunked.diagnostics[0].offset, 1ull);
  AMF3_CHECK_EQ(chunked.recoveries[0].resume_offset, 2ull);
  AMF3_CHECK_EQ(chunked.messages.size(), 2u);
}

AMF3_TEST_CASE(recovery_after_invalid_utf8_skips_to_next_boundary) {
  // Bad string root: marker 06, len=2 header 05, bytes FF FE at offsets 2..3.
  std::vector<std::uint8_t> data = {0x06, 0x05, 0xFF, 0xFE};
  AmfEncoder followup;
  followup.null_value();  // offset 4
  data.insert(data.end(), followup.bytes().begin(), followup.bytes().end());

  DecodeResult result = decode_buffer_resilient(data);
  AMF3_CHECK_EQ(result.diagnostics.size(), 1u);
  AMF3_CHECK(result.diagnostics[0].code == ErrorCode::InvalidUtf8);
  AMF3_CHECK_EQ(result.diagnostics[0].offset, 2ull);
  AMF3_CHECK_EQ(result.recoveries.size(), 1u);
  AMF3_CHECK_EQ(result.recoveries[0].resume_offset, 4ull);
  AMF3_CHECK_EQ(result.messages.size(), 1u);
  AMF3_CHECK(result.messages[0].root.type() == ValueType::Null);
}

AMF3_TEST_CASE(recovery_after_nesting_limit_resumes_and_reaches_eof) {
  std::vector<std::uint64_t> markers;
  AmfEncoder chain;
  emit_member_chain(chain, 129, &markers);
  chain.null_value();  // trailing clean message
  const std::vector<std::uint8_t> data = chain.bytes();

  DecodeResult result = decode_buffer_resilient(data);
  AMF3_CHECK(!result.diagnostics.empty());
  AMF3_CHECK(result.diagnostics[0].code == ErrorCode::NestingLimitExceeded);
  AMF3_CHECK_EQ(result.diagnostics[0].offset, markers[128]);
  // Resync accepts the innermost legal object as a boundary and then the null.
  AMF3_CHECK(result.recoveries.size() >= 1);
  AMF3_CHECK(!result.error.has_value());
  AMF3_CHECK(!result.messages.empty());
  AMF3_CHECK(result.messages.back().root.type() == ValueType::Null);
  AMF3_CHECK_EQ(result.messages.back().end_offset, data.size());
}

AMF3_TEST_CASE(unrecoverable_garbage_reports_no_boundary) {
  const std::vector<std::uint8_t> garbage = {0xFF, 0xFE, 0xFD};
  DecodeResult result = decode_buffer_resilient(garbage);
  AMF3_CHECK(result.error.has_value());
  AMF3_CHECK(result.error->code == ErrorCode::IllegalMarker);
  AMF3_CHECK(result.recoveries.empty());
  AMF3_CHECK(result.messages.empty());
}

AMF3_TEST_CASE(stats_checksum_stable_across_chunking) {
  const std::vector<std::uint8_t> fixture = build_grand_fixture();
  StatsVisitor whole_stats;
  SpanSource whole_source(fixture);
  StreamOutcome whole_outcome = decode_source(whole_source, whole_stats);
  AMF3_CHECK(whole_outcome.ok);

  std::vector<std::vector<std::uint8_t>> chunks = split_sizes(fixture, 13);
  StatsVisitor chunk_stats;
  ChunkVectorSource chunk_source(chunks);
  StreamOutcome chunk_outcome = decode_source(chunk_source, chunk_stats);
  AMF3_CHECK(chunk_outcome.ok);
  AMF3_CHECK_EQ(whole_stats.messages, chunk_stats.messages);
  AMF3_CHECK_EQ(whole_stats.byte_array_bytes, chunk_stats.byte_array_bytes);
  AMF3_CHECK_EQ(whole_stats.payload_hash.value(), chunk_stats.payload_hash.value());
  AMF3_CHECK_EQ(whole_stats.containers, chunk_stats.containers);
}
