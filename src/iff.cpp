#include "beam_detail.hpp"

#include <algorithm>
#include <cstring>

namespace beam_audit {
namespace {

bool has_chunk(const AuditReport& report, const char* id) {
  return std::any_of(report.chunks.begin(), report.chunks.end(),
                     [id](const ChunkInfo& chunk) {
                       return chunk_id_equals(chunk, id);
                     });
}

}  // namespace

void parse_iff_container(AuditReport& report, const std::uint8_t* data,
                         std::size_t size, const AuditOptions& options) {
  if (size < 12) {
    add_diagnostic(report, Severity::Error, "IFF_FILE_TOO_SHORT",
                   "BEAM/IFF header requires at least 12 bytes", 0);
    return;
  }

  if (std::memcmp(data, "FOR1", 4) != 0) {
    add_diagnostic(report, Severity::Error, "IFF_BAD_MAGIC",
                   "expected FOR1 container magic", 0);
    return;
  }

  ByteReader header_reader(data, size);
  header_reader.skip(4);
  const std::uint32_t form_size = header_reader.read_be_u32();

  if (std::memcmp(data + 8, "BEAM", 4) != 0) {
    add_diagnostic(report, Severity::Error, "BEAM_FORM_BAD_ID",
                   "FOR1 form type must be BEAM", 8);
  }

  const std::uint64_t declared_form_end =
      static_cast<std::uint64_t>(8) + static_cast<std::uint64_t>(form_size);
  if (options.enforce_form_size && declared_form_end != size) {
    add_diagnostic(
        report, Severity::Error, "FOR1_SIZE_MISMATCH",
        "FOR1 size does not exactly cover the supplied BEAM file", 4);
  }
  if (declared_form_end > size) {
    add_diagnostic(report, Severity::Error, "FOR1_TRUNCATED",
                   "declared FOR1 form extends beyond end of file", 4);
  }

  const std::uint64_t limit =
      std::min<std::uint64_t>(declared_form_end, static_cast<std::uint64_t>(size));
  std::uint64_t position = 12;

  while (position + 8 <= limit) {
    ChunkInfo chunk;
    chunk.header_offset = position;
    std::memcpy(chunk.id, data + position, 4);
    chunk.id_text = chunk_id_to_text(chunk.id);

    ByteReader chunk_header(data + position,
                            static_cast<std::size_t>(limit - position));
    chunk_header.skip(4);
    chunk.declared_size = chunk_header.read_be_u32();
    chunk.data_offset = position + 8;
    chunk.padding = static_cast<std::uint32_t>(
        (4U - (chunk.declared_size & 3U)) & 3U);

    const std::uint64_t payload_end =
        chunk.data_offset + static_cast<std::uint64_t>(chunk.declared_size);
    const std::uint64_t chunk_end =
        payload_end + static_cast<std::uint64_t>(chunk.padding);

    if (static_cast<std::uint64_t>(chunk.declared_size) + 8ULL +
            static_cast<std::uint64_t>(chunk.padding) >
        0xFFFFFFFFULL) {
      add_diagnostic(report, Severity::Error, "CHUNK_LENGTH_32BIT_OVERFLOW",
                     "aligned chunk length cannot be represented in 32 bits",
                     position + 4);
    }

    if (payload_end > limit) {
      add_diagnostic(report, Severity::Error, "CHUNK_DATA_TRUNCATED",
                     "chunk payload extends beyond FOR1/form boundary",
                     position + 4);
      chunk.end_offset = limit;
      report.chunks.push_back(chunk);
      break;
    }

    if (chunk_end > limit) {
      add_diagnostic(report, Severity::Error, "CHUNK_PADDING_OUT_OF_RANGE",
                     "four-byte alignment padding extends beyond file end",
                     payload_end);
      chunk.end_offset = limit;
      report.chunks.push_back(chunk);
      break;
    }

    chunk.end_offset = chunk_end;
    report.chunks.push_back(chunk);
    position = chunk_end;
  }

  if (position < limit && limit - position < 8) {
    add_diagnostic(report, Severity::Error, "CHUNK_HEADER_TRUNCATED",
                   "fewer than eight bytes remain for a chunk header",
                   position);
  }

  std::size_t code_count = 0;
  for (const ChunkInfo& chunk : report.chunks) {
    if (!chunk_id_equals(chunk, "Code")) {
      continue;
    }
    ++code_count;
    if (code_count > 1) {
      const ChunkInfo& first =
          *std::find_if(report.chunks.begin(), report.chunks.end(),
                        [](const ChunkInfo& candidate) {
                          return chunk_id_equals(candidate, "Code");
                        });
      const std::uint64_t first_available =
          first.data_offset <= size ? size - first.data_offset : 0;
      const std::uint64_t second_available =
          chunk.data_offset <= size ? size - chunk.data_offset : 0;
      const std::size_t compare_size = static_cast<std::size_t>(
          std::min<std::uint64_t>({first.declared_size, chunk.declared_size,
                                  first_available, second_available}));
      const bool conflicts =
          first.declared_size != chunk.declared_size ||
          std::memcmp(data + first.data_offset, data + chunk.data_offset,
                      compare_size) !=
              0;
      add_diagnostic(
          report, Severity::Error,
          conflicts ? "DUPLICATE_CODE_CONFLICT" : "DUPLICATE_CODE_CHUNK",
          conflicts ? "multiple Code chunks have conflicting contents"
                    : "multiple identical Code chunks are present",
          chunk.header_offset);
    }
  }

  const bool has_atom_table = has_chunk(report, "AtU8") || has_chunk(report, "Atom");
  if (options.require_all_core_chunks && !has_atom_table) {
    add_diagnostic(report, Severity::Error, "MISSING_CORE_CHUNK",
                   "required AtU8 or Atom chunk is absent");
  }
  for (const char* required : {"Code", "StrT", "ImpT", "ExpT", "LitT"}) {
    if (options.require_all_core_chunks && !has_chunk(report, required)) {
      add_diagnostic(report, Severity::Error, "MISSING_CORE_CHUNK",
                     std::string("required ") + required + " chunk is absent");
    }
  }

  report.container_parsed =
      std::memcmp(data, "FOR1", 4) == 0 && size >= 12 &&
      std::memcmp(data + 8, "BEAM", 4) == 0;
}

}  // namespace beam_audit
