#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cetverify/error.hpp"

namespace cet {

constexpr unsigned char ELF_MAG0 = 0x7f;
constexpr unsigned char ELF_MAG1 = 'E';
constexpr unsigned char ELF_MAG2 = 'L';
constexpr unsigned char ELF_MAG3 = 'F';

constexpr unsigned char ELFCLASS64 = 2;
constexpr unsigned char ELFDATA2LSB = 1;
constexpr unsigned char EV_CURRENT = 1;

constexpr uint16_t ET_NONE = 0;
constexpr uint16_t ET_REL = 1;
constexpr uint16_t ET_EXEC = 2;
constexpr uint16_t ET_DYN = 3;
constexpr uint16_t ET_CORE = 4;

constexpr uint16_t EM_X86_64 = 62;

constexpr uint32_t PT_LOAD = 1;
constexpr uint32_t PT_DYNAMIC = 2;
constexpr uint32_t PT_NOTE = 4;
constexpr uint32_t PT_GNU_RELRO = 0x6474e552;

constexpr uint32_t PF_X = 1;
constexpr uint32_t PF_W = 2;
constexpr uint32_t PF_R = 4;

constexpr uint32_t SHT_NULL = 0;
constexpr uint32_t SHT_PROGBITS = 1;
constexpr uint32_t SHT_SYMTAB = 2;
constexpr uint32_t SHT_STRTAB = 3;
constexpr uint32_t SHT_RELA = 4;
constexpr uint32_t SHT_HASH = 5;
constexpr uint32_t SHT_DYNAMIC = 6;
constexpr uint32_t SHT_NOTE = 7;
constexpr uint32_t SHT_DYNSYM = 11;

constexpr uint32_t SHF_ALLOC = 2;
constexpr uint32_t SHF_EXECINSTR = 4;
constexpr uint64_t SHF_WRITE = 1;

constexpr uint32_t DT_NULL = 0;
constexpr uint32_t DT_PLTRELSZ = 2;
constexpr uint32_t DT_HASH = 4;
constexpr uint32_t DT_STRTAB = 5;
constexpr uint32_t DT_SYMTAB = 6;
constexpr uint32_t DT_RELA = 7;
constexpr uint32_t DT_RELASZ = 8;
constexpr uint32_t DT_RELAENT = 9;
constexpr uint32_t DT_STRSZ = 10;
constexpr uint32_t DT_SYMENT = 11;
constexpr uint32_t DT_JMPREL = 23;

constexpr uint32_t NT_GNU_PROPERTY_TYPE_0 = 5;

constexpr uint32_t GNU_PROPERTY_X86_FEATURE_1_AND = 0xc0000002;
constexpr uint32_t GNU_PROPERTY_X86_FEATURE_1_IBT = 0x00000001;
constexpr uint32_t GNU_PROPERTY_X86_FEATURE_1_SHSTK = 0x00000002;

constexpr uint32_t R_X86_64_NONE = 0;
constexpr uint32_t R_X86_64_64 = 1;
constexpr uint32_t R_X86_64_GLOB_DAT = 6;
constexpr uint32_t R_X86_64_JUMP_SLOT = 7;
constexpr uint32_t R_X86_64_RELATIVE = 8;
constexpr uint32_t R_X86_64_IRELATIVE = 37;

constexpr unsigned char STT_NOTYPE = 0;
constexpr unsigned char STT_OBJECT = 1;
constexpr unsigned char STT_FUNC = 2;
constexpr unsigned char STT_GNU_IFUNC = 10;
constexpr unsigned char STT_SECTION = 3;
constexpr unsigned char STB_LOCAL = 0;
constexpr unsigned char STB_GLOBAL = 1;

#pragma pack(push, 1)

struct Elf64_Ehdr {
    std::array<unsigned char, 16> e_ident;
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

struct Elf64_Phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};

struct Elf64_Shdr {
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
};

struct Elf64_Dyn {
    int64_t d_tag;
    uint64_t d_val;
};

struct Elf64_Rela {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t r_addend;
};

struct Elf64_Sym {
    uint32_t st_name;
    unsigned char st_info;
    unsigned char st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
};

#pragma pack(pop)

static_assert(sizeof(Elf64_Ehdr) == 64, "Elf64_Ehdr size");
static_assert(sizeof(Elf64_Phdr) == 56, "Elf64_Phdr size");
static_assert(sizeof(Elf64_Shdr) == 64, "Elf64_Shdr size");
static_assert(sizeof(Elf64_Dyn) == 16, "Elf64_Dyn size");
static_assert(sizeof(Elf64_Rela) == 24, "Elf64_Rela size");
static_assert(sizeof(Elf64_Sym) == 24, "Elf64_Sym size");

inline unsigned char elf64_st_type(unsigned char info) {
    return static_cast<unsigned char>(info & 0xfU);
}

inline unsigned char elf64_st_bind(unsigned char info) {
    return static_cast<unsigned char>(info >> 4U);
}

inline uint32_t elf64_r_sym(uint64_t info) {
    return static_cast<uint32_t>(info >> 32U);
}

inline uint32_t elf64_r_type(uint64_t info) {
    return static_cast<uint32_t>(info & 0xffffffffULL);
}

struct Segment {
    const Elf64_Phdr* header;
    std::size_t index;
};

struct Section {
    const Elf64_Shdr* header;
    std::size_t index;
    std::string name;
};

struct DynamicEntry {
    int64_t tag;
    uint64_t value;
};

class Elf64Image {
public:
    explicit Elf64Image(std::vector<unsigned char> bytes);

    const std::vector<unsigned char>& bytes() const noexcept { return bytes_; }
    const Elf64_Ehdr& header() const noexcept { return *ehdr_; }

    const std::vector<Segment>& segments() const noexcept { return segments_; }
    const std::vector<Section>& sections() const noexcept { return sections_; }
    const std::vector<DynamicEntry>& dynamicEntries() const noexcept {
        return dynamic_;
    }

    const Section* sectionByName(const std::string& name) const;
    const Section* sectionByType(uint32_t type) const;
    const Segment* segmentByType(uint32_t type) const;

    bool containsFileOffset(uint64_t offset, uint64_t size) const;
    bool containsVirtualAddress(uint64_t vaddr, uint64_t size) const;

    const unsigned char* fileData(uint64_t offset, uint64_t size) const;
    const unsigned char* virtualData(uint64_t vaddr, uint64_t size) const;

    bool vaddrToOffset(uint64_t vaddr, uint64_t size, uint64_t& offset) const;
    bool isExecutableAddress(uint64_t vaddr) const;
    bool isWritableExecutable(const Elf64_Phdr& phdr) const;

private:
    friend Elf64Image parseElf64(const std::vector<unsigned char>& bytes);
    friend Elf64Image parseElf64(const unsigned char* data, std::size_t size);

    std::vector<unsigned char> bytes_;
    const Elf64_Ehdr* ehdr_ = nullptr;
    std::vector<Segment> segments_;
    std::vector<Section> sections_;
    std::vector<DynamicEntry> dynamic_;
};

Elf64Image parseElf64(const std::vector<unsigned char>& bytes);
Elf64Image parseElf64(const unsigned char* data, std::size_t size);

uint16_t readLe16(const unsigned char* p);
uint32_t readLe32(const unsigned char* p);
uint64_t readLe64(const unsigned char* p);

}  // namespace cet
