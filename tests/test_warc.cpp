#include "warc/warc.hpp"

#include "digest.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check_true(bool condition, const char* expression, const char* file,
                int line) {
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL " << file << ':' << line << ": " << expression
              << '\n';
  }
}

template <typename Left, typename Right>
void check_equal(const Left& left, const Right& right, const char* expression,
                 const char* file, int line) {
  if (!(left == right)) {
    ++g_failures;
    std::cerr << "FAIL " << file << ':' << line << ": " << expression
              << " (values differ)\n";
  }
}

#define CHECK(condition) \
  check_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(left, right) \
  check_equal((left), (right), #left " == " #right, __FILE__, __LINE__)

warc::ByteSpan byte_span(const std::string& data) {
  return warc::ByteSpan(reinterpret_cast<const std::uint8_t*>(data.data()),
                        data.size());
}

struct Collector {
  std::vector<warc::ParseError> errors;
  std::vector<warc::Record> records;
  std::string payload;
  std::vector<std::uint64_t> recoveries;
  warc::FinishStatus finish_status = warc::FinishStatus::Empty;
  bool finish_called = false;

  warc::Events events() {
    warc::Events result;
    result.error = [this](const warc::ParseError& error) {
      errors.push_back(error);
    };
    result.payload = [this](std::uint64_t, warc::ByteSpan chunk) {
      payload.append(reinterpret_cast<const char*>(chunk.data()),
                     chunk.size());
    };
    result.record_end = [this](const warc::Record& record) {
      records.push_back(record);
    };
    result.finish = [this](warc::FinishStatus status) {
      finish_status = status;
      finish_called = true;
    };
    result.recovered = [this](std::uint64_t offset) {
      recoveries.push_back(offset);
    };
    return result;
  }
};

struct Outcome {
  Collector collector;
  warc::FinishResult result;
};

Outcome run_once(const std::string& data,
                 warc::Options options = warc::Options{}) {
  Outcome outcome;
  warc::Parser parser(outcome.collector.events(), std::move(options));
  parser.feed(byte_span(data));
  outcome.result = parser.finish();
  return outcome;
}

Outcome run_chunked(const std::string& data, std::size_t chunk_size,
                    warc::Options options = warc::Options{}) {
  Outcome outcome;
  warc::Parser parser(outcome.collector.events(), std::move(options));
  for (std::size_t offset = 0; offset < data.size();
       offset += chunk_size) {
    const std::size_t size = std::min(chunk_size, data.size() - offset);
    parser.feed(warc::ByteSpan(
        reinterpret_cast<const std::uint8_t*>(data.data() + offset), size));
  }
  outcome.result = parser.finish();
  return outcome;
}

std::string sha1_base32(const std::string& data) {
  warc::detail::Sha1 hasher;
  hasher.update(reinterpret_cast<const std::uint8_t*>(data.data()),
                data.size());
  const auto digest = hasher.finalize();
  return warc::detail::base32_encode(digest.data(), digest.size());
}

template <std::size_t Size>
std::string hex_digest(const std::array<std::uint8_t, Size>& digest) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string result;
  result.resize(Size * 2);
  for (std::size_t i = 0; i < Size; ++i) {
    result[2 * i] = kHex[digest[i] >> 4];
    result[2 * i + 1] = kHex[digest[i] & 0x0fU];
  }
  return result;
}

void test_digest_known_answers() {
  warc::detail::Sha1 sha1;
  sha1.update(reinterpret_cast<const std::uint8_t*>("abc"), 3);
  CHECK_EQ(hex_digest(sha1.finalize()),
           std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));

  warc::detail::Sha1 empty_sha1;
  CHECK_EQ(hex_digest(empty_sha1.finalize()),
           std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));

  warc::detail::Sha256 sha256;
  sha256.update(reinterpret_cast<const std::uint8_t*>("abc"), 3);
  CHECK_EQ(hex_digest(sha256.finalize()),
           std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

  warc::detail::Sha256 empty_sha256;
  CHECK_EQ(hex_digest(empty_sha256.finalize()),
           std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

  const std::string abc = "abc";
  warc::detail::Sha1 encoder;
  encoder.update(reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size());
  const auto raw = encoder.finalize();
  const std::string encoded = warc::detail::base32_encode(raw.data(), raw.size());
  const std::vector<std::uint8_t> decoded =
      warc::detail::decode_digest_value("sha1", encoded);
  CHECK_EQ(decoded.size(), raw.size());
  CHECK(std::equal(decoded.begin(), decoded.end(), raw.begin()));

  const std::vector<std::uint8_t> hex_decoded =
      warc::detail::decode_digest_value("sha256",
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK_EQ(hex_decoded.size(), 32U);
}

class WarcWriter {
 public:
  WarcWriter& version(const std::string& value = "1.1") {
    stream_ += "WARC/" + value + "\r\n";
    return *this;
  }

  WarcWriter& field(const std::string& name, const std::string& value) {
    stream_ += name + ": " + value + "\r\n";
    return *this;
  }

  WarcWriter& raw(const std::string& value) {
    stream_ += value;
    return *this;
  }

  WarcWriter& end_headers() {
    stream_ += "\r\n";
    return *this;
  }

  WarcWriter& block(const std::string& payload) {
    stream_ += payload;
    return *this;
  }

  WarcWriter& tail() {
    stream_ += "\r\n\r\n";
    return *this;
  }

  const std::string& str() const noexcept { return stream_; }

  static std::string minimal(const std::string& payload = "payload",
                             const std::string& version = "1.1") {
    WarcWriter writer;
    writer.version(version)
        .field("WARC-Type", "response")
        .field("WARC-Record-ID", "<urn:uuid:test-record-id>")
        .field("WARC-Date", "2026-12-12T00:00:00Z")
        .field("Content-Length", std::to_string(payload.size()))
        .end_headers()
        .block(payload)
        .tail();
    return writer.str();
  }

 private:
  std::string stream_;
};

const warc::Header* find_header(const warc::Record& record,
                                std::string_view name) {
  for (const warc::Header& header : record.headers) {
    if (warc::equals_ignore_case(header.name, name)) return &header;
  }
  return nullptr;
}

void assert_outcomes_equivalent(const Outcome& expected,
                                const Outcome& actual) {
  CHECK_EQ(actual.result.status, expected.result.status);
  CHECK_EQ(actual.result.bytes_fed, expected.result.bytes_fed);
  CHECK_EQ(actual.result.records_completed,
           expected.result.records_completed);
  CHECK_EQ(actual.result.error_count, expected.result.error_count);
  CHECK_EQ(actual.collector.finish_status, expected.collector.finish_status);
  CHECK_EQ(actual.collector.errors.size(),
           expected.collector.errors.size());
  for (std::size_t i = 0;
       i < std::min(actual.collector.errors.size(),
                    expected.collector.errors.size());
       ++i) {
    const warc::ParseError& left = expected.collector.errors[i];
    const warc::ParseError& right = actual.collector.errors[i];
    CHECK_EQ(static_cast<int>(right.code), static_cast<int>(left.code));
    CHECK_EQ(right.offset, left.offset);
    CHECK_EQ(right.detail_offset, left.detail_offset);
    CHECK_EQ(right.message, left.message);
  }

  CHECK_EQ(actual.collector.records.size(),
           expected.collector.records.size());
  for (std::size_t i = 0;
       i < std::min(actual.collector.records.size(),
                    expected.collector.records.size());
       ++i) {
    const warc::Record& left = expected.collector.records[i];
    const warc::Record& right = actual.collector.records[i];
    CHECK_EQ(static_cast<int>(right.version),
             static_cast<int>(left.version));
    CHECK_EQ(static_cast<int>(right.type), static_cast<int>(left.type));
    CHECK_EQ(right.type_name, left.type_name);
    CHECK_EQ(right.record_id, left.record_id);
    CHECK_EQ(right.date, left.date);
    CHECK_EQ(right.content_length, left.content_length);
    CHECK_EQ(right.start_offset, left.start_offset);
    CHECK_EQ(right.version_end_offset, left.version_end_offset);
    CHECK_EQ(right.header_end_offset, left.header_end_offset);
    CHECK_EQ(right.payload_start_offset, left.payload_start_offset);
    CHECK_EQ(right.payload_end_offset, left.payload_end_offset);
    CHECK_EQ(right.end_offset, left.end_offset);
    CHECK_EQ(right.headers.size(), left.headers.size());
    for (std::size_t h = 0; h < std::min(right.headers.size(),
                                         left.headers.size());
         ++h) {
      CHECK_EQ(right.headers[h].name, left.headers[h].name);
      CHECK_EQ(right.headers[h].value, left.headers[h].value);
      CHECK_EQ(right.headers[h].offset, left.headers[h].offset);
    }
    CHECK_EQ(right.block_digest.value_or(std::string{}),
             left.block_digest.value_or(std::string{}));
    CHECK_EQ(right.payload_digest.value_or(std::string{}),
             left.payload_digest.value_or(std::string{}));
    CHECK_EQ(right.segment_origin_id.value_or(std::string{}),
             left.segment_origin_id.value_or(std::string{}));
    CHECK_EQ(right.segment_number.value_or(0),
             left.segment_number.value_or(0));
    CHECK_EQ(right.segment_length.value_or(0),
             left.segment_length.value_or(0));
    CHECK_EQ(right.concurrent_to, left.concurrent_to);
    CHECK_EQ(right.digest_ok, left.digest_ok);
  }
  CHECK_EQ(actual.collector.payload, expected.collector.payload);
  CHECK_EQ(actual.collector.recoveries, expected.collector.recoveries);
}

void check_chunk_equivalence(const std::string& data,
                             std::size_t chunk_size) {
  const Outcome one_shot = run_once(data);
  const Outcome chunked = run_chunked(data, chunk_size);
  assert_outcomes_equivalent(one_shot, chunked);
}

void test_valid_warc_1_1_with_folding_digest_and_segments() {
  std::string payload;
  payload += "binary\r\n";
  payload.push_back('\x00');
  payload.push_back('\x01');
  payload.push_back('\xfe');
  payload.push_back('\xff');
  const std::string digest = sha1_base32(payload);

  WarcWriter writer;
  writer.version("1.1")
      .field("WARC-Type", "response")
      .field("WARC-Record-ID", "<urn:uuid:basic-1>")
      .field("WARC-Date", "2026-12-12T01:02:03.123456Z")
      .field("WARC-Block-Digest", "sha1:" + digest)
      .field("WARC-Payload-Digest", "sha1:" + digest)
      .field("Content-Length", std::to_string(payload.size()))
      .raw("WARC-X-Folded: first physical\r\n")
      .raw(" continuation value\r\n")
      .raw("\tsecond continuation\r\n")
      .field("WARC-Segment-Number", "7")
      .field("WARC-Segment-Origin-ID", "<urn:uuid:origin-segment>")
      .field("WARC-Segment-Length", "987654")
      .field("WARC-Concurrent-To", "<urn:uuid:concurrent-1>")
      .field("WARC-Concurrent-To", "<urn:uuid:concurrent-2>")
      .field("WARC-Refers-To", "<urn:uuid:refers-to>")
      .field("WARC-Warcinfo-ID", "<urn:uuid:warcinfo>")
      .field("WARC-Target-URI", "https://example.com/path?q=1");
  writer.end_headers().block(payload).tail();
  const std::string data = writer.str();

  const Outcome outcome = run_once(data);
  CHECK_EQ(outcome.result.status, warc::FinishStatus::Clean);
  CHECK_EQ(outcome.collector.errors.size(), 0U);
  CHECK_EQ(outcome.collector.records.size(), 1U);
  if (outcome.collector.records.empty()) return;

  const warc::Record& record = outcome.collector.records[0];
  CHECK(record.version == warc::Version::Warc11);
  CHECK(record.type == warc::RecordType::Response);
  CHECK_EQ(record.type_name, std::string("response"));
  CHECK_EQ(record.record_id, std::string("<urn:uuid:basic-1>"));
  CHECK_EQ(record.date, std::string("2026-12-12T01:02:03.123456Z"));
  CHECK_EQ(record.content_length, payload.size());
  CHECK(record.digest_ok);

  const warc::Header* folded = find_header(record, "WARC-X-Folded");
  CHECK(folded != nullptr);
  if (folded != nullptr) {
    CHECK_EQ(folded->value, std::string("first physical continuation value "
                                        "second continuation"));
  }
  CHECK_EQ(record.segment_number.value_or(0), 7U);
  CHECK_EQ(record.segment_length.value_or(0), 987654U);
  CHECK_EQ(record.segment_origin_id.value_or(std::string{}),
           std::string("<urn:uuid:origin-segment>"));
  CHECK_EQ(record.warcinfo_id.value_or(std::string{}),
           std::string("<urn:uuid:warcinfo>"));
  CHECK_EQ(record.refers_to.value_or(std::string{}),
           std::string("<urn:uuid:refers-to>"));
  CHECK_EQ(record.target_uri.value_or(std::string{}),
           std::string("https://example.com/path?q=1"));
  CHECK_EQ(record.concurrent_to.size(), 2U);
  CHECK_EQ(outcome.collector.payload, payload);

  const std::size_t header_terminator = data.find("\r\n\r\n");
  CHECK(header_terminator != std::string::npos);
  const std::uint64_t payload_start =
      static_cast<std::uint64_t>(header_terminator + 4);
  CHECK_EQ(record.payload_start_offset, payload_start);
  CHECK_EQ(record.payload_end_offset, payload_start + payload.size());
  CHECK_EQ(record.end_offset, static_cast<std::uint64_t>(data.size()));

  check_chunk_equivalence(data, 1);
  check_chunk_equivalence(data, 3);
  check_chunk_equivalence(data, 64);
}

void test_warc_1_0_empty_and_zero_length_payload() {
  const std::string v10 = WarcWriter::minimal("hello", "1.0");
  const Outcome v10_outcome = run_once(v10);
  CHECK_EQ(v10_outcome.result.status, warc::FinishStatus::Clean);
  CHECK_EQ(v10_outcome.collector.errors.size(), 0U);
  CHECK_EQ(v10_outcome.collector.records.size(), 1U);
  if (!v10_outcome.collector.records.empty()) {
    CHECK(v10_outcome.collector.records[0].version ==
          warc::Version::Warc10);
    CHECK_EQ(v10_outcome.collector.payload, std::string("hello"));
  }

  const std::string zero = WarcWriter::minimal("");
  const Outcome zero_outcome = run_once(zero);
  CHECK_EQ(zero_outcome.result.status, warc::FinishStatus::Clean);
  CHECK_EQ(zero_outcome.collector.records.size(), 1U);
  CHECK_EQ(zero_outcome.collector.payload.size(), 0U);
  if (!zero_outcome.collector.records.empty()) {
    const warc::Record& record = zero_outcome.collector.records[0];
    CHECK_EQ(record.content_length, 0U);
    CHECK_EQ(record.payload_start_offset, record.payload_end_offset);
    CHECK_EQ(record.end_offset, static_cast<std::uint64_t>(zero.size()));
  }

  warc::Parser empty_parser;
  const warc::FinishResult empty_result = empty_parser.finish();
  CHECK(empty_result.status == warc::FinishStatus::Empty);
  CHECK_EQ(empty_result.bytes_fed, 0U);
  CHECK_EQ(empty_result.records_completed, 0U);
}

void test_large_binary_chunk_equivalence() {
  std::string payload(200000, '\0');
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<char>((i * 37U + 11U) & 0xffU);
  }
  const std::string data = WarcWriter::minimal(payload);

  for (std::size_t chunk = 1; chunk <= 64; ++chunk) {
    check_chunk_equivalence(data, chunk);
  }
  check_chunk_equivalence(data, 4096);
}

void test_invalid_version_recovery() {
  const std::string valid = WarcWriter::minimal("ok");

  const std::string garbage = "NOT-A-WARC-LINE\r\n" + valid;
  const Outcome garbage_outcome = run_once(garbage);
  CHECK_EQ(garbage_outcome.result.status,
           warc::FinishStatus::CompletedWithErrors);
  CHECK_EQ(garbage_outcome.collector.errors.size(), 1U);
  CHECK(garbage_outcome.collector.errors[0].code ==
        warc::ErrorCode::InvalidVersionLine);
  CHECK_EQ(garbage_outcome.collector.errors[0].offset, 0U);
  CHECK_EQ(garbage_outcome.collector.records.size(), 1U);
  CHECK_EQ(garbage_outcome.collector.recoveries.size(), 1U);
  const std::uint64_t valid_offset =
      static_cast<std::uint64_t>(garbage.size() - valid.size());
  CHECK_EQ(garbage_outcome.collector.recoveries[0], valid_offset);
  if (!garbage_outcome.collector.records.empty()) {
    CHECK_EQ(garbage_outcome.collector.records[0].start_offset,
             valid_offset);
  }
  check_chunk_equivalence(garbage, 1);

  const std::string unsupported = "WARC/2.0\r\n" + valid;
  const Outcome unsupported_outcome = run_once(unsupported);
  CHECK_EQ(unsupported_outcome.collector.errors.size(), 1U);
  CHECK(unsupported_outcome.collector.errors[0].code ==
        warc::ErrorCode::InvalidVersionLine);
  CHECK_EQ(unsupported_outcome.collector.errors[0].offset, 0U);
  CHECK_EQ(unsupported_outcome.collector.records.size(), 1U);
  check_chunk_equivalence(unsupported, 1);
}

void test_missing_and_duplicate_required_headers() {
  const std::string valid = WarcWriter::minimal("ok");

  WarcWriter missing_id;
  missing_id.version("1.1")
      .field("WARC-Type", "response")
      .field("WARC-Date", "2026-12-12T00:00:00Z")
      .field("Content-Length", "2")
      .end_headers()
      .block("ok")
      .tail();
  const std::string missing_stream = missing_id.str() + valid;
  const Outcome missing_outcome = run_once(missing_stream);
  CHECK_EQ(missing_outcome.collector.errors.size(), 1U);
  CHECK(missing_outcome.collector.errors[0].code ==
        warc::ErrorCode::MissingRequiredHeader);
  const std::size_t first_terminator = missing_id.str().find("\r\n\r\n");
  CHECK(first_terminator != std::string::npos);
  const std::uint64_t header_end =
      static_cast<std::uint64_t>(first_terminator + 4);
  CHECK_EQ(missing_outcome.collector.errors[0].offset, header_end - 2);
  CHECK_EQ(missing_outcome.collector.records.size(), 1U);
  CHECK_EQ(missing_outcome.collector.recoveries.size(), 1U);
  CHECK_EQ(missing_outcome.collector.recoveries[0],
           static_cast<std::uint64_t>(missing_id.str().size()));
  check_chunk_equivalence(missing_stream, 1);

  const std::string duplicate_stream =
      "WARC/1.1\r\n"
      "WARC-Type: response\r\n"
      "WARC-TYPE: resource\r\n"
      "WARC-Record-ID: <urn:uuid:duplicate>\r\n"
      "WARC-Date: 2026-12-12T00:00:00Z\r\n"
      "Content-Length: 0\r\n"
      "\r\n"
      "\r\n\r\n" +
      valid;
  const Outcome duplicate_outcome = run_once(duplicate_stream);
  CHECK_EQ(duplicate_outcome.collector.errors.size(), 1U);
  CHECK(duplicate_outcome.collector.errors[0].code ==
        warc::ErrorCode::DuplicateRequiredHeader);
  CHECK_EQ(duplicate_outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(
               duplicate_stream.find("WARC-TYPE")));
  CHECK_EQ(duplicate_outcome.collector.records.size(), 1U);
  check_chunk_equivalence(duplicate_stream, 1);
}

void test_length_errors() {
  const std::string valid = WarcWriter::minimal("ok");

  const std::string invalid_length =
      "WARC/1.1\r\n"
      "WARC-Type: response\r\n"
      "WARC-Record-ID: <urn:uuid:bad-length>\r\n"
      "WARC-Date: 2026-12-12T00:00:00Z\r\n"
      "Content-Length: not-a-number\r\n"
      "\r\n"
      "\r\n\r\n" +
      valid;
  const Outcome invalid_outcome = run_once(invalid_length);
  CHECK_EQ(invalid_outcome.collector.errors.size(), 1U);
  CHECK(invalid_outcome.collector.errors[0].code ==
        warc::ErrorCode::InvalidContentLength);
  CHECK_EQ(invalid_outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(
               invalid_length.find("Content-Length")));
  CHECK_EQ(invalid_outcome.collector.records.size(), 1U);
  check_chunk_equivalence(invalid_length, 1);

  const std::string overflow_length =
      "WARC/1.1\r\n"
      "WARC-Type: response\r\n"
      "WARC-Record-ID: <urn:uuid:overflow>\r\n"
      "WARC-Date: 2026-12-12T00:00:00Z\r\n"
      "Content-Length: 18446744073709551616\r\n"
      "\r\n"
      "\r\n\r\n" +
      valid;
  const Outcome overflow_outcome = run_once(overflow_length);
  CHECK_EQ(overflow_outcome.collector.errors.size(), 1U);
  CHECK(overflow_outcome.collector.errors[0].code ==
        warc::ErrorCode::ContentLengthOverflow);
  CHECK_EQ(overflow_outcome.collector.records.size(), 1U);
  check_chunk_equivalence(overflow_length, 1);
}

void test_invalid_record_type_recovery() {
  const std::string valid = WarcWriter::minimal("");
  WarcWriter invalid_type;
  invalid_type.version("1.1")
      .field("WARC-Type", "bad type")
      .field("WARC-Record-ID", "<urn:uuid:bad-type>")
      .field("WARC-Date", "2026-12-12T00:00:00Z")
      .field("Content-Length", "0")
      .end_headers()
      .tail();
  const std::string stream = invalid_type.str() + valid;
  const Outcome outcome = run_once(stream);
  CHECK_EQ(outcome.collector.errors.size(), 1U);
  CHECK(outcome.collector.errors[0].code ==
        warc::ErrorCode::MalformedHeader);
  CHECK_EQ(outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(
               invalid_type.str().find("WARC-Type")));
  CHECK_EQ(outcome.collector.records.size(), 1U);
  CHECK_EQ(outcome.collector.recoveries.size(), 1U);
  CHECK_EQ(outcome.collector.recoveries[0],
           static_cast<std::uint64_t>(invalid_type.str().size()));
  check_chunk_equivalence(stream, 1);
}

void test_tail_delimiter_failures_and_recovery() {
  const std::string valid = WarcWriter::minimal("ok");

  WarcWriter corrupt_tail_writer;
  corrupt_tail_writer.version("1.1")
      .field("WARC-Type", "response")
      .field("WARC-Record-ID", "<urn:uuid:bad-tail>")
      .field("WARC-Date", "2026-12-12T00:00:00Z")
      .field("Content-Length", "5")
      .end_headers()
      .block("abcde")
      .raw("\r\n\rX");
  const std::string corrupt_tail = corrupt_tail_writer.str();
  const std::string corrupt_stream = corrupt_tail + valid;
  const Outcome corrupt_outcome = run_once(corrupt_stream);
  CHECK_EQ(corrupt_outcome.collector.errors.size(), 1U);
  CHECK(corrupt_outcome.collector.errors[0].code ==
        warc::ErrorCode::TailDelimiterMissing);
  const std::uint64_t payload_start =
      static_cast<std::uint64_t>(corrupt_tail.find("\r\n\r\n") + 4);
  CHECK_EQ(corrupt_outcome.collector.errors[0].offset,
           payload_start + 5);
  CHECK_EQ(corrupt_outcome.collector.errors[0].detail_offset,
           payload_start + 8);
  CHECK_EQ(corrupt_outcome.collector.records.size(), 1U);
  CHECK_EQ(corrupt_outcome.collector.recoveries.size(), 1U);
  CHECK_EQ(corrupt_outcome.collector.recoveries[0],
           static_cast<std::uint64_t>(corrupt_tail.size()));
  check_chunk_equivalence(corrupt_stream, 1);

  WarcWriter missing_tail_writer;
  missing_tail_writer.version("1.1")
      .field("WARC-Type", "response")
      .field("WARC-Record-ID", "<urn:uuid:missing-tail>")
      .field("WARC-Date", "2026-12-12T00:00:00Z")
      .field("Content-Length", "5")
      .end_headers()
      .block("abcde");
  const std::string missing_tail = missing_tail_writer.str();
  const std::string missing_stream = missing_tail + valid;
  const Outcome missing_outcome = run_once(missing_stream);
  CHECK_EQ(missing_outcome.collector.errors.size(), 1U);
  CHECK(missing_outcome.collector.errors[0].code ==
        warc::ErrorCode::TailDelimiterMissing);
  CHECK_EQ(missing_outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(missing_tail.size()));
  CHECK_EQ(missing_outcome.collector.errors[0].detail_offset,
           static_cast<std::uint64_t>(missing_tail.size()));
  CHECK_EQ(missing_outcome.collector.records.size(), 1U);
  check_chunk_equivalence(missing_stream, 1);
}

void test_truncation_distinctions() {
  const Outcome partial_version = run_once("WARC/1.1");
  CHECK(partial_version.result.status == warc::FinishStatus::Truncated);
  CHECK_EQ(partial_version.collector.errors.size(), 1U);
  CHECK(partial_version.collector.errors[0].code ==
        warc::ErrorCode::TruncatedStream);

  const std::string partial_headers =
      "WARC/1.1\r\nWARC-Type: response\r\n";
  const Outcome partial_headers_outcome = run_once(partial_headers);
  CHECK(partial_headers_outcome.result.status ==
        warc::FinishStatus::Truncated);
  CHECK(partial_headers_outcome.collector.errors[0].code ==
        warc::ErrorCode::TruncatedStream);
  CHECK_EQ(partial_headers_outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(partial_headers.size()));

  const std::string short_payload =
      "WARC/1.1\r\n"
      "WARC-Type: response\r\n"
      "WARC-Record-ID: <urn:uuid:short>\r\n"
      "WARC-Date: 2026-12-12T00:00:00Z\r\n"
      "Content-Length: 10\r\n"
      "\r\n"
      "abc";
  const Outcome short_payload_outcome = run_once(short_payload);
  CHECK(short_payload_outcome.result.status ==
        warc::FinishStatus::Truncated);
  CHECK(short_payload_outcome.collector.errors[0].code ==
        warc::ErrorCode::TruncatedStream);
  CHECK_EQ(short_payload_outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(short_payload.size()));

  WarcWriter partial_tail;
  partial_tail.version("1.1")
      .field("WARC-Type", "response")
      .field("WARC-Record-ID", "<urn:uuid:partial-tail>")
      .field("WARC-Date", "2026-12-12T00:00:00Z")
      .field("Content-Length", "3")
      .end_headers()
      .block("abc")
      .raw("\r\n");
  const std::string partial_tail_data = partial_tail.str();
  const Outcome partial_tail_outcome = run_once(partial_tail_data);
  CHECK(partial_tail_outcome.result.status ==
        warc::FinishStatus::Truncated);
  CHECK(partial_tail_outcome.collector.errors[0].code ==
        warc::ErrorCode::TailDelimiterMissing);
  CHECK_EQ(partial_tail_outcome.collector.errors[0].offset,
           static_cast<std::uint64_t>(partial_tail_data.size() - 2));
}

void test_digest_mismatch_is_record_error_but_framing_continues() {
  const std::string payload = "integrity-check";
  WarcWriter writer;
  writer.version("1.1")
      .field("WARC-Type", "response")
      .field("WARC-Record-ID", "<urn:uuid:bad-digest>")
      .field("WARC-Date", "2026-12-12T00:00:00Z")
      .field("WARC-Block-Digest",
             "sha1:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA")
      .field("Content-Length", std::to_string(payload.size()))
      .end_headers()
      .block(payload)
      .tail();
  const Outcome outcome = run_once(writer.str());
  CHECK(outcome.result.status ==
        warc::FinishStatus::CompletedWithErrors);
  CHECK_EQ(outcome.collector.records.size(), 1U);
  CHECK_EQ(outcome.collector.errors.size(), 1U);
  CHECK(outcome.collector.errors[0].code ==
        warc::ErrorCode::DigestMismatch);
  if (!outcome.collector.records.empty()) {
    CHECK(!outcome.collector.records[0].digest_ok);
    CHECK_EQ(outcome.collector.records[0].errors.size(), 1U);
    CHECK(outcome.collector.records[0].errors[0].code ==
          warc::ErrorCode::DigestMismatch);
  }
  CHECK_EQ(outcome.collector.payload, payload);
}

void test_reset_allows_reuse() {
  Collector collector;
  warc::Parser parser(collector.events());
  parser.feed(byte_span(WarcWriter::minimal("first")));
  CHECK_EQ(parser.finish().records_completed, 1U);
  parser.reset();
  parser.feed(byte_span(WarcWriter::minimal("second")));
  const warc::FinishResult result = parser.finish();
  CHECK_EQ(result.records_completed, 1U);
  CHECK_EQ(collector.records.size(), 2U);
}

}  // namespace

int main() {
  test_digest_known_answers();
  test_valid_warc_1_1_with_folding_digest_and_segments();
  test_warc_1_0_empty_and_zero_length_payload();
  test_large_binary_chunk_equivalence();
  test_invalid_version_recovery();
  test_missing_and_duplicate_required_headers();
  test_length_errors();
  test_invalid_record_type_recovery();
  test_tail_delimiter_failures_and_recovery();
  test_truncation_distinctions();
  test_digest_mismatch_is_record_error_but_framing_continues();
  test_reset_allows_reuse();

  if (g_failures == 0) {
    std::cout << "All WARC stream parser tests passed.\n";
    return 0;
  }
  std::cerr << g_failures << " WARC parser test check(s) failed.\n";
  return 1;
}
