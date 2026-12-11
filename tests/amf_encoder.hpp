#pragma once

// Minimal canonical AMF3 byte encoder + tiny test framework used by the
// in-repository test suite and the amf3dump --selftest-vectors smoke check.
// Not part of the shipped library API.

#include "amf3/amf3.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

namespace amf3_test {

class AmfEncoder {
public:
  const std::vector<std::uint8_t>& bytes() const noexcept { return out_; }
  std::vector<std::uint8_t> take() { return std::move(out_); }

  void u8(std::uint8_t value) { out_.push_back(value); }
  void raw(const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    out_.insert(out_.end(), p, p + size);
  }

  void u29(std::uint32_t value) {
    if (value < 0x80u) {
      u8(static_cast<std::uint8_t>(value));
    } else if (value < 0x4000u) {
      u8(static_cast<std::uint8_t>(0x80u | ((value >> 7) & 0x7Fu)));
      u8(static_cast<std::uint8_t>(value & 0x7Fu));
    } else if (value < 0x200000u) {
      u8(static_cast<std::uint8_t>(0x80u | ((value >> 14) & 0x7Fu)));
      u8(static_cast<std::uint8_t>(0x80u | ((value >> 7) & 0x7Fu)));
      u8(static_cast<std::uint8_t>(value & 0x7Fu));
    } else {
      u8(static_cast<std::uint8_t>(0x80u | ((value >> 22) & 0x7Fu)));
      u8(static_cast<std::uint8_t>(0x80u | ((value >> 15) & 0x7Fu)));
      u8(static_cast<std::uint8_t>(0x80u | ((value >> 8) & 0x7Fu)));
      u8(static_cast<std::uint8_t>(value & 0xFFu));
    }
  }

  void be64(double value) {
    std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    std::uint8_t buffer[8];
    for (int i = 7; i >= 0; --i) {
      buffer[i] = static_cast<std::uint8_t>(bits & 0xFFu);
      bits >>= 8;
    }
    raw(buffer, sizeof(buffer));
  }

  void be32(std::int32_t value) {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    u8(static_cast<std::uint8_t>((bits >> 24) & 0xFFu));
    u8(static_cast<std::uint8_t>((bits >> 16) & 0xFFu));
    u8(static_cast<std::uint8_t>((bits >> 8) & 0xFFu));
    u8(static_cast<std::uint8_t>(bits & 0xFFu));
  }

  void marker(amf3::Marker marker_byte) {
    u8(static_cast<std::uint8_t>(marker_byte));
  }

  void string_inline(std::string_view text) {
    u29((static_cast<std::uint32_t>(text.size()) << 1) | 1u);
    raw(text.data(), text.size());
  }

  void string_ref(std::uint32_t index) { u29(index << 1); }

  void null_value() { marker(amf3::Marker::Null); }
  void undefined_value() { marker(amf3::Marker::Undefined); }
  void bool_value(bool value) {
    marker(value ? amf3::Marker::True : amf3::Marker::False);
  }

  /// Encode a signed 29-bit integer via two's-complement truncation.
  void integer_signed(std::int32_t value) {
    marker(amf3::Marker::Integer);
    u29(static_cast<std::uint32_t>(value) & 0x1FFFFFFFu);
  }

  void double_value(double value) {
    marker(amf3::Marker::Double);
    be64(value);
  }

  void date(double epoch_millis) {
    marker(amf3::Marker::Date);
    u29(1);  // inline date header flag
    be64(epoch_millis);
  }

  void byte_array_inline(std::span<const std::uint8_t> data) {
    marker(amf3::Marker::ByteArray);
    u29((static_cast<std::uint32_t>(data.size()) << 1) | 1u);
    raw(data.data(), data.size());
  }

  void byte_array_ref(std::uint32_t index) {
    marker(amf3::Marker::ByteArray);
    u29(index << 1);
  }

  void xml_inline(std::string_view text, amf3::Marker which = amf3::Marker::Xml) {
    marker(which);
    u29((static_cast<std::uint32_t>(text.size()) << 1) | 1u);
    raw(text.data(), text.size());
  }

  /// Begin a sparse array. dense_count trailing values must be emitted after
  /// the sparse pairs and the empty-key terminator.
  void array_begin(std::uint32_t dense_count) {
    marker(amf3::Marker::Array);
    u29((dense_count << 1) | 1u);
  }
  void array_key(std::string_view key) { string_inline(key); }
  void array_key_ref(std::uint32_t index) { string_ref(index); }
  void array_end_sparse() { u29(1); }  // empty string key terminator
  void array_ref(std::uint32_t index) {
    marker(amf3::Marker::Array);
    u29(index << 1);
  }

  /// Object traits header with explicit bit layout.
  void object_header(std::uint32_t member_count, bool dynamic,
                     bool externalizable, bool traits_reference = false,
                     std::uint32_t trait_ref_index = 0) {
    marker(amf3::Marker::Object);
    if (!traits_reference) {
      std::uint32_t info = 1u;                 // bit0: inline object
      info |= 1u << 1;                          // bit1: inline traits
      if (externalizable) info |= 1u << 2;
      if (dynamic) info |= 1u << 3;
      info |= member_count << 4;
      u29(info);
    } else {
      // bit0=1, bit1=0, trait index in bits 2..28.
      u29(1u | (trait_ref_index << 2));
    }
  }

  void object_class(std::string_view class_name) { string_inline(class_name); }
  void object_member_name(std::string_view name) { string_inline(name); }
  void object_dynamic_end() { u29(1); }
  void object_ref(std::uint32_t index) {
    marker(amf3::Marker::Object);
    u29(index << 1);
  }

  void vector_int_begin(std::uint32_t count, bool fixed = true) {
    marker(amf3::Marker::VectorInt);
    u29((count << 1) | 1u);
    u8(fixed ? 1u : 0u);
  }
  void vector_uint_begin(std::uint32_t count, bool fixed = true) {
    marker(amf3::Marker::VectorUInt);
    u29((count << 1) | 1u);
    u8(fixed ? 1u : 0u);
  }
  void vector_double_begin(std::uint32_t count, bool fixed = true) {
    marker(amf3::Marker::VectorDouble);
    u29((count << 1) | 1u);
    u8(fixed ? 1u : 0u);
  }
  void vector_object_begin(std::uint32_t count, std::string_view type_name = "*",
                           bool fixed = true) {
    marker(amf3::Marker::VectorObject);
    u29((count << 1) | 1u);
    u8(fixed ? 1u : 0u);
    string_inline(type_name);
  }
  void vector_int_element(std::int32_t value) { be32(value); }
  void vector_uint_element(std::uint32_t value) {
    u8(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    u8(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    u8(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    u8(static_cast<std::uint8_t>(value & 0xFFu));
  }

  void dictionary_begin(std::uint32_t count, bool weak_keys = false) {
    marker(amf3::Marker::Dictionary);
    u29((count << 1) | 1u);
    u8(weak_keys ? 1u : 0u);
  }
  void dictionary_ref(std::uint32_t index) {
    marker(amf3::Marker::Dictionary);
    u29(index << 1);
  }

  /// Append raw bytes (e.g. a deliberately corrupt marker).
  void append_bytes(std::initializer_list<std::uint8_t> bytes) {
    out_.insert(out_.end(), bytes.begin(), bytes.end());
  }

private:
  std::vector<std::uint8_t> out_;
};

// ---------------------------------------------------------------------------
// Tiny test registry / assertions (no external test framework).
// ---------------------------------------------------------------------------

struct TestFailure : std::runtime_error {
  explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

struct TestCase {
  const char* name;
  void (*function)();
};

inline std::vector<TestCase>& test_registry() {
  static std::vector<TestCase> registry;
  return registry;
}

struct TestRegistrar {
  TestRegistrar(const char* name, void (*function)()) {
    test_registry().push_back({name, function});
  }
};

}  // namespace amf3_test

#define AMF3_CHECK(condition)                                                       \
  do {                                                                             \
    if (!(condition)) {                                                            \
      throw ::amf3_test::TestFailure(                                              \
          std::string("CHECK failed: ") + #condition + " at " + __FILE__ + ":" +   \
          std::to_string(__LINE__));                                               \
    }                                                                              \
  } while (0)

#define AMF3_CHECK_EQ(actual, expected)                                             \
  do {                                                                             \
    auto amf3_actual_ = (actual);                                                  \
    auto amf3_expected_ = (expected);                                              \
    if (!(amf3_actual_ == amf3_expected_)) {                                        \
      throw ::amf3_test::TestFailure(                                              \
          std::string("CHECK_EQ failed: ") + #actual + " == " + #expected +        \
          " at " + __FILE__ + ":" + std::to_string(__LINE__));                     \
    }                                                                              \
  } while (0)

#define AMF3_TEST_CASE(name)                                                       \
  static void name();                                                              \
  static ::amf3_test::TestRegistrar registrar_##name(#name, name);                 \
  static void name()
