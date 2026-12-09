#include "arrow_ipc/stream_parser.hpp"

#include "flatbuffer_reader.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace gsb::arrow_ipc {

namespace {

using detail::FlatBufferError;
using detail::load_le32;
using detail::load_le64;

const FieldSchema* find_dictionary_field(const std::vector<FieldSchema>& fields,
                                         std::int64_t dictionary_id) {
  for (const FieldSchema& field : fields) {
    if (field.dictionary_id == dictionary_id) {
      return &field;
    }
    if (const FieldSchema* child =
            find_dictionary_field(field.children, dictionary_id)) {
      return child;
    }
  }
  return nullptr;
}

void copy_bytes(std::vector<std::byte>& destination,
                std::span<const std::byte> source) {
  destination.assign(source.data(), source.data() + source.size());
}

bool read_bit(std::span<const std::byte> bitmap, std::int64_t index) {
  const std::size_t byte_index = static_cast<std::size_t>(index / 8);
  if (byte_index >= bitmap.size()) {
    return true;
  }
  return (static_cast<unsigned char>(
              static_cast<std::uint8_t>(bitmap[byte_index])) >>
          (index % 8)) &
         1U;
}

void append_bits(std::vector<std::byte>& bitmap, std::int64_t old_length,
                 std::span<const std::byte> incoming,
                 std::int64_t added_length) {
  if (added_length < 0 || old_length < 0) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, 0, "negative dictionary length"});
  }
  if (!incoming.empty() &&
      incoming.size() * 8 < static_cast<std::size_t>(added_length)) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, 0,
        "dictionary validity bitmap is shorter than its row count"});
  }
  const std::uint64_t total =
      static_cast<std::uint64_t>(old_length) +
      static_cast<std::uint64_t>(added_length);
  bitmap.resize(static_cast<std::size_t>((total + 7U) / 8U), std::byte{0});
  for (std::int64_t i = 0; i < added_length; ++i) {
    const bool bit = read_bit(incoming, i);
    if (bit) {
      const std::uint64_t global =
          static_cast<std::uint64_t>(old_length) + static_cast<std::uint64_t>(i);
      bitmap[static_cast<std::size_t>(global / 8U)] |=
          static_cast<std::byte>(1U << (global % 8U));
    }
  }
}

std::uint64_t read_offset_value(std::span<const std::byte> offsets,
                                int offset_width, std::int64_t index) {
  const std::size_t position =
      static_cast<std::size_t>(index) * static_cast<std::size_t>(offset_width);
  if (position + static_cast<std::size_t>(offset_width) > offsets.size()) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, 0,
        "dictionary offset buffer is truncated"});
  }
  const auto* bytes =
      reinterpret_cast<const std::uint8_t*>(offsets.data() + position);
  return offset_width == 8 ? load_le64(bytes)
                           : static_cast<std::uint64_t>(load_le32(bytes));
}

void append_offset_value(std::vector<std::byte>& offsets, int offset_width,
                         std::uint64_t value) {
  if (offset_width == 8) {
    std::uint64_t little = value;
    std::uint8_t encoded[8];
    for (int i = 0; i < 8; ++i) {
      encoded[i] = static_cast<std::uint8_t>(little & 0xffU);
      little >>= 8;
    }
    for (std::uint8_t value_byte : encoded) {
      offsets.push_back(static_cast<std::byte>(value_byte));
    }
  } else {
    if (value > std::numeric_limits<std::uint32_t>::max()) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, 0,
          "32-bit dictionary offset overflow"});
    }
    std::uint32_t little = static_cast<std::uint32_t>(value);
    std::uint8_t encoded[4];
    for (int i = 0; i < 4; ++i) {
      encoded[i] = static_cast<std::uint8_t>(little & 0xffU);
      little >>= 8;
    }
    for (std::uint8_t value_byte : encoded) {
      offsets.push_back(static_cast<std::byte>(value_byte));
    }
  }
}

void validate_offset_array(std::span<const std::byte> offsets, int offset_width,
                           std::uint64_t row_count,
                           std::span<const std::byte> values,
                           std::uint64_t error_offset) {
  const std::uint64_t offset_count = row_count + 1U;
  if (offset_count > offsets.size() / static_cast<std::size_t>(offset_width)) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, error_offset,
        "dictionary offset count exceeds the offset buffer"});
  }

  std::uint64_t previous = 0;
  for (std::uint64_t i = 0; i <= row_count; ++i) {
    const std::uint64_t current = read_offset_value(offsets, offset_width,
                                                    static_cast<std::int64_t>(i));
    if (i != 0 && current < previous) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, error_offset,
          "dictionary offsets are not monotonic"});
    }
    previous = current;
  }
  if (previous > values.size()) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, error_offset,
        "dictionary offsets extend beyond the values buffer"});
  }
}

void validate_dictionary_payload(const DictionaryEvent& event,
                                 const FieldSchema& field) {
  if (event.batch.nodes.empty()) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
        "dictionary batch has no FieldNode"});
  }
  const std::int64_t signed_rows = event.batch.nodes.front().length;
  if (signed_rows < 0) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
        "dictionary row count is negative"});
  }
  const std::uint64_t rows = static_cast<std::uint64_t>(signed_rows);
  const std::vector<BufferView>& views = event.batch.buffer_views;
  const BufferView* validity = views.empty() ? nullptr : &views[0];
  if (validity != nullptr && !validity->bytes.empty()) {
    const std::uint64_t bitmap_bytes = (rows + 7U) / 8U;
    if (bitmap_bytes > validity->bytes.size()) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, validity->stream_offset,
          "dictionary validity bitmap is shorter than its row count"});
    }
  }

  const TypeInfo& value_type = field.type;
  const bool variable_length =
      value_type.kind == TypeKind::utf8 ||
      value_type.kind == TypeKind::binary ||
      value_type.kind == TypeKind::large_utf8 ||
      value_type.kind == TypeKind::large_binary;
  const int offset_width =
      value_type.kind == TypeKind::large_utf8 ||
              value_type.kind == TypeKind::large_binary
          ? 8
          : 4;

  if (variable_length) {
    if (views.size() < 3) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "variable-length dictionary requires validity, offsets and values"});
    }
    validate_offset_array(views[1].bytes, offset_width, rows, views[2].bytes,
                          views[1].stream_offset);
  } else if (value_type.kind == TypeKind::bool_) {
    if (views.size() < 2) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "boolean dictionary requires validity and values bitmap"});
    }
    const std::uint64_t bitmap_bytes = (rows + 7U) / 8U;
    if (bitmap_bytes > views[1].bytes.size()) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, views[1].stream_offset,
          "boolean dictionary values bitmap is shorter than its row count"});
    }
  } else if (value_type.byte_width > 0) {
    if (views.size() < 2) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "fixed-width dictionary requires validity and values"});
    }
    if (rows > views[1].bytes.size() /
                 static_cast<std::uint64_t>(value_type.byte_width)) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, views[1].stream_offset,
          "fixed-width dictionary values buffer is shorter than its row count"});
    }
  }
}

}  // namespace

struct DictionaryRegistry::Impl {
  std::unordered_map<std::int64_t, DictionarySnapshot> entries;
};

DictionaryRegistry::DictionaryRegistry() : impl_(std::make_unique<Impl>()) {}
DictionaryRegistry::~DictionaryRegistry() = default;
DictionaryRegistry::DictionaryRegistry(DictionaryRegistry&&) noexcept = default;
DictionaryRegistry& DictionaryRegistry::operator=(DictionaryRegistry&&) noexcept =
    default;

void DictionaryRegistry::clear() { impl_->entries.clear(); }

bool DictionaryRegistry::contains(std::int64_t id) const {
  return impl_->entries.find(id) != impl_->entries.end();
}

const DictionarySnapshot* DictionaryRegistry::find(std::int64_t id) const {
  const auto it = impl_->entries.find(id);
  return it == impl_->entries.end() ? nullptr : &it->second;
}

std::vector<std::int64_t> DictionaryRegistry::ids() const {
  std::vector<std::int64_t> result;
  result.reserve(impl_->entries.size());
  for (const auto& [id, entry] : impl_->entries) {
    result.push_back(id);
  }
  std::sort(result.begin(), result.end());
  return result;
}

void DictionaryRegistry::apply(const DictionaryEvent& event,
                               const SchemaInfo& schema) {
  const FieldSchema* field =
      find_dictionary_field(schema.fields, event.id);
  if (field == nullptr) {
    throw FlatBufferError(ParseError{
        ErrorCode::undeclared_dictionary, event.batch.metadata_offset,
        "dictionary id " + std::to_string(event.id) +
            " is not declared by the schema"});
  }
  if (event.batch.nodes.empty()) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
        "dictionary batch has no FieldNode"});
  }
  const std::int64_t added_length = event.batch.nodes.front().length;
  if (added_length < 0) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
        "dictionary length is negative"});
  }
  validate_dictionary_payload(event, *field);

  const std::vector<BufferView>& views = event.batch.buffer_views;
  const BufferView* validity = views.empty() ? nullptr : &views[0];
  const TypeInfo& value_type = field->type;
  const int offset_width =
      value_type.kind == TypeKind::large_utf8 ||
              value_type.kind == TypeKind::large_binary
          ? 8
          : 4;
  const bool variable_length =
      value_type.kind == TypeKind::utf8 ||
      value_type.kind == TypeKind::binary ||
      value_type.kind == TypeKind::large_utf8 ||
      value_type.kind == TypeKind::large_binary;
  const bool bit_packed = value_type.kind == TypeKind::bool_;
  const int fixed_width = variable_length || bit_packed ? 0
                          : value_type.byte_width > 0
                                ? value_type.byte_width
                                : 0;

  auto& entries = impl_->entries;
  auto it = entries.find(event.id);
  if (!event.is_delta) {
    DictionarySnapshot entry;
    entry.id = event.id;
    entry.length = added_length;
    entry.update_count = 1;
    entry.value_type = value_type.kind;
    entry.index_bit_width = field->dictionary_index_type.bit_width > 0
                                ? field->dictionary_index_type.bit_width
                                : 32;
    entry.index_is_signed = field->dictionary_index_type.is_signed;
    entry.offset_width = offset_width;
    entry.fixed_value_width = fixed_width;
    entry.bit_packed_values = bit_packed;

    if (validity != nullptr) {
      copy_bytes(entry.validity, validity->bytes);
    }

    if (variable_length) {
      if (views.size() < 3) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout,
            event.batch.metadata_offset,
            "variable-length dictionary requires validity, offsets and values"});
      }
      const BufferView& offsets_view = views[1];
      const BufferView& values_view = views[2];
      const std::size_t expected_offsets =
          static_cast<std::size_t>(added_length + 1) *
          static_cast<std::size_t>(offset_width);
      if (offsets_view.bytes.size() < expected_offsets) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout, offsets_view.stream_offset,
            "dictionary offsets buffer is too small"});
      }
      entry.offsets.assign(offsets_view.bytes.begin(),
                           offsets_view.bytes.end());
      const std::uint64_t final_offset =
          read_offset_value(std::span<const std::byte>(entry.offsets),
                             offset_width, added_length);
      if (final_offset > values_view.bytes.size()) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout, values_view.stream_offset,
            "dictionary offsets extend beyond values buffer"});
      }
      entry.values.assign(values_view.bytes.begin(),
                          values_view.bytes.begin() +
                              static_cast<std::ptrdiff_t>(final_offset));
    } else if (bit_packed) {
      if (views.size() < 2) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout,
            event.batch.metadata_offset,
            "boolean dictionary requires validity and values buffers"});
      }
      const BufferView& values_view = views[1];
      const std::size_t required =
          static_cast<std::size_t>((static_cast<std::uint64_t>(added_length) +
                                    7U) /
                                   8U);
      if (values_view.bytes.size() < required) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout, values_view.stream_offset,
            "boolean dictionary values bitmap is too small"});
      }
      entry.values.assign(values_view.bytes.begin(),
                          values_view.bytes.begin() +
                              static_cast<std::ptrdiff_t>(required));
    } else if (fixed_width > 0) {
      if (views.size() < 2) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout,
            event.batch.metadata_offset,
            "fixed-width dictionary requires validity and values buffers"});
      }
      const BufferView& values_view = views[1];
      const std::uint64_t required =
          static_cast<std::uint64_t>(added_length) *
          static_cast<std::uint64_t>(fixed_width);
      if (values_view.bytes.size() < required) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout, values_view.stream_offset,
            "dictionary values buffer is too small"});
      }
      entry.values.assign(
          values_view.bytes.begin(),
          values_view.bytes.begin() + static_cast<std::ptrdiff_t>(required));
    } else if (views.size() >= 2) {
      copy_bytes(entry.values, views[1].bytes);
    }

    entries[event.id] = std::move(entry);
    return;
  }

  if (it == entries.end()) {
    throw FlatBufferError(ParseError{
        ErrorCode::dictionary_delta_without_base,
        event.batch.metadata_offset,
        "delta dictionary " + std::to_string(event.id) +
            " arrived before a non-delta reset"});
  }

  DictionarySnapshot& entry = it->second;
  if (entry.value_type != value_type.kind ||
      entry.offset_width != offset_width ||
      entry.fixed_value_width != fixed_width ||
      entry.bit_packed_values != bit_packed) {
    throw FlatBufferError(ParseError{
        ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
        "dictionary value layout changed between reset and delta"});
  }

  if (validity != nullptr && !validity->bytes.empty()) {
    append_bits(entry.validity, entry.length, validity->bytes, added_length);
  }

  if (variable_length) {
    if (views.size() < 3) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "variable-length delta requires three buffers"});
    }
    const BufferView& offsets_view = views[1];
    const BufferView& values_view = views[2];
    const std::size_t expected_offsets =
        static_cast<std::size_t>(added_length + 1) *
        static_cast<std::size_t>(offset_width);
    if (offsets_view.bytes.size() < expected_offsets) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, offsets_view.stream_offset,
          "delta dictionary offsets buffer is too small"});
    }
    if (entry.offsets.size() !=
        static_cast<std::size_t>(entry.length + 1) *
            static_cast<std::size_t>(offset_width)) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "merged dictionary offset count does not match its length"});
    }
    const std::uint64_t old_total =
        read_offset_value(entry.offsets, offset_width, entry.length);
    const std::uint64_t delta_final =
        read_offset_value(offsets_view.bytes, offset_width, added_length);
    if (delta_final > values_view.bytes.size()) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, values_view.stream_offset,
          "delta dictionary offsets extend beyond values"});
    }
    for (std::int64_t i = 1; i <= added_length; ++i) {
      const std::uint64_t delta_offset =
          read_offset_value(offsets_view.bytes, offset_width, i);
      if (delta_offset <
          read_offset_value(offsets_view.bytes, offset_width, i - 1)) {
        throw FlatBufferError(ParseError{
            ErrorCode::invalid_dictionary_layout, offsets_view.stream_offset,
            "dictionary offsets are not monotonic"});
      }
      append_offset_value(entry.offsets, offset_width,
                          old_total + delta_offset);
    }
    entry.values.insert(
        entry.values.end(), values_view.bytes.begin(),
        values_view.bytes.begin() +
            static_cast<std::ptrdiff_t>(delta_final));
  } else if (bit_packed) {
    if (views.size() < 2) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "boolean delta requires values bitmap"});
    }
    append_bits(entry.values, entry.length, views[1].bytes, added_length);
  } else if (fixed_width > 0) {
    if (views.size() < 2) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, event.batch.metadata_offset,
          "fixed-width delta requires values"});
    }
    const BufferView& values_view = views[1];
    const std::uint64_t required =
        static_cast<std::uint64_t>(added_length) *
        static_cast<std::uint64_t>(fixed_width);
    if (values_view.bytes.size() < required) {
      throw FlatBufferError(ParseError{
          ErrorCode::invalid_dictionary_layout, values_view.stream_offset,
          "fixed-width delta values buffer is too small"});
    }
    entry.values.insert(
        entry.values.end(), values_view.bytes.begin(),
        values_view.bytes.begin() + static_cast<std::ptrdiff_t>(required));
  } else if (views.size() >= 2) {
    entry.values.insert(entry.values.end(), views[1].bytes.begin(),
                        views[1].bytes.end());
  }

  entry.length += added_length;
  ++entry.update_count;
}

}  // namespace gsb::arrow_ipc
