#include "dwarf_line/elf.hpp"

#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace dwarf_line {

namespace {

std::uint64_t load_fixed(const std::vector<std::uint8_t>& image,
                         std::size_t offset, std::size_t byte_count,
                         Endianness endian) {
    if (byte_count == 0 || byte_count > 8) {
        throw DwarfLineError("invalid ELF integer width");
    }
    if (offset > image.size() || byte_count > image.size() - offset) {
        throw DwarfLineError("truncated ELF header or section header");
    }

    std::uint64_t value = 0;
    if (endian == Endianness::Little) {
        for (std::size_t index = 0; index < byte_count; ++index) {
            value |= static_cast<std::uint64_t>(image[offset + index]) << (8U * index);
        }
    } else {
        for (std::size_t index = 0; index < byte_count; ++index) {
            value = (value << 8) | static_cast<std::uint64_t>(image[offset + index]);
        }
    }
    return value;
}

std::uint16_t load_u16(const std::vector<std::uint8_t>& image, std::size_t offset,
                       Endianness endian) {
    return static_cast<std::uint16_t>(load_fixed(image, offset, 2, endian));
}

std::uint32_t load_u32(const std::vector<std::uint8_t>& image, std::size_t offset,
                       Endianness endian) {
    return static_cast<std::uint32_t>(load_fixed(image, offset, 4, endian));
}

std::uint64_t load_u64(const std::vector<std::uint8_t>& image, std::size_t offset,
                       Endianness endian) {
    return load_fixed(image, offset, 8, endian);
}

struct RawElfSection {
    std::uint32_t name_offset = 0;
    std::uint32_t type = 0;
    std::uint64_t address = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
};

std::string section_name(const std::vector<std::uint8_t>& image,
                         const RawElfSection& string_table,
                         std::uint32_t name_offset) {
    if (static_cast<std::uint64_t>(name_offset) >= string_table.size) {
        throw DwarfLineError("ELF section name offset is outside shstrtab");
    }
    const std::size_t table_start = static_cast<std::size_t>(string_table.offset);
    const std::size_t table_end =
        table_start + static_cast<std::size_t>(string_table.size);
    const std::size_t name_start = table_start + name_offset;
    if (name_start >= image.size() || name_start >= table_end) {
        throw DwarfLineError("ELF section name is outside the file");
    }

    std::size_t name_end = name_start;
    while (name_end < table_end && name_end < image.size() &&
           image[name_end] != 0) {
        ++name_end;
    }
    if (name_end >= table_end || name_end >= image.size()) {
        throw DwarfLineError("ELF section name is not NUL-terminated");
    }
    return std::string(reinterpret_cast<const char*>(image.data() + name_start),
                       name_end - name_start);
}

}  // namespace

const ElfSection* ElfFile::find_section(const std::string& name) const {
    for (const ElfSection& section : sections) {
        if (section.name == name) {
            return &section;
        }
    }
    return nullptr;
}

ElfFile read_elf_file(const std::vector<std::uint8_t>& image) {
    if (image.size() < 16) {
        throw DwarfLineError("truncated ELF identification header");
    }
    static const std::uint8_t elf_magic[4] = {0x7F, 'E', 'L', 'F'};
    for (std::size_t index = 0; index < 4; ++index) {
        if (image[index] != elf_magic[index]) {
            throw DwarfLineError("input is not an ELF file");
        }
    }

    const std::uint8_t elf_class = image[4];
    const std::uint8_t endian_data = image[5];
    if (elf_class != 1 && elf_class != 2) {
        throw DwarfLineError("unsupported ELF class");
    }
    if (endian_data != 1 && endian_data != 2) {
        throw DwarfLineError("unsupported ELF endianness");
    }
    if (image[6] != 1) {
        throw DwarfLineError("unsupported ELF version");
    }

    const Endianness endian =
        endian_data == 1 ? Endianness::Little : Endianness::Big;
    ElfFile elf;
    elf.elf_class = elf_class;
    elf.endian = endian;

    std::size_t section_header_offset = 0;
    std::uint16_t section_header_size = 0;
    std::uint16_t section_count = 0;
    std::uint16_t section_name_index = 0;

    if (elf_class == 2) {
        if (image.size() < 64) {
            throw DwarfLineError("truncated ELF64 header");
        }
        section_header_offset = static_cast<std::size_t>(load_u64(image, 40, endian));
        section_header_size = load_u16(image, 58, endian);
        section_count = load_u16(image, 60, endian);
        section_name_index = load_u16(image, 62, endian);
        if (section_header_size < 64) {
            throw DwarfLineError("invalid ELF64 section header size");
        }
    } else {
        if (image.size() < 52) {
            throw DwarfLineError("truncated ELF32 header");
        }
        section_header_offset = static_cast<std::size_t>(load_u32(image, 32, endian));
        section_header_size = load_u16(image, 46, endian);
        section_count = load_u16(image, 48, endian);
        section_name_index = load_u16(image, 50, endian);
        if (section_header_size < 40) {
            throw DwarfLineError("invalid ELF32 section header size");
        }
    }

    if (section_count == 0 || section_name_index >= section_count) {
        throw DwarfLineError("ELF section name string table index is invalid");
    }
    const std::uint64_t table_byte_count =
        static_cast<std::uint64_t>(section_header_size) * section_count;
    if (table_byte_count > std::numeric_limits<std::size_t>::max() ||
        section_header_offset > image.size() ||
        static_cast<std::size_t>(table_byte_count) >
            image.size() - section_header_offset) {
        throw DwarfLineError("ELF section header table is truncated");
    }

    std::vector<RawElfSection> raw_sections;
    raw_sections.reserve(section_count);
    for (std::uint16_t index = 0; index < section_count; ++index) {
        const std::size_t header_offset =
            section_header_offset +
            static_cast<std::size_t>(index) * section_header_size;
        RawElfSection raw;
        if (elf_class == 2) {
            raw.name_offset = load_u32(image, header_offset + 0, endian);
            raw.type = load_u32(image, header_offset + 4, endian);
            raw.address = load_u64(image, header_offset + 16, endian);
            raw.offset = load_u64(image, header_offset + 24, endian);
            raw.size = load_u64(image, header_offset + 32, endian);
        } else {
            raw.name_offset = load_u32(image, header_offset + 0, endian);
            raw.type = load_u32(image, header_offset + 4, endian);
            raw.address = static_cast<std::uint64_t>(
                load_u32(image, header_offset + 12, endian));
            raw.offset = static_cast<std::uint64_t>(
                load_u32(image, header_offset + 16, endian));
            raw.size = static_cast<std::uint64_t>(
                load_u32(image, header_offset + 20, endian));
        }
        raw_sections.push_back(raw);
    }

    const RawElfSection& string_table = raw_sections[section_name_index];
    if (string_table.offset > image.size() ||
        string_table.size > image.size() - static_cast<std::size_t>(string_table.offset)) {
        throw DwarfLineError("ELF section name string table is truncated");
    }

    elf.sections.reserve(raw_sections.size());
    for (const RawElfSection& raw : raw_sections) {
        ElfSection section;
        section.name = section_name(image, string_table, raw.name_offset);
        section.address = raw.address;
        section.file_offset = raw.offset;

        constexpr std::uint32_t SHT_NOBITS = 8;
        if (raw.type != SHT_NOBITS) {
            if (raw.offset > image.size() ||
                raw.size > image.size() - static_cast<std::size_t>(raw.offset)) {
                throw DwarfLineError("ELF section data is truncated");
            }
            const std::size_t begin = static_cast<std::size_t>(raw.offset);
            const std::size_t end = begin + static_cast<std::size_t>(raw.size);
            section.data.assign(image.begin() + begin, image.begin() + end);
        }
        elf.sections.push_back(std::move(section));
    }

    return elf;
}

DebugLine parse_elf_debug_line(const std::vector<std::uint8_t>& elf_image,
                              const ParseOptions& options) {
    ElfFile elf = read_elf_file(elf_image);
    const ElfSection* line_section = elf.find_section(".debug_line");
    if (line_section == nullptr) {
        throw DwarfLineError("ELF image contains no .debug_line section");
    }

    ParseOptions effective_options = options;
    effective_options.endian = elf.endian;
    if (const ElfSection* line_str = elf.find_section(".debug_line_str")) {
        effective_options.debug_line_str =
            StringView{line_str->data.data(), line_str->data.size()};
    }
    if (const ElfSection* debug_str = elf.find_section(".debug_str")) {
        effective_options.debug_str =
            StringView{debug_str->data.data(), debug_str->data.size()};
    }
    return parse_debug_line(line_section->data, effective_options);
}

}  // namespace dwarf_line
