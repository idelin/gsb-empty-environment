#ifndef ELF_LINKER_TEST_ELF_TEST_BUILDER_HPP
#define ELF_LINKER_TEST_ELF_TEST_BUILDER_HPP

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "elf_linker/elf_linker.hpp"

#include "../src/elf_internal.hpp"

namespace elf_linker::test_support {

inline std::vector<std::uint8_t> byte_list(
    std::initializer_list<unsigned int> values) {
    std::vector<std::uint8_t> result;
    result.reserve(values.size());
    for (unsigned int value : values) {
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

inline std::vector<std::uint8_t> filled_bytes(std::size_t size,
                                                std::uint8_t value) {
    return std::vector<std::uint8_t>(size, value);
}

class ElfObjectBuilder {
private:
    struct SectionSpec {
        std::string name;
        std::uint32_t type = SHT_PROGBITS;
        std::uint64_t flags = SHF_ALLOC;
        std::uint64_t alignment = 1;
        std::uint64_t entsize = 0;
        std::uint32_t link = 0;
        std::uint32_t info = 0;
        std::vector<std::uint8_t> data;
    };

    struct SymbolSpec {
        std::string name;
        std::uint8_t info = Elf64Symbol::makeInfo(STB_GLOBAL, STT_NOTYPE);
        std::uint8_t other = 0;
        std::uint16_t shndx = SHN_UNDEF;
        std::uint64_t value = 0;
        std::uint64_t size = 0;
    };

    struct RelaGroup {
        std::uint32_t target_section;
        std::vector<Elf64Rela> relocations;
    };

    struct BuiltSection {
        std::string name;
        std::uint32_t type = SHT_PROGBITS;
        std::uint64_t flags = 0;
        std::uint64_t address = 0;
        std::uint64_t alignment = 1;
        std::uint64_t entsize = 0;
        std::uint32_t link = 0;
        std::uint32_t info = 0;
        std::uint64_t offset = 0;
        std::uint32_t name_offset = 0;
        std::vector<std::uint8_t> data;
    };

    std::vector<SectionSpec> sections_;
    std::vector<SymbolSpec> symbols_;
    std::vector<RelaGroup> rela_groups_;

    static std::size_t align_size(std::size_t value, std::size_t alignment) {
        const std::size_t mask = alignment - 1U;
        return (value + mask) & ~mask;
    }

    static void append_string_table(std::vector<std::uint8_t>& table,
                                    const std::string& name,
                                    std::uint32_t& offset) {
        offset = static_cast<std::uint32_t>(table.size());
        table.insert(table.end(), name.begin(), name.end());
        table.push_back(0);
    }

public:
    ElfObjectBuilder() {
        symbols_.push_back(SymbolSpec{});
    }

    std::uint32_t add_section(std::string name,
                              std::vector<std::uint8_t> data = {},
                              std::uint32_t type = SHT_PROGBITS,
                              std::uint64_t flags = SHF_ALLOC,
                              std::uint64_t alignment = 1,
                              std::uint64_t entsize = 0) {
        SectionSpec section;
        section.name = std::move(name);
        section.type = type;
        section.flags = flags;
        section.alignment = alignment;
        section.entsize = entsize;
        section.data = std::move(data);
        sections_.push_back(std::move(section));
        return static_cast<std::uint32_t>(sections_.size());
    }

    std::uint32_t add_symbol(std::string name,
                             std::uint8_t binding,
                             std::uint8_t type,
                             std::uint32_t shndx,
                             std::uint64_t value = 0,
                             std::uint64_t size = 0) {
        SymbolSpec symbol;
        symbol.name = std::move(name);
        symbol.info = Elf64Symbol::makeInfo(binding, type);
        if (shndx > 0xffffU) {
            throw ElfLinkError("test builder section index exceeds ELF64 range");
        }
        symbol.shndx = static_cast<std::uint16_t>(shndx);
        symbol.value = value;
        symbol.size = size;
        symbols_.push_back(std::move(symbol));
        return static_cast<std::uint32_t>(symbols_.size() - 1U);
    }

    std::uint32_t add_global(const std::string& name,
                             std::uint32_t shndx,
                             std::uint64_t value = 0,
                             std::uint64_t size = 0,
                             std::uint8_t type = STT_NOTYPE) {
        return add_symbol(name, STB_GLOBAL, type, shndx, value, size);
    }

    std::uint32_t add_weak(const std::string& name,
                           std::uint32_t shndx,
                           std::uint64_t value = 0,
                           std::uint64_t size = 0,
                           std::uint8_t type = STT_NOTYPE) {
        return add_symbol(name, STB_WEAK, type, shndx, value, size);
    }

    std::uint32_t add_local(const std::string& name,
                            std::uint32_t shndx,
                            std::uint64_t value = 0,
                            std::uint64_t size = 0,
                            std::uint8_t type = STT_NOTYPE) {
        return add_symbol(name, STB_LOCAL, type, shndx, value, size);
    }

    void add_rela(std::uint32_t target_section,
                  std::uint32_t symbol_index,
                  std::uint32_t type,
                  std::uint64_t offset,
                  std::int64_t addend) {
        for (RelaGroup& group : rela_groups_) {
            if (group.target_section == target_section) {
                group.relocations.push_back(
                    Elf64Rela{offset, symbol_index, type, addend});
                return;
            }
        }
        RelaGroup group;
        group.target_section = target_section;
        group.relocations.push_back(
            Elf64Rela{offset, symbol_index, type, addend});
        rela_groups_.push_back(std::move(group));
    }

    std::vector<std::uint8_t> build() const {
        std::vector<BuiltSection> built;
        built.push_back(BuiltSection{});

        for (const SectionSpec& spec : sections_) {
            BuiltSection section;
            section.name = spec.name;
            section.type = spec.type;
            section.flags = spec.flags;
            section.alignment = spec.alignment == 0 ? 1 : spec.alignment;
            section.entsize = spec.entsize;
            section.link = spec.link;
            section.info = spec.info;
            section.data = spec.data;
            built.push_back(std::move(section));
        }

        const std::uint32_t shstr_index = static_cast<std::uint32_t>(built.size());
        BuiltSection shstr_section;
        shstr_section.name = ".shstrtab";
        shstr_section.type = SHT_STRTAB;
        shstr_section.alignment = 1;
        built.push_back(std::move(shstr_section));
        const std::uint32_t strtab_index = static_cast<std::uint32_t>(built.size());
        BuiltSection strtab_section;
        strtab_section.name = ".strtab";
        strtab_section.type = SHT_STRTAB;
        strtab_section.alignment = 1;
        built.push_back(std::move(strtab_section));
        const std::uint32_t symtab_index = static_cast<std::uint32_t>(built.size());
        BuiltSection symtab;
        symtab.name = ".symtab";
        symtab.type = SHT_SYMTAB;
        symtab.alignment = 8;
        symtab.entsize = 24;
        symtab.link = strtab_index;
        symtab.info = 1;
        built.push_back(std::move(symtab));

        for (const RelaGroup& group : rela_groups_) {
            const std::string target_name =
                group.target_section < sections_.size() + 1U
                    ? built[group.target_section].name
                    : "text";
            BuiltSection rela;
            rela.name = ".rela." + target_name;
            rela.type = SHT_RELA;
            rela.alignment = 8;
            rela.entsize = 24;
            rela.link = symtab_index;
            rela.info = group.target_section;
            rela.data.resize(group.relocations.size() * 24U);
            for (std::size_t index = 0; index < group.relocations.size(); ++index) {
                const Elf64Rela& rela_entry = group.relocations[index];
                std::uint8_t* bytes = rela.data.data() + index * 24U;
                detail::write_le64(bytes + 0, rela_entry.offset);
                const std::uint64_t info =
                    (static_cast<std::uint64_t>(rela_entry.symbol) << 32) |
                    static_cast<std::uint64_t>(rela_entry.type);
                detail::write_le64(bytes + 8, info);
                detail::write_le64(
                    bytes + 16,
                    static_cast<std::uint64_t>(rela_entry.addend));
            }
            built.push_back(std::move(rela));
        }

        std::vector<std::uint8_t> shstrtab{0};
        for (BuiltSection& section : built) {
            if (section.name.empty()) {
                section.name_offset = 0;
            } else {
                append_string_table(shstrtab, section.name, section.name_offset);
            }
        }
        built[shstr_index].data = std::move(shstrtab);

        std::vector<std::uint8_t> strtab{0};
        std::map<std::string, std::uint32_t> string_offsets;
        std::vector<std::uint32_t> symbol_name_offsets(symbols_.size(), 0);
        for (std::size_t index = 0; index < symbols_.size(); ++index) {
            const SymbolSpec& symbol = symbols_[index];
            if (symbol.name.empty()) {
                continue;
            }
            auto found = string_offsets.find(symbol.name);
            if (found == string_offsets.end()) {
                std::uint32_t offset = 0;
                append_string_table(strtab, symbol.name, offset);
                string_offsets.emplace(symbol.name, offset);
                symbol_name_offsets[index] = offset;
            } else {
                symbol_name_offsets[index] = found->second;
            }
        }
        built[strtab_index].data = std::move(strtab);

        built[symtab_index].data.resize(symbols_.size() * 24U);
        for (std::size_t index = 0; index < symbols_.size(); ++index) {
            const SymbolSpec& symbol = symbols_[index];
            std::uint8_t* bytes = built[symtab_index].data.data() + index * 24U;
            detail::write_le32(bytes + 0, symbol_name_offsets[index]);
            bytes[4] = symbol.info;
            bytes[5] = symbol.other;
            detail::write_le16(bytes + 6, symbol.shndx);
            detail::write_le64(bytes + 8, symbol.value);
            detail::write_le64(bytes + 16, symbol.size);
        }

        std::vector<std::uint8_t> file(64, 0);
        for (std::size_t index = 1; index < built.size(); ++index) {
            BuiltSection& section = built[index];
            if (section.type == SHT_NOBITS) {
                section.offset = file.size();
                continue;
            }
            const std::size_t alignment =
                static_cast<std::size_t>(section.alignment);
            const std::size_t aligned_offset = align_size(file.size(), alignment);
            if (aligned_offset > file.size()) {
                file.insert(file.end(), aligned_offset - file.size(), 0);
            }
            section.offset = file.size();
            file.insert(file.end(), section.data.begin(), section.data.end());
        }

        const std::size_t shoff = align_size(file.size(), 8U);
        file.insert(file.end(), shoff - file.size(), 0);
        const std::size_t header_table_size = built.size() * 64U;
        file.resize(shoff + header_table_size, 0);

        std::uint8_t* header = file.data();
        const std::uint8_t elf_magic[4] = {
            0x7fU, static_cast<std::uint8_t>('E'),
            static_cast<std::uint8_t>('L'), static_cast<std::uint8_t>('F')};
        std::memcpy(header, elf_magic, sizeof(elf_magic));
        header[4] = 2;
        header[5] = 1;
        header[6] = 1;
        header[7] = 0;
        detail::write_le16(header + 16, ELF_TYPE_REL);
        detail::write_le16(header + 18, ELF_MACHINE_X86_64);
        detail::write_le32(header + 20, 1);
        detail::write_le64(header + 24, 0);
        detail::write_le64(header + 32, 0);
        detail::write_le64(header + 40, static_cast<std::uint64_t>(shoff));
        detail::write_le32(header + 48, 0);
        detail::write_le16(header + 52, 64);
        detail::write_le16(header + 54, 0);
        detail::write_le16(header + 56, 0);
        detail::write_le16(header + 58, 64);
        detail::write_le16(header + 60, static_cast<std::uint16_t>(built.size()));
        detail::write_le16(header + 62, static_cast<std::uint16_t>(shstr_index));

        for (std::size_t index = 0; index < built.size(); ++index) {
            std::uint8_t* shdr = file.data() + shoff + index * 64U;
            const BuiltSection& section = built[index];
            detail::write_le32(shdr + 0, section.name_offset);
            detail::write_le32(shdr + 4, section.type);
            detail::write_le64(shdr + 8, section.flags);
            detail::write_le64(shdr + 16, section.address);
            detail::write_le64(shdr + 24, section.offset);
            detail::write_le64(shdr + 32, section.data.size());
            detail::write_le32(shdr + 40, section.link);
            detail::write_le32(shdr + 44, section.info);
            detail::write_le64(shdr + 48, section.alignment);
            detail::write_le64(shdr + 56, section.entsize);
        }
        return file;
    }
};

inline std::vector<std::uint8_t> make_ar_archive(
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& members) {
    std::vector<std::uint8_t> archive;
    const char magic[8] = {'!', '<', 'a', 'r', 'c', 'h', '>', '\n'};
    archive.insert(archive.end(), magic, magic + 8);

    for (const auto& member : members) {
        char header[60];
        std::fill(header, header + 60, ' ');
        const std::string name_field = member.first + "/";
        const std::size_t name_copy = std::min(name_field.size(), std::size_t{16});
        std::memcpy(header, name_field.data(), name_copy);

        auto write_decimal = [&](std::size_t offset, std::size_t width,
                                 std::uint64_t value) {
            const std::string number = std::to_string(value);
            const std::size_t copy = std::min(number.size(), width);
            std::memcpy(header + offset + width - copy, number.data(), copy);
        };
        write_decimal(16, 12, 0);
        write_decimal(28, 6, 0);
        write_decimal(34, 6, 0);
        write_decimal(40, 8, 0);
        write_decimal(48, 10, member.second.size());
        header[58] = '`';
        header[59] = '\n';

        archive.insert(archive.end(), reinterpret_cast<std::uint8_t*>(header),
                       reinterpret_cast<std::uint8_t*>(header) + 60);
        archive.insert(archive.end(), member.second.begin(), member.second.end());
        if ((member.second.size() & 1U) != 0) {
            archive.push_back(static_cast<std::uint8_t>('\n'));
        }
    }
    return archive;
}

}  // namespace elf_linker::test_support

#endif
