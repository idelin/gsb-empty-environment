#include "arrow_metadata.hpp"

#include "flatbuffer_reader.hpp"

#include <cstring>
#include <string>
#include <utility>

namespace gsb::arrow_ipc::detail {

namespace {

TypeKind map_type_kind(std::uint8_t type_type) noexcept {
  switch (type_type) {
    case 1: return TypeKind::null;
    case 2: return TypeKind::int_;
    case 3: return TypeKind::floating_point;
    case 4: return TypeKind::binary;
    case 5: return TypeKind::utf8;
    case 6: return TypeKind::bool_;
    case 7: return TypeKind::decimal;
    case 8: return TypeKind::date;
    case 9: return TypeKind::time;
    case 10: return TypeKind::timestamp;
    case 11: return TypeKind::interval;
    case 12: return TypeKind::list;
    case 13: return TypeKind::struct_;
    case 14: return TypeKind::union_;
    case 15: return TypeKind::fixed_size_binary;
    case 16: return TypeKind::fixed_size_list;
    case 17: return TypeKind::map;
    case 18: return TypeKind::duration;
    case 19: return TypeKind::large_binary;
    case 20: return TypeKind::large_utf8;
    case 21: return TypeKind::large_list;
    case 22: return TypeKind::run_end_encoded;
    case 23: return TypeKind::binary_view;
    case 24: return TypeKind::utf8_view;
    case 25: return TypeKind::list_view;
    case 26: return TypeKind::large_list_view;
    default: return TypeKind::unknown;
  }
}

TypeInfo parse_type(const FlatBufferReader& reader, std::uint8_t type_type,
                    std::size_t table_position, bool has_table) {
  TypeInfo info;
  info.raw_type = type_type;
  info.kind = map_type_kind(type_type);
  if (!has_table) {
    return info;
  }

  const auto table = reader.read_table(table_position);
  switch (type_type) {
    case 2: {  // Int
      info.bit_width = reader.i32_field(table, 0, 0);
      info.is_signed = reader.bool_field(table, 1, true);
      if (info.bit_width == 8 || info.bit_width == 16 ||
          info.bit_width == 32 || info.bit_width == 64) {
        info.byte_width = info.bit_width / 8;
      }
      break;
    }
    case 3: {  // FloatingPoint
      info.precision = reader.i16_field(table, 0, 1);
      if (info.precision == 0) {
        info.bit_width = 16;
      } else if (info.precision == 1) {
        info.bit_width = 32;
      } else {
        info.bit_width = 64;
      }
      info.byte_width = info.bit_width / 8;
      break;
    }
    case 7: {  // Decimal
      info.bit_width = reader.i32_field(table, 2, 128);
      info.byte_width = info.bit_width / 8;
      break;
    }
    case 8: {  // Date
      const std::int16_t unit = reader.i16_field(table, 0, 0);
      info.bit_width = unit == 1 ? 64 : 32;
      info.byte_width = info.bit_width / 8;
      break;
    }
    case 9: {  // Time
      info.bit_width = reader.i32_field(table, 1, 32);
      info.byte_width = info.bit_width / 8;
      break;
    }
    case 10: {  // Timestamp
      info.bit_width = 64;
      info.byte_width = 8;
      break;
    }
    case 18: {  // Duration
      info.bit_width = 64;
      info.byte_width = 8;
      break;
    }
    case 15: {  // FixedSizeBinary
      info.byte_width = reader.i32_field(table, 0, 0);
      info.bit_width = info.byte_width * 8;
      break;
    }
    case 16: {  // FixedSizeList
      info.bit_width = reader.i32_field(table, 0, 0);
      break;
    }
    default:
      break;
  }
  return info;
}

void parse_field(const FlatBufferReader& reader, std::size_t field_position,
                 std::vector<FieldSchema>& output) {
  const auto table = reader.read_table(field_position);
  FieldSchema field;

  std::size_t name_location = 0;
  if (reader.field_location(table, 0, name_location)) {
    field.name = reader.read_string(name_location);
  }

  field.nullable = reader.bool_field(table, 1, true);
  const std::uint8_t type_type = reader.u8_field(table, 2, 0);

  std::size_t type_location = 0;
  const bool has_type = reader.field_location(table, 3, type_location);
  std::size_t type_position = 0;
  if (has_type) {
    type_position = reader.offset_target(type_location);
  }
  field.type = parse_type(reader, type_type, type_position, has_type);
  if (type_type == 0) {
    throw_parse(ErrorCode::invalid_schema, reader.absolute(table.position),
                "Field has Type.NONE");
  }

  std::size_t dictionary_location = 0;
  if (reader.field_location(table, 4, dictionary_location)) {
    const std::size_t dictionary_position =
        reader.offset_target(dictionary_location);
    const auto dictionary = reader.read_table(dictionary_position);

    std::size_t id_location = 0;
    if (!reader.field_location(dictionary, 0, id_location)) {
      throw_parse(ErrorCode::invalid_schema,
                  reader.absolute(dictionary_position),
                  "DictionaryEncoding.id is missing");
    }
    field.dictionary_id = reader.read_i64(id_location);
    field.dictionary_ordered = reader.bool_field(dictionary, 2, false);
    std::size_t dictionary_kind_location = 0;
    if (reader.field_location(dictionary, 3, dictionary_kind_location) &&
        reader.i16_field(dictionary, 3, 0) != 0) {
      throw_parse(ErrorCode::unsupported_message,
                  reader.absolute(dictionary_kind_location),
                  "only dense dictionary arrays are supported");
    }

    std::size_t index_type_location = 0;
    if (reader.field_location(dictionary, 1, index_type_location)) {
      const std::size_t index_type_position =
          reader.offset_target(index_type_location);
      field.dictionary_index_type =
          parse_type(reader, 2, index_type_position, true);
    } else {
      field.dictionary_index_type.kind = TypeKind::int_;
      field.dictionary_index_type.raw_type = 2;
      field.dictionary_index_type.bit_width = 32;
      field.dictionary_index_type.byte_width = 4;
      field.dictionary_index_type.is_signed = true;
    }
  }

  std::size_t children_location = 0;
  if (reader.field_location(table, 5, children_location)) {
    const auto children = reader.read_vector(children_location);
    for (std::uint32_t i = 0; i < children.length; ++i) {
      const std::size_t child_position =
          reader.table_vector_element(children, i);
      parse_field(reader, child_position, field.children);
    }
  }

  output.push_back(std::move(field));
}

BatchMetadata parse_batch_metadata(const FlatBufferReader& reader,
                                   std::size_t batch_position) {
  const auto table = reader.read_table(batch_position);
  BatchMetadata batch;

  batch.row_count = reader.i64_field(table, 0, 0);
  if (batch.row_count < 0) {
    throw_parse(ErrorCode::invalid_record_batch,
                reader.absolute(table.position),
                "RecordBatch.length is negative");
  }

  std::size_t compression_location = 0;
  if (reader.field_location(table, 3, compression_location)) {
    const std::size_t compression_position =
        reader.offset_target(compression_location);
    const auto compression_table = reader.read_table(compression_position);
    const std::uint8_t codec = reader.u8_field(compression_table, 0, 0);
    throw_parse(ErrorCode::unsupported_compression,
                reader.absolute(compression_location),
                "compressed Arrow IPC batches are not supported (codec=" +
                    std::to_string(static_cast<int>(codec)) + ")");
  }

  std::size_t nodes_location = 0;
  if (reader.field_location(table, 1, nodes_location)) {
    const auto nodes = reader.read_vector(nodes_location);
    const std::size_t data = reader.struct_vector_data(nodes, 16);
    for (std::uint32_t i = 0; i < nodes.length; ++i) {
      const std::size_t element = data + static_cast<std::size_t>(i) * 16;
      const std::int64_t length = reader.read_i64(element);
      const std::int64_t null_count = reader.read_i64(element + 8);
      if (length < 0 || null_count < 0) {
        throw_parse(ErrorCode::invalid_record_batch, reader.absolute(element),
                    "FieldNode contains a negative count");
      }
      batch.nodes.push_back(FieldNodeInfo{length, null_count});
      batch.node_offsets.push_back(reader.absolute(element));
    }
  }

  std::size_t buffers_location = 0;
  if (reader.field_location(table, 2, buffers_location)) {
    const auto buffers = reader.read_vector(buffers_location);
    const std::size_t data = reader.struct_vector_data(buffers, 16);
    for (std::uint32_t i = 0; i < buffers.length; ++i) {
      const std::size_t element = data + static_cast<std::size_t>(i) * 16;
      const std::int64_t offset = reader.read_i64(element);
      const std::int64_t length = reader.read_i64(element + 8);
      if (offset < 0 || length < 0) {
        throw_parse(ErrorCode::buffer_out_of_range, reader.absolute(element),
                    "Buffer descriptor contains a negative offset or length");
      }
      batch.buffers.push_back(BufferInfo{offset, length});
      batch.buffer_offsets.push_back(reader.absolute(element));
    }
  }

  return batch;
}

}  // namespace

MessageMetadata parse_message_metadata(std::span<const std::byte> metadata,
                                       std::uint64_t metadata_base_offset) {
  FlatBufferReader reader(metadata, metadata_base_offset);
  const std::size_t root_position = reader.root_table();
  const auto message = reader.read_table(root_position);

  MessageMetadata result;
  result.metadata_version = reader.i16_field(message, 0, 4);
  const std::uint8_t header_type = reader.u8_field(message, 1, 0);

  std::size_t header_type_location = 0;
  const bool has_header_type =
      reader.field_location(message, 1, header_type_location);

  std::size_t header_location = 0;
  if (!reader.field_location(message, 2, header_location)) {
    throw_parse(ErrorCode::bad_flatbuffer, reader.absolute(root_position),
                "Message.header union is missing");
  }
  const std::size_t header_position = reader.offset_target(header_location);

  std::size_t body_length_location = 0;
  if (reader.field_location(message, 3, body_length_location)) {
    result.body_length = reader.read_i64(body_length_location);
    result.body_length_offset = reader.absolute(body_length_location);
  }
  if (result.body_length < 0) {
    throw_parse(ErrorCode::invalid_message_order,
                result.body_length_offset == 0
                    ? reader.absolute(message.position)
                    : result.body_length_offset,
                "Message.bodyLength is negative");
  }

  switch (header_type) {
    case 1: {  // Schema
      result.kind = MessageKind::schema;
      const auto schema_table = reader.read_table(header_position);
      const std::int16_t endianness = reader.i16_field(schema_table, 0, 0);
      if (endianness != 0 && endianness != 1) {
        std::size_t endian_location = 0;
        (void)reader.field_location(schema_table, 0, endian_location);
        throw_parse(ErrorCode::unsupported_endianness,
                    endian_location ? reader.absolute(endian_location)
                                    : reader.absolute(schema_table.position),
                    "only little-endian Arrow streams are supported");
      }
      result.schema.endianness = endianness;
      result.schema.metadata_version = result.metadata_version;

      std::size_t fields_field_location = 0;
      if (!reader.field_location(schema_table, 1, fields_field_location)) {
        throw_parse(ErrorCode::invalid_schema,
                    reader.absolute(schema_table.position),
                    "Schema.fields offset field is missing");
      }
      const auto fields = reader.read_vector(fields_field_location);
      result.schema.frame_offset = metadata_base_offset - 8;
      result.schema.metadata_offset = metadata_base_offset;
      for (std::uint32_t i = 0; i < fields.length; ++i) {
        const std::size_t field_position =
            reader.table_vector_element(fields, i);
        parse_field(reader, field_position, result.schema.fields);
      }
      break;
    }
    case 2: {  // DictionaryBatch
      result.kind = MessageKind::dictionary_batch;
      const auto dictionary_table = reader.read_table(header_position);

      std::size_t id_location = 0;
      if (!reader.field_location(dictionary_table, 0, id_location)) {
        throw_parse(ErrorCode::invalid_dictionary,
                    reader.absolute(dictionary_table.position),
                    "DictionaryBatch.id is missing");
      }
      result.dictionary_id = reader.read_i64(id_location);
      result.dictionary_id_offset = reader.absolute(id_location);
      result.dictionary_is_delta = reader.bool_field(dictionary_table, 1, false);

      const std::size_t data_location =
          reader.required_offset_field(dictionary_table, 2,
                                        ErrorCode::invalid_dictionary,
                                        "DictionaryBatch.data");
      result.batch = parse_batch_metadata(reader, data_location);
      break;
    }
    case 3: {  // RecordBatch
      result.kind = MessageKind::record_batch;
      result.batch = parse_batch_metadata(reader, header_position);
      break;
    }
    default: {
      const std::uint64_t offset =
          has_header_type ? reader.absolute(header_type_location)
                          : reader.absolute(message.position);
      throw_parse(ErrorCode::unsupported_message, offset,
                  "unsupported Arrow MessageHeader type " +
                      std::to_string(static_cast<int>(header_type)));
    }
  }

  return result;
}

}  // namespace gsb::arrow_ipc::detail
