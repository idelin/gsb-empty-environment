#include "beam_detail.hpp"

#include <cstring>

namespace beam_audit {

std::uint8_t ByteReader::read_u8() {
  if (position_ >= size_) {
    throw BeamFormatError("unexpected end of byte stream", position_);
  }
  return data_[position_++];
}

std::uint16_t ByteReader::read_be_u16() {
  if (remaining() < 2) {
    throw BeamFormatError("truncated big-endian u16", position_);
  }
  const std::uint16_t value = static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(data_[position_]) << 8) |
      static_cast<std::uint16_t>(data_[position_ + 1]));
  position_ += 2;
  return value;
}

std::uint32_t ByteReader::read_be_u32() {
  if (remaining() < 4) {
    throw BeamFormatError("truncated big-endian u32", position_);
  }
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    value = (value << 8) | static_cast<std::uint32_t>(data_[position_ + i]);
  }
  position_ += 4;
  return value;
}

std::uint64_t ByteReader::read_be_u64() {
  if (remaining() < 8) {
    throw BeamFormatError("truncated big-endian u64", position_);
  }
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value = (value << 8) | static_cast<std::uint64_t>(data_[position_ + i]);
  }
  position_ += 8;
  return value;
}

ByteView ByteReader::read_bytes(std::size_t count) {
  if (count > remaining()) {
    throw BeamFormatError("byte range exceeds reader bounds", position_);
  }
  ByteView view{data_ + position_, count};
  position_ += count;
  return view;
}

void ByteReader::skip(std::size_t count) {
  if (count > remaining()) {
    throw BeamFormatError("skip exceeds reader bounds", position_);
  }
  position_ += count;
}

void add_diagnostic(AuditReport& report, Severity severity,
                    const std::string& code, const std::string& message,
                    std::uint64_t offset, std::uint32_t label) {
  Diagnostic diagnostic;
  diagnostic.severity = severity;
  diagnostic.code = code;
  diagnostic.message = message;
  diagnostic.file_offset = offset;
  diagnostic.label = label;
  report.diagnostics.push_back(std::move(diagnostic));
}

std::string chunk_id_to_text(const char id[4]) {
  return std::string(id, 4);
}

bool chunk_id_equals(const ChunkInfo& chunk, const char* id) {
  return std::memcmp(chunk.id, id, 4) == 0;
}

}  // namespace beam_audit
