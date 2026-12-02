#include "beam_detail.hpp"

#include <array>
#include <algorithm>
#include <cstring>
#include <vector>

namespace beam_audit {
namespace {

const ChunkInfo* find_first_chunk(const AuditReport& report, const char* id) {
  for (const ChunkInfo& chunk : report.chunks) {
    if (chunk_id_equals(chunk, id)) {
      return &chunk;
    }
  }
  return nullptr;
}

bool valid_utf8(const std::string& value) {
  std::size_t i = 0;
  while (i < value.size()) {
    const unsigned char byte = static_cast<unsigned char>(value[i]);
    std::size_t expected = 0;
    std::uint32_t codepoint = 0;
    if (byte <= 0x7F) {
      ++i;
      continue;
    } else if ((byte & 0xE0) == 0xC0) {
      expected = 2;
      codepoint = byte & 0x1F;
    } else if ((byte & 0xF0) == 0xE0) {
      expected = 3;
      codepoint = byte & 0x0F;
    } else if ((byte & 0xF8) == 0xF0) {
      expected = 4;
      codepoint = byte & 0x07;
    } else {
      return false;
    }
    if (i + expected > value.size()) {
      return false;
    }
    for (std::size_t j = 1; j < expected; ++j) {
      const unsigned char continuation =
          static_cast<unsigned char>(value[i + j]);
      if ((continuation & 0xC0) != 0x80) {
        return false;
      }
      codepoint = (codepoint << 6) | (continuation & 0x3F);
    }
    if ((expected == 2 && codepoint < 0x80) ||
        (expected == 3 && codepoint < 0x800) ||
        (expected == 4 && codepoint < 0x10000) || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return false;
    }
    i += expected;
  }
  return true;
}

void parse_atom_chunk(AuditReport& report, const ChunkInfo& chunk,
                     const std::uint8_t* file_data,
                     const AuditOptions& options) {
  const std::uint8_t* payload = file_data + chunk.data_offset;
  ByteReader reader(payload, chunk.declared_size);
  AtomTable& table = report.atoms;
  table.chunk_id = chunk.id_text;

  const std::uint32_t raw_count = reader.read_be_u32();
  std::uint32_t count = raw_count;
  if (chunk.id_text == "AtU8" && (raw_count & 0x80000000U) != 0) {
    table.extended_length_encoding = true;
    count = (raw_count == 0x80000000U)
                ? 0x80000000U
                : static_cast<std::uint32_t>(
                      -static_cast<std::int32_t>(raw_count));
  }

  if (count > options.max_atom_count) {
    add_diagnostic(report, Severity::Error, "ATOM_COUNT_LIMIT",
                   "atom count exceeds configured safety limit",
                   chunk.data_offset);
    return;
  }

  table.count = count;
  table.names.reserve(static_cast<std::size_t>(count) + 1);
  table.names.assign(1, std::string{});

  for (std::uint32_t index = 1; index <= count; ++index) {
    std::uint32_t length = 0;
    if (chunk.id_text == "Atom") {
      length = reader.read_u8();
    } else if (table.extended_length_encoding) {
      // OTP 28+ compact atom-length form uses the same layered variable
      // integer packing as Code compact terms; the low tag bits are zero for
      // the standalone length prefix.
      const CompactTerm length_term = read_compact_term(reader);
      if (length_term.value > static_cast<std::uint64_t>(UINT32_MAX)) {
        throw BeamFormatError("atom length exceeds u32", reader.position());
      }
      length = static_cast<std::uint32_t>(length_term.value);
    } else {
      length = reader.read_u8();
    }

    const ByteView name_bytes = reader.read_bytes(length);
    std::string name(reinterpret_cast<const char*>(name_bytes.data),
                     name_bytes.size);
    if (chunk.id_text == "AtU8" && options.validate_utf8_atoms &&
        !valid_utf8(name)) {
      add_diagnostic(report, Severity::Error, "ATOM_INVALID_UTF8",
                     "atom name is not valid UTF-8",
                     chunk.data_offset + reader.position() - name.size());
    }
    table.names.push_back(std::move(name));
  }

  if (!reader.at_end()) {
    add_diagnostic(report, Severity::Error, "ATOM_TABLE_TRAILING_BYTES",
                   "atom count and length prefixes do not consume the chunk "
                   "exactly",
                   chunk.data_offset + reader.position());
  }
}

void parse_imports(AuditReport& report, const ChunkInfo& chunk,
                   const std::uint8_t* file_data,
                   const AuditOptions& options) {
  ByteReader reader(file_data + chunk.data_offset, chunk.declared_size);
  const std::uint32_t count = reader.read_be_u32();
  if (count > options.max_table_rows) {
    add_diagnostic(report, Severity::Error, "IMPT_COUNT_LIMIT",
                   "Import table count exceeds safety limit",
                   chunk.data_offset);
    return;
  }
  report.imports.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    ImportEntry entry;
    entry.module_atom = reader.read_be_u32();
    entry.function_atom = reader.read_be_u32();
    entry.arity = reader.read_be_u32();
    report.imports.push_back(entry);

    if (report.atoms.count != 0) {
      if (entry.module_atom == 0 || entry.module_atom > report.atoms.count) {
        add_diagnostic(report, Severity::Error, "IMPT_MODULE_ATOM_OUT_OF_RANGE",
                       "ImpT module atom index does not exist in AtU8/Atom",
                       chunk.data_offset + 4 + static_cast<std::uint64_t>(i) * 12);
      }
      if (entry.function_atom == 0 ||
          entry.function_atom > report.atoms.count) {
        add_diagnostic(report, Severity::Error,
                       "IMPT_FUNCTION_ATOM_OUT_OF_RANGE",
                       "ImpT function atom index does not exist",
                       chunk.data_offset + 8 +
                           static_cast<std::uint64_t>(i) * 12);
      }
    }
  }
  if (!reader.at_end()) {
    add_diagnostic(report, Severity::Error, "IMPT_TRAILING_BYTES",
                   "ImpT row count does not exactly match chunk size",
                   chunk.data_offset + reader.position());
  }
}

void parse_exports(AuditReport& report, const ChunkInfo& chunk,
                   const std::uint8_t* file_data,
                   const AuditOptions& options) {
  ByteReader reader(file_data + chunk.data_offset, chunk.declared_size);
  const std::uint32_t count = reader.read_be_u32();
  if (count > options.max_table_rows) {
    add_diagnostic(report, Severity::Error, "EXPT_COUNT_LIMIT",
                   "Export table count exceeds safety limit",
                   chunk.data_offset);
    return;
  }
  report.exports.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    ExportEntry entry;
    entry.function_atom = reader.read_be_u32();
    entry.arity = reader.read_be_u32();
    entry.label = reader.read_be_u32();
    report.exports.push_back(entry);

    if (report.atoms.count != 0 &&
        (entry.function_atom == 0 || entry.function_atom > report.atoms.count)) {
      add_diagnostic(report, Severity::Error,
                     "EXPT_FUNCTION_ATOM_OUT_OF_RANGE",
                     "ExpT function atom index does not exist",
                     chunk.data_offset + 4 + static_cast<std::uint64_t>(i) * 12);
    }
  }
  if (!reader.at_end()) {
    add_diagnostic(report, Severity::Error, "EXPT_TRAILING_BYTES",
                   "ExpT row count does not exactly match chunk size",
                   chunk.data_offset + reader.position());
  }
}

void parse_string_table(AuditReport& report, const ChunkInfo& chunk,
                        const std::uint8_t* file_data) {
  const std::uint8_t* payload = file_data + chunk.data_offset;
  report.strings.raw.assign(payload, payload + chunk.declared_size);
  std::string current;
  for (std::uint8_t byte : report.strings.raw) {
    if (byte == 0) {
      if (!current.empty()) {
        report.strings.strings.push_back(current);
      }
      current.clear();
    } else {
      current.push_back(static_cast<char>(byte));
    }
  }
  if (!current.empty()) {
    report.strings.strings.push_back(current);
  }
}

void parse_literal_table(AuditReport& report, const ChunkInfo& chunk,
                         const std::uint8_t* file_data,
                         const AuditOptions& options) {
  const std::uint8_t* payload = file_data + chunk.data_offset;
  report.literals.raw.assign(payload, payload + chunk.declared_size);
  if (chunk.declared_size < 4) {
    add_diagnostic(report, Severity::Error, "LITT_HEADER_TRUNCATED",
                   "LitT requires a four-byte prefix", chunk.data_offset);
    return;
  }

  ByteReader reader(payload, chunk.declared_size);
  report.literals.prefix = reader.read_be_u32();
  if (report.literals.prefix != 0 || chunk.declared_size < 8) {
    // Legacy LitT stores a big-endian uncompressed size followed by zlib data.
    // The auditor is dependency-free and does not decompress; structural bounds
    // of the outer chunk were already validated by the IFF parser.
    report.literals.compressed = true;
    return;
  }

  report.literals.compressed = false;
  report.literals.count = reader.read_be_u32();
  if (report.literals.count > options.max_table_rows) {
    add_diagnostic(report, Severity::Error, "LITT_COUNT_LIMIT",
                   "Literal count exceeds safety limit", chunk.data_offset + 4);
    return;
  }
  for (std::uint32_t i = 0; i < report.literals.count; ++i) {
    const std::uint32_t size = reader.read_be_u32();
    const ByteView bytes = reader.read_bytes(size);
    LiteralEntry entry;
    entry.size = size;
    entry.term_bytes.assign(bytes.data, bytes.data + bytes.size);
    report.literals.literals.push_back(std::move(entry));
  }
  if (!reader.at_end()) {
    add_diagnostic(report, Severity::Error, "LITT_TRAILING_BYTES",
                   "LitT literal count does not exactly match chunk",
                   chunk.data_offset + reader.position());
  }
}

}  // namespace

void parse_chunk_tables(AuditReport& report, const std::uint8_t* data,
                        std::size_t file_size, const AuditOptions& options) {
  auto payload_complete = [file_size](const ChunkInfo& chunk) {
    return chunk.data_offset <= static_cast<std::uint64_t>(file_size) &&
           static_cast<std::uint64_t>(chunk.declared_size) <=
               static_cast<std::uint64_t>(file_size) - chunk.data_offset;
  };

  if (const ChunkInfo* atom = find_first_chunk(report, "AtU8")) {
    if (payload_complete(*atom)) {
      try {
        parse_atom_chunk(report, *atom, data, options);
      } catch (const BeamFormatError& error) {
        add_diagnostic(report, Severity::Error, "ATU8_PARSE_ERROR",
                       error.what(), atom->data_offset + error.offset());
      }
    }
  } else if (const ChunkInfo* legacy_atom = find_first_chunk(report, "Atom")) {
    if (payload_complete(*legacy_atom)) {
      try {
        parse_atom_chunk(report, *legacy_atom, data, options);
      } catch (const BeamFormatError& error) {
        add_diagnostic(report, Severity::Error, "ATOM_PARSE_ERROR",
                       error.what(),
                       legacy_atom->data_offset + error.offset());
      }
    }
  }

  if (const ChunkInfo* imports = find_first_chunk(report, "ImpT")) {
    if (payload_complete(*imports)) {
      try {
        parse_imports(report, *imports, data, options);
      } catch (const BeamFormatError& error) {
        add_diagnostic(report, Severity::Error, "IMPT_PARSE_ERROR",
                       error.what(), imports->data_offset + error.offset());
      }
    }
  }

  if (const ChunkInfo* exports = find_first_chunk(report, "ExpT")) {
    if (payload_complete(*exports)) {
      try {
        parse_exports(report, *exports, data, options);
      } catch (const BeamFormatError& error) {
        add_diagnostic(report, Severity::Error, "EXPT_PARSE_ERROR",
                       error.what(), exports->data_offset + error.offset());
      }
    }
  }

  if (const ChunkInfo* strings = find_first_chunk(report, "StrT")) {
    if (payload_complete(*strings)) {
      parse_string_table(report, *strings, data);
    }
  }

  if (const ChunkInfo* literals = find_first_chunk(report, "LitT")) {
    if (payload_complete(*literals)) {
      try {
        parse_literal_table(report, *literals, data, options);
      } catch (const BeamFormatError& error) {
        add_diagnostic(report, Severity::Error, "LITT_PARSE_ERROR",
                       error.what(), literals->data_offset + error.offset());
      }
    }
  }

  report.tables_parsed = true;
}

std::string AuditReport::atom_name(std::uint32_t index) const {
  if (index == 0 || index >= atoms.names.size()) {
    return {};
  }
  return atoms.names[index];
}

bool AuditReport::clean() const {
  return std::none_of(diagnostics.begin(), diagnostics.end(),
                      [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == Severity::Error;
                      });
}

bool AuditReport::has_error_code(const std::string& expected_code) const {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [&expected_code](const Diagnostic& diagnostic) {
                       return diagnostic.code == expected_code;
                     });
}

std::size_t AuditReport::error_count() const {
  const auto count = std::count_if(diagnostics.begin(), diagnostics.end(),
                       [](const Diagnostic& diagnostic) {
                         return diagnostic.severity == Severity::Error;
                       });
  return static_cast<std::size_t>(count);
}

}  // namespace beam_audit
