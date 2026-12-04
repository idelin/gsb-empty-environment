#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dwarf_line/dwarf_line.hpp"

namespace dwarf_line {

struct ElfSection {
    std::string name;
    std::vector<std::uint8_t> data;
    std::uint64_t address = 0;
    std::uint64_t file_offset = 0;
};

struct ElfFile {
    std::uint8_t elf_class = 0;
    Endianness endian = Endianness::Little;
    std::vector<ElfSection> sections;

    const ElfSection* find_section(const std::string& name) const;
};

/// Parses the ELF section table and extracts section contents.
/// Supports ELF32/ELF64 and little/big-endian headers.
ElfFile read_elf_file(const std::vector<std::uint8_t>& image);

/// Extracts .debug_line (plus .debug_line_str/.debug_str when present) and
/// decodes every DWARF v5 line unit in the section.
DebugLine parse_elf_debug_line(const std::vector<std::uint8_t>& elf_image,
                                const ParseOptions& options = ParseOptions{});

}  // namespace dwarf_line
