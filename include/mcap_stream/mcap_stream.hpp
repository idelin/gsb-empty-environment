#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mcap_stream {

inline constexpr std::uint8_t kMagic[8] = {
    0x89, 'M', 'C', 'A', 'P', '0', '\r', '\n'};
inline constexpr std::size_t kMagicSize = sizeof(kMagic);
inline constexpr std::size_t kRecordPrefixSize = 9;

enum class Opcode : std::uint8_t {
  Reserved = 0x00,
  Header = 0x01,
  Footer = 0x02,
  Schema = 0x03,
  Channel = 0x04,
  Message = 0x05,
  Chunk = 0x06,
  MessageIndex = 0x07,
  ChunkIndex = 0x08,
  Attachment = 0x09,
  AttachmentIndex = 0x0A,
  Statistics = 0x0B,
  Metadata = 0x0C,
  MetadataIndex = 0x0D,
  SummaryOffset = 0x0E,
  DataEnd = 0x0F,
};

// Some early draft/tooling descriptions number DataEnd as 0x10.  The parser
// accepts that body when it has the exact four-byte DataEnd layout; any other
// 0x10 record remains an unknown extension and is skipped by its length.
inline constexpr std::uint8_t kDataEndLegacyOpcode = 0x10;

enum class ErrorKind {
  Ok,
  MagicMismatch,
  TrailingMagicMismatch,
  TruncatedStream,
  RecordHeaderTruncated,
  RecordLengthOverflow,
  RecordBodyTooShort,
  InvalidRecordLayout,
  InvalidUtf8,
  UnexpectedFirstRecord,
  UnexpectedTrailingBytes,
  ChunkBounds,
  InnerRecordOverflow,
  InnerRecordTruncated,
  CrcMismatch,
  UnsupportedCompression,
  UnregisteredChannel,
  UnsupportedOpcodeLayout,
  ParserAlreadyFailed,
};

struct ErrorDetail {
  ErrorKind kind = ErrorKind::Ok;
  std::uint64_t offset = 0;
  std::uint64_t length_offset = 0;
  std::uint8_t opcode = 0;
  std::uint8_t inner_opcode = 0;
  std::uint64_t expected = 0;
  std::uint64_t actual = 0;
  std::string message;
  std::string record_type;
};

class Status {
 public:
  Status() = default;
  explicit Status(ErrorDetail error) : error_(std::move(error)) {}

  bool ok() const noexcept { return error_.kind == ErrorKind::Ok; }
  explicit operator bool() const noexcept { return ok(); }

  const ErrorDetail& error() const noexcept { return error_; }

  static Status success() { return Status{}; }

 private:
  ErrorDetail error_;
};

struct MagicEvent {
  std::uint64_t offset = 0;
  bool trailing = false;
};

struct HeaderEvent {
  std::string profile;
  std::string library;
  std::uint64_t offset = 0;
};

struct SchemaEvent {
  std::uint16_t id = 0;
  std::string name;
  std::string encoding;
  std::vector<std::uint8_t> data;
  std::uint64_t offset = 0;
};

struct ChannelMetadataEntry {
  std::string key;
  std::string value;
};

struct ChannelEvent {
  std::uint16_t id = 0;
  std::uint16_t schema_id = 0;
  std::string topic;
  std::string message_encoding;
  std::vector<ChannelMetadataEntry> metadata;
  std::uint64_t offset = 0;
};

struct MessageEvent {
  std::uint16_t channel_id = 0;
  std::uint32_t sequence = 0;
  std::uint64_t log_time = 0;
  std::uint64_t publish_time = 0;
  std::vector<std::uint8_t> data;
  std::uint64_t offset = 0;
  std::uint64_t chunk_offset = 0;
  bool inside_chunk = false;
};

struct AttachmentEvent {
  std::uint64_t log_time = 0;
  std::uint64_t create_time = 0;
  std::string name;
  std::string media_type;
  std::vector<std::uint8_t> data;
  std::uint64_t offset = 0;
};

struct StatisticsEvent {
  std::uint64_t message_count = 0;
  std::uint16_t schema_count = 0;
  std::uint32_t channel_count = 0;
  std::uint32_t attachment_count = 0;
  std::uint32_t metadata_count = 0;
  std::uint32_t chunk_count = 0;
  std::uint64_t message_start_time = 0;
  std::uint64_t message_end_time = 0;
  std::vector<std::pair<std::uint16_t, std::uint64_t>> channel_message_counts;
  std::uint64_t offset = 0;
};

struct SummaryOffsetEvent {
  std::uint8_t group_opcode = 0;
  std::uint64_t group_start = 0;
  std::uint64_t group_length = 0;
  std::uint64_t offset = 0;
};

struct SummaryEvent {
  std::uint64_t offset = 0;
  std::optional<StatisticsEvent> statistics;
  std::optional<SummaryOffsetEvent> summary_offset;
};

struct DataEndEvent {
  std::uint32_t data_section_crc = 0;
  std::uint64_t offset = 0;
};

struct FooterEvent {
  std::uint64_t summary_start = 0;
  std::uint64_t summary_offset_start = 0;
  std::uint32_t summary_crc = 0;
  std::uint64_t offset = 0;
};

struct ChunkEvent {
  std::uint64_t message_start_time = 0;
  std::uint64_t message_end_time = 0;
  std::uint64_t uncompressed_size = 0;
  std::uint64_t compressed_size = 0;
  std::uint32_t expected_crc = 0;
  std::uint32_t actual_crc = 0;
  std::string compression;
  std::uint64_t offset = 0;
  std::uint64_t payload_offset = 0;
  std::uint64_t payload_size = 0;
};

struct UnknownRecordEvent {
  std::uint8_t opcode = 0;
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

struct RegisteredChannel {
  std::uint16_t id = 0;
  std::uint16_t schema_id = 0;
  std::string topic;
  std::string message_encoding;
};

struct Options {
  // Validate MCAP strings as UTF-8 while decoding.
  bool validate_utf8 = true;

  // Require the trailing magic after Footer when finish() is called.
  bool require_trailing_magic = true;

  // Accept opcode 0x10 with a four-byte body as the legacy DataEnd encoding.
  bool accept_legacy_data_end = true;

  // Safety cap for one decoded string/byte field.  Zero means no cap beyond
  // the enclosing record length.  The parser never allocates for a record
  // merely because its outer length was declared.
  std::uint64_t max_field_bytes = 0;
};

class EventHandler {
 public:
  virtual ~EventHandler() = default;

  virtual void on_magic(const MagicEvent&) {}
  virtual void on_header(const HeaderEvent&) {}
  virtual void on_schema(const SchemaEvent&) {}
  virtual void on_channel(const ChannelEvent&) {}
  virtual void on_message(const MessageEvent&) {}
  virtual void on_attachment(const AttachmentEvent&) {}
  virtual void on_statistics(const StatisticsEvent&) {}
  virtual void on_summary_offset(const SummaryOffsetEvent&) {}
  virtual void on_summary(const SummaryEvent&) {}
  virtual void on_data_end(const DataEndEvent&) {}
  virtual void on_footer(const FooterEvent&) {}
  virtual void on_chunk_begin(const ChunkEvent&) {}
  virtual void on_chunk_end(const ChunkEvent&) {}
  virtual void on_unknown_record(const UnknownRecordEvent&) {}
};

// Streaming MCAP v0 decoder.  One Parser instance is not thread-safe; feed
// bytes from one transport thread and consume callbacks on that same thread.
class Parser {
 public:
  Parser(EventHandler& handler, Options options = {});
  ~Parser();
  Parser(const Parser&) = delete;
  Parser& operator=(const Parser&) = delete;
  Parser(Parser&&) noexcept;
  Parser& operator=(Parser&&) noexcept;

  Status feed(std::span<const std::uint8_t> bytes);
  Status feed(const void* data, std::size_t size) {
    return feed(std::span<const std::uint8_t>(
        static_cast<const std::uint8_t*>(data), size));
  }
  Status finish();
  void reset();

  bool failed() const noexcept;
  const ErrorDetail& last_error() const noexcept;
  std::uint64_t bytes_seen() const noexcept;
  std::size_t committed_channel_count() const noexcept;
  std::optional<RegisteredChannel> committed_channel(std::uint16_t id) const;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

const char* error_kind_name(ErrorKind kind) noexcept;
const char* opcode_name(std::uint8_t opcode) noexcept;
std::uint32_t crc32_ieee(std::span<const std::uint8_t> data,
                         std::uint32_t initial = 0xFFFFFFFFu) noexcept;

}  // namespace mcap_stream
