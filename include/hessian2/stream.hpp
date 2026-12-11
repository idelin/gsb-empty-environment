#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace hessian2 {

enum class ErrorCode : std::uint8_t {
  Ok = 0,
  Truncated,
  IllegalTag,
  InvalidEncoding,
  InvalidUtf8,
  InvalidChunkLength,
  InvalidChunkSequence,
  UnterminatedChunk,
  ReferenceOutOfRange,
  ClassReferenceOutOfRange,
  NestingLimit,
  ClassFieldLimit,
  ClassTableLimit,
  HeaderTooLarge,
  UnexpectedEndMarker,
  InvalidState
};

const char* error_code_name(ErrorCode code) noexcept;

struct Error {
  ErrorCode code = ErrorCode::Ok;
  std::uint64_t offset = 0;
  std::string message;

  [[nodiscard]] explicit operator bool() const noexcept {
    return code != ErrorCode::Ok;
  }
};

struct Options {
  std::uint32_t max_depth = 4096;
  std::uint32_t max_class_fields = 100000;
  std::uint32_t max_class_definitions = 100000;
  std::uint64_t max_class_header_bytes = 32ULL * 1024ULL * 1024ULL;
  std::uint64_t max_class_type_bytes = 16ULL * 1024ULL * 1024ULL;
  std::uint64_t max_header_string_bytes = 16ULL * 1024ULL * 1024ULL;
  bool reset_tables_per_root = true;
};

enum class EventKind : std::uint8_t {
  Null,
  True,
  False,
  Int,
  Long,
  Double,
  Date,
  String,
  StringChunk,
  Binary,
  BinaryChunk,
  ClassDefinition,
  ObjectBegin,
  ObjectEnd,
  ListBegin,
  ListEnd,
  MapBegin,
  MapEnd,
  Reference
};

const char* event_kind_name(EventKind kind) noexcept;

// All string/byte views and field-name views are owned by the parser and are
// only valid for the duration of on_event(). Copy them if retention is needed.
struct Event {
  EventKind kind = EventKind::Null;

  // Absolute offset of the first byte of the encoded construct.
  std::uint64_t start = 0;
  // Absolute offset immediately after the complete encoded construct.
  std::uint64_t end = 0;
  // For chunk payloads, absolute offset of the first payload byte.
  std::uint64_t data_offset = 0;

  // Class definition id for ClassDefinition and ObjectBegin.
  std::uint32_t class_id = UINT32_MAX;
  // Assigned list/map/object reference id for *_Begin; wire index for Reference.
  std::uint32_t ref_id = 0;

  // Declared length: compact string/binary byte length, chunk 16-bit length
  // (UTF-16 code units for text, bytes for binary), list/object field count.
  std::uint32_t length = 0;
  // Zero-based chunk ordinal within one R/S or A/B sequence.
  std::uint32_t chunk_index = 0;

  std::int64_t integer = 0;
  double real = 0.0;
  bool flag = false;
  bool variable = false;
  bool final_chunk = false;

  // UTF-8 bytes for String/StringChunk and ClassDefinition type.
  std::string_view text;
  // Raw bytes for Binary/BinaryChunk (and the same UTF-8 bytes for text).
  std::span<const std::byte> data;
  // Class field names for ClassDefinition.
  std::span<const std::string_view> field_names;
};

class EventSink {
 public:
  virtual ~EventSink() = default;
  virtual void on_event(const Event& event) = 0;
};

using EventCallback = std::function<void(const Event&)>;

class CallbackSink final : public EventSink {
 public:
  explicit CallbackSink(EventCallback callback)
      : callback_(std::move(callback)) {}

  void on_event(const Event& event) override { callback_(event); }

 private:
  EventCallback callback_;
};

enum class FeedStatus : std::uint8_t { Ok, Error };

class StreamParser {
 public:
  StreamParser(EventSink& sink, Options options = {});
  ~StreamParser();

  StreamParser(const StreamParser&) = delete;
  StreamParser& operator=(const StreamParser&) = delete;
  StreamParser(StreamParser&&) noexcept;
  StreamParser& operator=(StreamParser&&) noexcept;

  // Accepts any byte range and returns as soon as all currently complete
  // events have been delivered. A short construct is retained internally.
  FeedStatus feed(const std::byte* data, std::size_t size);
  FeedStatus feed(std::span<const std::byte> data);

  // Signals end of the byte stream. Reports Truncated/UnterminatedChunk for
  // an incomplete final construct. Returns false after a parsing error.
  bool finish();

  [[nodiscard]] bool failed() const noexcept;
  [[nodiscard]] const Error& error() const noexcept;
  [[nodiscard]] std::uint64_t bytes_fed() const noexcept;
  [[nodiscard]] std::uint64_t events_emitted() const noexcept;
  [[nodiscard]] std::size_t buffered_bytes() const noexcept;
  [[nodiscard]] std::uint32_t current_depth() const noexcept;
  [[nodiscard]] std::uint64_t roots_completed() const noexcept;

  // Clears all protocol tables and buffered state. The sink and options remain.
  void reset();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Convenience for a complete contiguous document.
bool parse_complete(std::span<const std::byte> input, EventSink& sink,
                    const Options& options = {}, Error* error = nullptr);

}  // namespace hessian2
