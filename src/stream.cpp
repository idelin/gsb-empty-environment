#include "hessian2/stream.hpp"

#include <bit>
#include <cstring>
#include <limits>
#include <utility>

namespace hessian2 {

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::Ok: return "ok";
    case ErrorCode::Truncated: return "truncated";
    case ErrorCode::IllegalTag: return "illegal_tag";
    case ErrorCode::InvalidEncoding: return "invalid_encoding";
    case ErrorCode::InvalidUtf8: return "invalid_utf8";
    case ErrorCode::InvalidChunkLength: return "invalid_chunk_length";
    case ErrorCode::InvalidChunkSequence: return "invalid_chunk_sequence";
    case ErrorCode::UnterminatedChunk: return "unterminated_chunk";
    case ErrorCode::ReferenceOutOfRange: return "reference_out_of_range";
    case ErrorCode::ClassReferenceOutOfRange: return "class_reference_out_of_range";
    case ErrorCode::NestingLimit: return "nesting_limit";
    case ErrorCode::ClassFieldLimit: return "class_field_limit";
    case ErrorCode::ClassTableLimit: return "class_table_limit";
    case ErrorCode::HeaderTooLarge: return "header_too_large";
    case ErrorCode::UnexpectedEndMarker: return "unexpected_end_marker";
    case ErrorCode::InvalidState: return "invalid_state";
  }
  return "unknown_error";
}

const char* event_kind_name(EventKind kind) noexcept {
  switch (kind) {
    case EventKind::Null: return "null";
    case EventKind::True: return "true";
    case EventKind::False: return "false";
    case EventKind::Int: return "int";
    case EventKind::Long: return "long";
    case EventKind::Double: return "double";
    case EventKind::Date: return "date";
    case EventKind::String: return "string";
    case EventKind::StringChunk: return "string_chunk";
    case EventKind::Binary: return "binary";
    case EventKind::BinaryChunk: return "binary_chunk";
    case EventKind::ClassDefinition: return "class_definition";
    case EventKind::ObjectBegin: return "object_begin";
    case EventKind::ObjectEnd: return "object_end";
    case EventKind::ListBegin: return "list_begin";
    case EventKind::ListEnd: return "list_end";
    case EventKind::MapBegin: return "map_begin";
    case EventKind::MapEnd: return "map_end";
    case EventKind::Reference: return "reference";
  }
  return "unknown_event";
}

namespace {

constexpr std::uint8_t kTagNull = 'N';       // 0x4e
constexpr std::uint8_t kTagTrue = 'T';       // 0x54
constexpr std::uint8_t kTagFalse = 'F';      // 0x46
constexpr std::uint8_t kTagInt = 'I';        // 0x49
constexpr std::uint8_t kTagDouble = 'D';     // 0x44
constexpr std::uint8_t kTagDateMillis = 'J'; // 0x4a
constexpr std::uint8_t kTagDateMinutes = 'K';// 0x4b
constexpr std::uint8_t kTagLong = 'L';       // 0x4c
constexpr std::uint8_t kTagMap = 'M';        // 0x4d
constexpr std::uint8_t kTagObject = 'O';     // 0x4f
constexpr std::uint8_t kTagRef = 'Q';        // 0x51
constexpr std::uint8_t kTagStringChunk = 'R';// 0x52
constexpr std::uint8_t kTagStringFinal = 'S';// 0x53
constexpr std::uint8_t kTagListVariableTyped = 0x55;
constexpr std::uint8_t kTagListFixedTyped = 'V'; // 0x56
constexpr std::uint8_t kTagListVariableUntyped = 0x57;
constexpr std::uint8_t kTagListFixedUntyped = 0x58;
constexpr std::uint8_t kTagLongAsInt = 0x59;
constexpr std::uint8_t kTagEnd = 'Z';        // 0x5a
constexpr std::uint8_t kTagDoubleZero = 0x5b;
constexpr std::uint8_t kTagDoubleOne = 0x5c;
constexpr std::uint8_t kTagDoubleByte = 0x5d;
constexpr std::uint8_t kTagDoubleShort = 0x5e;
constexpr std::uint8_t kTagDoubleMill = 0x5f;
constexpr std::uint8_t kTagBinaryChunk = 'A';// 0x41
constexpr std::uint8_t kTagBinaryFinal = 'B';// 0x42
constexpr std::uint8_t kTagClassDef = 'C';   // 0x43
constexpr std::uint8_t kTagMapUntyped = 'H'; // 0x48

constexpr std::size_t kCompactThreshold = 64ULL * 1024ULL;
constexpr std::size_t kShrinkCapacity = 1ULL * 1024ULL * 1024ULL;
constexpr std::size_t kShrinkSize = 64ULL * 1024ULL;

enum class Step { Advanced, Waiting, Failed };
enum class Decode { Ok, NeedMore, Invalid };

std::uint16_t load_be16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t load_be32(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

std::uint64_t load_be64(const std::uint8_t* p) noexcept {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) value = (value << 8) | p[i];
  return value;
}

std::string_view as_text(std::span<const std::byte> bytes) noexcept {
  return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::span<const std::byte> as_bytes(std::string_view text) noexcept {
  return std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(text.data()), text.size());
}

struct Utf8Decoder {
  std::uint8_t need = 0;
  std::uint8_t length = 0;
  std::uint8_t first = 0;
  std::uint32_t codepoint = 0;
  std::uint64_t start_offset = 0;

  enum class Result { NeedByte, Codepoint, Invalid };

  Result feed(std::uint8_t byte, std::uint64_t offset, std::uint32_t& produced_units) {
    if (need == 0) {
      start_offset = offset;
      first = byte;
      if (byte < 0x80) {
        codepoint = byte;
        length = 1;
        produced_units = 1;
        return Result::Codepoint;
      }
      if (byte >= 0xC2 && byte <= 0xDF) {
        need = 1;
        length = 2;
        codepoint = byte & 0x1F;
        return Result::NeedByte;
      }
      if (byte >= 0xE0 && byte <= 0xEF) {
        need = 2;
        length = 3;
        codepoint = byte & 0x0F;
        return Result::NeedByte;
      }
      if (byte >= 0xF0 && byte <= 0xF4) {
        need = 3;
        length = 4;
        codepoint = byte & 0x07;
        return Result::NeedByte;
      }
      return Result::Invalid;
    }

    if ((byte & 0xC0) != 0x80) return Result::Invalid;
    codepoint = (codepoint << 6) | (byte & 0x3F);
    --need;
    if (need != 0) return Result::NeedByte;

    if (length == 2 && codepoint < 0x80) return Result::Invalid;
    if (length == 3) {
      if (codepoint < 0x800 || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        return Result::Invalid;
      }
      if (first == 0xE0 && codepoint < 0xA00) return Result::Invalid;
      if (first == 0xED && codepoint >= 0xD000) return Result::Invalid;
    } else if (length == 4) {
      if (codepoint < 0x10000 || codepoint > 0x10FFFF) return Result::Invalid;
      if (first == 0xF0 && codepoint < 0x10000) return Result::Invalid;
      if (first == 0xF4 && codepoint > 0x10FFFF) return Result::Invalid;
    }

    produced_units = codepoint <= 0xFFFF ? 1U : 2U;
    return Result::Codepoint;
  }
};

struct ClassInfo {
  std::uint32_t id = 0;
  std::string type;
  std::uint32_t field_count = 0;
};

enum class FrameKind { List, Map, Object };

struct Frame {
  FrameKind kind = FrameKind::List;
  std::uint32_t ref_id = 0;
  std::uint32_t remaining = 0;
  bool variable = false;
  bool expect_key = true;
  std::uint64_t start = 0;
};

struct HeaderStringState {
  bool active = false;
  bool continuation = false;
  bool in_data = false;
  bool current_final = false;
  std::uint64_t start = 0;
  std::uint32_t declared_units = 0;
  std::uint32_t units = 0;
  std::string data;
  Utf8Decoder utf8;
};

struct ChunkState {
  bool active = false;
  bool is_string = false;
  std::uint64_t sequence_start = 0;
  std::uint32_t chunk_index = 0;
  std::uint8_t marker = 0;
  std::uint64_t marker_offset = 0;
  std::uint32_t declared = 0;
  std::uint32_t units = 0;
  bool final_chunk = false;
  std::vector<std::byte> data;
  Utf8Decoder utf8;
};

struct ClassParse {
  bool active = false;
  std::uint64_t start = 0;
  std::string type;
  std::uint32_t field_count = 0;
  std::uint32_t fields_seen = 0;
  std::vector<std::string> field_names;
};

struct PendingContainer {
  bool active = false;
  FrameKind kind = FrameKind::List;
  std::uint8_t tag = 0;
  std::uint64_t start = 0;
  std::uint32_t fixed_length = 0;
  bool variable = false;
  bool typed = false;
  bool length_after_type = false;
  std::string type;
};

struct PendingInt {
  enum class Purpose { Reference, ClassRef, ListLength };
  bool active = false;
  Purpose purpose = Purpose::Reference;
  std::uint64_t start = 0;
};

enum class HeaderPurpose { ClassType, ClassField, ContainerType };

}  // namespace

struct StreamParser::Impl {
  EventSink& sink;
  Options options;

  std::vector<std::byte> buffer;
  std::size_t pos = 0;
  std::uint64_t base_offset = 0;
  std::uint64_t fed = 0;
  std::uint64_t event_count = 0;
  std::uint64_t root_count = 0;

  bool failed = false;
  bool eof = false;
  Error error;

  std::vector<ClassInfo> classes;
  std::uint32_t class_count = 0;
  std::uint64_t class_type_bytes = 0;
  std::uint64_t class_header_bytes = 0;

  std::vector<Frame> frames;
  std::uint64_t ref_count = 0;

  enum class Mode {
    Value,
    ClassHeader,
    HeaderString,
    PendingInt,
    ChunkMarker,
    ChunkData
  };
  Mode mode = Mode::Value;
  HeaderPurpose header_purpose = HeaderPurpose::ClassType;

  HeaderStringState header;
  ChunkState chunk;
  ClassParse class_parse;
  PendingContainer pending_container;
  PendingInt pending_int;

  Impl(EventSink& sink_ref, Options parser_options)
      : sink(sink_ref), options(std::move(parser_options)) {}

  [[nodiscard]] std::uint64_t offset_at(std::size_t index) const noexcept {
    return base_offset + static_cast<std::uint64_t>(index);
  }

  [[nodiscard]] std::uint64_t current_offset() const noexcept {
    return offset_at(pos);
  }

  [[nodiscard]] std::size_t available() const noexcept { return buffer.size() - pos; }

  void fail(ErrorCode code, std::uint64_t offset, std::string message) {
    failed = true;
    error = Error{code, offset, std::move(message)};
  }

  void emit(const Event& event) {
    ++event_count;
    sink.on_event(event);
  }

  void compact() {
    if (pos == 0) return;
    const std::size_t remaining = buffer.size() - pos;
    if (remaining != 0) {
      std::memmove(buffer.data(), buffer.data() + pos, remaining);
    }
    buffer.resize(remaining);
    base_offset += static_cast<std::uint64_t>(pos);
    pos = 0;

    if (buffer.capacity() > kShrinkCapacity && buffer.size() < kShrinkSize) {
      std::vector<std::byte> tight;
      tight.reserve(buffer.size());
      tight.insert(tight.end(), buffer.begin(), buffer.end());
      buffer.swap(tight);
    }
  }

  void compact_if_needed() {
    if (pos >= kCompactThreshold) compact();
  }

  void reset_state() {
    std::vector<std::byte>().swap(buffer);
    pos = 0;
    base_offset = 0;
    fed = 0;
    event_count = 0;
    root_count = 0;
    failed = false;
    eof = false;
    error = Error{};
    classes.clear();
    classes.shrink_to_fit();
    class_count = 0;
    class_type_bytes = 0;
    class_header_bytes = 0;
    frames.clear();
    frames.shrink_to_fit();
    ref_count = 0;
    mode = Mode::Value;
    header_purpose = HeaderPurpose::ClassType;
    header = HeaderStringState{};
    chunk = ChunkState{};
    class_parse = ClassParse{};
    pending_container = PendingContainer{};
    pending_int = PendingInt{};
  }

  FeedStatus feed(const std::byte* data, std::size_t size) {
    if (failed) return FeedStatus::Error;
    if (size != 0) {
      fed += static_cast<std::uint64_t>(size);
      buffer.insert(buffer.end(), data, data + size);
    }
    pump();
    return failed ? FeedStatus::Error : FeedStatus::Ok;
  }

  bool finish() {
    eof = true;
    pump();
    return !failed;
  }

  void pump() {
    while (!failed) {
      compact_if_needed();
      const Step step_result = step_once();
      if (step_result == Step::Failed) break;
      if (step_result == Step::Waiting) {
        if (eof) handle_eof_wait();
        break;
      }
    }
    compact();
  }

  void handle_eof_wait() {
    if (mode == Mode::Value && frames.empty() && pos == buffer.size()) return;

    switch (mode) {
      case Mode::ChunkMarker:
        fail(ErrorCode::UnterminatedChunk, chunk.sequence_start,
             "non-final chunk has no R/S or A/B terminator");
        return;
      case Mode::HeaderString:
        if (header.continuation && !header.in_data) {
          fail(ErrorCode::UnterminatedChunk, header.start,
               "non-final text chunk has no R/S terminator");
          return;
        }
        break;
      case Mode::ChunkData:
        fail(ErrorCode::Truncated, fed, "chunk payload is truncated");
        return;
      case Mode::ClassHeader:
      case Mode::PendingInt:
      case Mode::Value:
        break;
    }
    fail(ErrorCode::Truncated, fed, "Hessian value ends before completion");
  }

  Step step_once() {
    switch (mode) {
      case Mode::Value: return step_value();
      case Mode::ClassHeader: return step_class_header();
      case Mode::HeaderString: return step_header_string();
      case Mode::PendingInt: return step_pending_int();
      case Mode::ChunkMarker: return step_chunk_marker();
      case Mode::ChunkData: return step_chunk_data();
    }
    fail(ErrorCode::InvalidState, 0, "unknown parser mode");
    return Step::Failed;
  }

  Decode decode_int(std::size_t at, std::int32_t& value, std::size_t& width) const {
    if (at >= buffer.size()) return Decode::NeedMore;
    const std::uint8_t tag = static_cast<std::uint8_t>(buffer[at]);

    if (tag >= 0x80 && tag <= 0xBF) {
      value = static_cast<std::int32_t>(tag) - 0x90;
      width = 1;
      return Decode::Ok;
    }
    if (tag >= 0xC0 && tag <= 0xCF) {
      if (buffer.size() - at < 2) return Decode::NeedMore;
      const std::uint32_t bits =
          (static_cast<std::uint32_t>(static_cast<std::int32_t>(tag) - 0xC8) << 8) |
          static_cast<std::uint8_t>(buffer[at + 1]);
      value = static_cast<std::int32_t>(bits);
      width = 2;
      return Decode::Ok;
    }
    if (tag >= 0xD0 && tag <= 0xD7) {
      if (buffer.size() - at < 3) return Decode::NeedMore;
      const std::uint32_t bits =
          (static_cast<std::uint32_t>(static_cast<std::int32_t>(tag) - 0xD4) << 16) |
          (static_cast<std::uint32_t>(static_cast<std::uint8_t>(buffer[at + 1])) << 8) |
          static_cast<std::uint8_t>(buffer[at + 2]);
      value = static_cast<std::int32_t>(bits);
      width = 3;
      return Decode::Ok;
    }
    if (tag == kTagInt) {
      if (buffer.size() - at < 5) return Decode::NeedMore;
      value = static_cast<std::int32_t>(load_be32(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + at + 1)));
      width = 5;
      return Decode::Ok;
    }
    return Decode::Invalid;
  }

  Decode decode_long(std::size_t at, std::int64_t& value, std::size_t& width) const {
    if (at >= buffer.size()) return Decode::NeedMore;
    const std::uint8_t tag = static_cast<std::uint8_t>(buffer[at]);

    if (tag >= 0xD8 && tag <= 0xEF) {
      value = static_cast<std::int64_t>(static_cast<std::int32_t>(tag) - 0xE0);
      width = 1;
      return Decode::Ok;
    }
    if (tag >= 0xF0 && tag <= 0xFF) {
      if (buffer.size() - at < 2) return Decode::NeedMore;
      const std::uint32_t bits =
          (static_cast<std::uint32_t>(static_cast<std::int32_t>(tag) - 0xF8) << 8) |
          static_cast<std::uint8_t>(buffer[at + 1]);
      value = static_cast<std::int64_t>(static_cast<std::int32_t>(bits));
      width = 2;
      return Decode::Ok;
    }
    if (tag >= 0x38 && tag <= 0x3F) {
      if (buffer.size() - at < 3) return Decode::NeedMore;
      const std::uint32_t bits =
          (static_cast<std::uint32_t>(static_cast<std::int32_t>(tag) - 0x3C) << 16) |
          (static_cast<std::uint32_t>(static_cast<std::uint8_t>(buffer[at + 1])) << 8) |
          static_cast<std::uint8_t>(buffer[at + 2]);
      value = static_cast<std::int64_t>(static_cast<std::int32_t>(bits));
      width = 3;
      return Decode::Ok;
    }
    if (tag == kTagLongAsInt) {
      if (buffer.size() - at < 5) return Decode::NeedMore;
      const std::int32_t narrowed = static_cast<std::int32_t>(load_be32(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + at + 1)));
      value = static_cast<std::int64_t>(narrowed);
      width = 5;
      return Decode::Ok;
    }
    if (tag == kTagLong) {
      if (buffer.size() - at < 9) return Decode::NeedMore;
      value = static_cast<std::int64_t>(load_be64(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + at + 1)));
      width = 9;
      return Decode::Ok;
    }
    return Decode::Invalid;
  }

  Decode decode_double(std::size_t at, double& value, std::size_t& width) const {
    if (at >= buffer.size()) return Decode::NeedMore;
    const std::uint8_t tag = static_cast<std::uint8_t>(buffer[at]);
    const auto* p = reinterpret_cast<const std::uint8_t*>(buffer.data() + at);

    if (tag == kTagDoubleZero) {
      value = 0.0; width = 1; return Decode::Ok;
    }
    if (tag == kTagDoubleOne) {
      value = 1.0; width = 1; return Decode::Ok;
    }
    if (tag == kTagDoubleByte) {
      if (buffer.size() - at < 2) return Decode::NeedMore;
      value = static_cast<double>(static_cast<std::int8_t>(p[1]));
      width = 2; return Decode::Ok;
    }
    if (tag == kTagDoubleShort) {
      if (buffer.size() - at < 3) return Decode::NeedMore;
      const std::int16_t raw = static_cast<std::int16_t>(
          static_cast<std::uint16_t>((p[1] << 8) | p[2]));
      value = static_cast<double>(raw);
      width = 3; return Decode::Ok;
    }
    if (tag == kTagDoubleMill) {
      if (buffer.size() - at < 4) return Decode::NeedMore;
      const std::uint32_t raw = (static_cast<std::uint32_t>(p[1]) << 16) |
                                (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
      const std::int32_t millis = (raw & 0x00800000U)
                                      ? static_cast<std::int32_t>(raw | 0xFF000000U)
                                      : static_cast<std::int32_t>(raw);
      value = static_cast<double>(millis) / 1000.0;
      width = 4; return Decode::Ok;
    }
    if (tag == kTagDouble) {
      if (buffer.size() - at < 9) return Decode::NeedMore;
      const std::uint64_t bits = load_be64(p + 1);
      value = std::bit_cast<double>(bits);
      width = 9; return Decode::Ok;
    }
    return Decode::Invalid;
  }

  bool validate_utf8(std::string_view text, std::uint64_t start) {
    Utf8Decoder decoder;
    std::uint32_t units = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      const std::uint8_t byte = static_cast<std::uint8_t>(text[i]);
      const auto result = decoder.feed(byte, start + i, units);
      if (result == Utf8Decoder::Result::Invalid) {
        fail(ErrorCode::InvalidUtf8, decoder.start_offset, "invalid UTF-8 encoding");
        return false;
      }
    }
    if (decoder.need != 0) {
      fail(ErrorCode::InvalidUtf8, decoder.start_offset, "truncated UTF-8 sequence");
      return false;
    }
    return true;
  }

  void notify_value_completed() {
    if (frames.empty()) {
      ++root_count;
      if (options.reset_tables_per_root) {
        classes.clear();
        class_count = 0;
        class_type_bytes = 0;
        ref_count = 0;
        class_parse = ClassParse{};
        header = HeaderStringState{};
        chunk = ChunkState{};
        pending_container = PendingContainer{};
        pending_int = PendingInt{};
        mode = Mode::Value;
      }
      return;
    }

    Frame& parent = frames.back();
    if (parent.kind == FrameKind::Object) {
      if (parent.remaining != 0) --parent.remaining;
      if (parent.remaining == 0) close_fixed_frame();
    } else if (parent.kind == FrameKind::List && !parent.variable) {
      if (parent.remaining != 0) --parent.remaining;
      if (parent.remaining == 0) close_fixed_frame();
    } else if (parent.kind == FrameKind::Map) {
      parent.expect_key = !parent.expect_key;
    }
  }

  void close_fixed_frame() {
    Frame frame = std::move(frames.back());
    frames.pop_back();
    const std::uint64_t end = current_offset();
    Event event;
    event.kind = frame.kind == FrameKind::Object ? EventKind::ObjectEnd
                 : EventKind::ListEnd;
    event.start = end;
    event.end = end;
    event.ref_id = frame.ref_id;
    emit(event);
    notify_value_completed();
  }

  void close_variable_frame(std::uint64_t marker_offset) {
    Frame frame = std::move(frames.back());
    frames.pop_back();
    Event event;
    event.kind = frame.kind == FrameKind::Map ? EventKind::MapEnd : EventKind::ListEnd;
    event.start = marker_offset;
    event.end = current_offset();
    event.ref_id = frame.ref_id;
    emit(event);
    notify_value_completed();
  }

  void begin_class_definition(std::uint64_t offset) {
    if (class_count >= options.max_class_definitions) {
      fail(ErrorCode::ClassTableLimit, offset, "class definition table limit exceeded");
      return;
    }
    class_parse = ClassParse{};
    class_parse.active = true;
    class_parse.start = offset;
    class_header_bytes = 0;
    header = HeaderStringState{};
    header.active = true;
    header_purpose = HeaderPurpose::ClassType;
    mode = Mode::HeaderString;
  }

  void begin_class_field_header() {
    header = HeaderStringState{};
    header.active = true;
    header_purpose = HeaderPurpose::ClassField;
    mode = Mode::HeaderString;
  }

  Step step_class_header() {
    if (!class_parse.active) {
      mode = Mode::Value;
      return Step::Waiting;
    }
    const std::uint64_t count_offset = current_offset();
    std::int32_t count = 0;
    std::size_t width = 0;
    const Decode result = decode_int(pos, count, width);
    if (result == Decode::NeedMore) return Step::Waiting;
    if (result == Decode::Invalid) {
      return fail_step(ErrorCode::InvalidEncoding, count_offset,
                       "invalid class field count");
    }
    pos += width;

    if (count < 0 || static_cast<std::uint32_t>(count) > options.max_class_fields) {
      return fail_step(ErrorCode::ClassFieldLimit, count_offset,
                       "class field count exceeds configured limit");
    }

    class_parse.field_count = static_cast<std::uint32_t>(count);
    class_parse.fields_seen = 0;
    class_header_bytes += class_parse.type.size();
    if (class_parse.type.size() > options.max_class_type_bytes ||
        class_header_bytes > options.max_class_header_bytes) {
      return fail_step(ErrorCode::ClassTableLimit, class_parse.start,
                       "class definition header exceeds configured memory limit");
    }

    if (class_parse.field_count == 0) {
      finish_class_definition();
      return failed ? Step::Failed : Step::Advanced;
    }
    begin_class_field_header();
    return Step::Advanced;
  }

  void finish_class_definition() {
    if (failed) return;
    if (class_parse.type.size() > options.max_class_type_bytes ||
        class_type_bytes + class_parse.type.size() > options.max_class_type_bytes) {
      fail(ErrorCode::ClassTableLimit, class_parse.start, "class type table limit exceeded");
      return;
    }
    if (class_header_bytes > options.max_class_header_bytes) {
      fail(ErrorCode::ClassTableLimit, class_parse.start, "class definition header limit exceeded");
      return;
    }

    const std::uint32_t id = class_count++;
    ClassInfo info;
    info.id = id;
    info.type = std::move(class_parse.type);
    info.field_count = class_parse.field_count;
    class_type_bytes += info.type.size();
    classes.push_back(std::move(info));

    std::vector<std::string_view> field_views;
    field_views.reserve(class_parse.field_names.size());
    for (const std::string& name : class_parse.field_names) {
      field_views.push_back(name);
    }

    Event event;
    event.kind = EventKind::ClassDefinition;
    event.start = class_parse.start;
    event.end = current_offset();
    event.class_id = id;
    event.length = class_parse.field_count;
    event.text = classes.back().type;
    event.field_names = field_views;
    emit(event);

    class_parse.active = false;
    class_parse.field_names.clear();
    mode = Mode::Value;
  }

  Step finish_header_string() {
    if (failed) return Step::Failed;
    switch (header_purpose) {
      case HeaderPurpose::ClassType:
        class_parse.type = std::move(header.data);
        mode = Mode::ClassHeader;
        return Step::Advanced;

      case HeaderPurpose::ClassField: {
        const std::size_t name_size = header.data.size();
        class_parse.field_names.push_back(std::move(header.data));
        class_header_bytes += name_size;
        ++class_parse.fields_seen;
        if (class_header_bytes > options.max_class_header_bytes) {
          fail(ErrorCode::ClassTableLimit, class_parse.start,
               "class definition header limit exceeded");
          return Step::Failed;
        }
        if (class_parse.fields_seen == class_parse.field_count) {
          finish_class_definition();
          return failed ? Step::Failed : Step::Advanced;
        }
        begin_class_field_header();
        return Step::Advanced;
      }

      case HeaderPurpose::ContainerType:
        pending_container.type = std::move(header.data);
        if (pending_container.length_after_type) {
          pending_int = PendingInt{};
          pending_int.active = true;
          pending_int.purpose = PendingInt::Purpose::ListLength;
          pending_int.start = pending_container.start;
          mode = Mode::PendingInt;
        } else {
          finalize_container_header();
        }
        return failed ? Step::Failed : Step::Advanced;
    }
    fail(ErrorCode::InvalidState, current_offset(), "unknown header purpose");
    return Step::Failed;
  }

  Step process_header_chunk_data() {
    while (pos < buffer.size()) {
      if (header.units >= header.declared_units) break;
      const std::uint8_t byte = static_cast<std::uint8_t>(buffer[pos]);
      const std::uint64_t byte_offset = current_offset();
      ++pos;
      header.data.push_back(static_cast<char>(byte));
      if (header.data.size() > options.max_header_string_bytes) {
        fail(ErrorCode::HeaderTooLarge, byte_offset, "header string exceeds size limit");
        return Step::Failed;
      }

      std::uint32_t produced_units = 0;
      const auto result = header.utf8.feed(byte, byte_offset, produced_units);
      if (result == Utf8Decoder::Result::Invalid) {
        fail(ErrorCode::InvalidUtf8, header.utf8.start_offset, "invalid UTF-8 encoding");
        return Step::Failed;
      }
      if (result == Utf8Decoder::Result::Codepoint) header.units += produced_units;
      if (header.units > header.declared_units) {
        fail(ErrorCode::InvalidChunkLength, header.utf8.start_offset,
             "text chunk declares fewer UTF-16 code units than its data");
        return Step::Failed;
      }
    }

    if (header.units == header.declared_units && header.utf8.need == 0) {
      if (!header.current_final) {
        header.in_data = false;
        header.units = 0;
        header.declared_units = 0;
        header.utf8 = Utf8Decoder{};
        return Step::Advanced;
      }
      header.active = false;
      return finish_header_string();
    }
    return Step::Waiting;
  }

  Step step_header_string() {
    if (!header.active) {
      mode = Mode::Value;
      return Step::Waiting;
    }

    if (!header.in_data) {
      if (pos >= buffer.size()) return Step::Waiting;
      const std::uint8_t tag = static_cast<std::uint8_t>(buffer[pos]);
      const std::uint64_t tag_offset = current_offset();

      if (!header.continuation) {
        if (tag <= 0x1F) {
          const std::uint32_t length = tag;
          const std::size_t total = 1 + static_cast<std::size_t>(length);
          if (available() < total) return Step::Waiting;
          std::string_view text(reinterpret_cast<const char*>(buffer.data() + pos + 1),
                                length);
          if (!validate_utf8(text, tag_offset + 1)) return Step::Failed;
          if (text.size() > options.max_header_string_bytes) {
            fail(ErrorCode::HeaderTooLarge, tag_offset, "header string exceeds size limit");
            return Step::Failed;
          }
          header.start = tag_offset;
          header.data.assign(text);
          pos += total;
          header.active = false;
          return finish_header_string();
        }

        if (tag >= 0x30 && tag <= 0x33) {
          if (available() < 2) return Step::Waiting;
          const std::uint32_t length =
              ((static_cast<std::uint32_t>(tag) & 0x03U) << 8) |
              static_cast<std::uint8_t>(buffer[pos + 1]);
          const std::size_t total = 2 + static_cast<std::size_t>(length);
          if (available() < total) return Step::Waiting;
          std::string_view text(reinterpret_cast<const char*>(buffer.data() + pos + 2),
                                length);
          if (!validate_utf8(text, tag_offset + 2)) return Step::Failed;
          if (text.size() > options.max_header_string_bytes) {
            fail(ErrorCode::HeaderTooLarge, tag_offset, "header string exceeds size limit");
            return Step::Failed;
          }
          header.start = tag_offset;
          header.data.assign(text);
          pos += total;
          header.active = false;
          return finish_header_string();
        }
      }

      if (tag != kTagStringChunk && tag != kTagStringFinal) {
        fail(ErrorCode::InvalidEncoding, tag_offset, "expected a string encoding");
        return Step::Failed;
      }
      if (available() < 3) return Step::Waiting;

      const std::uint32_t units = load_be16(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + pos + 1));
      pos += 3;
      if (!header.continuation) header.start = tag_offset;
      header.continuation = true;
      header.in_data = true;
      header.current_final = (tag == kTagStringFinal);
      header.declared_units = units;
      header.units = 0;
      header.utf8 = Utf8Decoder{};
      if (header.data.size() > options.max_header_string_bytes) {
        fail(ErrorCode::HeaderTooLarge, tag_offset, "header string exceeds size limit");
        return Step::Failed;
      }
      return Step::Advanced;
    }

    return process_header_chunk_data();
  }

  void finalize_container_header() {
    if (failed) return;
    if (frames.size() >= options.max_depth) {
      fail(ErrorCode::NestingLimit, pending_container.start, "container nesting limit exceeded");
      return;
    }
    if (ref_count >= std::numeric_limits<std::uint32_t>::max()) {
      fail(ErrorCode::InvalidState, pending_container.start, "reference table id overflow");
      return;
    }

    const std::uint32_t ref_id = static_cast<std::uint32_t>(ref_count++);
    Frame frame;
    frame.kind = pending_container.kind;
    frame.ref_id = ref_id;
    frame.remaining = pending_container.fixed_length;
    frame.variable = pending_container.variable;
    frame.expect_key = true;
    frame.start = pending_container.start;
    frames.push_back(frame);

    Event event;
    event.kind = frame.kind == FrameKind::List ? EventKind::ListBegin : EventKind::MapBegin;
    event.start = pending_container.start;
    event.end = current_offset();
    event.ref_id = ref_id;
    event.length = pending_container.fixed_length;
    event.variable = pending_container.variable;
    if (pending_container.typed) event.text = pending_container.type;
    emit(event);

    pending_container.active = false;
    mode = Mode::Value;
    if (!frame.variable && frame.remaining == 0) {
      close_fixed_frame();
    }
  }

  void begin_object(std::uint64_t offset, std::int32_t class_ref) {
    if (class_ref < 0 || static_cast<std::uint32_t>(class_ref) >= class_count) {
      fail(ErrorCode::ClassReferenceOutOfRange, offset, "class definition reference is out of range");
      return;
    }
    if (frames.size() >= options.max_depth) {
      fail(ErrorCode::NestingLimit, offset, "object nesting limit exceeded");
      return;
    }
    if (ref_count >= std::numeric_limits<std::uint32_t>::max()) {
      fail(ErrorCode::InvalidState, offset, "reference table id overflow");
      return;
    }

    const ClassInfo& class_info = classes[static_cast<std::size_t>(class_ref)];
    const std::uint32_t object_ref = static_cast<std::uint32_t>(ref_count++);
    Frame frame;
    frame.kind = FrameKind::Object;
    frame.ref_id = object_ref;
    frame.remaining = class_info.field_count;
    frame.variable = false;
    frame.start = offset;
    frames.push_back(frame);

    Event event;
    event.kind = EventKind::ObjectBegin;
    event.start = offset;
    event.end = current_offset();
    event.ref_id = object_ref;
    event.class_id = class_info.id;
    event.length = class_info.field_count;
    event.text = class_info.type;
    emit(event);
    mode = Mode::Value;
    if (class_info.field_count == 0) {
      close_fixed_frame();
    }
  }

  Step step_pending_int() {
    if (!pending_int.active) {
      mode = Mode::Value;
      return Step::Waiting;
    }
    std::int32_t value = 0;
    std::size_t width = 0;
    const Decode decode_result = decode_int(pos, value, width);
    if (decode_result == Decode::NeedMore) return Step::Waiting;
    const std::uint64_t integer_offset = current_offset();
    if (decode_result == Decode::Invalid) {
      fail(ErrorCode::InvalidEncoding, integer_offset, "expected compact Hessian integer");
      return Step::Failed;
    }
    pos += width;

    const PendingInt::Purpose purpose = pending_int.purpose;
    const std::uint64_t construct_offset = pending_int.start;
    pending_int.active = false;

    if (purpose == PendingInt::Purpose::Reference) {
      if (value < 0 || static_cast<std::uint64_t>(value) >= ref_count) {
        fail(ErrorCode::ReferenceOutOfRange, construct_offset, "object reference index is out of range");
        return Step::Failed;
      }
      Event event;
      event.kind = EventKind::Reference;
      event.start = construct_offset;
      event.end = current_offset();
      event.ref_id = static_cast<std::uint32_t>(value);
      event.integer = value;
      emit(event);
      mode = Mode::Value;
      notify_value_completed();
      return failed ? Step::Failed : Step::Advanced;
    }

    if (purpose == PendingInt::Purpose::ClassRef) {
      begin_object(construct_offset, value);
      return failed ? Step::Failed : Step::Advanced;
    }

    if (value < 0) {
      fail(ErrorCode::InvalidEncoding, construct_offset, "fixed container length is negative");
      return Step::Failed;
    }
    pending_container.fixed_length = static_cast<std::uint32_t>(value);
    pending_container.active = true;
    finalize_container_header();
    return failed ? Step::Failed : Step::Advanced;
  }

  void begin_chunk_sequence(std::uint8_t tag, std::uint64_t offset, std::uint32_t length) {
    chunk = ChunkState{};
    chunk.active = true;
    chunk.is_string = (tag == kTagStringChunk || tag == kTagStringFinal);
    chunk.sequence_start = offset;
    chunk.chunk_index = 0;
    chunk.marker = tag;
    chunk.marker_offset = offset;
    chunk.declared = length;
    chunk.final_chunk = (tag == kTagStringFinal || tag == kTagBinaryFinal);
    if (chunk.is_string) {
      chunk.data.reserve(static_cast<std::size_t>(length) * 3U);
    } else {
      chunk.data.reserve(length);
    }
    mode = Mode::ChunkData;
  }

  Step complete_current_chunk() {
    Event event;
    event.kind = chunk.is_string ? EventKind::StringChunk : EventKind::BinaryChunk;
    event.start = chunk.marker_offset;
    event.end = current_offset();
    event.data_offset = chunk.marker_offset + 3;
    event.ref_id = 0;
    event.length = chunk.declared;
    event.chunk_index = chunk.chunk_index;
    event.final_chunk = chunk.final_chunk;
    event.data = std::span<const std::byte>(chunk.data.data(), chunk.data.size());
    if (chunk.is_string) event.text = as_text(event.data);
    emit(event);

    const bool is_string = chunk.is_string;
    const bool final_chunk = chunk.final_chunk;
    const std::uint64_t sequence_start = chunk.sequence_start;
    const std::uint32_t next_index = chunk.chunk_index + 1;

    if (final_chunk) {
      chunk.active = false;
      mode = Mode::Value;
      notify_value_completed();
      return failed ? Step::Failed : Step::Advanced;
    }

    chunk = ChunkState{};
    chunk.active = true;
    chunk.is_string = is_string;
    chunk.sequence_start = sequence_start;
    chunk.chunk_index = next_index;
    mode = Mode::ChunkMarker;
    return Step::Advanced;
  }

  Step step_chunk_marker() {
    if (!chunk.active) {
      mode = Mode::Value;
      return Step::Waiting;
    }
    if (pos >= buffer.size()) return Step::Waiting;
    const std::uint8_t tag = static_cast<std::uint8_t>(buffer[pos]);
    const std::uint64_t offset = current_offset();

    const bool valid_marker = chunk.is_string
        ? (tag == kTagStringChunk || tag == kTagStringFinal)
        : (tag == kTagBinaryChunk || tag == kTagBinaryFinal);
    if (!valid_marker) {
      fail(ErrorCode::InvalidChunkSequence, offset, "expected matching R/S or A/B chunk marker");
      return Step::Failed;
    }
    if (available() < 3) return Step::Waiting;

    ++pos;
    const std::uint32_t length = load_be16(
        reinterpret_cast<const std::uint8_t*>(buffer.data() + pos));
    pos += 2;

    chunk.marker = tag;
    chunk.marker_offset = offset;
    chunk.declared = length;
    chunk.units = 0;
    chunk.final_chunk = chunk.is_string ? (tag == kTagStringFinal)
                                        : (tag == kTagBinaryFinal);
    chunk.data.clear();
    chunk.utf8 = Utf8Decoder{};
    mode = Mode::ChunkData;
    return Step::Advanced;
  }

  Step step_chunk_data() {
    if (!chunk.active) {
      mode = Mode::Value;
      return Step::Waiting;
    }

    if (!chunk.is_string) {
      const std::size_t wanted = static_cast<std::size_t>(chunk.declared) - chunk.data.size();
      const std::size_t take = std::min(wanted, available());
      if (take != 0) {
        const auto first = buffer.begin() + static_cast<std::ptrdiff_t>(pos);
        const auto last = first + static_cast<std::ptrdiff_t>(take);
        chunk.data.insert(chunk.data.end(), first, last);
        pos += take;
      }
      if (chunk.data.size() == chunk.declared) return complete_current_chunk();
      return Step::Waiting;
    }

    while (pos < buffer.size()) {
      if (chunk.units >= chunk.declared) break;
      const std::uint8_t byte = static_cast<std::uint8_t>(buffer[pos]);
      const std::uint64_t byte_offset = current_offset();
      ++pos;
      chunk.data.push_back(static_cast<std::byte>(byte));

      std::uint32_t produced_units = 0;
      const auto result = chunk.utf8.feed(byte, byte_offset, produced_units);
      if (result == Utf8Decoder::Result::Invalid) {
        fail(ErrorCode::InvalidUtf8, chunk.utf8.start_offset, "invalid UTF-8 encoding");
        return Step::Failed;
      }
      if (result == Utf8Decoder::Result::Codepoint) chunk.units += produced_units;
      if (chunk.units > chunk.declared) {
        fail(ErrorCode::InvalidChunkLength, chunk.utf8.start_offset,
             "text chunk declares fewer UTF-16 code units than its data");
        return Step::Failed;
      }
    }

    if (chunk.units == chunk.declared && chunk.utf8.need == 0) {
      return complete_current_chunk();
    }
    return Step::Waiting;
  }

  Step handle_end_tag(std::uint64_t offset) {
    ++pos;
    if (frames.empty()) {
      fail(ErrorCode::UnexpectedEndMarker, offset, "Z end marker without an open container");
      return Step::Failed;
    }
    const Frame& top = frames.back();
    if (!top.variable) {
      fail(ErrorCode::UnexpectedEndMarker, offset, "fixed-length container cannot use Z");
      return Step::Failed;
    }
    if (top.kind == FrameKind::Map && !top.expect_key) {
      fail(ErrorCode::InvalidEncoding, offset, "map ended after key without value");
      return Step::Failed;
    }
    close_variable_frame(offset);
    return failed ? Step::Failed : Step::Advanced;
  }

  Step step_value() {
    if (pos >= buffer.size()) return Step::Waiting;
    const std::uint8_t tag = static_cast<std::uint8_t>(buffer[pos]);
    const std::uint64_t offset = current_offset();

    if (tag == kTagNull) {
      ++pos;
      Event event; event.kind = EventKind::Null; event.start = offset; event.end = current_offset();
      emit(event);
      notify_value_completed();
      return Step::Advanced;
    }
    if (tag == kTagTrue) {
      ++pos;
      Event event; event.kind = EventKind::True; event.start = offset; event.end = current_offset(); event.flag = true;
      emit(event); notify_value_completed(); return Step::Advanced;
    }
    if (tag == kTagFalse) {
      ++pos;
      Event event; event.kind = EventKind::False; event.start = offset; event.end = current_offset(); event.flag = false;
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if ((tag >= 0x80 && tag <= 0xBF) || (tag >= 0xC0 && tag <= 0xCF) ||
        (tag >= 0xD0 && tag <= 0xD7) || tag == kTagInt) {
      std::int32_t value = 0;
      std::size_t width = 0;
      const Decode result = decode_int(pos, value, width);
      if (result == Decode::NeedMore) return Step::Waiting;
      if (result == Decode::Invalid) return fail_step(ErrorCode::InvalidEncoding, offset, "invalid integer encoding");
      pos += width;
      Event event; event.kind = EventKind::Int; event.start = offset; event.end = current_offset(); event.integer = value;
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if ((tag >= 0xD8 && tag <= 0xEF) || (tag >= 0xF0 && tag <= 0xFF) ||
        (tag >= 0x38 && tag <= 0x3F) || tag == kTagLongAsInt || tag == kTagLong) {
      std::int64_t value = 0;
      std::size_t width = 0;
      const Decode result = decode_long(pos, value, width);
      if (result == Decode::NeedMore) return Step::Waiting;
      if (result == Decode::Invalid) return fail_step(ErrorCode::InvalidEncoding, offset, "invalid long encoding");
      pos += width;
      Event event; event.kind = EventKind::Long; event.start = offset; event.end = current_offset(); event.integer = value;
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if (tag == kTagDouble || (tag >= kTagDoubleZero && tag <= kTagDoubleMill)) {
      double value = 0.0;
      std::size_t width = 0;
      const Decode result = decode_double(pos, value, width);
      if (result == Decode::NeedMore) return Step::Waiting;
      if (result == Decode::Invalid) return fail_step(ErrorCode::InvalidEncoding, offset, "invalid double encoding");
      pos += width;
      Event event; event.kind = EventKind::Double; event.start = offset; event.end = current_offset(); event.real = value;
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if (tag == kTagDateMillis) {
      if (available() < 9) return Step::Waiting;
      const std::int64_t millis = static_cast<std::int64_t>(load_be64(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + pos + 1)));
      pos += 9;
      Event event; event.kind = EventKind::Date; event.start = offset; event.end = current_offset(); event.integer = millis;
      emit(event); notify_value_completed(); return Step::Advanced;
    }
    if (tag == kTagDateMinutes) {
      if (available() < 5) return Step::Waiting;
      const std::int32_t minutes = static_cast<std::int32_t>(load_be32(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + pos + 1)));
      pos += 5;
      Event event; event.kind = EventKind::Date; event.start = offset; event.end = current_offset();
      event.integer = static_cast<std::int64_t>(minutes) * 60000;
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if (tag <= 0x1F || (tag >= 0x30 && tag <= 0x33)) {
      std::uint32_t length = 0;
      std::size_t header_width = 1;
      if (tag <= 0x1F) {
        length = tag;
      } else {
        if (available() < 2) return Step::Waiting;
        length = ((static_cast<std::uint32_t>(tag) & 0x03U) << 8) |
                 static_cast<std::uint8_t>(buffer[pos + 1]);
        header_width = 2;
      }
      const std::size_t total = header_width + length;
      if (available() < total) return Step::Waiting;
      std::string_view text(reinterpret_cast<const char*>(buffer.data() + pos + header_width),
                            length);
      if (!validate_utf8(text, offset + header_width)) return Step::Failed;
      pos += total;
      Event event; event.kind = EventKind::String; event.start = offset; event.end = current_offset();
      event.data_offset = offset + header_width; event.length = length;
      event.text = text; event.data = as_bytes(text);
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if ((tag >= 0x20 && tag <= 0x2F) || (tag >= 0x34 && tag <= 0x37)) {
      std::uint32_t length = 0;
      std::size_t header_width = 1;
      if (tag >= 0x20 && tag <= 0x2F) {
        length = tag - 0x20;
      } else {
        if (available() < 2) return Step::Waiting;
        length = ((static_cast<std::uint32_t>(tag) & 0x03U) << 8) |
                 static_cast<std::uint8_t>(buffer[pos + 1]);
        header_width = 2;
      }
      const std::size_t total = header_width + length;
      if (available() < total) return Step::Waiting;
      const std::byte* data_ptr = buffer.data() + pos + header_width;
      pos += total;
      Event event; event.kind = EventKind::Binary; event.start = offset; event.end = current_offset();
      event.data_offset = offset + header_width; event.length = length;
      event.data = std::span<const std::byte>(data_ptr, length);
      emit(event); notify_value_completed(); return Step::Advanced;
    }

    if (tag == kTagStringChunk || tag == kTagStringFinal ||
        tag == kTagBinaryChunk || tag == kTagBinaryFinal) {
      if (available() < 3) return Step::Waiting;
      ++pos;
      const std::uint32_t length = load_be16(
          reinterpret_cast<const std::uint8_t*>(buffer.data() + pos));
      pos += 2;
      begin_chunk_sequence(tag, offset, length);
      return Step::Advanced;
    }

    if (tag == kTagClassDef) {
      ++pos;
      begin_class_definition(offset);
      return failed ? Step::Failed : Step::Advanced;
    }

    if (tag == kTagMap || tag == kTagMapUntyped) {
      ++pos;
      pending_container = PendingContainer{};
      pending_container.active = true;
      pending_container.kind = FrameKind::Map;
      pending_container.tag = tag;
      pending_container.start = offset;
      pending_container.variable = true;
      pending_container.typed = (tag == kTagMap);
      if (pending_container.typed) {
        header = HeaderStringState{};
        header.active = true;
        header_purpose = HeaderPurpose::ContainerType;
        mode = Mode::HeaderString;
      } else {
        finalize_container_header();
      }
      return failed ? Step::Failed : Step::Advanced;
    }

    if (tag == kTagListVariableTyped || tag == kTagListVariableUntyped ||
        tag == kTagListFixedTyped || tag == kTagListFixedUntyped ||
        (tag >= 0x70 && tag <= 0x7F)) {
      ++pos;
      pending_container = PendingContainer{};
      pending_container.active = true;
      pending_container.kind = FrameKind::List;
      pending_container.tag = tag;
      pending_container.start = offset;

      if (tag == kTagListVariableTyped) {
        pending_container.variable = true;
        pending_container.typed = true;
        header = HeaderStringState{}; header.active = true;
        header_purpose = HeaderPurpose::ContainerType; mode = Mode::HeaderString;
      } else if (tag == kTagListFixedTyped) {
        pending_container.variable = false;
        pending_container.typed = true;
        pending_container.length_after_type = true;
        header = HeaderStringState{}; header.active = true;
        header_purpose = HeaderPurpose::ContainerType; mode = Mode::HeaderString;
      } else if (tag == kTagListVariableUntyped) {
        pending_container.variable = true;
        pending_container.typed = false;
        finalize_container_header();
      } else if (tag == kTagListFixedUntyped) {
        pending_container.variable = false;
        pending_container.typed = false;
        pending_int = PendingInt{}; pending_int.active = true;
        pending_int.purpose = PendingInt::Purpose::ListLength;
        pending_int.start = offset; mode = Mode::PendingInt;
      } else if (tag >= 0x70 && tag <= 0x77) {
        pending_container.variable = false;
        pending_container.typed = true;
        pending_container.fixed_length = static_cast<std::uint32_t>(tag - 0x70);
        header = HeaderStringState{}; header.active = true;
        header_purpose = HeaderPurpose::ContainerType; mode = Mode::HeaderString;
      } else {  // 0x78..0x7f
        pending_container.variable = false;
        pending_container.typed = false;
        pending_container.fixed_length = static_cast<std::uint32_t>(tag - 0x78);
        finalize_container_header();
      }
      return failed ? Step::Failed : Step::Advanced;
    }

    if (tag == kTagObject) {
      ++pos;
      pending_int = PendingInt{};
      pending_int.active = true;
      pending_int.purpose = PendingInt::Purpose::ClassRef;
      pending_int.start = offset;
      mode = Mode::PendingInt;
      return Step::Advanced;
    }

    if (tag >= 0x60 && tag <= 0x6F) {
      const std::int32_t class_ref = static_cast<std::int32_t>(tag - 0x60);
      ++pos;
      begin_object(offset, class_ref);
      return failed ? Step::Failed : Step::Advanced;
    }

    if (tag == kTagRef) {
      ++pos;
      pending_int = PendingInt{};
      pending_int.active = true;
      pending_int.purpose = PendingInt::Purpose::Reference;
      pending_int.start = offset;
      mode = Mode::PendingInt;
      return Step::Advanced;
    }

    if (tag == kTagEnd) return handle_end_tag(offset);

    return fail_step(ErrorCode::IllegalTag, offset, "unknown or reserved Hessian tag");
  }

  Step fail_step(ErrorCode code, std::uint64_t offset, std::string message) {
    fail(code, offset, std::move(message));
    return Step::Failed;
  }
};

StreamParser::StreamParser(EventSink& sink, Options options)
    : impl_(std::make_unique<Impl>(sink, std::move(options))) {}

StreamParser::~StreamParser() = default;
StreamParser::StreamParser(StreamParser&&) noexcept = default;
StreamParser& StreamParser::operator=(StreamParser&&) noexcept = default;

FeedStatus StreamParser::feed(const std::byte* data, std::size_t size) {
  return impl_->feed(data, size);
}

FeedStatus StreamParser::feed(std::span<const std::byte> data) {
  return feed(data.data(), data.size());
}

bool StreamParser::finish() { return impl_->finish(); }

bool StreamParser::failed() const noexcept { return impl_->failed; }
const Error& StreamParser::error() const noexcept { return impl_->error; }
std::uint64_t StreamParser::bytes_fed() const noexcept { return impl_->fed; }
std::uint64_t StreamParser::events_emitted() const noexcept { return impl_->event_count; }

std::size_t StreamParser::buffered_bytes() const noexcept {
  return impl_->buffer.size() + impl_->chunk.data.size() + impl_->header.data.size() +
         impl_->class_parse.type.size();
}

std::uint32_t StreamParser::current_depth() const noexcept {
  return static_cast<std::uint32_t>(impl_->frames.size());
}

std::uint64_t StreamParser::roots_completed() const noexcept { return impl_->root_count; }

void StreamParser::reset() { impl_->reset_state(); }

bool parse_complete(std::span<const std::byte> input, EventSink& sink,
                    const Options& options, Error* error) {
  StreamParser parser(sink, options);
  if (parser.feed(input.data(), input.size()) == FeedStatus::Error) {
    if (error != nullptr) *error = parser.error();
    return false;
  }
  if (!parser.finish()) {
    if (error != nullptr) *error = parser.error();
    return false;
  }
  return true;
}

}  // namespace hessian2
