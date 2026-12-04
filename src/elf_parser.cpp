#include "elf_linker/elf_linker.hpp"

#include <cstring>
#include <limits>

#include "elf_internal.hpp"

namespace elf_linker {

using detail::ELF64_HEADER_SIZE;
using detail::ELF64_RELA_SIZE;
using detail::ELF64_SHDR_SIZE;
using detail::ELF64_SYM_SIZE;
using detail::read_c_string;
using detail::read_le16;
using detail::read_le32;
using detail::read_le64;
using detail::require_range;

namespace {

std::size_t checked_size_t(std::uint64_t value, const std::string& what) {
    if (value > std::numeric_limits<std::size_t>::max()) {
        throw ElfLinkError(what + " is too large");
    }
    return static_cast<std::size_t>(value);
}

void validate_section_data(const std::vector<std::uint8_t>& bytes,
                           const Elf64Section& section,
                           std::size_t index) {
    const std::string label = "section " + std::to_string(index) +
                             " (" + section.name + ")";
    if (section.type == SHT_NOBITS) {
        if (section.offset > bytes.size()) {
            throw ElfLinkError(label + " has an out-of-bounds NOBITS offset");
        }
        return;
    }
    if (section.type == SHT_NULL || section.size == 0) {
        return;
    }
    require_range(checked_size_t(section.offset, label + " offset"),
                  checked_size_t(section.size, label + " size"),
                  bytes.size(), label + " data");
}

}  // namespace

Elf64Object parseElf64(const std::vector<std::uint8_t>& bytes,
                       const std::string& source) {
    if (bytes.size() < ELF64_HEADER_SIZE) {
        throw ElfLinkError(source + ": truncated ELF64 header");
    }

    const std::uint8_t elf_magic[4] = {0x7fU, static_cast<std::uint8_t>('E'),
                                       static_cast<std::uint8_t>('L'),
                                       static_cast<std::uint8_t>('F')};
    const std::uint8_t* header = bytes.data();
    if (std::memcmp(header, elf_magic, sizeof(elf_magic)) != 0) {
        throw ElfLinkError(source + ": bad ELF magic");
    }
    if (header[4] != 2) {
        throw ElfLinkError(source + ": only ELF64 is supported");
    }
    if (header[5] != 1) {
        throw ElfLinkError(source + ": only little-endian ELF64 is supported");
    }
    if (header[6] != 1) {
        throw ElfLinkError(source + ": unsupported ELF version");
    }

    const std::uint16_t type = read_le16(header + 16);
    const std::uint16_t machine = read_le16(header + 18);
    const std::uint32_t version = read_le32(header + 20);
    const std::uint64_t entry = read_le64(header + 24);
    const std::uint64_t phoff = read_le64(header + 32);
    const std::uint64_t shoff = read_le64(header + 40);
    const std::uint16_t ehsize = read_le16(header + 52);
    const std::uint16_t phentsize = read_le16(header + 54);
    const std::uint16_t phnum = read_le16(header + 56);
    const std::uint16_t shentsize = read_le16(header + 58);
    const std::uint16_t shnum_field = read_le16(header + 60);
    const std::uint16_t shstrndx_field = read_le16(header + 62);

    if (type != ELF_TYPE_REL) {
        throw ElfLinkError(source + ": only ET_REL relocatable objects are supported");
    }
    if (machine != ELF_MACHINE_X86_64) {
        throw ElfLinkError(source + ": only EM_X86_64 objects are supported");
    }
    if (version != 1) {
        throw ElfLinkError(source + ": unsupported ELF object version");
    }
    if (ehsize != ELF64_HEADER_SIZE || shentsize != ELF64_SHDR_SIZE) {
        throw ElfLinkError(source + ": invalid ELF64 header/section entry size");
    }
    if (phoff != 0 || phentsize != 0 || phnum != 0) {
        throw ElfLinkError(source + ": relocatable objects must not contain program headers");
    }
    if (shoff == 0) {
        throw ElfLinkError(source + ": missing section header table");
    }
    if (shoff > bytes.size()) {
        throw ElfLinkError(source + ": section header offset is out of bounds");
    }

    std::size_t section_count = shnum_field;
    std::size_t shstrndx = shstrndx_field;
    if (shnum_field == 0 || shstrndx_field == SHN_XINDEX) {
        require_range(checked_size_t(shoff, "section header table"),
                      ELF64_SHDR_SIZE, bytes.size(), "extended null section header");
        const std::uint8_t* null_header = bytes.data() + static_cast<std::size_t>(shoff);
        if (shnum_field == 0) {
            section_count = static_cast<std::size_t>(read_le64(null_header + 32));
        }
        if (shstrndx_field == SHN_XINDEX) {
            shstrndx = static_cast<std::size_t>(read_le32(null_header + 40));
        }
    }

    if (section_count == 0) {
        throw ElfLinkError(source + ": empty section header table");
    }
    if (shstrndx >= section_count) {
        throw ElfLinkError(source + ": invalid e_shstrndx");
    }

    const std::size_t shoff_size = checked_size_t(shoff, "section header offset");
    if (section_count > (bytes.size() - shoff_size) / ELF64_SHDR_SIZE) {
        throw ElfLinkError(source + ": section header table is truncated");
    }
    const std::size_t table_bytes = section_count * ELF64_SHDR_SIZE;
    require_range(shoff_size, table_bytes, bytes.size(), "section header table");

    Elf64Object object;
    object.source = source;
    object.machine = machine;
    object.entry = entry;
    object.sections.resize(section_count);

    for (std::size_t index = 0; index < section_count; ++index) {
        const std::size_t base = shoff_size + index * ELF64_SHDR_SIZE;
        const std::uint8_t* section_header = bytes.data() + base;
        Elf64Section& section = object.sections[index];
        section.name_offset = read_le32(section_header + 0);
        section.type = read_le32(section_header + 4);
        section.flags = read_le64(section_header + 8);
        section.address = read_le64(section_header + 16);
        section.offset = read_le64(section_header + 24);
        section.size = read_le64(section_header + 32);
        section.link = read_le32(section_header + 40);
        section.info = read_le32(section_header + 44);
        section.addralign = read_le64(section_header + 48);
        section.entsize = read_le64(section_header + 56);

        if (section.addralign != 0 && !detail::is_power_of_two(section.addralign)) {
            throw ElfLinkError(source + ": section " + std::to_string(index) +
                               " has non-power-of-two alignment");
        }
        validate_section_data(bytes, section, index);
    }

    const Elf64Section& shstrtab = object.sections[shstrndx];
    if (shstrtab.type != SHT_STRTAB) {
        throw ElfLinkError(source + ": e_shstrndx does not name a string table");
    }
    const std::size_t shstr_offset = checked_size_t(shstrtab.offset, ".shstrtab offset");
    const std::size_t shstr_size = checked_size_t(shstrtab.size, ".shstrtab size");

    for (std::size_t index = 0; index < section_count; ++index) {
        Elf64Section& section = object.sections[index];
        section.name = read_c_string(bytes.data() + shstr_offset,
                                     shstr_size, section.name_offset,
                                     "section name");
        if (section.type != SHT_NOBITS && section.type != SHT_NULL &&
            section.size != 0) {
            const std::size_t offset = checked_size_t(section.offset, "section offset");
            const std::size_t size = checked_size_t(section.size, "section size");
            section.contents.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                    bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
        }
    }

    std::vector<std::uint32_t> symtab_by_section(section_count, 0xffffffffU);
    for (std::uint32_t section_index = 0;
         section_index < static_cast<std::uint32_t>(object.sections.size());
         ++section_index) {
        const Elf64Section& section = object.sections[section_index];
        if (section.type != SHT_SYMTAB) {
            continue;
        }
        if (section.entsize != ELF64_SYM_SIZE) {
            throw ElfLinkError(source + ": invalid SHT_SYMTAB entsize");
        }
        if (section.size % ELF64_SYM_SIZE != 0) {
            throw ElfLinkError(source + ": SHT_SYMTAB size is not a multiple of 24");
        }
        if (section.link >= object.sections.size() ||
            object.sections[section.link].type != SHT_STRTAB) {
            throw ElfLinkError(source + ": SHT_SYMTAB has an invalid sh_link");
        }

        Elf64SymbolTable table;
        table.section_index = section_index;
        table.string_section = section.link;
        const Elf64Section& strtab = object.sections[section.link];
        const std::size_t str_offset = checked_size_t(strtab.offset, ".strtab offset");
        const std::size_t str_size = checked_size_t(strtab.size, ".strtab size");
        const std::size_t symbol_count =
            checked_size_t(section.size / ELF64_SYM_SIZE, "symbol count");
        const std::size_t table_offset = checked_size_t(section.offset, ".symtab offset");

        table.symbols.reserve(symbol_count);
        for (std::size_t index = 0; index < symbol_count; ++index) {
            const std::size_t position = table_offset + index * ELF64_SYM_SIZE;
            const std::uint8_t* symbol_bytes = bytes.data() + position;
            Elf64Symbol symbol;
            symbol.name_offset = read_le32(symbol_bytes + 0);
            symbol.info = symbol_bytes[4];
            symbol.other = symbol_bytes[5];
            symbol.shndx = read_le16(symbol_bytes + 6);
            symbol.value = read_le64(symbol_bytes + 8);
            symbol.size = read_le64(symbol_bytes + 16);
            symbol.name = read_c_string(bytes.data() + str_offset, str_size,
                                        symbol.name_offset, "symbol name");

            if (symbol.shndx != SHN_UNDEF && symbol.shndx != SHN_ABS &&
                symbol.shndx != SHN_COMMON && symbol.shndx != SHN_XINDEX &&
                symbol.shndx >= object.sections.size()) {
                throw ElfLinkError(source + ": symbol " + symbol.name +
                                   " has invalid section index");
            }
            table.symbols.push_back(symbol);
        }

        symtab_by_section[section_index] =
            static_cast<std::uint32_t>(object.symbol_tables.size());
        object.symbol_tables.push_back(std::move(table));
    }

    for (std::uint32_t section_index = 0;
         section_index < static_cast<std::uint32_t>(object.sections.size());
         ++section_index) {
        const Elf64Section& section = object.sections[section_index];
        if (section.type != SHT_RELA) {
            continue;
        }
        if (section.entsize != ELF64_RELA_SIZE) {
            throw ElfLinkError(source + ": invalid SHT_RELA entsize");
        }
        if (section.size % ELF64_RELA_SIZE != 0) {
            throw ElfLinkError(source + ": SHT_RELA size is not a multiple of 24");
        }
        if (section.info >= object.sections.size()) {
            throw ElfLinkError(source + ": relocation table has invalid target section");
        }
        if (section.link >= object.sections.size() ||
            object.sections[section.link].type != SHT_SYMTAB ||
            symtab_by_section[section.link] == 0xffffffffU) {
            throw ElfLinkError(source + ": relocation table has invalid symbol table");
        }

        Elf64RelocationTable table;
        table.section_index = section_index;
        table.symbol_table_section = section.link;
        table.target_section = section.info;
        const Elf64SymbolTable& symbol_table =
            object.symbol_tables[symtab_by_section[section.link]];
        const std::size_t entry_count =
            checked_size_t(section.size / ELF64_RELA_SIZE, "relocation count");
        const std::size_t table_offset = checked_size_t(section.offset, ".rela offset");
        table.entries.reserve(entry_count);

        for (std::size_t index = 0; index < entry_count; ++index) {
            const std::size_t position = table_offset + index * ELF64_RELA_SIZE;
            const std::uint8_t* rela_bytes = bytes.data() + position;
            Elf64Rela rela;
            rela.offset = read_le64(rela_bytes + 0);
            const std::uint64_t info = read_le64(rela_bytes + 8);
            rela.symbol = static_cast<std::uint32_t>(info >> 32);
            rela.type = static_cast<std::uint32_t>(info & 0xffffffffULL);
            rela.addend = static_cast<std::int64_t>(read_le64(rela_bytes + 16));

            if (rela.symbol >= symbol_table.symbols.size()) {
                throw ElfLinkError(source + ": relocation references missing symbol");
            }
            table.entries.push_back(rela);
        }
        object.relocation_tables.push_back(std::move(table));
    }

    return object;
}

}  // namespace elf_linker
