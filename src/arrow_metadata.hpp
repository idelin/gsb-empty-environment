#pragma once

#include "arrow_ipc/stream_parser.hpp"

#include <span>
#include <cstdint>
#include <vector>

namespace gsb::arrow_ipc::detail {

enum class MessageKind : std::uint8_t {
  schema,
  dictionary_batch,
  record_batch,
};

struct BatchMetadata {
  std::int64_t row_count = 0;
  std::vector<FieldNodeInfo> nodes;
  std::vector<BufferInfo> buffers;
  std::vector<std::uint64_t> node_offsets;
  std::vector<std::uint64_t> buffer_offsets;
};

struct MessageMetadata {
  MessageKind kind = MessageKind::record_batch;
  int metadata_version = 4;
  std::int64_t body_length = 0;
  std::uint64_t body_length_offset = 0;
  SchemaInfo schema;
  std::int64_t dictionary_id = 0;
  std::uint64_t dictionary_id_offset = 0;
  bool dictionary_is_delta = false;
  BatchMetadata batch;
};

[[nodiscard]] MessageMetadata parse_message_metadata(
    std::span<const std::byte> metadata, std::uint64_t metadata_base_offset);

}  // namespace gsb::arrow_ipc::detail
