#pragma once

#include "s3boot_guard/WireFormat.hpp"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace s3bs {

// Decoded payload of a WRITE-family record (IO_WRITE / MEM_WRITE /
// PCI_CONFIG_WRITE).  `data` holds Count * WidthBytes little-endian bytes;
// element i is written at Address + i * WidthBytes for plain Uint widths.
struct WriteOperands {
  Width width = Width::Uint8;
  std::uint64_t address = 0;
  std::uint32_t count = 0;
  std::vector<std::uint8_t> data;
};

// Decoded payload of a READ_WRITE-family record.
struct ReadWriteOperands {
  Width width = Width::Uint8;
  std::uint64_t address = 0;
  std::uint64_t data = 0;   // OR value, zero-extended from WidthBytes
  std::uint64_t mask = 0;   // AND mask, zero-extended from WidthBytes
};

// Decoded MEM_POLL record.  Ready when (read(width) & mask) == value.
struct MemPollOperands {
  Width width = Width::Uint8;
  std::uint64_t address = 0;
  std::uint64_t delay_us = 0;
  std::uint64_t loop_times = 0;
  std::uint64_t mask = 0;
  std::uint64_t value = 0;
};

struct DispatchOperands {
  std::uint64_t entry_point = 0;
};

struct Dispatch2Operands {
  std::uint64_t entry_point = 0;
  std::uint64_t context = 0;
};

struct InformationOperands {
  std::vector<std::uint8_t> bytes;

  std::string AsString() const {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }
};

using RecordPayload = std::variant<std::monostate, WriteOperands, ReadWriteOperands,
                                 MemPollOperands, DispatchOperands,
                                 Dispatch2Operands, InformationOperands>;

struct Record {
  std::uint8_t opcode = 0;       // Raw opcode byte.
  std::size_t offset = 0;        // Start offset inside the table buffer.
  std::uint8_t length_field = 0;  // Raw Length byte (0 for the terminator).
  std::size_t record_size = 0;   // Bytes consumed while walking the stream.
  RecordPayload payload;

  bool Is(Opcode op) const noexcept { return opcode == static_cast<std::uint8_t>(op); }
};

struct TableHeader {
  std::uint8_t magic = 0;
  std::uint8_t header_length = 0;
  std::uint16_t version = 0;
  std::uint32_t table_length = 0;
};

struct ParsedTable {
  TableHeader header{};
  std::vector<Record> records;  // All non-terminator records in stream order.
  std::size_t terminator_offset = 0;
  bool has_terminator = false;
};

struct DecodeResult {
  bool ok = false;  // True iff no structural Issue was produced.
  ParsedTable table;
  std::vector<Issue> issues;
};

// Decode and structurally validate a complete table buffer.  Never reads
// outside [data, data + size) and never throws on malformed input (aside
// from allocation failure).  Header policy limits (TableLength vs the host
// protected-buffer cap) are enforced by the Verifier with a Policy.
DecodeResult DecodeTable(const std::uint8_t* data, std::size_t size);
DecodeResult DecodeTable(const std::vector<std::uint8_t>& table);

// Human-readable opcode name for diagnostics.
const char* OpcodeName(std::uint8_t opcode) noexcept;

}  // namespace s3bs
