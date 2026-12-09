#pragma once

#include "arrow_ipc/stream_parser.hpp"

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gsb::arrow_ipc::test {

enum class ArrowType : std::uint8_t {
  Null,
  Int8,
  UInt8,
  Int16,
  UInt16,
  Int32,
  UInt32,
  Int64,
  UInt64,
  Float32,
  Float64,
  Bool,
  Utf8,
  Binary,
  LargeUtf8,
  LargeBinary,
};

struct FieldSpec {
  std::string name;
  ArrowType type = ArrowType::Int64;
  bool nullable = true;
  std::optional<std::int64_t> dictionary_id;
  bool dictionary_ordered = false;
  int dictionary_index_bits = 32;
  bool dictionary_index_signed = true;
  std::vector<FieldSpec> children;
};

struct BatchSpec {
  std::int64_t row_count = 0;
  std::vector<FieldNodeInfo> nodes;
  std::vector<std::vector<std::uint8_t>> buffers;
};

class FlatBufferBuilder {
public:
  FlatBufferBuilder() : data_(4, 0) {}

  [[nodiscard]] std::size_t size() const noexcept { return data_.size(); }
  [[nodiscard]] const std::vector<std::uint8_t>& data() const noexcept {
    return data_;
  }

  void append_u8(std::uint8_t value) { data_.push_back(value); }

  void append_le(std::uint64_t value, std::size_t bytes) {
    for (std::size_t i = 0; i < bytes; ++i) {
      data_.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
  }

  void append_u16(std::uint16_t value) { append_le(value, 2); }
  void append_u32(std::uint32_t value) { append_le(value, 4); }
  void append_i32(std::int32_t value) {
    append_le(static_cast<std::uint32_t>(value), 4);
  }
  void append_i64(std::int64_t value) {
    append_le(static_cast<std::uint64_t>(value), 8);
  }

  void align(std::size_t alignment) {
    while (data_.size() % alignment != 0) {
      data_.push_back(0);
    }
  }

  void patch_u32(std::size_t position, std::uint32_t value) {
    std::uint8_t encoded[4];
    for (int i = 0; i < 4; ++i) {
      encoded[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU);
    }
    std::memcpy(data_.data() + position, encoded, 4);
  }

  void patch_offset(std::size_t field_position, std::size_t target_position) {
    const std::uint32_t relative =
        static_cast<std::uint32_t>(target_position - field_position);
    patch_u32(field_position, relative);
  }

  void patch_root(std::size_t root_table_position) {
    patch_u32(0, static_cast<std::uint32_t>(root_table_position));
  }

  std::size_t write_string(std::string_view value) {
    align(4);
    const std::size_t position = size();
    append_u32(static_cast<std::uint32_t>(value.size()));
    data_.insert(data_.end(), value.data(), value.data() + value.size());
    data_.push_back(0);
    return position;
  }

  std::size_t write_struct_vector(const void* elements, std::size_t count,
                                  std::size_t stride) {
    align(4);
    const std::size_t position = size();
    append_u32(static_cast<std::uint32_t>(count));
    const auto* bytes = static_cast<const std::uint8_t*>(elements);
    data_.insert(data_.end(), bytes, bytes + count * stride);
    return position;
  }

  std::size_t write_offset_vector_header(std::size_t count) {
    align(4);
    const std::size_t position = size();
    append_u32(static_cast<std::uint32_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
      append_u32(0);
    }
    return position;
  }

  [[nodiscard]] static std::size_t offset_element_position(
      std::size_t vector_position, std::uint32_t index) noexcept {
    return vector_position + 4 + static_cast<std::size_t>(index) * 4;
  }

  class TableWriter {
  public:
    struct Field {
      std::uint16_t slot;
      std::uint8_t size;
      std::uint64_t scalar;
      bool is_offset;
    };

    struct Handle {
      std::size_t position = 0;
      std::vector<std::pair<std::uint16_t, std::size_t>> offset_patches;

      [[nodiscard]] std::size_t patch_position(std::uint16_t slot) const {
        for (const auto& [field_slot, position] : offset_patches) {
          if (field_slot == slot) return position;
        }
        return 0;
      }
    };

    TableWriter(FlatBufferBuilder& builder, std::uint16_t slot_count)
        : builder_(builder), slot_count_(slot_count) {}

    void add_u8(std::uint16_t slot, std::uint8_t value) {
      fields_.push_back({slot, 1, value, false});
    }
    void add_i16(std::uint16_t slot, std::int16_t value) {
      fields_.push_back({slot, 2, static_cast<std::uint64_t>(value), false});
    }
    void add_i32(std::uint16_t slot, std::int32_t value) {
      fields_.push_back(
          {slot, 4, static_cast<std::uint64_t>(value), false});
    }
    void add_i64(std::uint16_t slot, std::int64_t value) {
      fields_.push_back(
          {slot, 8, static_cast<std::uint64_t>(value), false});
    }
    void add_offset(std::uint16_t slot) {
      fields_.push_back({slot, 4, 0, true});
    }

    Handle end() {
      std::vector<std::size_t> field_offsets(slot_count_, 0);
      std::size_t cursor = 4;
      for (std::uint16_t slot = 0; slot < slot_count_; ++slot) {
        const Field* field = find(slot);
        if (field == nullptr) continue;
        const std::size_t alignment = field->is_offset ? 4 : field->size;
        cursor = (cursor + alignment - 1) / alignment * alignment;
        field_offsets[slot] = cursor;
        cursor += field->size;
      }

      const std::uint16_t vtable_length =
          static_cast<std::uint16_t>(4 + 2 * slot_count_);
      const std::uint16_t object_length = static_cast<std::uint16_t>(cursor);
      const std::size_t vtable_position = builder_.size();
      builder_.append_u16(vtable_length);
      builder_.append_u16(object_length);
      for (std::uint16_t slot = 0; slot < slot_count_; ++slot) {
        builder_.append_u16(static_cast<std::uint16_t>(field_offsets[slot]));
      }

      const std::size_t table_position = builder_.size();
      builder_.append_i32(
          static_cast<std::int32_t>(table_position - vtable_position));

      Handle handle;
      handle.position = table_position;
      for (std::uint16_t slot = 0; slot < slot_count_; ++slot) {
        const Field* field = find(slot);
        if (field == nullptr) continue;
        const std::size_t wanted_object_offset = field_offsets[slot];
        while (builder_.size() - table_position < wanted_object_offset) {
          builder_.append_u8(0);
        }
        const std::size_t field_position = builder_.size();
        if (field->is_offset) {
          builder_.append_u32(0);
          handle.offset_patches.push_back({slot, field_position});
        } else {
          builder_.append_le(field->scalar, field->size);
        }
      }
      return handle;
    }

  private:
    [[nodiscard]] const Field* find(std::uint16_t slot) const {
      for (const Field& field : fields_) {
        if (field.slot == slot) return &field;
      }
      return nullptr;
    }

    FlatBufferBuilder& builder_;
    std::uint16_t slot_count_;
    std::vector<Field> fields_;
  };

  using TableHandle = TableWriter::Handle;

  [[nodiscard]] TableWriter table(std::uint16_t slot_count) {
    return TableWriter(*this, slot_count);
  }

private:
  std::vector<std::uint8_t> data_;
};

inline std::uint8_t arrow_type_enum(ArrowType type) noexcept {
  switch (type) {
    case ArrowType::Null: return 1;
    case ArrowType::Int8:
    case ArrowType::UInt8:
    case ArrowType::Int16:
    case ArrowType::UInt16:
    case ArrowType::Int32:
    case ArrowType::UInt32:
    case ArrowType::Int64:
    case ArrowType::UInt64: return 2;
    case ArrowType::Float32:
    case ArrowType::Float64: return 3;
    case ArrowType::Bool: return 6;
    case ArrowType::Utf8: return 5;
    case ArrowType::Binary: return 4;
    case ArrowType::LargeUtf8: return 20;
    case ArrowType::LargeBinary: return 19;
  }
  return 0;
}

inline int arrow_int_bits(ArrowType type) noexcept {
  switch (type) {
    case ArrowType::Int8:
    case ArrowType::UInt8: return 8;
    case ArrowType::Int16:
    case ArrowType::UInt16: return 16;
    case ArrowType::Int32:
    case ArrowType::UInt32: return 32;
    case ArrowType::Int64:
    case ArrowType::UInt64: return 64;
    default: return 32;
  }
}

inline bool arrow_int_signed(ArrowType type) noexcept {
  return type == ArrowType::Int8 || type == ArrowType::Int16 ||
         type == ArrowType::Int32 || type == ArrowType::Int64;
}

inline std::size_t align8(std::size_t value) noexcept {
  return (value + 7U) & ~static_cast<std::size_t>(7U);
}

class ArrowStreamWriter {
public:
  struct FrameInfo {
    std::uint64_t frame_offset = 0;
    std::uint32_t metadata_length = 0;
    std::uint64_t metadata_offset = 0;
    std::uint64_t body_offset = 0;
    std::uint64_t metadata_padding = 0;
    std::uint64_t body_length = 0;
    std::uint64_t body_padding = 0;
  };

  [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept {
    return stream_;
  }
  [[nodiscard]] const std::vector<FrameInfo>& frames() const noexcept {
    return frames_;
  }
  [[nodiscard]] std::uint64_t end_offset() const noexcept {
    return end_offset_;
  }

  void write_schema(const std::vector<FieldSpec>& fields) {
    FlatBufferBuilder fb;

    auto message = fb.table(5);
    message.add_i16(0, 4);
    message.add_u8(1, 1);
    message.add_offset(2);
    message.add_i64(3, 0);
    auto message_handle = message.end();
    fb.patch_root(message_handle.position);

    auto schema = fb.table(4);
    schema.add_i16(0, 0);
    schema.add_offset(1);
    auto schema_handle = schema.end();
    fb.patch_offset(message_handle.patch_position(2), schema_handle.position);

    const std::size_t fields_vector =
        fb.write_offset_vector_header(fields.size());
    fb.patch_offset(schema_handle.patch_position(1), fields_vector);

    for (std::uint32_t i = 0; i < fields.size(); ++i) {
      const auto field_handle = write_field(fb, fields[i]);
      fb.patch_offset(FlatBufferBuilder::offset_element_position(
                          fields_vector, i),
                      field_handle.position);
    }

    append_frame(fb.data(), {});
  }

  void write_record_batch(const BatchSpec& batch) {
    write_batch_message(/*header_type=*/3, std::nullopt, false, batch);
  }

  void write_dictionary_batch(std::int64_t id, bool is_delta,
                              const BatchSpec& batch) {
    write_batch_message(/*header_type=*/2, id, is_delta, batch);
  }

  void write_end() {
    const std::uint8_t eos[8] = {0xff, 0xff, 0xff, 0xff,
                                 0x00, 0x00, 0x00, 0x00};
    stream_.insert(stream_.end(), eos, eos + 8);
    end_offset_ = static_cast<std::uint64_t>(stream_.size() - 8);
  }

private:
  struct LaidOutBatch {
    std::vector<BufferInfo> buffers;
    std::vector<std::uint8_t> body;
  };

  static LaidOutBatch layout_batch(const BatchSpec& batch) {
    LaidOutBatch result;
    std::size_t cursor = 0;
    for (const auto& buffer : batch.buffers) {
      const std::size_t aligned = align8(cursor);
      if (aligned > cursor) {
        result.body.insert(result.body.end(), aligned - cursor, 0);
      }
      cursor = aligned;
      result.buffers.push_back(
          BufferInfo{static_cast<std::int64_t>(cursor),
                     static_cast<std::int64_t>(buffer.size())});
      result.body.insert(result.body.end(), buffer.begin(), buffer.end());
      cursor += buffer.size();
    }
    const std::size_t padded = align8(cursor);
    if (padded > cursor) {
      result.body.insert(result.body.end(), padded - cursor, 0);
    }
    return result;
  }

  static FlatBufferBuilder::TableHandle write_type_table(
      FlatBufferBuilder& fb, ArrowType type) {
    if (type == ArrowType::Int8 || type == ArrowType::UInt8 ||
        type == ArrowType::Int16 || type == ArrowType::UInt16 ||
        type == ArrowType::Int32 || type == ArrowType::UInt32 ||
        type == ArrowType::Int64 || type == ArrowType::UInt64) {
      auto table = fb.table(2);
      table.add_i32(0, arrow_int_bits(type));
      table.add_u8(1, arrow_int_signed(type) ? 1 : 0);
      return table.end();
    }
    if (type == ArrowType::Float32 || type == ArrowType::Float64) {
      auto table = fb.table(1);
      table.add_i16(0, type == ArrowType::Float32 ? 1 : 2);
      return table.end();
    }
    auto table = fb.table(0);
    return table.end();
  }

  static FlatBufferBuilder::TableHandle write_field(
      FlatBufferBuilder& fb, const FieldSpec& field) {
    auto table = fb.table(7);
    table.add_offset(0);
    table.add_u8(1, field.nullable ? 1 : 0);
    table.add_u8(2, arrow_type_enum(field.type));
    table.add_offset(3);
    if (field.dictionary_id.has_value()) {
      table.add_offset(4);
    }
    table.add_offset(5);
    auto handle = table.end();

    const std::size_t name_position = fb.write_string(field.name);
    fb.patch_offset(handle.patch_position(0), name_position);

    const auto type_handle = write_type_table(fb, field.type);
    fb.patch_offset(handle.patch_position(3), type_handle.position);

    if (field.dictionary_id.has_value()) {
      auto dictionary = fb.table(4);
      dictionary.add_i64(0, *field.dictionary_id);
      dictionary.add_offset(1);
      dictionary.add_u8(2, field.dictionary_ordered ? 1 : 0);
      dictionary.add_i16(3, 0);
      auto dictionary_handle = dictionary.end();
      fb.patch_offset(handle.patch_position(4), dictionary_handle.position);

      auto index_type = fb.table(2);
      index_type.add_i32(0, field.dictionary_index_bits);
      index_type.add_u8(1, field.dictionary_index_signed ? 1 : 0);
      auto index_handle = index_type.end();
      fb.patch_offset(dictionary_handle.patch_position(1),
                      index_handle.position);
    }

    const std::size_t children_vector =
        fb.write_offset_vector_header(field.children.size());
    fb.patch_offset(handle.patch_position(5), children_vector);
    for (std::uint32_t i = 0; i < field.children.size(); ++i) {
      const auto child_handle = write_field(fb, field.children[i]);
      fb.patch_offset(FlatBufferBuilder::offset_element_position(
                          children_vector, i),
                      child_handle.position);
    }
    return handle;
  }

  void write_batch_message(std::uint8_t header_type,
                           std::optional<std::int64_t> dictionary_id,
                           bool dictionary_is_delta,
                           const BatchSpec& batch) {
    const LaidOutBatch layout = layout_batch(batch);
    FlatBufferBuilder fb;

    auto message = fb.table(5);
    message.add_i16(0, 4);
    message.add_u8(1, header_type);
    message.add_offset(2);
    message.add_i64(3, static_cast<std::int64_t>(layout.body.size()));
    auto message_handle = message.end();
    fb.patch_root(message_handle.position);

    std::size_t batch_table_position = 0;
    std::size_t batch_nodes_patch = 0;
    std::size_t batch_buffers_patch = 0;

    if (header_type == 2) {
      auto dictionary = fb.table(3);
      dictionary.add_i64(0, *dictionary_id);
      dictionary.add_u8(1, dictionary_is_delta ? 1 : 0);
      dictionary.add_offset(2);
      auto dictionary_handle = dictionary.end();
      fb.patch_offset(message_handle.patch_position(2),
                      dictionary_handle.position);

      auto record_batch = fb.table(5);
      record_batch.add_i64(0, batch.row_count);
      record_batch.add_offset(1);
      record_batch.add_offset(2);
      auto batch_handle = record_batch.end();
      fb.patch_offset(dictionary_handle.patch_position(2),
                      batch_handle.position);
      batch_table_position = batch_handle.position;
      batch_nodes_patch = batch_handle.patch_position(1);
      batch_buffers_patch = batch_handle.patch_position(2);
    } else {
      auto record_batch = fb.table(5);
      record_batch.add_i64(0, batch.row_count);
      record_batch.add_offset(1);
      record_batch.add_offset(2);
      auto batch_handle = record_batch.end();
      fb.patch_offset(message_handle.patch_position(2),
                      batch_handle.position);
      batch_table_position = batch_handle.position;
      batch_nodes_patch = batch_handle.patch_position(1);
      batch_buffers_patch = batch_handle.patch_position(2);
    }

    const std::size_t nodes_position = fb.write_struct_vector(
        batch.nodes.data(), batch.nodes.size(), sizeof(FieldNodeInfo));
    fb.patch_offset(batch_nodes_patch, nodes_position);

    const std::size_t buffers_position = fb.write_struct_vector(
        layout.buffers.data(), layout.buffers.size(), sizeof(BufferInfo));
    fb.patch_offset(batch_buffers_patch, buffers_position);

    (void)batch_table_position;
    append_frame(fb.data(), layout.body);
  }

  void append_frame(const std::vector<std::uint8_t>& metadata,
                    const std::vector<std::uint8_t>& body) {
    FrameInfo frame;
    frame.frame_offset = static_cast<std::uint64_t>(stream_.size());
    frame.metadata_length = static_cast<std::uint32_t>(metadata.size());
    frame.metadata_offset = frame.frame_offset + 8;
    const std::uint8_t continuation[4] = {0xff, 0xff, 0xff, 0xff};
    stream_.insert(stream_.end(), continuation, continuation + 4);
    append_u32_le(static_cast<std::uint32_t>(metadata.size()));
    stream_.insert(stream_.end(), metadata.begin(), metadata.end());
    const std::size_t metadata_padding = align8(metadata.size()) - metadata.size();
    stream_.insert(stream_.end(), metadata_padding, 0);
    stream_.insert(stream_.end(), body.begin(), body.end());
    const std::size_t body_padding = align8(body.size()) - body.size();
    stream_.insert(stream_.end(), body_padding, 0);
    frame.metadata_padding = metadata_padding;
    frame.body_length = static_cast<std::uint64_t>(body.size());
    frame.body_padding = body_padding;
    frame.body_offset =
        frame.metadata_offset + static_cast<std::uint64_t>(align8(metadata.size()));
    frames_.push_back(frame);
  }

  void append_u32_le(std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      stream_.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
  }

  std::vector<std::uint8_t> stream_;
  std::vector<FrameInfo> frames_;
  std::uint64_t end_offset_ = 0;
};

inline std::vector<std::uint8_t> make_utf8_buffer(
    const std::vector<std::string>& values) {
  std::vector<std::uint8_t> offsets;
  std::vector<std::uint8_t> data;
  std::uint32_t offset = 0;
  auto append_u32 = [&](std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      offsets.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
  };
  append_u32(0);
  for (const std::string& value : values) {
    data.insert(data.end(), value.data(), value.data() + value.size());
    offset += static_cast<std::uint32_t>(value.size());
    append_u32(offset);
  }
  std::vector<std::uint8_t> result;
  result.reserve(offsets.size() + data.size());
  result.insert(result.end(), offsets.begin(), offsets.end());
  result.insert(result.end(), data.begin(), data.end());
  return result;
}

// Splits a byte sequence into deterministic pieces. Strategy 0 is one byte at
// a time; other strategies exercise fixed and pseudo-random boundaries.
inline std::vector<std::vector<std::byte>> split_stream(
    const std::vector<std::uint8_t>& stream, int strategy,
    std::uint64_t seed = 0) {
  std::vector<std::vector<std::byte>> chunks;
  std::size_t pos = 0;
  std::uint64_t state = seed == 0 ? 0x9e3779b97f4a7c15ULL : seed;
  auto next_random = [&]() -> std::size_t {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<std::size_t>(state % 17U) + 1;
  };
  while (pos < stream.size()) {
    std::size_t size = stream.size() - pos;
    if (strategy == 0) {
      size = 1;
    } else if (strategy == 1) {
      size = std::min<std::size_t>(3, stream.size() - pos);
    } else if (strategy == 2) {
      size = std::min<std::size_t>(7, stream.size() - pos);
    } else if (strategy == 3) {
      size = std::min<std::size_t>(next_random(), stream.size() - pos);
    } else if (strategy == 4) {
      size = std::min<std::size_t>(
          1 + static_cast<std::size_t>((pos * 37) % 64),
          stream.size() - pos);
    }
    std::vector<std::byte> chunk(size);
    std::memcpy(chunk.data(), stream.data() + pos, size);
    chunks.push_back(std::move(chunk));
    pos += size;
  }
  return chunks;
}

}  // namespace gsb::arrow_ipc::test
