#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gsb::arrow_ipc {

enum class ErrorCode : std::uint8_t {
  ok = 0,
  truncated_header,
  bad_continuation,
  invalid_metadata_length,
  truncated_metadata,
  bad_flatbuffer,
  invalid_schema,
  invalid_message_order,
  unsupported_message,
  unsupported_compression,
  unsupported_endianness,
  truncated_alignment_padding,
  invalid_alignment_padding,
  truncated_body,
  invalid_record_batch,
  buffer_out_of_range,
  invalid_dictionary,
  undeclared_dictionary,
  invalid_dictionary_layout,
  dictionary_delta_without_base,
  stream_ended,
  trailing_bytes_after_end,
  parser_failed,
  out_of_memory,
};

[[nodiscard]] std::string_view error_code_name(ErrorCode code) noexcept;

struct ParseError {
  ErrorCode code = ErrorCode::ok;
  std::uint64_t offset = 0;
  std::string message;

  [[nodiscard]] std::string to_string() const;
};

enum class TypeKind : std::uint8_t {
  unknown = 0,
  null,
  int_,
  floating_point,
  binary,
  utf8,
  bool_,
  decimal,
  date,
  time,
  timestamp,
  interval,
  list,
  struct_,
  union_,
  fixed_size_binary,
  fixed_size_list,
  map,
  duration,
  large_binary,
  large_utf8,
  large_list,
  run_end_encoded,
  binary_view,
  utf8_view,
  list_view,
  large_list_view,
};

struct TypeInfo {
  TypeKind kind = TypeKind::unknown;
  std::uint8_t raw_type = 0;
  int bit_width = 0;
  int byte_width = 0;
  bool is_signed = true;
  int precision = 0;
};

struct FieldSchema {
  std::string name;
  bool nullable = true;
  TypeInfo type;
  std::optional<std::int64_t> dictionary_id;
  bool dictionary_ordered = false;
  TypeInfo dictionary_index_type;
  std::vector<FieldSchema> children;
};

struct SchemaInfo {
  int metadata_version = 4;
  int endianness = 0;
  std::uint64_t frame_offset = 0;
  std::uint64_t metadata_offset = 0;
  std::vector<FieldSchema> fields;
};

struct FieldNodeInfo {
  std::int64_t length = 0;
  std::int64_t null_count = 0;
};

struct BufferInfo {
  std::int64_t offset = 0;
  std::int64_t length = 0;
};

struct BufferView {
  std::uint32_t index = 0;
  std::uint64_t body_offset = 0;
  std::uint64_t stream_offset = 0;
  std::uint64_t length = 0;
  std::span<const std::byte> bytes;
};

struct RecordBatchInfo {
  std::uint64_t frame_offset = 0;
  std::uint64_t metadata_offset = 0;
  std::uint64_t body_offset = 0;
  std::uint64_t body_length = 0;
  std::int64_t row_count = 0;
  std::vector<FieldNodeInfo> nodes;
  std::vector<BufferInfo> buffers;
  std::vector<BufferView> buffer_views;
  std::span<const std::byte> body;
};

struct DictionaryEvent {
  std::int64_t id = 0;
  bool is_delta = false;
  RecordBatchInfo batch;
};

struct StreamEndInfo {
  // Zero-based absolute offset of the first 0xFF continuation byte in the
  // 8-byte 0xFFFFFFFF/0x00000000 EOS marker.
  std::uint64_t offset = 0;
};

class EventSink {
public:
  virtual ~EventSink();

  virtual void on_schema(const SchemaInfo&) {}
  virtual void on_record_batch(const RecordBatchInfo&) {}
  virtual void on_dictionary_batch(const DictionaryEvent&) {}
  virtual void on_stream_end(const StreamEndInfo&) {}
};

struct ParserOptions {
  bool validate_alignment_padding = true;
  bool track_dictionaries = true;
  std::uint64_t max_metadata_length = 0x7fffffffULL;
};

struct DictionarySnapshot {
  std::int64_t id = 0;
  std::int64_t length = 0;
  std::uint64_t update_count = 0;
  TypeKind value_type = TypeKind::unknown;
  int index_bit_width = 32;
  bool index_is_signed = true;
  int offset_width = 4;
  int fixed_value_width = 0;
  bool bit_packed_values = false;
  std::vector<std::byte> validity;
  std::vector<std::byte> offsets;
  std::vector<std::byte> values;
};

class DictionaryRegistry {
public:
  DictionaryRegistry();
  ~DictionaryRegistry();
  DictionaryRegistry(const DictionaryRegistry&) = delete;
  DictionaryRegistry& operator=(const DictionaryRegistry&) = delete;
  DictionaryRegistry(DictionaryRegistry&&) noexcept;
  DictionaryRegistry& operator=(DictionaryRegistry&&) noexcept;

  void clear();
  [[nodiscard]] bool contains(std::int64_t id) const;
  [[nodiscard]] const DictionarySnapshot* find(std::int64_t id) const;
  [[nodiscard]] std::vector<std::int64_t> ids() const;
  void apply(const DictionaryEvent& event, const SchemaInfo& schema);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

class StreamParser {
public:
  explicit StreamParser(EventSink* sink = nullptr, ParserOptions options = {});
  ~StreamParser();
  StreamParser(const StreamParser&) = delete;
  StreamParser& operator=(const StreamParser&) = delete;
  StreamParser(StreamParser&&) noexcept;
  StreamParser& operator=(StreamParser&&) noexcept;

  void set_sink(EventSink* sink) noexcept;

  // Feeds one arbitrary chunk. Returns false exactly when the stream has
  // entered the failed state; inspect error() for the first violation.
  bool feed(std::span<const std::byte> chunk);
  bool feed_byte(std::byte value);

  // Call after the byte source reaches EOF. A partially received frame is an
  // error rather than a silently truncated event.
  bool finish();
  void reset();

  [[nodiscard]] bool ok() const noexcept;
  [[nodiscard]] bool failed() const noexcept;
  [[nodiscard]] bool finished() const noexcept;
  [[nodiscard]] const ParseError& error() const noexcept;
  [[nodiscard]] std::uint64_t bytes_fed() const noexcept;
  [[nodiscard]] const SchemaInfo* schema() const noexcept;
  [[nodiscard]] DictionaryRegistry& dictionaries() noexcept;
  [[nodiscard]] const DictionaryRegistry& dictionaries() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Convenience sink for tests and small utilities. It copies event metadata and
// borrowed payload bytes so recorded events outlive the feed call. Production
// streaming code should implement EventSink and process views synchronously.
class RecordingSink : public EventSink {
public:
  struct RecordedSchema {
    SchemaInfo schema;
  };
  struct RecordedBatch {
    std::uint64_t kind_sequence = 0;
    RecordBatchInfo batch;
    std::vector<std::byte> body_copy;
    std::vector<std::vector<std::byte>> buffer_copies;
  };
  struct RecordedDictionary {
    DictionaryEvent event;
    std::vector<std::byte> body_copy;
    std::vector<std::vector<std::byte>> buffer_copies;
  };
  struct RecordedEnd {
    StreamEndInfo end;
  };

  void on_schema(const SchemaInfo& schema) override;
  void on_record_batch(const RecordBatchInfo& batch) override;
  void on_dictionary_batch(const DictionaryEvent& dictionary) override;
  void on_stream_end(const StreamEndInfo& end) override;

  std::vector<RecordedSchema> schemas;
  std::vector<RecordedBatch> batches;
  std::vector<RecordedDictionary> dictionaries;
  std::vector<RecordedEnd> ends;

  void clear();
};

}  // namespace gsb::arrow_ipc
