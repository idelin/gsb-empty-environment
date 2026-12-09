#pragma once

#include "mcap_stream/mcap_stream.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace mcap_test {

struct ByteWriter {
  std::vector<std::uint8_t> bytes;

  void u8(std::uint8_t value) { bytes.push_back(value); }

  void u16(std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
  }

  void u32(std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
      bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
  }

  void u64(std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
      bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
  }

  void raw(const void* data, std::size_t size) {
    const auto* pointer = static_cast<const std::uint8_t*>(data);
    bytes.insert(bytes.end(), pointer, pointer + size);
  }

  void raw(std::span<const std::uint8_t> data) {
    bytes.insert(bytes.end(), data.begin(), data.end());
  }

  void string(std::string_view value) {
    u32(static_cast<std::uint32_t>(value.size()));
    raw(value.data(), value.size());
  }

  void field_bytes(std::string_view value) {
    u32(static_cast<std::uint32_t>(value.size()));
    raw(value.data(), value.size());
  }

  std::size_t size() const { return bytes.size(); }
};

struct RecordOffsets {
  std::uint64_t start = 0;
  std::uint64_t length_field = 0;
  std::uint64_t body = 0;
  std::uint64_t length = 0;
};

inline RecordOffsets append_record(std::vector<std::uint8_t>& file,
                                   std::uint8_t opcode,
                                   const ByteWriter& body) {
  RecordOffsets offsets;
  offsets.start = file.size();
  offsets.length_field = offsets.start + 1;
  offsets.body = offsets.start + 9;
  offsets.length = body.size();
  file.push_back(opcode);
  ByteWriter length_writer;
  length_writer.u64(body.size());
  file.insert(file.end(), length_writer.bytes.begin(),
              length_writer.bytes.end());
  file.insert(file.end(), body.bytes.begin(), body.bytes.end());
  return offsets;
}

inline RecordOffsets append_record(ByteWriter& file, std::uint8_t opcode,
                                   const ByteWriter& body) {
  RecordOffsets offsets;
  offsets.start = file.size();
  offsets.length_field = offsets.start + 1;
  offsets.body = offsets.start + 9;
  offsets.length = body.size();
  file.u8(opcode);
  ByteWriter length_writer;
  length_writer.u64(body.size());
  file.raw(length_writer.bytes);
  file.raw(body.bytes);
  return offsets;
}

inline void append_magic(std::vector<std::uint8_t>& file, bool trailing = false) {
  (void)trailing;
  file.insert(file.end(), mcap_stream::kMagic,
              mcap_stream::kMagic + mcap_stream::kMagicSize);
}

inline ByteWriter header_body(std::string_view profile = "",
                              std::string_view library = "mcap-stream-tests") {
  ByteWriter body;
  body.string(profile);
  body.string(library);
  return body;
}

inline ByteWriter schema_body(std::uint16_t id, std::string_view name,
                              std::string_view encoding,
                              std::string_view data) {
  ByteWriter body;
  body.u16(id);
  body.string(name);
  body.string(encoding);
  body.field_bytes(data);
  return body;
}

inline ByteWriter channel_body(
    std::uint16_t id, std::uint16_t schema_id, std::string_view topic,
    std::string_view message_encoding,
    const std::vector<std::pair<std::string, std::string>>& metadata = {}) {
  ByteWriter body;
  body.u16(id);
  body.u16(schema_id);
  body.string(topic);
  body.string(message_encoding);
  body.u32(static_cast<std::uint32_t>(metadata.size()));
  for (const auto& [key, value] : metadata) {
    body.string(key);
    body.string(value);
  }
  return body;
}

inline ByteWriter message_body(std::uint16_t channel_id,
                               std::uint32_t sequence,
                               std::uint64_t log_time,
                               std::uint64_t publish_time,
                               std::string_view data) {
  ByteWriter body;
  body.u16(channel_id);
  body.u32(sequence);
  body.u64(log_time);
  body.u64(publish_time);
  body.field_bytes(data);
  return body;
}

inline ByteWriter attachment_body(std::uint64_t log_time,
                                  std::uint64_t create_time,
                                  std::string_view name,
                                  std::string_view media_type,
                                  std::string_view data) {
  ByteWriter body;
  body.u64(log_time);
  body.u64(create_time);
  body.string(name);
  body.string(media_type);
  body.field_bytes(data);
  return body;
}

struct ChunkFixture {
  std::vector<std::uint8_t> file;
  RecordOffsets record;
  std::uint64_t crc_offset = 0;
  std::uint64_t payload_offset = 0;
  std::uint64_t payload_size = 0;
  std::uint32_t crc = 0;
};

inline ChunkFixture make_chunk_with_records(
    const ByteWriter& inner, std::uint64_t start_time = 1000,
    std::uint64_t end_time = 1003, std::string_view compression = "",
    std::uint32_t crc_override = 0, bool use_crc_override = false,
    std::uint64_t uncompressed_size_override = 0,
    bool use_uncompressed_override = false) {
  ChunkFixture result;
  append_magic(result.file);
  append_record(result.file, static_cast<std::uint8_t>(mcap_stream::Opcode::Header),
                header_body("test-profile", "chunk-fixture"));

  result.crc = mcap_stream::crc32_ieee(inner.bytes);
  ByteWriter chunk;
  chunk.u64(start_time);
  chunk.u64(end_time);
  chunk.u64(use_uncompressed_override ? uncompressed_size_override
                                      : inner.size());
  chunk.u32(use_crc_override ? crc_override : result.crc);
  result.crc_offset = result.file.size() + 9 + 24;
  chunk.string(compression);
  chunk.u64(inner.size());
  result.payload_offset = result.file.size() + 9 + chunk.size();
  result.payload_size = inner.size();
  chunk.raw(inner.bytes);
  result.record = append_record(
      result.file, static_cast<std::uint8_t>(mcap_stream::Opcode::Chunk), chunk);
  result.crc_offset = result.record.body + 24;
  result.payload_offset = result.record.body +
                          (28 + 4 + static_cast<std::uint32_t>(compression.size()) + 8);

  ByteWriter data_end_body;
  data_end_body.u32(0);
  append_record(result.file, static_cast<std::uint8_t>(mcap_stream::Opcode::DataEnd),
                data_end_body);
  append_record(result.file, static_cast<std::uint8_t>(mcap_stream::Opcode::Footer),
                [] {
                  ByteWriter footer;
                  footer.u64(0);
                  footer.u64(0);
                  footer.u32(0);
                  return footer;
                }());
  append_magic(result.file);
  return result;
}

struct ComplexFixture {
  std::vector<std::uint8_t> bytes;
  RecordOffsets header;
  RecordOffsets schema;
  RecordOffsets channel;
  RecordOffsets direct_message;
  RecordOffsets attachment;
  RecordOffsets chunk;
  std::uint64_t chunk_crc_offset = 0;
  std::uint64_t chunk_payload_offset = 0;
  RecordOffsets data_end;
  RecordOffsets unknown_extension;
  RecordOffsets statistics;
  RecordOffsets summary_offset;
  RecordOffsets footer;
};

inline ComplexFixture make_complex_fixture() {
  ComplexFixture fixture;
  auto& file = fixture.bytes;
  append_magic(file);

  fixture.header = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Header),
      header_body("embodied-rl", "mcap-stream-tests/1.0"));

  fixture.schema = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Schema),
      schema_body(1, "sensor/imu.proto", "protobuf",
                  "syntax = proto3; message Imu {}"));

  fixture.channel = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Channel),
      channel_body(1, 1, "/sensor/imu", "protobuf",
                   {{"vendor", "robot"}, {"zone", "head"}}));

  fixture.direct_message = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Message),
      message_body(1, 1, 1'000'000, 1'000'001, "direct-imu"));

  fixture.attachment = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Attachment),
      attachment_body(2'000'000, 1'999'999, "calibration.json",
                      "application/json", "{\"ok\":true}"));

  ByteWriter inner_schema = schema_body(3, "camera/image.proto", "protobuf",
                                        "message Image {}");
  ByteWriter inner_channel = channel_body(3, 3, "/camera/left", "protobuf");

  ByteWriter inner;
  append_record(inner, static_cast<std::uint8_t>(mcap_stream::Opcode::Schema),
                inner_schema);
  append_record(inner, static_cast<std::uint8_t>(mcap_stream::Opcode::Channel),
                inner_channel);
  for (std::uint32_t i = 0; i < 5; ++i) {
    ByteWriter message = message_body(
        3, 100 + i, 3'000'000 + i * 1000, 3'000'001 + i * 1000,
        "camera-frame-" + std::to_string(i));
    append_record(inner, static_cast<std::uint8_t>(mcap_stream::Opcode::Message),
                  message);
  }
  ByteWriter inner_unknown_body;
  inner_unknown_body.raw("extend", 7);
  append_record(inner, 0x7E, inner_unknown_body);

  ByteWriter chunk;
  const std::uint32_t chunk_crc = mcap_stream::crc32_ieee(inner.bytes);
  chunk.u64(3'000'000);
  chunk.u64(3'004'001);
  chunk.u64(inner.size());
  chunk.u32(chunk_crc);
  chunk.string("");
  chunk.u64(inner.size());
  chunk.raw(inner.bytes);
  fixture.chunk = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Chunk), chunk);
  fixture.chunk_crc_offset = fixture.chunk.body + 24;
  fixture.chunk_payload_offset = fixture.chunk.body + 40;

  ByteWriter data_end;
  data_end.u32(0);
  fixture.data_end = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::DataEnd),
      data_end);

  ByteWriter extension;
  extension.raw("unknown-extension", 17);
  fixture.unknown_extension = append_record(file, 0xD7, extension);

  ByteWriter statistics;
  statistics.u64(7);
  statistics.u16(2);
  statistics.u32(2);
  statistics.u32(1);
  statistics.u32(0);
  statistics.u32(1);
  statistics.u64(1'000'000);
  statistics.u64(3'004'001);
  statistics.u32(2);
  statistics.u16(1);
  statistics.u64(1);
  statistics.u16(3);
  statistics.u64(5);
  fixture.statistics = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Statistics),
      statistics);

  ByteWriter summary_offset;
  summary_offset.u8(static_cast<std::uint8_t>(mcap_stream::Opcode::Statistics));
  summary_offset.u64(fixture.statistics.start);
  summary_offset.u64(fixture.statistics.length + 9);
  fixture.summary_offset = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::SummaryOffset),
      summary_offset);

  ByteWriter footer;
  footer.u64(fixture.data_end.start + fixture.data_end.length + 9);
  footer.u64(fixture.summary_offset.start);
  footer.u32(0);
  fixture.footer = append_record(
      file, static_cast<std::uint8_t>(mcap_stream::Opcode::Footer), footer);
  append_magic(file);
  return fixture;
}

inline std::vector<std::uint8_t> with_byte(const std::vector<std::uint8_t>& input,
                                          std::size_t index,
                                          std::uint8_t value) {
  auto result = input;
  result.at(index) = value;
  return result;
}

}  // namespace mcap_test
