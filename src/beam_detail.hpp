#pragma once

#include "beam_audit/beam_audit.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace beam_audit {

struct ByteView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
};

class BeamFormatError : public std::runtime_error {
 public:
  explicit BeamFormatError(std::string message, std::size_t offset = 0)
      : std::runtime_error(std::move(message)), offset_(offset) {}

  std::size_t offset() const noexcept { return offset_; }

 private:
  std::size_t offset_;
};

class ByteReader {
 public:
  ByteReader(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  std::size_t position() const noexcept { return position_; }
  std::size_t remaining() const noexcept { return size_ - position_; }
  bool at_end() const noexcept { return position_ == size_; }

  std::uint8_t read_u8();
  std::uint16_t read_be_u16();
  std::uint32_t read_be_u32();
  std::uint64_t read_be_u64();
  ByteView read_bytes(std::size_t count);
  void skip(std::size_t count);

 private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t position_ = 0;
};

CompactTerm read_compact_term(ByteReader& reader,
                             std::size_t max_chain = 64,
                             unsigned depth = 0);

void parse_iff_container(AuditReport& report, const std::uint8_t* data,
                         std::size_t size, const AuditOptions& options);
void parse_chunk_tables(AuditReport& report, const std::uint8_t* data,
                        std::size_t size, const AuditOptions& options);
void disassemble_code(AuditReport& report, const std::uint8_t* data,
                      std::size_t file_size, const AuditOptions& options);
void analyze_control_flow(AuditReport& report);

void add_diagnostic(AuditReport& report, Severity severity,
                    const std::string& code, const std::string& message,
                    std::uint64_t offset = static_cast<std::uint64_t>(-1),
                    std::uint32_t label = 0);

std::string chunk_id_to_text(const char id[4]);
bool chunk_id_equals(const ChunkInfo& chunk, const char* id);

}  // namespace beam_audit
