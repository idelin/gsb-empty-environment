// Unit, golden-offset and chunk-equivalence tests for gsb::unpack.
// No external test framework: a tiny checked runner with a global failure count.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "gsb/stream_unpacker.hpp"

using namespace gsb::unpack;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                      \
  do {                                                                                  \
    if (!(cond)) {                                                                      \
      std::fprintf(stderr, "FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);      \
      ++g_failures;                                                                    \
      return;                                                                           \
    }                                                                                   \
  } while (0)

#define CHECK_EQ(a, b)                                                                  \
  do {                                                                                  \
    auto check_lhs_ = (a);                                                              \
    auto check_rhs_ = (b);                                                              \
    if (!(check_lhs_ == check_rhs_)) {                                                  \
      std::fprintf(stderr, "FAIL %s:%d: CHECK_EQ(%s, %s)\n", __FILE__, __LINE__, #a,   \
                   #b);                                                                 \
      ++g_failures;                                                                    \
      return;                                                                           \
    }                                                                                   \
  } while (0)

bool same_event(const Event& actual, EventKind kind, WireType wire,
                std::uint64_t field, std::uint64_t value, std::uint64_t offset,
                std::uint64_t end) {
  return actual.kind == kind && actual.wire == wire && actual.field == field &&
         actual.value == value && actual.offset == offset && actual.end == end;
}

#define CHECK_EVENT(actual, ...)                                                        \
  do {                                                                                  \
    if (!same_event((actual), __VA_ARGS__)) {                                           \
      std::fprintf(stderr, "FAIL %s:%d: CHECK_EVENT(%s)\n", __FILE__, __LINE__, #actual);\
      std::fprintf(stderr, "  actual: %s\n", event_signature(actual).c_str());         \
      ++g_failures;                                                                    \
      return;                                                                           \
    }                                                                                   \
  } while (0)

struct XorShift64 {
  std::uint64_t state;
  explicit XorShift64(std::uint64_t seed = 0x123456789abcdef0ULL) : state(seed) {}
  std::uint64_t next() {
    std::uint64_t x = state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state = x;
    return x;
  }
  unsigned below(unsigned bound) { return static_cast<unsigned>(next() % bound); }
};

struct ByteBuilder {
  std::vector<std::uint8_t> bytes;

  void push(std::uint8_t value) { bytes.push_back(value); }
  void append(const std::vector<std::uint8_t>& other) {
    bytes.insert(bytes.end(), other.begin(), other.end());
  }
  void varint(std::uint64_t value) {
    do {
      std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
      value >>= 7;
      if (value != 0) byte |= 0x80u;
      push(byte);
    } while (value != 0);
  }
  void key(std::uint64_t field, WireType wire) {
    varint((field << 3) | static_cast<std::uint64_t>(wire));
  }
  void fixed_le(std::uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) {
      push(static_cast<std::uint8_t>((value >> (8u * i)) & 0xFFu));
    }
  }
  void var_field(std::uint64_t field, std::uint64_t value) {
    key(field, WireType::Varint);
    varint(value);
  }
  void fixed_field(std::uint64_t field, WireType wire, std::uint64_t value) {
    key(field, wire);
    fixed_le(value, wire == WireType::Fixed64 ? 8u : 4u);
  }
  void length_field(std::uint64_t field, const std::vector<std::uint8_t>& payload) {
    key(field, WireType::LengthDelimited);
    varint(payload.size());
    append(payload);
  }
};

struct Log {
  std::vector<Event> events;
  ParseError error;
};

Log parse_whole(const std::vector<std::uint8_t>& input) {
  UnpackerCore unpacker;
  EventCollector sink;
  ParseError error = unpacker.feed(sink, input.data(), input.size());
  if (!error.ok()) return Log{sink.events, error};
  error = unpacker.finish(sink);
  return Log{sink.events, error};
}

Log parse_chunked(const std::vector<std::uint8_t>& input, std::uint64_t seed,
                  unsigned max_chunk) {
  UnpackerCore unpacker;
  EventCollector sink;
  XorShift64 rng(seed);
  std::size_t pos = 0;
  while (pos < input.size()) {
    unsigned chunk = 1u;
    if (max_chunk > 1u) chunk = 1u + rng.below(max_chunk);
    chunk = static_cast<unsigned>(std::min<std::size_t>(chunk, input.size() - pos));
    ParseError error = unpacker.feed(sink, input.data() + pos, chunk);
    pos += chunk;
    if (!error.ok()) return Log{sink.events, error};
  }
  ParseError error = unpacker.finish(sink);
  return Log{sink.events, error};
}

std::string event_signature(const Event& event) {
  char buffer[256];
  std::snprintf(buffer, sizeof(buffer), "%s f=%llu w=%s v=%llu off=%llu end=%llu",
                event_kind_name(event.kind),
                static_cast<unsigned long long>(event.field),
                wire_type_name(event.wire),
                static_cast<unsigned long long>(event.value),
                static_cast<unsigned long long>(event.offset),
                static_cast<unsigned long long>(event.end));
  return buffer;
}

bool logs_equal(const Log& expected, const Log& actual, const char* context) {
  bool equal = true;
  if (expected.events.size() != actual.events.size()) {
    std::fprintf(stderr, "LOG MISMATCH (%s): event count %zu != %zu\n", context,
                 expected.events.size(), actual.events.size());
    equal = false;
  }
  const std::size_t common = std::min(expected.events.size(), actual.events.size());
  for (std::size_t i = 0; i < common; ++i) {
    if (!(expected.events[i] == actual.events[i])) {
      std::fprintf(stderr, "LOG MISMATCH (%s): event[%zu]\n  expected %s\n  actual   %s\n",
                   context, i, event_signature(expected.events[i]).c_str(),
                   event_signature(actual.events[i]).c_str());
      equal = false;
      break;
    }
  }
  if (!(expected.error == actual.error)) {
    std::fprintf(stderr,
                 "LOG MISMATCH (%s): error expected %s off=%llu detail=%llu; "
                 "actual %s off=%llu detail=%llu\n",
                 context, error_code_name(expected.error.code),
                 static_cast<unsigned long long>(expected.error.offset),
                 static_cast<unsigned long long>(expected.error.detail),
                 error_code_name(actual.error.code),
                 static_cast<unsigned long long>(actual.error.offset),
                 static_cast<unsigned long long>(actual.error.detail));
    equal = false;
  }
  return equal;
}

// Independent, deliberately simple whole-buffer recursive reference parser for
// valid structured streams. It mirrors the documented event ordering and
// offset conventions but is written as a separate cursor implementation.
class ReferenceParser {
public:
  explicit ReferenceParser(const std::vector<std::uint8_t>& input) : input_(input) {}

  std::vector<Event> run() {
    parse_container(kUnboundedEnd);
    return events_;
  }

  const ParseError& error() const { return error_; }

private:
  void fail(ErrorCode code, std::uint64_t offset, std::uint64_t detail) {
    if (!failed_) {
      failed_ = true;
      error_ = make_error(code, offset, detail, "reference failure");
    }
  }

  bool read_byte(std::uint8_t& byte) {
    if (pos_ >= input_.size()) {
      fail(ErrorCode::VarintTruncated, static_cast<std::uint64_t>(pos_), 0);
      return false;
    }
    byte = input_[pos_++];
    return true;
  }

  bool read_varint(std::uint64_t& value, std::uint64_t& start) {
    value = 0;
    start = pos_;
    unsigned count = 0;
    unsigned shift = 0;
    while (true) {
      std::uint8_t byte = 0;
      if (!read_byte(byte)) return false;
      ++count;
      if (count <= 9) {
        value |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
        shift += 7;
        if ((byte & 0x80u) == 0) return true;
      } else {
        if ((byte & 0x80u) != 0 || (byte & 0x7Eu) != 0) {
          fail(ErrorCode::VarintOverflow, static_cast<std::uint64_t>(pos_ - 1), start);
          return false;
        }
        value |= static_cast<std::uint64_t>(byte & 0x01u) << 63;
        return true;
      }
    }
  }

  std::uint64_t read_fixed(unsigned width) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
      std::uint8_t byte = 0;
      if (!read_byte(byte)) return 0;
      value |= static_cast<std::uint64_t>(byte) << (8u * i);
    }
    return value;
  }

  void emit(EventKind kind, WireType wire, std::uint64_t field, std::uint64_t value,
            std::uint64_t offset, std::uint64_t end) {
    events_.push_back(Event{kind, wire, field, value, offset, end});
  }

  void parse_container(std::uint64_t end) {
    while (!failed_ && pos_ < end) {
      if (pos_ >= input_.size()) {
        // The root container is unbounded: reaching EOF between fields is a
        // clean end. A finite length-record boundary past EOF is truncation.
        if (end == kUnboundedEnd) return;
        fail(ErrorCode::NestingTruncated, static_cast<std::uint64_t>(pos_), end);
        return;
      }
      std::uint64_t key_start = pos_;
      std::uint64_t key = 0;
      std::uint64_t key_var_start = 0;
      if (!read_varint(key, key_var_start)) return;
      std::uint64_t key_end = pos_;
      std::uint64_t field = key >> 3;
      unsigned wire_number = static_cast<unsigned>(key & 0x7u);
      if (wire_number >= 6u) {
        fail(ErrorCode::InvalidWireType, key_start, key);
        return;
      }
      WireType wire = static_cast<WireType>(wire_number);
      switch (wire) {
        case WireType::Varint: {
          std::uint64_t value = 0;
          std::uint64_t value_start = 0;
          if (!read_varint(value, value_start)) return;
          emit(EventKind::Field, wire, field, value, key_start, pos_);
          break;
        }
        case WireType::Fixed64:
        case WireType::Fixed32: {
          unsigned width = wire == WireType::Fixed64 ? 8u : 4u;
          if (static_cast<std::uint64_t>(pos_) + width > input_.size()) {
            fail(ErrorCode::NestingTruncated, static_cast<std::uint64_t>(pos_), width);
            return;
          }
          std::uint64_t value = read_fixed(width);
          if (failed_) return;
          emit(EventKind::Field, wire, field, value, key_start, pos_);
          break;
        }
        case WireType::LengthDelimited: {
          std::uint64_t length = 0;
          std::uint64_t length_start = 0;
          if (!read_varint(length, length_start)) return;
          std::uint64_t payload_start = pos_;
          if (length > kUnboundedEnd - payload_start) {
            fail(ErrorCode::BudgetExceeded, static_cast<std::uint64_t>(pos_ - 1), length);
            return;
          }
          std::uint64_t payload_end = payload_start + length;
          if (payload_end > end) {
            fail(ErrorCode::BudgetExceeded, end, payload_end);
            return;
          }
          emit(EventKind::Field, wire, field, length, key_start, payload_end);
          emit(EventKind::BeginRecord, wire, field, length, payload_start, payload_end);
          parse_container(payload_end);
          if (failed_) return;
          emit(EventKind::EndRecord, wire, field, length, payload_start, payload_end);
          break;
        }
        case WireType::StartGroup: {
          emit(EventKind::Field, wire, field, 0, key_start, key_end);
          emit(EventKind::BeginGroup, wire, field, 0, key_start, key_end);
          parse_group_body(field);
          if (failed_) return;
          break;
        }
        case WireType::EndGroup: {
          fail(ErrorCode::GroupMismatch, key_start, field);
          return;
        }
      }
    }
  }

  void parse_group_body(std::uint64_t group_field) {
    while (!failed_) {
      if (pos_ >= input_.size()) {
        fail(ErrorCode::GroupUnterminated, static_cast<std::uint64_t>(pos_), group_field);
        return;
      }
      std::uint64_t key_start = pos_;
      std::uint64_t key = 0;
      std::uint64_t key_var_start = 0;
      if (!read_varint(key, key_var_start)) return;
      std::uint64_t key_end = pos_;
      std::uint64_t field = key >> 3;
      unsigned wire_number = static_cast<unsigned>(key & 0x7u);
      if (wire_number >= 6u) {
        fail(ErrorCode::InvalidWireType, key_start, key);
        return;
      }
      WireType wire = static_cast<WireType>(wire_number);
      if (wire == WireType::EndGroup) {
        if (field != group_field) {
          fail(ErrorCode::GroupMismatch, key_start, field);
          return;
        }
        emit(EventKind::Field, wire, field, 0, key_start, key_end);
        emit(EventKind::EndGroup, wire, field, 0, key_start, key_end);
        return;
      }
      if (wire == WireType::StartGroup) {
        emit(EventKind::Field, wire, field, 0, key_start, key_end);
        emit(EventKind::BeginGroup, wire, field, 0, key_start, key_end);
        parse_group_body(field);
        if (failed_) return;
        continue;
      }
      if (wire == WireType::LengthDelimited) {
        std::uint64_t length = 0;
        std::uint64_t length_start = 0;
        if (!read_varint(length, length_start)) return;
        std::uint64_t payload_start = pos_;
        std::uint64_t payload_end = payload_start + length;
        emit(EventKind::Field, wire, field, length, key_start, payload_end);
        emit(EventKind::BeginRecord, wire, field, length, payload_start, payload_end);
        parse_container(payload_end);
        if (failed_) return;
        emit(EventKind::EndRecord, wire, field, length, payload_start, payload_end);
        continue;
      }
      // Scalar field inside a group body.
      if (wire == WireType::Varint) {
        std::uint64_t value = 0;
        std::uint64_t value_start = 0;
        if (!read_varint(value, value_start)) return;
        emit(EventKind::Field, wire, field, value, key_start, pos_);
      } else {
        unsigned width = wire == WireType::Fixed64 ? 8u : 4u;
        if (static_cast<std::uint64_t>(pos_) + width > input_.size()) {
          fail(ErrorCode::NestingTruncated, static_cast<std::uint64_t>(pos_), width);
          return;
        }
        std::uint64_t value = read_fixed(width);
        if (failed_) return;
        emit(EventKind::Field, wire, field, value, key_start, pos_);
      }
    }
  }

  const std::vector<std::uint8_t>& input_;
  std::vector<Event> events_;
  ParseError error_;
  std::size_t pos_ = 0;
  bool failed_ = false;
};

struct ValidatingCollector {
  std::vector<Event> events;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> record_stack;

  void on_event(const Event& event) {
    switch (event.kind) {
      case EventKind::BeginRecord:
        record_stack.emplace_back(event.field, event.end);
        break;
      case EventKind::EndRecord: {
        CHECK(!record_stack.empty());
        CHECK_EQ(record_stack.back().first, event.field);
        CHECK_EQ(record_stack.back().second, event.end);
        record_stack.pop_back();
        break;
      }
      case EventKind::Field:
        CHECK(event.end > event.offset);
        break;
      default:
        break;
    }
    events.push_back(event);
  }
};

struct CountingSink {
  std::uint64_t fields = 0;
  std::uint64_t begins = 0;
  std::uint64_t ends = 0;
  std::uint64_t groups_begin = 0;
  std::uint64_t groups_end = 0;
  std::uint64_t checksum = 0;

  void on_event(const Event& event) {
    checksum ^= event.field + event.value + event.offset + event.end +
                 static_cast<std::uint64_t>(event.kind) * 0x9e3779b97f4a7c15ULL;
    switch (event.kind) {
      case EventKind::Field: ++fields; break;
      case EventKind::BeginRecord: ++begins; break;
      case EventKind::EndRecord: ++ends; break;
      case EventKind::BeginGroup: ++groups_begin; break;
      case EventKind::EndGroup: ++groups_end; break;
    }
  }
};

std::vector<std::uint8_t> generate_tree(XorShift64& rng, int depth) {
  ByteBuilder builder;
  const unsigned field_count = 1u + rng.below(5);
  for (unsigned i = 0; i < field_count; ++i) {
    const std::uint64_t field = 1 + rng.below(12);
    const unsigned roll = rng.below(100);
    if (roll < 30 && depth < 5) {
      builder.length_field(field, generate_tree(rng, depth + 1));
    } else if (roll < 40 && depth < 4) {
      ByteBuilder group_body;
      group_body.var_field(1 + rng.below(4), rng.next());
      builder.key(field, WireType::StartGroup);
      builder.append(group_body.bytes);
      builder.key(field, WireType::EndGroup);
    } else if (roll < 70) {
      static const std::uint64_t edges[] = {
          0, 1, 2, 127, 128, 255, 256, 16383, 16384, (1ULL << 31) - 1,
          (1ULL << 32), (1ULL << 40), (1ULL << 53), (1ULL << 63) - 1,
          (1ULL << 63), UINT64_MAX};
      builder.var_field(field, edges[rng.below(sizeof(edges) / sizeof(edges[0]))]);
    } else if (roll < 88) {
      builder.fixed_field(field, WireType::Fixed64, rng.next());
    } else {
      builder.fixed_field(field, WireType::Fixed32, static_cast<std::uint32_t>(rng.next()));
    }
  }
  return builder.bytes;
}

std::vector<std::uint8_t> random_bytes(XorShift64& rng, std::size_t size) {
  std::vector<std::uint8_t> result(size);
  for (auto& byte : result) byte = static_cast<std::uint8_t>(rng.next() & 0xFFu);
  return result;
}

void test_golden_scalars() {
  ByteBuilder builder;
  builder.var_field(1, 42);
  Log log = parse_whole(builder.bytes);
  CHECK(log.error.ok());
  CHECK_EQ(log.events.size(), 1u);
  const Event& event = log.events[0];
  CHECK_EQ(event.kind, EventKind::Field);
  CHECK_EQ(event.wire, WireType::Varint);
  CHECK_EQ(event.field, 1ULL);
  CHECK_EQ(event.value, 42ULL);
  CHECK_EQ(event.offset, 0ULL);
  CHECK_EQ(event.end, 2ULL);

  ByteBuilder multi;
  multi.var_field(1, 1);
  multi.var_field(2, 2);
  multi.fixed_field(3, WireType::Fixed32, 0x01020304u);
  multi.fixed_field(4, WireType::Fixed64, UINT64_MAX);
  Log multi_log = parse_whole(multi.bytes);
  CHECK(multi_log.error.ok());
  CHECK_EQ(multi_log.events.size(), 4u);
  CHECK_EQ(multi_log.events[2].value, 0x01020304ULL);
  CHECK_EQ(multi_log.events[2].offset, 4ULL);  // 08 01 10 02 -> key3 at 4
  CHECK_EQ(multi_log.events[2].end, 9ULL);      // key 1 + 4 value
  CHECK_EQ(multi_log.events[3].value, UINT64_MAX);
  CHECK_EQ(multi_log.events[3].end, static_cast<std::uint64_t>(multi.bytes.size()));
}

void test_golden_nested() {
  ByteBuilder inner;
  inner.var_field(1, 7);
  ByteBuilder outer;
  outer.length_field(2, inner.bytes);  // 12 02 08 07

  Log log = parse_whole(outer.bytes);
  CHECK(log.error.ok());
  CHECK_EQ(log.events.size(), 4u);
  CHECK_EVENT(log.events[0], EventKind::Field, WireType::LengthDelimited, 2, 2, 0, 4);
  CHECK_EVENT(log.events[1], EventKind::BeginRecord, WireType::LengthDelimited, 2, 2, 2, 4);
  CHECK_EVENT(log.events[2], EventKind::Field, WireType::Varint, 1, 7, 2, 4);
  CHECK_EVENT(log.events[3], EventKind::EndRecord, WireType::LengthDelimited, 2, 2, 2, 4);

  // Same stream fed one byte at a time must be identical.
  Log byte_log = parse_chunked(outer.bytes, 1, 1);
  CHECK(logs_equal(log, byte_log, "nested byte-at-a-time"));

  // Empty length-delimited record: bounds are the EOF position.
  const std::vector<std::uint8_t> empty_record = {0x12, 0x00};
  Log empty_log = parse_whole(empty_record);
  CHECK(empty_log.error.ok());
  CHECK_EQ(empty_log.events.size(), 3u);
  CHECK_EVENT(empty_log.events[0], EventKind::Field, WireType::LengthDelimited, 2, 0, 0, 2);
  CHECK_EVENT(empty_log.events[1], EventKind::BeginRecord, WireType::LengthDelimited, 2, 0, 2, 2);
  CHECK_EVENT(empty_log.events[2], EventKind::EndRecord, WireType::LengthDelimited, 2, 0, 2, 2);
}

void test_varint_limits() {
  // Maximum valid uint64 as a value: key 08 + ten-byte varint.
  ByteBuilder max_value;
  max_value.push(0x08);
  for (int i = 0; i < 9; ++i) max_value.push(0xFF);
  max_value.push(0x01);
  Log max_log = parse_whole(max_value.bytes);
  CHECK(max_log.error.ok());
  CHECK_EQ(max_log.events.size(), 1u);
  CHECK_EQ(max_log.events[0].value, UINT64_MAX);
  CHECK_EQ(max_log.events[0].end, 11ULL);  // 1 key byte + 10 varint bytes

  // Tenth byte with payload bit above bit 63 (0x02): offending byte at offset 10.
  std::vector<std::uint8_t> overflow_bit = {0x08};
  for (int i = 0; i < 9; ++i) overflow_bit.push_back(0xFF);
  overflow_bit.push_back(0x02);
  Log overflow_log = parse_whole(overflow_bit);
  CHECK_EQ(overflow_log.error.code, ErrorCode::VarintOverflow);
  CHECK_EQ(overflow_log.error.offset, 10ULL);
  CHECK(overflow_log.events.empty());

  // Eleven-byte encoding: the tenth byte still carries continuation -> offset 10.
  std::vector<std::uint8_t> too_long = {0x08};
  for (int i = 0; i < 10; ++i) too_long.push_back(0x80);
  too_long.push_back(0x00);
  Log long_log = parse_whole(too_long);
  CHECK_EQ(long_log.error.code, ErrorCode::VarintOverflow);
  CHECK_EQ(long_log.error.offset, 10ULL);

  // Overflow inside a key varint reports the key byte offset (start 0 + 9).
  std::vector<std::uint8_t> bad_key;
  for (int i = 0; i < 9; ++i) bad_key.push_back(0xFF);
  bad_key.push_back(0x02);
  Log bad_key_log = parse_whole(bad_key);
  CHECK_EQ(bad_key_log.error.code, ErrorCode::VarintOverflow);
  CHECK_EQ(bad_key_log.error.offset, 9ULL);

  // Unterminated varint at EOF reports the EOF offset.
  const std::vector<std::uint8_t> truncated_varint = {0x08, 0x80, 0x80};
  Log trunc_log = parse_whole(truncated_varint);
  CHECK_EQ(trunc_log.error.code, ErrorCode::VarintTruncated);
  CHECK_EQ(trunc_log.error.offset, 3ULL);

  // Invalid wire type 6 encoded in the first key byte.
  const std::vector<std::uint8_t> bad_wire = {0x0E};  // field 1, wire 6
  Log wire_log = parse_whole(bad_wire);
  CHECK_EQ(wire_log.error.code, ErrorCode::InvalidWireType);
  CHECK_EQ(wire_log.error.offset, 0ULL);
}

void test_budget_errors() {
  // Parent field 1 record declares 4 payload bytes [2, 6). Inside it a field 2
  // length-delimited child declares 10 payload bytes starting at offset 4, so
  // its end (14) crosses the parent boundary at offset 6.
  const std::vector<std::uint8_t> over_budget = {
      0x0A, 0x04,  // outer field 1, length 4
      0x12, 0x0A   // inner field 2, length 10 (only the header is present)
  };
  Log log = parse_whole(over_budget);
  CHECK_EQ(log.error.code, ErrorCode::BudgetExceeded);
  CHECK_EQ(log.error.offset, 6ULL);  // first byte outside the parent budget
  CHECK_EQ(log.error.detail, 14ULL); // declared child exclusive end
  // The outer Field + Begin events were delivered before the violation.
  CHECK_EQ(log.events.size(), 2u);
  CHECK_EQ(log.events[0].kind, EventKind::Field);
  CHECK_EQ(log.events[1].kind, EventKind::BeginRecord);

  // Same bytes via one-byte feeds must report the identical offset.
  Log byte_log = parse_chunked(over_budget, 7, 1);
  CHECK(logs_equal(log, byte_log, "budget byte-at-a-time"));

  // A child whose declared end exactly equals the parent end is legal.
  const std::vector<std::uint8_t> exact_fit = {
      0x0A, 0x03,        // outer length 3: payload [2, 5)
      0x08, 0x01, 0x00   // inner field1 varint=1 (2 bytes) + empty field? byte 0x00 is key field0 wire0...
  };
  // Rebuild precisely: outer payload = inner field `08 01` (2 bytes) plus an
  // empty length record `12 00` (2 bytes) -> length 4, boundary at 6.
  const std::vector<std::uint8_t> exact = {0x0A, 0x04, 0x08, 0x01, 0x12, 0x00};
  Log exact_log = parse_whole(exact);
  CHECK(exact_log.error.ok());
  CHECK_EQ(exact_log.events.size(), 7u);  // outer F/B, inner F, empty F/B/End, outer End
  CHECK_EQ(exact_log.events.back().kind, EventKind::EndRecord);
  CHECK_EQ(exact_log.events.back().offset, 2ULL);
  CHECK_EQ(exact_log.events.back().end, 6ULL);
}

void test_truncated_nesting() {
  // Outer record declares 6 payload bytes but the stream ends after a complete
  // inner varint field at offset 4.
  const std::vector<std::uint8_t> cut_between_fields = {0x0A, 0x06, 0x08, 0x01};
  Log log = parse_whole(cut_between_fields);
  CHECK_EQ(log.error.code, ErrorCode::NestingTruncated);
  CHECK_EQ(log.error.offset, 4ULL);  // EOF / cut position
  CHECK_EQ(log.error.detail, 8ULL);  // declared outer end

  Log byte_log = parse_chunked(cut_between_fields, 3, 1);
  CHECK(logs_equal(log, byte_log, "truncated nesting byte-at-a-time"));

  // Cut in the middle of an inner value varint.
  const std::vector<std::uint8_t> cut_mid_varint = {0x0A, 0x06, 0x08, 0x80};
  Log mid_log = parse_whole(cut_mid_varint);
  CHECK(!mid_log.error.ok());
  CHECK_EQ(mid_log.error.offset, 4ULL);

  // A nested record whose header itself crosses the parent declared boundary:
  // parent length 1 leaves one payload byte; that byte is a key start and the
  // rest of the key is missing before the parent boundary at offset 3.
  const std::vector<std::uint8_t> header_crosses = {0x0A, 0x01, 0x80};
  Log cross_log = parse_whole(header_crosses);
  CHECK_EQ(cross_log.error.code, ErrorCode::NestingTruncated);
  CHECK_EQ(cross_log.error.offset, 3ULL);  // parent end boundary

  // Empty input is a valid empty stream.
  Log empty_input = parse_whole({});
  CHECK(empty_input.error.ok());
  CHECK(empty_input.events.empty());
}

void test_groups() {
  // field 3 start group, field 1 varint 42, field 3 end group.
  const std::vector<std::uint8_t> groups = {0x1B, 0x08, 0x2A, 0x1C};
  Log log = parse_whole(groups);
  CHECK(log.error.ok());
  CHECK_EQ(log.events.size(), 5u);
  CHECK_EQ(log.events[0].kind, EventKind::Field);
  CHECK_EQ(log.events[0].wire, WireType::StartGroup);
  CHECK_EQ(log.events[0].field, 3ULL);
  CHECK_EQ(log.events[1].kind, EventKind::BeginGroup);
  CHECK_EVENT(log.events[2], EventKind::Field, WireType::Varint, 1, 42, 1, 3);
  CHECK_EQ(log.events[3].kind, EventKind::Field);
  CHECK_EQ(log.events[3].wire, WireType::EndGroup);
  CHECK_EQ(log.events[4].kind, EventKind::EndGroup);

  // End-group at root with no start is a mismatch at the key offset.
  Log orphan = parse_whole({0x1C});
  CHECK_EQ(orphan.error.code, ErrorCode::GroupMismatch);
  CHECK_EQ(orphan.error.offset, 0ULL);

  // Field number mismatch between start and end.
  Log mismatch = parse_whole({0x1B, 0x14});  // start f3, end f2
  CHECK_EQ(mismatch.error.code, ErrorCode::GroupMismatch);
  CHECK_EQ(mismatch.error.offset, 1ULL);
}

void test_packed_readers() {
  std::vector<std::uint64_t> values = {0, 1, 127, 128, 16384, 1ULL << 40,
                                       (1ULL << 63), UINT64_MAX, 0xDEADBEEFCAFEULL};
  std::vector<std::uint8_t> payload;
  std::vector<std::uint64_t> expected_offsets;
  for (std::uint64_t value : values) {
    ByteBuilder one;
    one.varint(value);
    expected_offsets.push_back(16 + payload.size());
    payload.insert(payload.end(), one.bytes.begin(), one.bytes.end());
  }

  auto verify_packed_collector = [&](const PackedValueCollector& collector) {
    CHECK_EQ(collector.values.size(), values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
      CHECK_EQ(collector.values[i].index, static_cast<std::uint64_t>(i));
      CHECK_EQ(collector.values[i].value, values[i]);
      CHECK_EQ(collector.values[i].offset, expected_offsets[i]);
    }
  };

  // Byte-at-a-time feeding of the packed run.
  {
    PackedVarintDecoder decoder;
    PackedValueCollector collector;
    decoder.begin(16);
    for (std::uint8_t byte : payload) {
      ParseError error = decoder.feed(collector, &byte, 1);
      CHECK(error.ok());
    }
    CHECK(decoder.finish().ok());
    verify_packed_collector(collector);
  }

  {
    PackedVarintDecoder decoder;
    PackedValueCollector collector;
    decoder.begin(16);
    CHECK(decoder.feed(collector, payload).ok());
    CHECK(decoder.finish().ok());
    verify_packed_collector(collector);
  }
  // Random splits must produce the same decoded elements/offsets.
  for (std::uint64_t seed = 1; seed <= 16; ++seed) {
    PackedVarintDecoder decoder;
    PackedValueCollector collector;
    decoder.begin(16);
    XorShift64 rng(seed * 7919 + 1);
    std::size_t pos = 0;
    while (pos < payload.size()) {
      unsigned chunk = 1u + rng.below(33);
      chunk = static_cast<unsigned>(std::min<std::size_t>(chunk, payload.size() - pos));
      ParseError error = decoder.feed(collector, payload.data() + pos, chunk);
      CHECK(error.ok());
      pos += chunk;
    }
    CHECK(decoder.finish().ok());
    CHECK_EQ(collector.values.size(), values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
      CHECK_EQ(collector.values[i].value, values[i]);
      CHECK_EQ(collector.values[i].offset, expected_offsets[i]);
    }
  }

  // Overflow inside a packed run uses the same precise byte offset (base 5 + 9).
  const std::vector<std::uint8_t> packed_overflow = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                      0xFF, 0xFF, 0xFF, 0xFF, 0x02};
  PackedVarintDecoder bad_decoder;
  PackedValueCollector bad_collector;
  bad_decoder.begin(5);
  ParseError bad_error = bad_decoder.feed(bad_collector, packed_overflow);
  CHECK_EQ(bad_error.code, ErrorCode::VarintOverflow);
  CHECK_EQ(bad_error.offset, 14ULL);

  // Packed fixed64 sequence with split feeds and element offsets.
  PackedFixedDecoder<8> fixed_decoder;
  PackedValueCollector fixed_collector;
  fixed_decoder.begin(3);
  std::vector<std::uint8_t> fixed_payload;
  ByteBuilder fixed_builder;
  fixed_builder.fixed_le(0x1122334455667788ULL, 8);
  fixed_builder.fixed_le(0x0102030405060708ULL, 8);
  fixed_payload = fixed_builder.bytes;
  CHECK(fixed_decoder.feed(fixed_collector, fixed_payload.data(), 3).ok());
  CHECK(fixed_decoder.feed(fixed_collector, fixed_payload.data() + 3,
                           fixed_payload.size() - 3).ok());
  CHECK(fixed_decoder.finish().ok());
  CHECK_EQ(fixed_collector.values.size(), 2u);
  CHECK_EQ(fixed_collector.values[0].value, 0x1122334455667788ULL);
  CHECK_EQ(fixed_collector.values[0].offset, 3ULL);
  CHECK_EQ(fixed_collector.values[1].value, 0x0102030405060708ULL);
  CHECK_EQ(fixed_collector.values[1].offset, 11ULL);

  // Partial fixed element at the end is reported.
  PackedFixedDecoder<4> partial;
  PackedValueCollector partial_sink;
  partial.begin(0);
  CHECK(partial.feed(partial_sink, std::vector<std::uint8_t>{0x01, 0x02, 0x03}).ok());
  ParseError partial_error = partial.finish();
  CHECK_EQ(partial_error.code, ErrorCode::NestingTruncated);
  CHECK_EQ(partial_error.offset, 3ULL);
}

void test_virtual_wrapper() {
  class Handler : public IEventHandler {
  public:
    std::vector<Event> events;
    void handle_event(const Event& event) noexcept override { events.push_back(event); }
  };

  ByteBuilder builder;
  builder.var_field(1, 123);
  ByteBuilder child;
  child.var_field(2, 456);
  builder.length_field(3, child.bytes);

  StreamUnpacker unpacker;
  Handler handler;
  for (std::size_t i = 0; i < builder.bytes.size(); ++i) {
    ParseError error = unpacker.feed(handler, builder.bytes.data() + i, 1);
    CHECK(error.ok());
  }
  CHECK(unpacker.finish(handler).ok());

  Log expected = parse_whole(builder.bytes);
  CHECK(expected.error.ok());
  CHECK_EQ(handler.events.size(), expected.events.size());
  for (std::size_t i = 0; i < expected.events.size(); ++i) {
    CHECK(handler.events[i] == expected.events[i]);
  }
}

void test_structured_equivalence_and_reference() {
  XorShift64 rng(0xC0FFEE1234567890ULL);
  for (int iteration = 0; iteration < 300; ++iteration) {
    std::vector<std::uint8_t> stream = generate_tree(rng, 0);

    Log whole = parse_whole(stream);
    if (!whole.error.ok()) {
      std::fprintf(stderr, "generated valid tree failed at iteration %d: %s off=%llu\n",
                   iteration, error_code_name(whole.error.code),
                   static_cast<unsigned long long>(whole.error.offset));
      CHECK(whole.error.ok());
    }

    // Structural validation (LIFO boundaries, sane bounds).
    {
      UnpackerCore core;
      ValidatingCollector validator;
      ParseError error = core.feed(validator, stream);
      CHECK(error.ok());
      CHECK(core.finish(validator).ok());
      CHECK(validator.record_stack.empty());
      CHECK_EQ(validator.events.size(), whole.events.size());
    }

    // Independent reference parser agrees on every event and offset.
    ReferenceParser reference(stream);
    std::vector<Event> reference_events = reference.run();
    if (!reference.error().ok()) {
      std::fprintf(stderr, "reference failure iteration=%d code=%s off=%llu detail=%llu\n",
                   iteration, error_code_name(reference.error().code),
                   static_cast<unsigned long long>(reference.error().offset),
                   static_cast<unsigned long long>(reference.error().detail));
    }
    CHECK(reference.error().ok());
    CHECK_EQ(reference_events.size(), whole.events.size());
    for (std::size_t i = 0; i < whole.events.size(); ++i) {
      if (!(reference_events[i] == whole.events[i])) {
        std::fprintf(stderr, "reference mismatch iteration %d event %zu\n  ref %s\n  core %s\n",
                     iteration, i, event_signature(reference_events[i]).c_str(),
                     event_signature(whole.events[i]).c_str());
        CHECK(false);
      }
    }

    // Byte-at-a-time and several seeded random splits match the whole log.
    Log byte_log = parse_chunked(stream, 1, 1);
    CHECK(logs_equal(whole, byte_log, "structured byte"));
    for (unsigned seed = 1; seed <= 6; ++seed) {
      Log chunked = parse_chunked(stream, rng.next(), 1u + seed * 5u);
      CHECK(logs_equal(whole, chunked, "structured random"));
    }
  }
}

void test_fuzz_chunk_equivalence() {
  XorShift64 rng(0xABCDEF0123456789ULL);

  auto check_blob = [&](const std::vector<std::uint8_t>& blob, const char* label) {
    Log whole = parse_whole(blob);
    Log byte_log = parse_chunked(blob, 1, 1);
    if (!logs_equal(whole, byte_log, label)) {
      CHECK(false);
    }
    for (unsigned seed = 0; seed < 12; ++seed) {
      const unsigned max_chunk = 1u + static_cast<unsigned>(rng.below(64));
      Log chunked = parse_chunked(blob, rng.next(), max_chunk);
      if (!logs_equal(whole, chunked, label)) {
        CHECK(false);
      }
    }
    // Fixed small split sizes exhaustively cover boundary alignment.
    for (unsigned split = 2; split <= 8; ++split) {
      Log fixed = parse_chunked(blob, split, split);
      if (!logs_equal(whole, fixed, label)) {
        CHECK(false);
      }
    }
  };

  // Fully random byte blobs (including empty and single-byte inputs).
  for (int i = 0; i < 1200; ++i) {
    std::size_t size = rng.below(257);
    check_blob(random_bytes(rng, size), "random-blob");
  }

  // Mutations of structured valid streams and hand-built malformed blobs.
  for (int i = 0; i < 2500; ++i) {
    std::vector<std::uint8_t> blob = generate_tree(rng, rng.below(4));
    const unsigned mutations = 1 + rng.below(4);
    for (unsigned m = 0; m < mutations; ++m) {
      const unsigned kind = rng.below(4);
      if (blob.empty()) {
        blob.push_back(static_cast<std::uint8_t>(rng.next() & 0xFFu));
        continue;
      }
      if (kind == 0) {  // flip a byte
        blob[rng.below(static_cast<unsigned>(blob.size()))] ^=
            static_cast<std::uint8_t>(1u << rng.below(8));
      } else if (kind == 1) {  // insert a byte
        std::size_t at = rng.below(static_cast<unsigned>(blob.size() + 1));
        blob.insert(blob.begin() + static_cast<std::ptrdiff_t>(at),
                    static_cast<std::uint8_t>(rng.next() & 0xFFu));
      } else if (kind == 2) {  // delete a byte
        blob.erase(blob.begin() + rng.below(static_cast<unsigned>(blob.size())));
      } else {  // truncate
        blob.resize(rng.below(static_cast<unsigned>(blob.size() + 1)));
      }
    }
    check_blob(blob, "mutated-tree");
  }

  // Targeted malformed byte patterns.
  const std::vector<std::vector<std::uint8_t>> targeted = {
      {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00},
      {0x0A, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01},
      {0x0A, 0x01, 0xFF},
      {0x0A, 0x0A, 0x12},
      {0x1B, 0x1B, 0x1C},
      {0x1C, 0x1C},
      {0x08},
      {0x12, 0x80},
      {0x12, 0x80, 0x80, 0x02},
      {0x0F},
      {0x07},
  };
  for (const auto& blob : targeted) check_blob(blob, "targeted");
}

void test_deep_nesting_iterative() {
  constexpr unsigned kDepth = 20000;
  // Chain: each level wraps the previous blob in field 1 length-delimited.
  std::vector<std::uint8_t> chain = {0x08, 0x2A};  // leaf: field1 varint 42
  for (unsigned depth = 0; depth < kDepth; ++depth) {
    ByteBuilder wrapper;
    wrapper.key(1, WireType::LengthDelimited);
    wrapper.varint(chain.size());
    wrapper.append(chain);
    chain = wrapper.bytes;
  }

  UnpackerCore unpacker;
  CountingSink sink;
  XorShift64 rng(424242);
  std::size_t pos = 0;
  while (pos < chain.size()) {
    unsigned chunk = 1u + rng.below(13);
    chunk = static_cast<unsigned>(std::min<std::size_t>(chunk, chain.size() - pos));
    ParseError error = unpacker.feed(sink, chain.data() + pos, chunk);
    CHECK(error.ok());
    pos += chunk;
  }
  ParseError finish_error = unpacker.finish(sink);
  CHECK(finish_error.ok());
  CHECK_EQ(sink.begins, static_cast<std::uint64_t>(kDepth));
  CHECK_EQ(sink.ends, static_cast<std::uint64_t>(kDepth));
  // kDepth length-field events + one leaf varint field.
  CHECK_EQ(sink.fields, static_cast<std::uint64_t>(kDepth + 1));
  CHECK_EQ(unpacker.nesting_depth(), 1u);
}

using TestFunction = void (*)();

struct TestCase {
  const char* name;
  TestFunction function;
};

}  // namespace

int main() {
  const TestCase tests[] = {
      {"golden_scalars", test_golden_scalars},
      {"golden_nested", test_golden_nested},
      {"varint_limits", test_varint_limits},
      {"budget_errors", test_budget_errors},
      {"truncated_nesting", test_truncated_nesting},
      {"groups", test_groups},
      {"packed_readers", test_packed_readers},
      {"virtual_wrapper", test_virtual_wrapper},
      {"structured_equivalence_reference", test_structured_equivalence_and_reference},
      {"fuzz_chunk_equivalence", test_fuzz_chunk_equivalence},
      {"deep_nesting_iterative", test_deep_nesting_iterative},
  };

  int passed = 0;
  for (const TestCase& test : tests) {
    const int before = g_failures;
    std::printf("[ RUN  ] %s\n", test.name);
    test.function();
    if (g_failures == before) {
      std::printf("[  OK  ] %s\n", test.name);
      ++passed;
    } else {
      std::printf("[ FAIL ] %s\n", test.name);
    }
  }

  if (g_failures == 0) {
    std::printf("ALL %d/%zu TEST GROUPS PASSED\n", passed, sizeof(tests) / sizeof(tests[0]));
    return 0;
  }
  std::fprintf(stderr, "%d check failure(s)\n", g_failures);
  return 1;
}
