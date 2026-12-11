#ifndef WARC_STREAM_WARC_HPP
#define WARC_STREAM_WARC_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace warc {

using ByteSpan = std::span<const std::uint8_t>;

enum class Version : std::uint8_t {
  Warc10,
  Warc11,
};

enum class RecordType : std::uint8_t {
  Warcinfo,
  Response,
  Resource,
  Request,
  Metadata,
  Revisit,
  Conversion,
  Continuation,
  Unknown,
};

enum class ErrorCode : std::uint8_t {
  InvalidVersionLine,
  MalformedHeader,
  MissingRequiredHeader,
  EmptyRequiredHeader,
  DuplicateRequiredHeader,
  InvalidContentLength,
  ContentLengthOverflow,
  InvalidTimestamp,
  InvalidDigest,
  DigestMismatch,
  TailDelimiterMissing,
  HeaderBlockTooLarge,
  TruncatedStream,
};

enum class FinishStatus : std::uint8_t {
  Empty,
  Clean,
  CompletedWithErrors,
  Truncated,
};

struct Header {
  std::string name;
  std::string value;
  std::uint64_t offset = 0;
};

struct ParseError {
  ErrorCode code = ErrorCode::MalformedHeader;
  std::uint64_t offset = 0;
  std::uint64_t detail_offset = 0;
  std::string message;
};

struct Record {
  Version version = Version::Warc11;
  RecordType type = RecordType::Unknown;
  std::string type_name;
  std::string record_id;
  std::string date;
  std::uint64_t content_length = 0;

  std::uint64_t start_offset = 0;
  std::uint64_t version_end_offset = 0;
  std::uint64_t header_end_offset = 0;
  std::uint64_t payload_start_offset = 0;
  std::uint64_t payload_end_offset = 0;
  std::uint64_t end_offset = 0;

  std::uint64_t warc_type_header_offset = 0;
  std::uint64_t record_id_header_offset = 0;
  std::uint64_t date_header_offset = 0;
  std::uint64_t content_length_header_offset = 0;

  std::vector<Header> headers;
  std::optional<std::string> block_digest;
  std::optional<std::string> payload_digest;
  std::optional<std::string> segment_origin_id;
  std::optional<std::uint64_t> segment_number;
  std::optional<std::uint64_t> segment_length;
  std::optional<std::string> warcinfo_id;
  std::optional<std::string> refers_to;
  std::optional<std::string> target_uri;
  std::vector<std::string> concurrent_to;

  bool digest_ok = true;
  std::vector<ParseError> errors;
};

struct Events {
  std::function<void(const ParseError&)> error;
  std::function<void(const Record&)> headers;
  std::function<void(std::uint64_t payload_offset, ByteSpan payload)> payload;
  std::function<void(const Record&)> record_end;
  std::function<void(FinishStatus status)> finish;
  std::function<void(std::uint64_t next_record_offset)> recovered;
};

struct Options {
  std::size_t max_header_block_bytes = 2U * 1024U * 1024U;
  std::size_t max_physical_header_line_bytes = 1U * 1024U * 1024U;
  bool strict_crlf = true;
  bool verify_digests = true;
};

struct FinishResult {
  FinishStatus status = FinishStatus::Empty;
  std::uint64_t bytes_fed = 0;
  std::uint64_t records_completed = 0;
  std::uint64_t error_count = 0;
};

class Parser {
 public:
  explicit Parser(Events events = {}, Options options = {});
  ~Parser();
  Parser(const Parser&) = delete;
  Parser& operator=(const Parser&) = delete;
  Parser(Parser&&) noexcept;
  Parser& operator=(Parser&&) noexcept;

  void feed(ByteSpan data);
  FinishResult finish();
  void reset();

  std::uint64_t bytes_fed() const noexcept;
  std::uint64_t records_completed() const noexcept;
  std::uint64_t error_count() const noexcept;
  const Record& current_record() const noexcept;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

const char* error_code_name(ErrorCode code) noexcept;
const char* finish_status_name(FinishStatus status) noexcept;
std::string to_lower_ascii(std::string_view value);
bool equals_ignore_case(std::string_view left, std::string_view right) noexcept;
RecordType classify_record_type(std::string_view type_name) noexcept;
bool is_valid_warc_date(std::string_view value) noexcept;

}  // namespace warc

#endif
