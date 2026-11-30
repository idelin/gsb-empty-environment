#include "elf_builder.hpp"

#include <array>
#include <cassert>
#include <cstring>

#include "cetverify/elf_types.hpp"

namespace cet_test {
namespace {

using cet::Elf64_Dyn;
using cet::Elf64_Ehdr;
using cet::Elf64_Phdr;
using cet::Elf64_Rela;
using cet::Elf64_Shdr;
using cet::Elf64_Sym;

constexpr uint64_t BASE = 0x400000;
constexpr uint64_t EHDR_SIZE = 64;
constexpr uint64_t PHDR_SIZE = 56;
constexpr uint64_t SHDR_SIZE = 64;
constexpr uint16_t PHNUM = 5;
constexpr uint16_t SHNUM = 15;
constexpr uint16_t SHSTRNDX = 1;

constexpr uint64_t PHDR_OFF = EHDR_SIZE;
constexpr uint64_t NOTE_OFF = 0x200;
constexpr uint64_t NOTE_VADDR = BASE + NOTE_OFF;
constexpr uint64_t PLT_OFF = 0x280;
constexpr uint64_t PLT_VADDR = BASE + PLT_OFF;
constexpr uint64_t PLT_SIZE = 32;
constexpr uint64_t TEXT_OFF = 0x2c0;
constexpr uint64_t TEXT_VADDR = BASE + TEXT_OFF;
constexpr uint64_t TEXT_SIZE = 0x80;
constexpr uint64_t RODATA_OFF = 0x340;
constexpr uint64_t RODATA_VADDR = BASE + RODATA_OFF;
constexpr uint64_t RODATA_SIZE = 16;
constexpr uint64_t RW_BASE_OFF = 0x1000;
constexpr uint64_t RW_BASE_VADDR = BASE + RW_BASE_OFF;
constexpr uint64_t DYNSYM_OFF = 0x1000;
constexpr uint64_t DYNSTR_OFF = 0x1080;
constexpr uint64_t HASH_OFF = 0x10c0;
constexpr uint64_t RELA_DYN_OFF = 0x1100;
constexpr uint64_t RELA_PLT_OFF = 0x1180;
constexpr uint64_t DYNAMIC_OFF = 0x1200;
constexpr uint64_t GOT_OFF = 0x1280;
constexpr uint64_t DATA_OFF = 0x1300;
constexpr uint64_t DATA_SIZE = 32;
constexpr uint64_t SHSTRTAB_OFF = 0x1400;
constexpr uint64_t SHDR_OFF = 0x1500;
constexpr uint64_t IMAGE_SIZE = SHDR_OFF + SHNUM * SHDR_SIZE;

constexpr uint64_t MAIN_ADDR = TEXT_VADDR;
constexpr uint64_t HELPER_ADDR = TEXT_VADDR + 16;
constexpr uint64_t GADGET_ADDR = TEXT_VADDR + 20;

void put16(std::vector<unsigned char>& buf, uint64_t off, uint16_t v) {
    buf[off] = static_cast<unsigned char>(v & 0xffU);
    buf[off + 1] = static_cast<unsigned char>((v >> 8U) & 0xffU);
}

void put32(std::vector<unsigned char>& buf, uint64_t off, uint32_t v) {
    for (unsigned i = 0; i < 4U; ++i) {
        buf[off + i] =
            static_cast<unsigned char>(
                (v >> static_cast<unsigned>(8U * i)) & 0xffU);
    }
}

void put64(std::vector<unsigned char>& buf, uint64_t off, uint64_t v) {
    for (unsigned i = 0; i < 8U; ++i) {
        buf[off + i] =
            static_cast<unsigned char>(
                (v >> static_cast<unsigned>(8U * i)) & 0xffU);
    }
}

void putBytes(std::vector<unsigned char>& buf, uint64_t off,
              const std::vector<unsigned char>& bytes) {
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        buf[off + i] = bytes[i];
    }
}

void putCString(std::vector<unsigned char>& buf, uint64_t off,
                const std::string& value) {
    for (std::size_t i = 0; i < value.size(); ++i) {
        buf[off + i] = static_cast<unsigned char>(value[i]);
    }
    buf[off + value.size()] = 0;
}

struct SectionNameTable {
    std::vector<std::string> names;
    std::vector<uint32_t> offsets;
    uint32_t size = 1;
};

SectionNameTable buildSectionNames() {
    SectionNameTable table;
    const std::array<const char*, SHNUM> names = {
        "",
        ".shstrtab",
        ".note.gnu.property",
        ".plt",
        ".text",
        ".rodata",
        ".dynsym",
        ".dynstr",
        ".hash",
        ".rela.dyn",
        ".rela.plt",
        ".dynamic",
        ".got",
        ".data",
        ".got.plt",
    };
    table.names.reserve(names.size());
    table.offsets.reserve(names.size());
    for (const char* name : names) {
        table.names.emplace_back(name);
        table.offsets.push_back(table.size);
        table.size += static_cast<uint32_t>(std::string(name).size() + 1);
    }
    return table;
}

uint64_t buildNote(std::vector<unsigned char>& buf,
                   ImageProfile profile) {
    const uint32_t flags =
        (profile == ImageProfile::MissingShstk)
            ? cet::GNU_PROPERTY_X86_FEATURE_1_IBT
            : (profile == ImageProfile::MissingIbt)
                  ? cet::GNU_PROPERTY_X86_FEATURE_1_SHSTK
            : (cet::GNU_PROPERTY_X86_FEATURE_1_IBT |
               cet::GNU_PROPERTY_X86_FEATURE_1_SHSTK);
    put32(buf, NOTE_OFF + 0, 4);       // namesz
    put32(buf, NOTE_OFF + 4,
          profile == ImageProfile::NoteLengthWrap ? 0xffffffffU : 16U);
    put32(buf, NOTE_OFF + 8, cet::NT_GNU_PROPERTY_TYPE_0);
    putCString(buf, NOTE_OFF + 12, "GNU");
    put32(buf, NOTE_OFF + 16, cet::GNU_PROPERTY_X86_FEATURE_1_AND);
    put32(buf, NOTE_OFF + 20, 4);
    put32(buf, NOTE_OFF + 24, flags);
    put32(buf, NOTE_OFF + 28, 0);
    if (profile == ImageProfile::NoteMisaligned) {
        put32(buf, NOTE_OFF + 32, 5);
        put32(buf, NOTE_OFF + 36, 8);
        put32(buf, NOTE_OFF + 40, cet::NT_GNU_PROPERTY_TYPE_0);
        for (uint64_t i = 0; i < 20; ++i) {
            buf[NOTE_OFF + 44 + i] = 0;
        }
    }
    if (profile == ImageProfile::TruncatedNote) {
        return 8;
    }
    if (profile == ImageProfile::NoteLengthWrap) {
        return 32;
    }
    if (profile == ImageProfile::NoteMisaligned) {
        return 64;
    }
    return 32;
}

void buildText(std::vector<unsigned char>& buf, ImageProfile profile) {
    std::vector<unsigned char> main_code;
    const std::array<unsigned char, 4> endbr64 = {0xF3, 0x0F, 0x1E, 0xFA};
    main_code.insert(main_code.end(), endbr64.begin(), endbr64.end());
    main_code.insert(main_code.end(), {0x55});                 // push rbp
    main_code.insert(main_code.end(), {0x48, 0x89, 0xE5});     // mov rbp,rsp
    main_code.insert(main_code.end(),
                     {0x48, 0x83, 0xEC, 0x10});                // sub rsp,16
    main_code.insert(main_code.end(), {0x5D});                 // pop rbp
    main_code.insert(main_code.end(), {0xC3});                 // ret
    main_code.insert(main_code.end(), {0x90, 0x90});           // nop padding
    assert(main_code.size() == 16);
    putBytes(buf, TEXT_OFF, main_code);

    std::vector<unsigned char> helper_code;
    helper_code.insert(helper_code.end(), endbr64.begin(), endbr64.end());
    helper_code.insert(helper_code.end(), {0x31, 0xC0});       // xor eax,eax
    helper_code.insert(helper_code.end(), {0xC3});             // ret
    putBytes(buf, TEXT_OFF + 16, helper_code);

    if (profile == ImageProfile::MidInstructionEndbr) {
        const std::array<unsigned char, 5> host = {
            0x48, 0x89, 0xF3, 0x0F, 0x1E};
        putBytes(buf, TEXT_OFF + 23,
                 std::vector<unsigned char>(host.begin(), host.end()));
        putBytes(buf, TEXT_OFF + 27,
                 std::vector<unsigned char>({0xFA, 0x90}));
    }
    if (profile == ImageProfile::NotrackBypass) {
        putBytes(buf, TEXT_OFF + 24,
                 std::vector<unsigned char>(
                     {0x3E, 0xFF, 0xD0, 0x90, 0x90, 0x90, 0x90, 0x90}));
    }
    if (profile == ImageProfile::ShadowStackWrite) {
        putBytes(buf, TEXT_OFF + 24,
                 std::vector<unsigned char>(
                     {0xF3, 0x48, 0x0F, 0x38, 0xF6, 0x00,
                      0x90, 0x90}));
    }
    if (profile == ImageProfile::RstorSsp) {
        putBytes(buf, TEXT_OFF + 24,
                 std::vector<unsigned char>(
                     {0xF3, 0x0F, 0x01, 0x2C, 0x24,
                      0x90, 0x90, 0x90}));
    }
    if (profile == ImageProfile::Wruss) {
        putBytes(buf, TEXT_OFF + 24,
                 std::vector<unsigned char>(
                     {0x66, 0xF3, 0x48, 0x0F, 0x38, 0xF5, 0x00,
                      0x90}));
    }
    if (profile == ImageProfile::BadTarget) {
        buf[TEXT_OFF] = 0x90;
    }
}

void buildPlt(std::vector<unsigned char>& buf) {
    const std::array<unsigned char, 4> endbr64 = {0xF3, 0x0F, 0x1E, 0xFA};
    for (uint64_t slot = 0; slot < 2; ++slot) {
        const uint64_t off = PLT_OFF + slot * 16;
        putBytes(buf, off,
                 std::vector<unsigned char>(endbr64.begin(), endbr64.end()));
        putBytes(buf, off + 4,
                 std::vector<unsigned char>(
                     {0xF2, 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00}));
        putBytes(buf, off + 11, std::vector<unsigned char>({0x0F, 0x1F, 0x40, 0x00, 0x90}));
    }
}

constexpr uint32_t DYNSYM_COUNT = 4;
constexpr uint32_t DYNSYM_LOCAL = 1;

void buildDynamicTables(std::vector<unsigned char>& buf) {
    const uint32_t str_main = 1;
    const uint32_t str_helper = 6;
    const uint32_t str_external = 13;
    putCString(buf, DYNSTR_OFF + str_main, "main");
    putCString(buf, DYNSTR_OFF + str_helper, "helper");
    putCString(buf, DYNSTR_OFF + str_external, "external");

    auto putSym = [&](uint32_t index, uint32_t name, unsigned char info,
                      uint16_t shndx, uint64_t value, uint64_t size) {
        const uint64_t off = DYNSYM_OFF + index * sizeof(Elf64_Sym);
        put32(buf, off + 0, name);
        buf[off + 4] = info;
        buf[off + 5] = 0;
        put16(buf, off + 6, shndx);
        put64(buf, off + 8, value);
        put64(buf, off + 16, size);
    };
    putSym(1, str_main,
           static_cast<unsigned char>((cet::STB_GLOBAL << 4U) |
                                      cet::STT_FUNC),
           4, MAIN_ADDR, 16);
    putSym(2, str_helper,
           static_cast<unsigned char>((cet::STB_GLOBAL << 4U) |
                                      cet::STT_FUNC),
           4, HELPER_ADDR, 8);
    putSym(3, str_external,
           static_cast<unsigned char>((cet::STB_GLOBAL << 4U) |
                                      cet::STT_FUNC),
           0, 0, 0);

    put32(buf, HASH_OFF + 0, DYNSYM_COUNT);
    put32(buf, HASH_OFF + 4, 1);
    put32(buf, HASH_OFF + 8, 1);
    put32(buf, HASH_OFF + 12, 0);
    put32(buf, HASH_OFF + 16, 2);
    put32(buf, HASH_OFF + 20, 1);
    put32(buf, HASH_OFF + 24, 3);

    auto putRela = [&](uint64_t off, uint64_t r_offset, uint32_t sym,
                       uint32_t type, int64_t addend) {
        put64(buf, off + 0, r_offset);
        put64(buf, off + 8,
              (static_cast<uint64_t>(sym) << 32U) | type);
        put64(buf, off + 16, static_cast<uint64_t>(addend));
    };
    putRela(RELA_DYN_OFF, BASE + DATA_OFF, 0,
            cet::R_X86_64_RELATIVE,
            static_cast<int64_t>(MAIN_ADDR));
    putRela(RELA_DYN_OFF + 24, BASE + DATA_OFF + 8, 0,
            cet::R_X86_64_RELATIVE,
            static_cast<int64_t>(HELPER_ADDR));
    putRela(RELA_PLT_OFF, GOT_OFF, 3, cet::R_X86_64_JUMP_SLOT, 0);

    uint64_t dyn = DYNAMIC_OFF;
    auto putDyn = [&](int64_t tag, uint64_t value) {
        put64(buf, dyn, static_cast<uint64_t>(tag));
        put64(buf, dyn + 8, value);
        dyn += 16;
    };
    putDyn(cet::DT_HASH, BASE + HASH_OFF);
    putDyn(cet::DT_STRTAB, BASE + DYNSTR_OFF);
    putDyn(cet::DT_SYMTAB, BASE + DYNSYM_OFF);
    putDyn(cet::DT_STRSZ, 32);
    putDyn(cet::DT_SYMENT, sizeof(Elf64_Sym));
    putDyn(cet::DT_RELA, BASE + RELA_DYN_OFF);
    putDyn(cet::DT_RELASZ, 48);
    putDyn(cet::DT_RELAENT, sizeof(Elf64_Rela));
    putDyn(cet::DT_JMPREL, BASE + RELA_PLT_OFF);
    putDyn(cet::DT_PLTRELSZ, 24);
    putDyn(cet::DT_NULL, 0);

    put64(buf, GOT_OFF, 0);
    put64(buf, GOT_OFF + 8, 0);
    put64(buf, GOT_OFF + 16, 0);
    for (uint64_t i = 0; i < DATA_SIZE; ++i) {
        buf[DATA_OFF + i] = 0;
    }
}

void buildHeaders(std::vector<unsigned char>& buf,
                  const SectionNameTable& names, ImageProfile profile) {
    auto* ehdr = reinterpret_cast<Elf64_Ehdr*>(buf.data());
    const std::array<unsigned char, 16> ident = {
        0x7F, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    std::memcpy(ehdr->e_ident.data(), ident.data(), ident.size());
    ehdr->e_type = cet::ET_DYN;
    ehdr->e_machine = cet::EM_X86_64;
    ehdr->e_version = 1;
    ehdr->e_entry = MAIN_ADDR;
    ehdr->e_phoff = PHDR_OFF;
    ehdr->e_shoff = SHDR_OFF;
    ehdr->e_flags = 0;
    ehdr->e_ehsize = EHDR_SIZE;
    ehdr->e_phentsize = PHDR_SIZE;
    ehdr->e_phnum = PHNUM;
    ehdr->e_shentsize = SHDR_SIZE;
    ehdr->e_shnum = SHNUM;
    ehdr->e_shstrndx = SHSTRNDX;

    auto putPhdr = [&](uint32_t index, uint32_t type, uint32_t flags,
                       uint64_t off, uint64_t vaddr, uint64_t filesz,
                       uint64_t memsz, uint64_t align) {
        const uint64_t base = PHDR_OFF + index * PHDR_SIZE;
        put32(buf, base + 0, type);
        put32(buf, base + 4, flags);
        put64(buf, base + 8, off);
        put64(buf, base + 16, vaddr);
        put64(buf, base + 24, vaddr);
        put64(buf, base + 32, filesz);
        put64(buf, base + 40, memsz);
        put64(buf, base + 48, align);
    };

    const bool wx = profile == ImageProfile::WxorX;
    const uint32_t exec_flags =
        cet::PF_R | cet::PF_X | (wx ? cet::PF_W : 0U);
    const uint64_t rx_filesz =
        RODATA_OFF + RODATA_SIZE - PLT_OFF;
    putPhdr(0, cet::PT_LOAD, exec_flags, PLT_OFF, PLT_VADDR,
            rx_filesz, rx_filesz, 0x1000);
    const uint64_t rw_filesz = SHSTRTAB_OFF - RW_BASE_OFF;
    putPhdr(1, cet::PT_LOAD, cet::PF_R | cet::PF_W, RW_BASE_OFF,
            RW_BASE_VADDR, rw_filesz, rw_filesz + DATA_SIZE, 0x1000);
    const uint64_t note_size =
        profile == ImageProfile::TruncatedNote
            ? 8
            : (profile == ImageProfile::NoteMisaligned ? 64 : 32);
    putPhdr(2, cet::PT_NOTE, cet::PF_R, NOTE_OFF, NOTE_VADDR,
            note_size, note_size, 8);
    putPhdr(3, cet::PT_DYNAMIC, cet::PF_R | cet::PF_W, DYNAMIC_OFF,
            BASE + DYNAMIC_OFF, 176, 176, 8);
    putPhdr(4, cet::PT_GNU_RELRO, cet::PF_R, DYNSYM_OFF,
            BASE + DYNSYM_OFF, GOT_OFF + 24 - DYNSYM_OFF,
            GOT_OFF + 24 - DYNSYM_OFF, 1);

    for (std::size_t i = 0; i < names.names.size(); ++i) {
        putCString(buf, SHSTRTAB_OFF + names.offsets[i], names.names[i]);
    }

    auto putShdr = [&](uint32_t index, uint32_t type, uint64_t flags,
                       uint64_t addr, uint64_t off, uint64_t size,
                       uint32_t link, uint32_t info, uint64_t align,
                       uint64_t entsize) {
        const uint64_t base = SHDR_OFF + index * SHDR_SIZE;
        put32(buf, base + 0, names.offsets[index]);
        put32(buf, base + 4, type);
        put64(buf, base + 8, flags);
        put64(buf, base + 16, addr);
        put64(buf, base + 24, off);
        put64(buf, base + 32, size);
        put32(buf, base + 40, link);
        put32(buf, base + 44, info);
        put64(buf, base + 48, align);
        put64(buf, base + 56, entsize);
    };

    putShdr(0, cet::SHT_NULL, 0, 0, 0, 0, 0, 0, 0, 0);
    putShdr(1, cet::SHT_STRTAB, 0, 0, SHSTRTAB_OFF, names.size, 0, 0, 1, 0);
    putShdr(2, cet::SHT_NOTE, cet::SHF_ALLOC, NOTE_VADDR, NOTE_OFF,
            note_size, 0, 0, 8, 0);
    putShdr(3, cet::SHT_PROGBITS,
            cet::SHF_ALLOC | cet::SHF_EXECINSTR, PLT_VADDR, PLT_OFF,
            PLT_SIZE, 0, 0, 16, 16);
    putShdr(4, cet::SHT_PROGBITS,
            cet::SHF_ALLOC | cet::SHF_EXECINSTR, TEXT_VADDR, TEXT_OFF,
            TEXT_SIZE, 0, 0, 16, 0);
    putShdr(5, cet::SHT_PROGBITS, cet::SHF_ALLOC, RODATA_VADDR,
            RODATA_OFF, RODATA_SIZE, 0, 0, 8, 0);
    putShdr(6, cet::SHT_DYNSYM, cet::SHF_ALLOC, BASE + DYNSYM_OFF,
            DYNSYM_OFF, DYNSYM_COUNT * sizeof(Elf64_Sym), 7, DYNSYM_LOCAL,
            8, sizeof(Elf64_Sym));
    putShdr(7, cet::SHT_STRTAB, cet::SHF_ALLOC, BASE + DYNSTR_OFF,
            DYNSTR_OFF, 64, 0, 0, 1, 0);
    putShdr(8, cet::SHT_HASH, cet::SHF_ALLOC, BASE + HASH_OFF,
            HASH_OFF, 28, 6, 0, 8, 4);
    putShdr(9, cet::SHT_RELA, cet::SHF_ALLOC, BASE + RELA_DYN_OFF,
            RELA_DYN_OFF, 48, 6, 0, 8, sizeof(Elf64_Rela));
    putShdr(10, cet::SHT_RELA, cet::SHF_ALLOC, BASE + RELA_PLT_OFF,
            RELA_PLT_OFF, 24, 6, 0, 8, sizeof(Elf64_Rela));
    putShdr(11, cet::SHT_DYNAMIC, cet::SHF_ALLOC | cet::SHF_WRITE,
            BASE + DYNAMIC_OFF, DYNAMIC_OFF, 176, 7, 0, 8,
            sizeof(Elf64_Dyn));
    putShdr(12, cet::SHT_PROGBITS,
            cet::SHF_ALLOC | cet::SHF_WRITE, BASE + GOT_OFF,
            GOT_OFF, 24, 0, 0, 8, 0);
    putShdr(13, cet::SHT_PROGBITS,
            cet::SHF_ALLOC | cet::SHF_WRITE, BASE + DATA_OFF,
            DATA_OFF, DATA_SIZE, 0, 0, 8, 0);
    putShdr(14, cet::SHT_PROGBITS,
            cet::SHF_ALLOC | cet::SHF_WRITE, BASE + GOT_OFF,
            GOT_OFF, 24, 0, 0, 8, 0);
}

}  // namespace

BuiltImage buildImage(ImageProfile profile) {
    std::vector<unsigned char> buf(IMAGE_SIZE, 0);
    for (uint64_t off = NOTE_OFF; off < RODATA_OFF + RODATA_SIZE; ++off) {
        buf[off] = 0x90;
    }
    SectionNameTable names = buildSectionNames();
    buildNote(buf, profile);
    buildPlt(buf);
    buildText(buf, profile);
    buildDynamicTables(buf);
    buildHeaders(buf, names, profile);
    BuiltImage image;
    image.bytes = std::move(buf);
    image.main_addr = MAIN_ADDR;
    image.helper_addr = HELPER_ADDR;
    image.gadget_addr = GADGET_ADDR;
    image.plt_addr = PLT_VADDR;
    return image;
}

}  // namespace cet_test
