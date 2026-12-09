#include "arrow_ipc/stream_parser.hpp"

#include "arrow_metadata.hpp"
#include "flatbuffer_reader.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gsb::arrow_ipc {

std::string_view error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::ok: return "ok";
    case ErrorCode::truncated_header: return "truncated_header";
    case ErrorCode::bad_continuation: return "bad_continuation";
    case ErrorCode::invalid_metadata_length: return "invalid_metadata_length";
    case ErrorCode::truncated_metadata: return "truncated_metadata";
    case ErrorCode::bad_flatbuffer: return "bad_flatbuffer";
    case ErrorCode::invalid_schema: return "invalid_schema";
    case ErrorCode::invalid_message_order: return "invalid_message_order";
    case ErrorCode::unsupported_message: return "unsupported_message";
    case ErrorCode::unsupported_compression:
      return "unsupported_compression";
    case ErrorCode::unsupported_endianness: return "unsupported_endianness";
    case ErrorCode::truncated_alignment_padding:
      return "truncated_alignment_padding";
    case ErrorCode::invalid_alignment_padding:
      return "invalid_alignment_padding";
    case ErrorCode::truncated_body: return "truncated_body";
    case ErrorCode::invalid_record_batch: return "invalid_record_batch";
    case ErrorCode::buffer_out_of_range: return "buffer_out_of_range";
    case ErrorCode::invalid_dictionary: return "invalid_dictionary";
    case ErrorCode::undeclared_dictionary: return "undeclared_dictionary";
    case ErrorCode::invalid_dictionary_layout: return "invalid_dictionary_layout";
    case ErrorCode::dictionary_delta_without_base:
      return "dictionary_delta_without_base";
    case ErrorCode::stream_ended: return "stream_ended";
    case ErrorCode::trailing_bytes_after_end: return "trailing_bytes_after_end";
    case ErrorCode::parser_failed: return "parser_failed";
    case ErrorCode::out_of_memory: return "out_of_memory";
  }
  return "unknown_error";
}

std::string ParseError::to_string() const {
  return std::string(error_code_name(code)) + " at byte " +
         std::to_string(offset) + ": " + message;
}

EventSink::~EventSink() = default;

void RecordingSink::on_schema(const SchemaInfo& schema) {
  schemas.push_back(RecordedSchema{schema});
}

void RecordingSink::on_record_batch(const RecordBatchInfo& batch) {
  RecordedBatch recorded;
  recorded.batch = batch;
  recorded.body_copy.assign(batch.body.begin(), batch.body.end());
  recorded.buffer_copies.resize(batch.buffer_views.size());
  for (std::size_t i = 0; i < batch.buffer_views.size(); ++i) {
    const BufferView& view = batch.buffer_views[i];
    recorded.buffer_copies[i].assign(view.bytes.begin(), view.bytes.end());
  }
  recorded.batch.body = std::span<const std::byte>(recorded.body_copy);
  for (std::size_t i = 0; i < recorded.batch.buffer_views.size(); ++i) {
    recorded.batch.buffer_views[i].bytes =
        std::span<const std::byte>(recorded.buffer_copies[i]);
  }
  batches.push_back(std::move(recorded));
}

void RecordingSink::on_dictionary_batch(const DictionaryEvent& dictionary) {
  RecordedDictionary recorded;
  recorded.event = dictionary;
  recorded.body_copy.assign(dictionary.batch.body.begin(),
                            dictionary.batch.body.end());
  recorded.buffer_copies.resize(dictionary.batch.buffer_views.size());
  for (std::size_t i = 0; i < dictionary.batch.buffer_views.size(); ++i) {
    const BufferView& view = dictionary.batch.buffer_views[i];
    recorded.buffer_copies[i].assign(view.bytes.begin(), view.bytes.end());
  }
  recorded.event.batch.body =
      std::span<const std::byte>(recorded.body_copy);
  for (std::size_t i = 0; i < recorded.event.batch.buffer_views.size(); ++i) {
    recorded.event.batch.buffer_views[i].bytes =
        std::span<const std::byte>(recorded.buffer_copies[i]);
  }
  dictionaries.push_back(std::move(recorded));
}

void RecordingSink::on_stream_end(const StreamEndInfo& end) {
  ends.push_back(RecordedEnd{end});
}

void RecordingSink::clear() {
  schemas.clear();
  batches.clear();
  dictionaries.clear();
  ends.clear();
}

namespace {

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) noexcept {
  const std::uint64_t remainder = value % alignment;
  return value + (remainder == 0 ? 0 : alignment - remainder);
}

void collect_dictionary_ids(const std::vector<FieldSchema>& fields,
                            std::unordered_set<std::int64_t>& ids) {
  for (const FieldSchema& field : fields) {
    if (field.dictionary_id.has_value()) {
      ids.insert(*field.dictionary_id);
    }
    collect_dictionary_ids(field.children, ids);
  }
}

}  // namespace

struct StreamParser::Impl {
  enum class Stage : std::uint8_t {
    header,
    metadata,
    metadata_padding,
    body,
    body_padding,
    done,
  };

  EventSink* sink = nullptr;
  ParserOptions options{};
  ParseError error{};
  bool failed = false;
  bool finished = false;
  std::uint64_t bytes_fed = 0;

  Stage stage = Stage::header;
  std::array<std::byte, 8> header_bytes{};
  std::size_t header_have = 0;
  std::uint64_t frame_start = 0;
  std::uint64_t metadata_start = 0;
  std::uint32_t metadata_length = 0;
  std::vector<std::byte> metadata;
  std::uint64_t padding_remaining = 0;
  bool padding_is_metadata = true;

  detail::MessageMetadata message;
  std::uint64_t body_start = 0;
  std::uint64_t body_length = 0;
  std::vector<std::byte> body;

  SchemaInfo schema;
  bool has_schema = false;
  std::unordered_set<std::int64_t> declared_dictionary_ids;
  DictionaryRegistry dictionaries;

  void reset_state() {
    EventSink* sink_copy = sink;
    ParserOptions options_copy = options;
    *this = Impl{};
    sink = sink_copy;
    options = options_copy;
  }

  bool feed(std::span<const std::byte> chunk) {
    if (chunk.empty()) {
      return !failed;
    }
    if (failed) {
      return false;
    }
    if (finished) {
      error = ParseError{ErrorCode::stream_ended, bytes_fed,
                         "feed called after EOS marker"};
      failed = true;
      return false;
    }

    const std::uint64_t base_offset = bytes_fed;
    std::size_t consumed = 0;
    try {
      while (consumed < chunk.size() && stage != Stage::done) {
        const std::uint64_t current_offset =
            base_offset + static_cast<std::uint64_t>(consumed);
        switch (stage) {
          case Stage::header:
            consumed += consume_header(chunk.subspan(consumed), current_offset);
            break;
          case Stage::metadata:
            consumed += consume_metadata(chunk.subspan(consumed));
            break;
          case Stage::metadata_padding:
          case Stage::body_padding:
            consumed += consume_padding(chunk.subspan(consumed),
                                         current_offset);
            break;
          case Stage::body:
            consumed += consume_body(chunk.subspan(consumed));
            break;
          case Stage::done:
            break;
        }
      }

      if (stage == Stage::done && consumed < chunk.size()) {
        detail::throw_parse(
            ErrorCode::trailing_bytes_after_end,
            base_offset + static_cast<std::uint64_t>(consumed),
            "bytes remain after the zero-length EOS marker");
      }
    } catch (const detail::FlatBufferError& caught) {
      error = caught.error();
      failed = true;
      return false;
    } catch (const std::bad_alloc&) {
      error = ParseError{ErrorCode::out_of_memory, bytes_fed,
                         "parser allocation failed"};
      failed = true;
      return false;
    } catch (const std::exception& caught) {
      error = ParseError{ErrorCode::parser_failed, bytes_fed, caught.what()};
      failed = true;
      return false;
    }

    bytes_fed += chunk.size();
    return true;
  }

  bool finish() {
    if (failed) {
      return false;
    }
    if (finished) {
      return true;
    }

    ErrorCode code = ErrorCode::truncated_header;
    std::uint64_t offset = bytes_fed;
    std::string message_text =
        "input ended before a complete IPC framing header";

    switch (stage) {
      case Stage::header:
        code = ErrorCode::truncated_header;
        break;
      case Stage::metadata:
        code = ErrorCode::truncated_metadata;
        offset = metadata_start + metadata.size();
        message_text = "input ended before complete FlatBuffer metadata";
        break;
      case Stage::metadata_padding:
      case Stage::body_padding:
        code = ErrorCode::truncated_alignment_padding;
        message_text = "input ended before complete 8-byte alignment padding";
        break;
      case Stage::body:
        code = ErrorCode::truncated_body;
        offset = body_start + body.size();
        message_text = "input ended before complete message body";
        break;
      case Stage::done:
        return true;
    }

    error = ParseError{code, offset, std::move(message_text)};
    failed = true;
    return false;
  }

  std::size_t consume_header(std::span<const std::byte> input,
                             std::uint64_t current_offset) {
    if (header_have == 0) {
      frame_start = current_offset;
    }

    const std::size_t needed = 8 - header_have;
    const std::size_t take = std::min(needed, input.size());
    std::memcpy(header_bytes.data() + header_have, input.data(), take);
    header_have += take;
    if (header_have < 8) {
      return take;
    }

    const auto* raw = reinterpret_cast<const std::uint8_t*>(header_bytes.data());
    const std::uint32_t continuation = detail::load_le32(raw);
    if (continuation != 0xffffffffU) {
      detail::throw_parse(ErrorCode::bad_continuation, frame_start,
                          "expected 0xFFFFFFFF continuation marker");
    }

    const std::int32_t length_signed =
        static_cast<std::int32_t>(detail::load_le32(raw + 4));
    if (length_signed < 0) {
      detail::throw_parse(ErrorCode::invalid_metadata_length,
                          frame_start + 4,
                          "metadata length is negative");
    }

    const auto metadata_length_value =
        static_cast<std::uint32_t>(length_signed);
    if (metadata_length_value == 0) {
      finished = true;
      stage = Stage::done;
      if (sink != nullptr) {
        sink->on_stream_end(StreamEndInfo{frame_start});
      }
      return take;
    }
    if (static_cast<std::uint64_t>(metadata_length_value) >
        options.max_metadata_length) {
      detail::throw_parse(ErrorCode::invalid_metadata_length,
                          frame_start + 4,
                          "metadata length exceeds configured limit");
    }

    metadata_length = metadata_length_value;
    metadata_start = frame_start + 8;
    metadata.clear();
    metadata.reserve(std::min<std::size_t>(
        static_cast<std::size_t>(metadata_length), 1U << 20));
    stage = Stage::metadata;
    return take;
  }

  std::size_t consume_metadata(std::span<const std::byte> input) {
    const std::uint64_t have = metadata.size();
    const std::uint64_t need = metadata_length - have;
    const std::size_t take =
        static_cast<std::size_t>(std::min<std::uint64_t>(need, input.size()));
    if (take == 1) {
      metadata.push_back(input[0]);
    } else {
      metadata.insert(metadata.end(), input.begin(),
                      input.begin() + static_cast<std::ptrdiff_t>(take));
    }

    if (metadata.size() != metadata_length) {
      return take;
    }

    detail::MessageMetadata parsed =
        detail::parse_message_metadata(metadata, metadata_start);
    message = std::move(parsed);

    if (message.kind == detail::MessageKind::schema) {
      if (has_schema) {
        detail::throw_parse(ErrorCode::invalid_message_order, frame_start,
                            "second Schema message in one IPC stream");
      }
      schema = message.schema;
      has_schema = true;
      declared_dictionary_ids.clear();
      collect_dictionary_ids(schema.fields, declared_dictionary_ids);
    } else {
      if (!has_schema) {
        detail::throw_parse(ErrorCode::invalid_message_order, frame_start,
                            "first IPC message must be Schema");
      }
      if (message.kind == detail::MessageKind::dictionary_batch &&
          !declared_dictionary_ids.contains(message.dictionary_id)) {
        detail::throw_parse(
            ErrorCode::undeclared_dictionary, message.dictionary_id_offset,
            "DictionaryBatch references id " +
                std::to_string(message.dictionary_id) +
                " absent from Schema.dictionary");
      }
    }

    body_length = static_cast<std::uint64_t>(message.body_length);
    const std::uint64_t padded_metadata = align_up(metadata_length, 8);
    body_start = metadata_start + padded_metadata;
    padding_remaining = padded_metadata - metadata_length;
    padding_is_metadata = true;
    body.clear();
    stage = padding_remaining == 0 ? Stage::body
                                   : Stage::metadata_padding;
    return take;
  }

  std::size_t consume_padding(std::span<const std::byte> input,
                               std::uint64_t current_offset) {
    const std::size_t take = static_cast<std::size_t>(
        std::min<std::uint64_t>(padding_remaining, input.size()));
    if (options.validate_alignment_padding) {
      for (std::size_t i = 0; i < take; ++i) {
        if (input[i] != std::byte{0}) {
          detail::throw_parse(ErrorCode::invalid_alignment_padding,
                              current_offset + i,
                              "8-byte alignment padding must contain zero bytes");
        }
      }
    }
    padding_remaining -= take;
    if (padding_remaining == 0) {
      if (padding_is_metadata) {
        stage = Stage::body;
      } else {
        stage = Stage::header;
        header_have = 0;
      }
    }
    return take;
  }

  std::size_t consume_body(std::span<const std::byte> input) {
    const std::uint64_t have = body.size();
    const std::uint64_t need = body_length - have;
    const std::size_t take =
        static_cast<std::size_t>(std::min<std::uint64_t>(need, input.size()));
    if (take == 1) {
      body.push_back(input[0]);
    } else {
      body.insert(body.end(), input.begin(),
                  input.begin() + static_cast<std::ptrdiff_t>(take));
    }

    if (body.size() != body_length) {
      return take;
    }

    complete_body();
    return take;
  }

  RecordBatchInfo build_batch_info() const {
    RecordBatchInfo info;
    info.frame_offset = frame_start;
    info.metadata_offset = metadata_start;
    info.body_offset = body_start;
    info.body_length = body_length;
    info.row_count = message.batch.row_count;
    info.nodes = message.batch.nodes;
    info.buffers = message.batch.buffers;
    info.body = std::span<const std::byte>(body);

    for (std::size_t i = 0; i < message.batch.buffers.size(); ++i) {
      const BufferInfo& descriptor = message.batch.buffers[i];
      const auto offset = static_cast<std::uint64_t>(descriptor.offset);
      const auto length = static_cast<std::uint64_t>(descriptor.length);
      if (offset > body_length || length > body_length - offset) {
        const std::uint64_t violation_offset =
            i < message.batch.buffer_offsets.size()
                ? message.batch.buffer_offsets[i]
                : metadata_start;
        detail::throw_parse(
            ErrorCode::buffer_out_of_range, violation_offset,
            "buffer " + std::to_string(i) + " [" +
                std::to_string(descriptor.offset) + ", " +
                std::to_string(descriptor.length) +
                ") is outside body of length " +
                std::to_string(body_length));
      }

      BufferView view;
      view.index = static_cast<std::uint32_t>(i);
      view.body_offset = offset;
      view.stream_offset = body_start + offset;
      view.length = length;
      view.bytes = std::span<const std::byte>(body).subspan(offset, length);
      info.buffer_views.push_back(view);
    }
    return info;
  }

  void complete_body() {
    if (message.kind == detail::MessageKind::schema) {
      if (sink != nullptr) {
        sink->on_schema(schema);
      }
      message = detail::MessageMetadata{};
      stage = Stage::header;
      header_have = 0;
      return;
    }

    RecordBatchInfo batch = build_batch_info();

    if (message.kind == detail::MessageKind::record_batch) {
      if (sink != nullptr) {
        sink->on_record_batch(batch);
      }
    } else {
      DictionaryEvent dictionary;
      dictionary.id = message.dictionary_id;
      dictionary.is_delta = message.dictionary_is_delta;
      dictionary.batch = batch;

      if (options.track_dictionaries) {
        dictionaries.apply(dictionary, schema);
      }
      if (sink != nullptr) {
        sink->on_dictionary_batch(dictionary);
      }
    }

    std::vector<std::byte> released_body;
    body.swap(released_body);
    message = detail::MessageMetadata{};

    const std::uint64_t body_padding =
        align_up(body_length, 8) - body_length;
    padding_remaining = body_padding;
    padding_is_metadata = false;
    stage = body_padding == 0 ? Stage::header : Stage::body_padding;
    header_have = 0;
  }
};

StreamParser::StreamParser(EventSink* sink, ParserOptions options)
    : impl_(std::make_unique<Impl>()) {
  impl_->sink = sink;
  impl_->options = options;
}

StreamParser::~StreamParser() = default;
StreamParser::StreamParser(StreamParser&&) noexcept = default;
StreamParser& StreamParser::operator=(StreamParser&&) noexcept = default;

void StreamParser::set_sink(EventSink* sink) noexcept { impl_->sink = sink; }

bool StreamParser::feed(std::span<const std::byte> chunk) {
  return impl_->feed(chunk);
}

bool StreamParser::feed_byte(std::byte value) {
  return feed(std::span<const std::byte>(&value, 1));
}

bool StreamParser::finish() { return impl_->finish(); }

void StreamParser::reset() { impl_->reset_state(); }

bool StreamParser::ok() const noexcept { return !impl_->failed; }
bool StreamParser::failed() const noexcept { return impl_->failed; }
bool StreamParser::finished() const noexcept { return impl_->finished; }

const ParseError& StreamParser::error() const noexcept { return impl_->error; }

std::uint64_t StreamParser::bytes_fed() const noexcept {
  return impl_->bytes_fed;
}

const SchemaInfo* StreamParser::schema() const noexcept {
  return impl_->has_schema ? &impl_->schema : nullptr;
}

DictionaryRegistry& StreamParser::dictionaries() noexcept {
  return impl_->dictionaries;
}

const DictionaryRegistry& StreamParser::dictionaries() const noexcept {
  return impl_->dictionaries;
}

}  // namespace gsb::arrow_ipc
