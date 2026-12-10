#pragma once

// Streaming unpacker for the binary varint-prefix metric stream used by the
// distributed training monitor host.
//
// The wire grammar is the schema-less protobuf wire subset:
//   field   := key_varint value
//   key     := (field_number << 3) | wire_type
//   wire 0  : unsigned LEB128 varint (up to 10 bytes / 64 bits)
//   wire 1  : 8 little-endian fixed bytes
//   wire 2  : length_varint payload; the payload is a nested sub-record that
//             is parsed recursively under the declared length budget
//   wire 3/4: deprecated groups (start/end tag pairs)
//   wire 5  : 4 little-endian fixed bytes
//
// The parser is driven by feeding arbitrary chunks. Every byte goes through
// exactly one state-machine step with its absolute stream offset, so feeding
// one byte at a time, random chunks or one whole block yields the same event
// sequence and the same error offset. Only the small in-flight construct state
// and the nesting frame stack are retained; input chunks are never copied and
// whole frames are never buffered.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace gsb::unpack {

#if defined(__clang__) || defined(__GNUC__)
#define GSB_ALWAYS_INLINE inline __attribute__((always_inline))
#else
#define GSB_ALWAYS_INLINE inline
#endif

inline constexpr std::uint64_t kUnboundedEnd = UINT64_MAX;

enum class WireType : std::uint8_t {
  Varint = 0,
  Fixed64 = 1,
  LengthDelimited = 2,
  StartGroup = 3,
  EndGroup = 4,
  Fixed32 = 5,
};

[[nodiscard]] inline constexpr const char* wire_type_name(WireType type) noexcept {
  switch (type) {
    case WireType::Varint: return "Varint";
    case WireType::Fixed64: return "Fixed64";
    case WireType::LengthDelimited: return "LengthDelimited";
    case WireType::StartGroup: return "StartGroup";
    case WireType::EndGroup: return "EndGroup";
    case WireType::Fixed32: return "Fixed32";
  }
  return "Unknown";
}

enum class EventKind : std::uint8_t {
  Field = 0,
  BeginRecord = 1,
  EndRecord = 2,
  BeginGroup = 3,
  EndGroup = 4,
};

[[nodiscard]] inline constexpr const char* event_kind_name(EventKind kind) noexcept {
  switch (kind) {
    case EventKind::Field: return "Field";
    case EventKind::BeginRecord: return "BeginRecord";
    case EventKind::EndRecord: return "EndRecord";
    case EventKind::BeginGroup: return "BeginGroup";
    case EventKind::EndGroup: return "EndGroup";
  }
  return "Unknown";
}

// One incremental structural event. All offsets are absolute 0-based byte
// positions from the first byte of the stream (independent of chunk cuts).
//
// Event.offset / Event.end meaning by kind:
//   Field        : offset = first byte of the key varint;
//                  end    = exclusive end of the complete field encoding
//                           (for wire 2 this is the declared payload end,
//                           known as soon as the length is decoded; for group
//                           keys it is the end of the key itself).
//   BeginRecord  : offset = first payload byte; end = exclusive payload end.
//   EndRecord    : same bounds as the matching BeginRecord.
//   BeginGroup   : offset = first byte of the start-group key;
//                  end    = one past that key.
//   EndGroup     : offset = first byte of the end-group key;
//                  end    = one past that key.
// Event.value is the decoded integer for Varint/Fixed32/Fixed64 fields and the
// declared length for LengthDelimited fields.
struct Event {
  EventKind kind = EventKind::Field;
  WireType wire = WireType::Varint;
  std::uint64_t field = 0;
  std::uint64_t value = 0;
  std::uint64_t offset = 0;
  std::uint64_t end = 0;

  friend constexpr bool operator==(const Event& lhs, const Event& rhs) noexcept {
    return lhs.kind == rhs.kind && lhs.wire == rhs.wire && lhs.field == rhs.field &&
           lhs.value == rhs.value && lhs.offset == rhs.offset && lhs.end == rhs.end;
  }
};

enum class ErrorCode : std::uint8_t {
  Ok = 0,
  VarintOverflow,
  VarintTruncated,
  InvalidWireType,
  BudgetExceeded,
  NestingTruncated,
  GroupMismatch,
  GroupUnterminated,
};

[[nodiscard]] inline constexpr const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::VarintOverflow: return "VarintOverflow";
    case ErrorCode::VarintTruncated: return "VarintTruncated";
    case ErrorCode::InvalidWireType: return "InvalidWireType";
    case ErrorCode::BudgetExceeded: return "BudgetExceeded";
    case ErrorCode::NestingTruncated: return "NestingTruncated";
    case ErrorCode::GroupMismatch: return "GroupMismatch";
    case ErrorCode::GroupUnterminated: return "GroupUnterminated";
  }
  return "Unknown";
}

// Precise parse failure. `offset` is the absolute offset of the first byte at
// which the violated invariant is observed:
//   VarintOverflow   : the offending varint byte (10th byte with continuation
//                      or payload bits above bit 63).
//   InvalidWireType   : first byte of the key (its low bits encode wire 6/7).
//   BudgetExceeded    : the enclosing record's exclusive end boundary, i.e.
//                      the first byte that would belong to the over-budget
//                      child outside its parent budget.
//   NestingTruncated  : the boundary byte that had to be read but is outside
//                      the declared record (during feeding), or the EOF
//                      offset (total bytes fed) when the stream ends early.
//   VarintTruncated   : EOF offset when a varint is left unterminated.
//   GroupMismatch     : first byte of the mismatching end-group key.
//   GroupUnterminated : EOF offset.
// `detail` carries auxiliary information (varint start offset, declared end
// or field number) for diagnostics.
struct ParseError {
  ErrorCode code = ErrorCode::Ok;
  std::uint64_t offset = 0;
  std::uint64_t detail = 0;
  const char* message = "";

  [[nodiscard]] constexpr bool ok() const noexcept { return code == ErrorCode::Ok; }

  friend bool operator==(const ParseError& lhs, const ParseError& rhs) noexcept {
    return lhs.code == rhs.code && lhs.offset == rhs.offset && lhs.detail == rhs.detail;
  }
};

[[nodiscard]] inline ParseError make_error(ErrorCode code, std::uint64_t offset,
                                           std::uint64_t detail,
                                           const char* message) noexcept {
  return ParseError{code, offset, detail, message};
}

enum class VarintStep : std::uint8_t { NeedMore, Complete, Overflow };

// Incremental unsigned LEB128 decoder with strict 64-bit enforcement. The same
// accumulator is reused for keys, lengths and integer values, and by the
// packed-sequence readers, so all paths share identical offset/overflow rules.
class VarintAccumulator {
public:
  void reset() noexcept {
    value_ = 0;
    start_ = 0;
    shift_ = 0;
    count_ = 0;
  }

  [[nodiscard]] GSB_ALWAYS_INLINE VarintStep absorb(std::uint8_t byte,
                                                    std::uint64_t offset,
                                                    ParseError& error) noexcept {
    if (count_ == 0) start_ = offset;
    ++count_;
    if (count_ <= 9) {
      value_ |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift_;
      shift_ = static_cast<unsigned>(shift_ + 7u);
      if ((byte & 0x80u) == 0) return VarintStep::Complete;
      return VarintStep::NeedMore;
    }
    // The tenth byte may contribute exactly bit 63 and must be terminal.
    if ((byte & 0x80u) != 0 || (byte & 0x7Eu) != 0) {
      error = make_error(ErrorCode::VarintOverflow, offset, start_,
                         "varint exceeds the 64-bit limit (at most 10 bytes; "
                         "the 10th byte may only carry bit 63)");
      return VarintStep::Overflow;
    }
    value_ |= static_cast<std::uint64_t>(byte & 0x01u) << 63;
    return VarintStep::Complete;
  }

  [[nodiscard]] bool active() const noexcept { return count_ != 0; }
  [[nodiscard]] std::uint64_t value() const noexcept { return value_; }
  [[nodiscard]] std::uint64_t start_offset() const noexcept { return start_; }
  [[nodiscard]] unsigned byte_count() const noexcept { return count_; }

private:
  std::uint64_t value_ = 0;
  std::uint64_t start_ = 0;
  unsigned shift_ = 0;
  unsigned count_ = 0;
};

// Default event sink that records every event. Useful for tests and for
// hosts that want the full event sequence; the hot path can instead pass a
// custom sink with an inline `on_event` for zero-allocation processing.
class EventCollector {
public:
  std::vector<Event> events;

  void on_event(const Event& event) { events.push_back(event); }
  void clear() noexcept { events.clear(); }
};

// Minimal sink interface for hosts that prefer a virtual callback boundary.
class IEventHandler {
public:
  virtual ~IEventHandler() = default;
  virtual void handle_event(const Event& event) noexcept = 0;
};

namespace detail {

enum class FrameKind : std::uint8_t { Root, LengthRecord, Group };

struct Frame {
  std::uint64_t start;
  std::uint64_t end;
  std::uint64_t field;
  FrameKind kind;
};

enum class Phase : std::uint8_t { Key, ValueVarint, Length, Fixed };

struct VirtualSinkAdapter {
  IEventHandler* handler;
  void on_event(const Event& event) noexcept { handler->handle_event(event); }
};

}  // namespace detail

// The streaming unpacker engine. It is intentionally a plain class with
// template `feed`/`finish` sink methods so the compiler can inline the event
// dispatch on the hot path. One instance must be used by one thread at a time;
// independent instances may run on different threads.
class UnpackerCore {
public:
  UnpackerCore() {
    frames_.push_back(detail::Frame{0, kUnboundedEnd, 0, detail::FrameKind::Root});
    refresh_top();
  }

  [[nodiscard]] std::uint64_t bytes_fed() const noexcept { return total_; }
  [[nodiscard]] std::size_t nesting_depth() const noexcept { return frames_.size(); }

  // Feeds one chunk. All bytes are processed in order; if a violation is
  // encountered the error is returned at the first offending byte and the
  // unpacker is considered failed (discard it). Events before the failure have
  // already been delivered to the sink.
  template <class Sink>
  ParseError feed(Sink& sink, const std::uint8_t* data, std::size_t size) {
    const std::uint64_t base = total_;
    total_ += static_cast<std::uint64_t>(size);
    for (std::size_t i = 0; i < size; ++i) {
      ParseError error = step(sink, data[i], base + static_cast<std::uint64_t>(i));
      if (!error.ok()) return error;
    }
    return ParseError{};
  }

  template <class Sink>
  ParseError feed(Sink& sink, std::span<const std::uint8_t> chunk) {
    return feed(sink, chunk.data(), chunk.size());
  }

  // Signals end of input. Flushes boundary events for records that end exactly
  // at EOF and reports truncated nesting / incomplete constructs.
  template <class Sink>
  ParseError finish(Sink& sink) {
    if (ParseError error = reconcile_boundary(total_, sink); !error.ok()) return error;

    if (var_.active()) {
      return make_error(ErrorCode::VarintTruncated, total_, var_.start_offset(),
                        "stream ended while a varint encoding was incomplete");
    }
    if (phase_ == detail::Phase::Fixed && fixed_have_ != fixed_need_) {
      return make_error(ErrorCode::NestingTruncated, total_, 0,
                        "stream ended while a fixed-width value was incomplete");
    }
    if (phase_ != detail::Phase::Key) {
      return make_error(ErrorCode::NestingTruncated, total_, 0,
                        "stream ended in the middle of a field encoding");
    }

    while (frames_.size() > 1) {
      const detail::Frame& frame = frames_.back();
      if (frame.kind == detail::FrameKind::LengthRecord) {
        return make_error(ErrorCode::NestingTruncated, total_, frame.end,
                          "length-delimited sub-record is terminated by EOF "
                          "before reaching its declared boundary");
      }
      return make_error(ErrorCode::GroupUnterminated, total_, frame.field,
                        "group has no matching end-group tag before EOF");
    }
    return ParseError{};
  }

private:
  template <class Sink>
  GSB_ALWAYS_INLINE ParseError step(Sink& sink, std::uint8_t byte,
                                   std::uint64_t offset) {
    if (ParseError error = reconcile_boundary(offset, sink); !error.ok()) return error;
    switch (phase_) {
      case detail::Phase::Key:
        return consume_key(sink, byte, offset);
      case detail::Phase::ValueVarint:
        return consume_value_varint(sink, byte, offset);
      case detail::Phase::Length:
        return consume_length(sink, byte, offset);
      case detail::Phase::Fixed:
        return consume_fixed(sink, byte, offset);
    }
    return make_error(ErrorCode::Ok, 0, 0, "unreachable");
  }

  // Closes hard-bounded records whose exclusive end has been reached. A byte
  // at `offset == frame.end` is the first byte outside that record; when the
  // parser is idle between fields the record completed exactly and its End
  // event is emitted. Otherwise a construct crosses the budget boundary.
  template <class Sink>
  GSB_ALWAYS_INLINE ParseError reconcile_boundary(std::uint64_t offset, Sink& sink) {
    while (true) {
      if (!top_hard_ || offset < top_end_) {
        return ParseError{};
      }
      detail::Frame& frame = frames_.back();
      if (phase_ != detail::Phase::Key || var_.active() || fixed_have_ != 0) {
        return make_error(ErrorCode::NestingTruncated, frame.end, frame.field,
                         "a field construct crosses the declared end of its "
                         "enclosing sub-record budget");
      }
      sink.on_event(Event{EventKind::EndRecord, WireType::LengthDelimited, frame.field,
                          frame.end - frame.start, frame.start, frame.end});
      frames_.pop_back();
      refresh_top();
    }
  }

  void refresh_top() {
    const detail::Frame& top = frames_.back();
    top_end_ = top.end;
    top_hard_ = top.kind == detail::FrameKind::LengthRecord;
  }

  template <class Sink>
  GSB_ALWAYS_INLINE ParseError consume_key(Sink& sink, std::uint8_t byte,
                                           std::uint64_t offset) {
    ParseError error;
    const VarintStep step_result = var_.absorb(byte, offset, error);
    if (step_result == VarintStep::Overflow) return error;
    if (step_result == VarintStep::NeedMore) return ParseError{};

    const std::uint64_t key = var_.value();
    const std::uint64_t key_start = var_.start_offset();
    const std::uint64_t key_end = offset + 1;
    var_.reset();

    cur_key_offset_ = key_start;
    cur_field_ = key >> 3;
    const unsigned wire_number = static_cast<unsigned>(key & 0x7u);
    if (wire_number >= 6u) {
      return make_error(ErrorCode::InvalidWireType, key_start, key,
                        "key carries reserved/unsupported wire type 6 or 7");
    }
    const WireType wire = static_cast<WireType>(wire_number);
    cur_wire_ = wire;

    switch (wire) {
      case WireType::Varint:
        phase_ = detail::Phase::ValueVarint;
        return ParseError{};
      case WireType::Fixed64:
        phase_ = detail::Phase::Fixed;
        fixed_need_ = 8;
        fixed_have_ = 0;
        fixed_acc_ = 0;
        return ParseError{};
      case WireType::Fixed32:
        phase_ = detail::Phase::Fixed;
        fixed_need_ = 4;
        fixed_have_ = 0;
        fixed_acc_ = 0;
        return ParseError{};
      case WireType::LengthDelimited:
        phase_ = detail::Phase::Length;
        return ParseError{};
      case WireType::StartGroup:
        sink.on_event(Event{EventKind::Field, wire, cur_field_, 0, key_start, key_end});
        sink.on_event(Event{EventKind::BeginGroup, wire, cur_field_, 0, key_start, key_end});
        frames_.push_back(detail::Frame{key_end, kUnboundedEnd, cur_field_,
                                        detail::FrameKind::Group});
        refresh_top();
        phase_ = detail::Phase::Key;
        return ParseError{};
      case WireType::EndGroup:
        return consume_end_group(sink, key_start, key_end);
    }
    return make_error(ErrorCode::InvalidWireType, key_start, key,
                      "unsupported wire type");
  }

  template <class Sink>
  ParseError consume_end_group(Sink& sink, std::uint64_t key_start,
                               std::uint64_t key_end) {
    const detail::Frame& top = frames_.back();
    if (top.kind != detail::FrameKind::Group || top.field != cur_field_) {
      return make_error(ErrorCode::GroupMismatch, key_start, cur_field_,
                        "end-group key has no matching open start-group with "
                        "the same field number");
    }
    sink.on_event(Event{EventKind::Field, WireType::EndGroup, cur_field_, 0,
                        key_start, key_end});
    sink.on_event(Event{EventKind::EndGroup, WireType::EndGroup, cur_field_, 0,
                        key_start, key_end});
    frames_.pop_back();
    refresh_top();
    phase_ = detail::Phase::Key;
    return ParseError{};
  }

  template <class Sink>
  GSB_ALWAYS_INLINE ParseError consume_value_varint(Sink& sink, std::uint8_t byte,
                                                    std::uint64_t offset) {
    ParseError error;
    const VarintStep step_result = var_.absorb(byte, offset, error);
    if (step_result == VarintStep::Overflow) return error;
    if (step_result == VarintStep::NeedMore) return ParseError{};

    const std::uint64_t value = var_.value();
    var_.reset();
    sink.on_event(Event{EventKind::Field, WireType::Varint, cur_field_, value,
                        cur_key_offset_, offset + 1});
    phase_ = detail::Phase::Key;
    return ParseError{};
  }

  template <class Sink>
  GSB_ALWAYS_INLINE ParseError consume_fixed(Sink& sink, std::uint8_t byte,
                                            std::uint64_t offset) {
    fixed_acc_ |= static_cast<std::uint64_t>(byte) << (8u * fixed_have_);
    ++fixed_have_;
    if (fixed_have_ < fixed_need_) return ParseError{};

    const std::uint64_t value = fixed_acc_;
    const WireType wire = cur_wire_;
    sink.on_event(Event{EventKind::Field, wire, cur_field_, value,
                        cur_key_offset_, offset + 1});
    phase_ = detail::Phase::Key;
    fixed_have_ = 0;
    fixed_need_ = 0;
    fixed_acc_ = 0;
    return ParseError{};
  }

  template <class Sink>
  GSB_ALWAYS_INLINE ParseError consume_length(Sink& sink, std::uint8_t byte,
                                               std::uint64_t offset) {
    ParseError error;
    const VarintStep step_result = var_.absorb(byte, offset, error);
    if (step_result == VarintStep::Overflow) return error;
    if (step_result == VarintStep::NeedMore) return ParseError{};

    const std::uint64_t length = var_.value();
    var_.reset();

    const std::uint64_t payload_start = offset + 1;
    const detail::Frame& parent = frames_.back();
    const detail::FrameKind parent_kind = parent.kind;
    const std::uint64_t parent_end = parent.end;

    if (length > kUnboundedEnd - payload_start) {
      return make_error(ErrorCode::BudgetExceeded, offset, length,
                        "declared length cannot fit in 64-bit offset arithmetic");
    }
    const std::uint64_t payload_end = payload_start + length;

    if (parent_kind == detail::FrameKind::LengthRecord && payload_end > parent_end) {
      return make_error(ErrorCode::BudgetExceeded, parent_end, payload_end,
                        "length-delimited sub-field exceeds the remaining budget "
                        "of its parent sub-record");
    }

    frames_.push_back(detail::Frame{payload_start, payload_end, cur_field_,
                                    detail::FrameKind::LengthRecord});
    refresh_top();
    sink.on_event(Event{EventKind::Field, WireType::LengthDelimited, cur_field_,
                        length, cur_key_offset_, payload_end});
    sink.on_event(Event{EventKind::BeginRecord, WireType::LengthDelimited,
                        cur_field_, length, payload_start, payload_end});
    phase_ = detail::Phase::Key;
    return ParseError{};
  }

  std::uint64_t total_ = 0;
  std::vector<detail::Frame> frames_;
  std::uint64_t top_end_ = kUnboundedEnd;
  bool top_hard_ = false;
  VarintAccumulator var_;
  detail::Phase phase_ = detail::Phase::Key;

  std::uint64_t cur_key_offset_ = 0;
  std::uint64_t cur_field_ = 0;
  WireType cur_wire_ = WireType::Varint;

  std::uint64_t fixed_acc_ = 0;
  unsigned fixed_have_ = 0;
  unsigned fixed_need_ = 0;
};

// Convenience non-template wrapper around UnpackerCore with a virtual sink.
// Use UnpackerCore directly (with a concrete sink) for maximum throughput.
class StreamUnpacker {
public:
  StreamUnpacker() = default;

  ParseError feed(IEventHandler& handler, const std::uint8_t* data, std::size_t size) {
    detail::VirtualSinkAdapter adapter{&handler};
    return core_.feed(adapter, data, size);
  }

  ParseError feed(IEventHandler& handler, std::span<const std::uint8_t> chunk) {
    return feed(handler, chunk.data(), chunk.size());
  }

  ParseError finish(IEventHandler& handler) {
    detail::VirtualSinkAdapter adapter{&handler};
    return core_.finish(adapter);
  }

  [[nodiscard]] std::uint64_t bytes_fed() const noexcept { return core_.bytes_fed(); }
  [[nodiscard]] std::size_t nesting_depth() const noexcept { return core_.nesting_depth(); }

private:
  UnpackerCore core_;
};

// Sink for packed scalar runs: one callback per decoded element. The sink
// implements `on_packed_value(index, value, offset)` where offset is the
// absolute offset of the element's first byte inside the whole stream (the
// decoder is initialized with the packed payload's absolute start offset).
class PackedValueCollector {
public:
  struct Value {
    std::uint64_t index = 0;
    std::uint64_t value = 0;
    std::uint64_t offset = 0;
  };

  std::vector<Value> values;

  void on_packed_value(std::uint64_t index, std::uint64_t value,
                       std::uint64_t offset) {
    values.push_back(Value{index, value, offset});
  }
};

class PackedVarintDecoder {
public:
  void begin(std::uint64_t region_offset) noexcept {
    next_offset_ = region_offset;
    index_ = 0;
    accumulator_.reset();
  }

  template <class ConcreteSink>
  ParseError feed(ConcreteSink& sink, const std::uint8_t* data, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
      const std::uint64_t offset = next_offset_;
      ++next_offset_;
      ParseError error;
      const VarintStep step_result = accumulator_.absorb(data[i], offset, error);
      if (step_result == VarintStep::Overflow) return error;
      if (step_result == VarintStep::Complete) {
        sink.on_packed_value(index_++, accumulator_.value(),
                             accumulator_.start_offset());
        accumulator_.reset();
      }
    }
    return ParseError{};
  }

  template <class ConcreteSink>
  ParseError feed(ConcreteSink& sink, std::span<const std::uint8_t> chunk) {
    return feed(sink, chunk.data(), chunk.size());
  }

  ParseError finish() {
    if (accumulator_.active()) {
      return make_error(ErrorCode::VarintTruncated, next_offset_,
                         accumulator_.start_offset(),
                         "packed varint sequence ends in the middle of an integer");
    }
    return ParseError{};
  }

  [[nodiscard]] std::uint64_t element_count() const noexcept { return index_; }

private:
  VarintAccumulator accumulator_;
  std::uint64_t next_offset_ = 0;
  std::uint64_t index_ = 0;
};

// Split-safe incremental decoder for contiguous packed fixed-width sequences
// (Width = 4 for fixed32/float, Width = 8 for fixed64/double), little-endian.
template <unsigned Width>
class PackedFixedDecoder {
  static_assert(Width == 4 || Width == 8, "PackedFixedDecoder supports Width 4 or 8");

public:
  void begin(std::uint64_t region_offset) noexcept {
    next_offset_ = region_offset;
    index_ = 0;
    accumulator_ = 0;
    have_ = 0;
    element_start_ = region_offset;
  }

  template <class ConcreteSink>
  ParseError feed(ConcreteSink& sink, const std::uint8_t* data, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
      const std::uint8_t byte = data[i];
      if (have_ == 0) element_start_ = next_offset_;
      accumulator_ |= static_cast<std::uint64_t>(byte) << (8u * have_);
      ++have_;
      next_offset_ += 1;
      if (have_ == Width) {
        sink.on_packed_value(index_++, accumulator_, element_start_);
        accumulator_ = 0;
        have_ = 0;
      }
    }
    return ParseError{};
  }

  template <class ConcreteSink>
  ParseError feed(ConcreteSink& sink, std::span<const std::uint8_t> chunk) {
    return feed(sink, chunk.data(), chunk.size());
  }

  ParseError finish() {
    if (have_ != 0) {
      return make_error(ErrorCode::NestingTruncated, next_offset_, have_,
                        "packed fixed-width sequence ends with a partial element");
    }
    return ParseError{};
  }

  [[nodiscard]] std::uint64_t element_count() const noexcept { return index_; }

private:
  std::uint64_t next_offset_ = 0;
  std::uint64_t element_start_ = 0;
  std::uint64_t accumulator_ = 0;
  std::uint64_t index_ = 0;
  unsigned have_ = 0;
};

}  // namespace gsb::unpack

#undef GSB_ALWAYS_INLINE
