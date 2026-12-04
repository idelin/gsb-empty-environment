#ifndef ELF_LINKER_ELF_LINKER_HPP
#define ELF_LINKER_ELF_LINKER_HPP

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace elf_linker {

constexpr std::uint16_t ELF_MACHINE_X86_64 = 62;
constexpr std::uint16_t ELF_TYPE_REL = 1;

constexpr std::uint32_t SHT_NULL = 0;
constexpr std::uint32_t SHT_PROGBITS = 1;
constexpr std::uint32_t SHT_SYMTAB = 2;
constexpr std::uint32_t SHT_STRTAB = 3;
constexpr std::uint32_t SHT_RELA = 4;
constexpr std::uint32_t SHT_NOBITS = 8;

constexpr std::uint64_t SHF_WRITE = 0x1;
constexpr std::uint64_t SHF_ALLOC = 0x2;
constexpr std::uint64_t SHF_EXECINSTR = 0x4;
constexpr std::uint64_t SHF_MERGE = 0x10;
constexpr std::uint64_t SHF_STRINGS = 0x20;

constexpr std::uint16_t SHN_UNDEF = 0;
constexpr std::uint16_t SHN_ABS = 0xfff1;
constexpr std::uint16_t SHN_COMMON = 0xfff2;
constexpr std::uint16_t SHN_XINDEX = 0xffff;
constexpr std::uint16_t SHN_LORESERVE = 0xff00;

constexpr std::uint8_t STB_LOCAL = 0;
constexpr std::uint8_t STB_GLOBAL = 1;
constexpr std::uint8_t STB_WEAK = 2;
constexpr std::uint8_t STB_GNU_UNIQUE = 10;

constexpr std::uint8_t STT_NOTYPE = 0;
constexpr std::uint8_t STT_OBJECT = 1;
constexpr std::uint8_t STT_FUNC = 2;
constexpr std::uint8_t STT_SECTION = 3;

constexpr std::uint32_t R_X86_64_NONE = 0;
constexpr std::uint32_t R_X86_64_64 = 1;
constexpr std::uint32_t R_X86_64_PC32 = 2;
constexpr std::uint32_t R_X86_64_32 = 10;
constexpr std::uint32_t R_X86_64_32S = 11;
constexpr std::uint32_t R_X86_64_PLT32 = 4;
constexpr std::uint32_t R_X86_64_PC64 = 24;

class ElfLinkError : public std::runtime_error {
public:
    explicit ElfLinkError(const std::string& message)
        : std::runtime_error(message) {}
};

struct Elf64Section {
    std::string name;
    std::uint32_t name_offset = 0;
    std::uint32_t type = SHT_NULL;
    std::uint64_t flags = 0;
    std::uint64_t address = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint32_t link = 0;
    std::uint32_t info = 0;
    std::uint64_t addralign = 1;
    std::uint64_t entsize = 0;
    std::vector<std::uint8_t> contents;
};

struct Elf64Symbol {
    std::string name;
    std::uint32_t name_offset = 0;
    std::uint8_t info = 0;
    std::uint8_t other = 0;
    std::uint16_t shndx = SHN_UNDEF;
    std::uint64_t value = 0;
    std::uint64_t size = 0;

    std::uint8_t binding() const {
        return static_cast<std::uint8_t>(info >> 4);
    }

    std::uint8_t type() const {
        return static_cast<std::uint8_t>(info & 0x0fU);
    }

    static std::uint8_t makeInfo(std::uint8_t binding, std::uint8_t type) {
        return static_cast<std::uint8_t>((binding << 4) | (type & 0x0fU));
    }
};

struct Elf64SymbolTable {
    std::uint32_t section_index = 0;
    std::uint32_t string_section = 0;
    std::vector<Elf64Symbol> symbols;
};

struct Elf64Rela {
    std::uint64_t offset = 0;
    std::uint32_t symbol = 0;
    std::uint32_t type = R_X86_64_NONE;
    std::int64_t addend = 0;
};

struct Elf64RelocationTable {
    std::uint32_t section_index = 0;
    std::uint32_t symbol_table_section = 0;
    std::uint32_t target_section = 0;
    std::vector<Elf64Rela> entries;
};

struct Elf64Object {
    std::string source;
    std::uint16_t machine = ELF_MACHINE_X86_64;
    std::uint64_t entry = 0;
    std::vector<Elf64Section> sections;
    std::vector<Elf64SymbolTable> symbol_tables;
    std::vector<Elf64RelocationTable> relocation_tables;
};

struct ArchiveMember {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

struct Archive {
    std::vector<ArchiveMember> members;
};

Elf64Object parseElf64(const std::vector<std::uint8_t>& bytes,
                       const std::string& source = "<elf64>");

Archive parseArArchive(const std::vector<std::uint8_t>& bytes,
                       const std::string& source = "<archive>");

struct LinkOptions {
    std::uint64_t base_address = 0x400000ULL;
};

struct LinkInputObject {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

struct LinkInputArchive {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

struct LinkInputs {
    std::vector<LinkInputObject> objects;
    std::vector<LinkInputArchive> archives;
};

enum class ResolvedSymbolKind {
    Undefined,
    Strong,
    Weak,
    Common
};

struct ResolvedSymbolInfo {
    std::string name;
    std::uint64_t address = 0;
    std::uint64_t size = 0;
    ResolvedSymbolKind kind = ResolvedSymbolKind::Undefined;
};

struct OutputSectionImage {
    std::string name;
    std::uint64_t address = 0;
    std::uint64_t image_offset = 0;
    std::uint64_t size = 0;
    std::uint64_t alignment = 1;
    std::uint32_t type = SHT_PROGBITS;
    std::uint64_t flags = SHF_ALLOC;
    std::vector<std::uint8_t> data;
};

struct LinkResult {
    std::uint64_t base_address = 0;
    std::uint64_t memory_size = 0;
    std::vector<std::uint8_t> image;
    std::vector<OutputSectionImage> sections;
    std::vector<ResolvedSymbolInfo> symbols;
};

LinkResult linkInputs(const LinkInputs& inputs,
                      const LinkOptions& options = LinkOptions{});

LinkResult linkObjects(const std::vector<std::vector<std::uint8_t>>& object_bytes,
                       const LinkOptions& options = LinkOptions{});

}  // namespace elf_linker

#endif
