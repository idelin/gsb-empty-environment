#include "internal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oat_audit::internal {
namespace {

constexpr std::uint64_t kElfPhdrOffset = 32;
constexpr std::uint64_t kElfShdrOffset = 40;
constexpr std::uint64_t kElfEhdrSizeOffset = 52;
constexpr std::uint64_t kElfPhentsizeOffset = 54;
constexpr std::uint64_t kElfPhnumOffset = 56;
constexpr std::uint64_t kElfShentsizeOffset = 58;
constexpr std::uint64_t kElfShnumOffset = 60;
constexpr std::uint64_t kElfShstrndxOffset = 62;

struct HeaderCounts {
  std::uint64_t section_offset = 0;
  std::uint64_t program_offset = 0;
  std::uint64_t section_count = 0;
  std::uint64_t program_count = 0;
  std::uint64_t section_string_index = 0;
};

struct SegmentMatch {
  std::size_t index = 0;
  std::uint32_t count = 0;
};

[[nodiscard]] bool AddWouldOverflow(std::uint64_t left,
                                    std::uint64_t right) noexcept {
  return right > std::numeric_limits<std::uint64_t>::max() - left;
}

[[nodiscard]] bool MulWouldOverflow(std::uint64_t left,
                                    std::uint64_t right) noexcept {
  return left != 0U && right > std::numeric_limits<std::uint64_t>::max() / left;
}

[[nodiscard]] bool ReadCString(const BinaryReader& reader,
                               std::uint64_t base,
                               std::uint64_t table_size,
                               std::uint64_t relative_offset,
                               std::string& output) {
  if (relative_offset >= table_size || !reader.Contains(base, table_size)) {
    return false;
  }
  output.clear();
  const std::uint64_t end = base + table_size;
  for (std::uint64_t current = base + relative_offset; current < end;
       ++current) {
    const std::uint8_t value = reader.U8(current);
    if (value == 0U) {
      return true;
    }
    output.push_back(static_cast<char>(value));
  }
  return false;
}

[[nodiscard]] bool ParseHeaderCounts(AuditContext& context,
                                     HeaderCounts& counts) {
  counts.program_offset = context.reader.U64(kElfPhdrOffset);
  counts.section_offset = context.reader.U64(kElfShdrOffset);
  const std::uint16_t program_count =
      context.reader.U16(kElfPhnumOffset);
  const std::uint16_t section_count =
      context.reader.U16(kElfShnumOffset);
  const std::uint16_t section_string_index =
      context.reader.U16(kElfShstrndxOffset);

  counts.program_count = program_count;
  counts.section_count = section_count;
  counts.section_string_index = section_string_index;

  const bool needs_extended =
      program_count == 0xffffU || section_count == 0U ||
      section_string_index == kElfShnXIndex;
  if (!needs_extended) {
    return true;
  }
  if (counts.section_offset == 0U ||
      !context.reader.Contains(counts.section_offset, kElfSectionHeaderSize)) {
    context.Add(ErrorCode::kInvalidElfLayout, counts.section_offset,
                "extended ELF counts require a valid section zero");
    return false;
  }
  if (section_count == 0U) {
    counts.section_count = context.reader.U64(counts.section_offset + 32U);
  }
  if (program_count == 0xffffU) {
    counts.program_count =
        context.reader.U32(counts.section_offset + 44U);
  }
  if (section_string_index == kElfShnXIndex) {
    counts.section_string_index =
        context.reader.U32(counts.section_offset + 40U);
  }
  return true;
}

[[nodiscard]] bool ValidateTableBounds(
    AuditContext& context, std::uint64_t offset, std::uint64_t count,
    std::uint64_t entry_size, std::string_view table_name) {
  if (count == 0U) {
    context.Add(ErrorCode::kInvalidElfLayout, offset,
                std::string(table_name) + " table is empty");
    return false;
  }
  if (MulWouldOverflow(count, entry_size)) {
    context.Add(ErrorCode::kInvalidElfLayout, offset,
                std::string(table_name) + " table size overflows");
    return false;
  }
  const std::uint64_t total_size = count * entry_size;
  if (offset == 0U || !context.reader.Contains(offset, total_size)) {
    context.Add(ErrorCode::kInvalidElfLayout, offset,
                std::string(table_name) + " table is outside the image");
    return false;
  }
  return true;
}

[[nodiscard]] bool ParseSections(AuditContext& context,
                                 const HeaderCounts& counts,
                                 ElfImage& image) {
  if (!ValidateTableBounds(context, counts.section_offset,
                           counts.section_count, kElfSectionHeaderSize,
                           "section header")) {
    return false;
  }
  image.sections.reserve(static_cast<std::size_t>(counts.section_count));
  for (std::uint64_t i = 0; i < counts.section_count; ++i) {
    const std::uint64_t base = counts.section_offset + i * kElfSectionHeaderSize;
    ElfSection section;
    section.name_offset = context.reader.U32(base);
    section.type = context.reader.U32(base + 4U);
    section.flags = context.reader.U64(base + 8U);
    section.address = context.reader.U64(base + 16U);
    section.offset = context.reader.U64(base + 24U);
    section.size = context.reader.U64(base + 32U);
    section.link = context.reader.U32(base + 40U);
    section.info = context.reader.U32(base + 44U);
    section.alignment = context.reader.U64(base + 48U);
    section.entry_size = context.reader.U64(base + 56U);

    if (AddWouldOverflow(section.offset, section.size) ||
        (!context.reader.Contains(section.offset, section.size) &&
         section.type != kElfShtNoBits)) {
      context.Add(ErrorCode::kInvalidElfLayout, base + 24U,
                  "section file range is outside the image");
      return false;
    }
    if (AddWouldOverflow(section.address, section.size)) {
      context.Add(ErrorCode::kInvalidElfLayout, base + 16U,
                  "section virtual range wraps");
      return false;
    }
    image.sections.push_back(std::move(section));
  }

  if (counts.section_string_index >= image.sections.size()) {
    context.Add(ErrorCode::kInvalidElfLayout, counts.section_offset,
                "section-name string table index is invalid");
    return false;
  }
  const ElfSection& strings =
      image.sections[static_cast<std::size_t>(counts.section_string_index)];
  if (strings.type != kElfShtStrtab ||
      !context.reader.Contains(strings.offset, strings.size)) {
    context.Add(ErrorCode::kInvalidElfLayout, strings.offset,
                "section-name string table is invalid");
    return false;
  }
  for (ElfSection& section : image.sections) {
    if (!ReadCString(context.reader, strings.offset, strings.size,
                     section.name_offset, section.name)) {
      context.Add(ErrorCode::kInvalidElfLayout, strings.offset,
                  "section name is not NUL terminated");
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool ParseSegments(AuditContext& context,
                                 const HeaderCounts& counts,
                                 ElfImage& image) {
  if (!ValidateTableBounds(context, counts.program_offset,
                           counts.program_count, kElfProgramHeaderSize,
                           "program header")) {
    return false;
  }
  image.segments.reserve(static_cast<std::size_t>(counts.program_count));
  bool has_load = false;
  for (std::uint64_t i = 0; i < counts.program_count; ++i) {
    const std::uint64_t base =
        counts.program_offset + i * kElfProgramHeaderSize;
    ElfSegment segment;
    segment.type = context.reader.U32(base);
    segment.flags = context.reader.U32(base + 4U);
    segment.offset = context.reader.U64(base + 8U);
    segment.virtual_address = context.reader.U64(base + 16U);
    segment.physical_address = context.reader.U64(base + 24U);
    segment.file_size = context.reader.U64(base + 32U);
    segment.memory_size = context.reader.U64(base + 40U);
    segment.alignment = context.reader.U64(base + 48U);

    if (segment.file_size > segment.memory_size ||
        AddWouldOverflow(segment.offset, segment.file_size) ||
        AddWouldOverflow(segment.virtual_address, segment.memory_size) ||
        !context.reader.Contains(segment.offset, segment.file_size)) {
      context.Add(ErrorCode::kInvalidElfLayout, base,
                  "program segment range is invalid or wraps");
      return false;
    }
    if (segment.type == kElfPtLoad) {
      has_load = true;
    }
    image.segments.push_back(segment);
  }
  if (!has_load) {
    context.Add(ErrorCode::kInvalidElfLayout, counts.program_offset,
                "ELF image has no PT_LOAD segment");
    return false;
  }
  return true;
}

[[nodiscard]] SegmentMatch FindLoadSegment(const ElfImage& image,
                                           const ElfSection& section) {
  SegmentMatch match;
  for (std::size_t i = 0; i < image.segments.size(); ++i) {
    const ElfSegment& segment = image.segments[i];
    if (segment.type != kElfPtLoad ||
        section.address < segment.virtual_address ||
        AddWouldOverflow(section.address, section.size) ||
        section.address + section.size >
            segment.virtual_address + segment.memory_size ||
        section.offset < segment.offset ||
        AddWouldOverflow(section.offset, section.size) ||
        section.offset + section.size > segment.offset + segment.file_size) {
      continue;
    }
    ++match.count;
    match.index = i;
  }
  return match;
}

[[nodiscard]] bool SectionHasFlags(const ElfSection& section,
                                   std::uint64_t required,
                                   std::uint64_t forbidden) noexcept {
  return (section.flags & required) == required &&
         (section.flags & forbidden) == 0U;
}

[[nodiscard]] bool SegmentHasFlags(const ElfSegment& segment,
                                   std::uint32_t required,
                                   std::uint32_t forbidden) noexcept {
  return (segment.flags & required) == required &&
         (segment.flags & forbidden) == 0U;
}

[[nodiscard]] bool ValidateSectionSecurity(
    AuditContext& context, const ElfImage& image, std::size_t section_index,
    bool executable, std::string_view purpose) {
  if (section_index >= image.sections.size()) {
    context.Add(ErrorCode::kInvalidSectionPermissions, 0U,
                std::string(purpose) + " section index is invalid");
    return false;
  }
  const ElfSection& section = image.sections[section_index];
  const std::uint64_t required =
      kElfShfAlloc | (executable ? kElfShfExecInstr : 0U);
  const bool section_ok =
      section.type != kElfShtNoBits &&
      SectionHasFlags(section, required, kElfShfWrite);
  if (!section_ok) {
    context.Add(ErrorCode::kInvalidSectionPermissions, section.offset,
                std::string(purpose) +
                    " section must be allocated, non-writable" +
                    (executable ? " and executable" : " and non-executable"));
    return false;
  }

  const SegmentMatch match = FindLoadSegment(image, section);
  if (match.count != 1U) {
    context.Add(ErrorCode::kInvalidSectionPermissions, section.offset,
                std::string(purpose) +
                    " section must be contained by exactly one PT_LOAD");
    return false;
  }
  const ElfSegment& segment =
      image.segments[static_cast<std::size_t>(match.index)];
  const std::uint32_t required_segment_flags =
      kElfPfR | (executable ? kElfPfX : 0U);
  if (!SegmentHasFlags(segment, required_segment_flags, kElfPfW) ||
      (!executable && (segment.flags & kElfPfX) != 0U)) {
    context.Add(ErrorCode::kInvalidSectionPermissions, segment.offset,
                std::string(purpose) +
                    " PT_LOAD must be read-only and " +
                    (executable ? "executable" : "non-executable"));
    return false;
  }
  return true;
}

[[nodiscard]] bool ValidateReadOnlyLocation(AuditContext& context,
                                            const ElfImage& image,
                                            std::size_t section_index,
                                            std::string_view purpose) {
  if (section_index >= image.sections.size()) {
    context.Add(ErrorCode::kInvalidSectionPermissions, 0U,
                std::string(purpose) + " section index is invalid");
    return false;
  }
  const ElfSection& section = image.sections[section_index];
  if (section.type == kElfShtNoBits ||
      (section.flags & kElfShfWrite) != 0U) {
    context.Add(ErrorCode::kInvalidSectionPermissions, section.offset,
                std::string(purpose) +
                    " section must be file-backed and non-writable");
    return false;
  }
  const SegmentMatch match = FindLoadSegment(image, section);
  if (match.count != 1U) {
    context.Add(ErrorCode::kInvalidSectionPermissions, section.offset,
                std::string(purpose) +
                    " section must be contained by exactly one PT_LOAD");
    return false;
  }
  const ElfSegment& segment =
      image.segments[static_cast<std::size_t>(match.index)];
  if (!SegmentHasFlags(segment, kElfPfR, kElfPfW)) {
    context.Add(ErrorCode::kInvalidSectionPermissions, segment.offset,
                std::string(purpose) + " PT_LOAD must be readable and "
                                        "non-writable");
    return false;
  }
  return true;
}

struct SymbolLocation {
  bool found = false;
  std::uint64_t file_offset = 0;
  std::size_t section_index = 0;
};

[[nodiscard]] bool ExtractSymbols(AuditContext& context, ElfImage& image,
                                  std::array<SymbolLocation, 3>& symbols) {
  static constexpr std::array<std::string_view, 3> kSymbolNames{
      "oatdata", "oatexec", "oatlastword"};

  std::size_t dynsym_index = image.sections.size();
  std::size_t dynsym_count = 0;
  for (std::size_t i = 0; i < image.sections.size(); ++i) {
    if (image.sections[i].name == ".dynsym") {
      dynsym_index = i;
      ++dynsym_count;
    }
  }
  if (dynsym_count != 1U || dynsym_index == image.sections.size()) {
    context.Add(ErrorCode::kMissingElfSymbol, 0U,
                "exactly one .dynsym section is required");
    return false;
  }
  const ElfSection& dynsym =
      image.sections[dynsym_index];
  if (dynsym.type != kElfShtDynSym || dynsym.entry_size != kElfSymbolSize ||
      dynsym.size % kElfSymbolSize != 0U ||
      !context.reader.Contains(dynsym.offset, dynsym.size)) {
    context.Add(ErrorCode::kInvalidElfLayout, dynsym.offset,
                ".dynsym has an invalid type, entry size or file range");
    return false;
  }
  if (dynsym.link >= image.sections.size()) {
    context.Add(ErrorCode::kInvalidElfLayout, dynsym.offset,
                ".dynsym string-table link is invalid");
    return false;
  }
  const ElfSection& dynstr =
      image.sections[static_cast<std::size_t>(dynsym.link)];
  if (dynstr.name != ".dynstr" || dynstr.type != kElfShtStrtab ||
      !context.reader.Contains(dynstr.offset, dynstr.size)) {
    context.Add(ErrorCode::kInvalidElfLayout, dynsym.offset,
                ".dynsym must link to a valid .dynstr string table");
    return false;
  }

  const std::uint64_t symbol_count = dynsym.size / kElfSymbolSize;
  for (std::uint64_t i = 0; i < symbol_count; ++i) {
    const std::uint64_t base = dynsym.offset + i * kElfSymbolSize;
    const std::uint32_t name_offset = context.reader.U32(base);
    std::string name;
    if (!ReadCString(context.reader, dynstr.offset, dynstr.size, name_offset,
                     name)) {
      context.Add(ErrorCode::kInvalidElfSymbol, base,
                  "dynamic symbol name is not NUL terminated");
      return false;
    }
    const std::size_t version = name.find('@');
    if (version != std::string::npos) {
      name.resize(version);
    }

    for (std::size_t required = 0; required < kSymbolNames.size(); ++required) {
      if (name != kSymbolNames[required]) {
        continue;
      }
      if (symbols[required].found) {
        context.Add(ErrorCode::kInvalidElfSymbol, base,
                    "duplicate required dynamic symbol " + name);
        return false;
      }
      const std::uint16_t section_index =
          context.reader.U16(base + 6U);
      if (section_index == kElfShnUndef ||
          section_index >= image.sections.size()) {
        context.Add(ErrorCode::kInvalidElfSymbol, base,
                    name + " has an invalid defining section");
        return false;
      }
      const ElfSection& section =
          image.sections[static_cast<std::size_t>(section_index)];
      if (section.type == kElfShtNoBits ||
          !context.reader.Contains(section.offset, section.size)) {
        context.Add(ErrorCode::kInvalidElfSymbol, base,
                    name + " is not backed by file data");
        return false;
      }
      const std::uint64_t value = context.reader.U64(base + 8U);
      const std::uint64_t symbol_size = context.reader.U64(base + 16U);
      if (value < section.address ||
          (AddWouldOverflow(section.address, section.size)) ||
          value > section.address + section.size ||
          AddWouldOverflow(value, symbol_size) ||
          (symbol_size != 0U &&
           value + symbol_size > section.address + section.size)) {
        context.Add(ErrorCode::kInvalidElfSymbol, base,
                    name + " value lies outside its defining section");
        return false;
      }
      const std::uint64_t relative = value - section.address;
      if (AddWouldOverflow(section.offset, relative)) {
        context.Add(ErrorCode::kInvalidElfSymbol, base,
                    name + " file offset wraps");
        return false;
      }
      const std::uint64_t file_offset = section.offset + relative;
      if (symbol_size != 0U &&
          !context.reader.Contains(file_offset, symbol_size)) {
        context.Add(ErrorCode::kInvalidElfSymbol, base,
                    name + " file range is outside the image");
        return false;
      }
      symbols[required].found = true;
      symbols[required].file_offset = file_offset;
      symbols[required].section_index =
          static_cast<std::size_t>(section_index);
    }
  }

  bool all_found = true;
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    if (!symbols[i].found) {
      context.Add(ErrorCode::kMissingElfSymbol, 0U,
                  "required dynamic symbol " +
                      std::string(kSymbolNames[i]) + " is missing");
      all_found = false;
    }
  }
  return all_found;
}

}  // namespace

bool ParseElf(AuditContext& context, ElfImage& image) {
  if (context.reader.size < kElfHeaderSize) {
    context.Add(ErrorCode::kInvalidElfHeader, 0U,
                "ELF64 header is truncated");
    return false;
  }
  static constexpr std::array<std::uint8_t, 4> kMagic{0x7fU, 'E', 'L', 'F'};
  for (std::size_t i = 0; i < kMagic.size(); ++i) {
    if (context.reader.U8(i) != kMagic[i]) {
      context.Add(ErrorCode::kInvalidElfHeader, i, "ELF magic is invalid");
      return false;
    }
  }
  if (context.reader.U8(4U) != 2U) {
    context.Add(ErrorCode::kInvalidElfHeader, 4U, "ELF class is not ELF64");
    return false;
  }
  if (context.reader.U8(5U) != 1U) {
    context.Add(ErrorCode::kInvalidElfHeader, 5U,
                "ELF data encoding is not little-endian");
    return false;
  }
  if (context.reader.U8(6U) != 1U) {
    context.Add(ErrorCode::kInvalidElfHeader, 6U, "ELF version is invalid");
    return false;
  }
  const std::uint16_t type = context.reader.U16(16U);
  if (type != kElfEtExec && type != kElfEtDyn) {
    context.Add(ErrorCode::kInvalidElfHeader, 16U,
                "ELF type must be ET_EXEC or ET_DYN");
    return false;
  }
  if (context.reader.U32(20U) != 1U ||
      context.reader.U16(kElfEhdrSizeOffset) != kElfHeaderSize ||
      context.reader.U16(kElfPhentsizeOffset) != kElfProgramHeaderSize ||
      context.reader.U16(kElfShentsizeOffset) != kElfSectionHeaderSize) {
    context.Add(ErrorCode::kInvalidElfHeader, 20U,
                "ELF header, program-header or section-header size is invalid");
    return false;
  }

  HeaderCounts counts;
  if (!ParseHeaderCounts(context, counts) ||
      !ParseSections(context, counts, image) ||
      !ParseSegments(context, counts, image)) {
    return false;
  }

  std::array<SymbolLocation, 3> symbols{};
  if (!ExtractSymbols(context, image, symbols)) {
    return false;
  }

  image.oatdata_offset = symbols[0].file_offset;
  image.oatexec_offset = symbols[1].file_offset;
  image.oatlastword_offset = symbols[2].file_offset;
  image.oatdata_section = symbols[0].section_index;
  image.oatexec_section = symbols[1].section_index;
  image.oatlastword_section = symbols[2].section_index;

  bool valid = true;
  if (image.oatdata_offset >= image.oatexec_offset ||
      image.oatexec_offset > image.oatlastword_offset ||
      image.oatlastword_offset > context.reader.size) {
    context.Add(ErrorCode::kInvalidSymbolOrder,
                image.oatdata_offset,
                "require oatdata < oatexec <= oatlastword <= file_size");
    valid = false;
  }

  if (!ValidateSectionSecurity(context, image, image.oatdata_section, false,
                               "oatdata")) {
    valid = false;
  }
  if (!ValidateSectionSecurity(context, image, image.oatexec_section, true,
                               "oatexec")) {
    valid = false;
  }
  if (!ValidateReadOnlyLocation(context, image, image.oatlastword_section,
                                "oatlastword")) {
    valid = false;
  }

  const ElfSection& data_section =
      image.sections[image.oatdata_section];
  const ElfSection& exec_section =
      image.sections[image.oatexec_section];
  if (AddWouldOverflow(data_section.offset, data_section.size) ||
      AddWouldOverflow(exec_section.offset, exec_section.size) ||
      (data_section.offset < exec_section.offset + exec_section.size &&
       exec_section.offset < data_section.offset + data_section.size)) {
    context.Add(ErrorCode::kInvalidSectionPermissions, image.oatdata_offset,
                "oatdata and oatexec defining sections overlap physically");
    valid = false;
  }
  return valid;
}

}  // namespace oat_audit::internal
