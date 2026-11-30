// elf_audit.cpp - implementation of the ELF64 static security auditor.

#include "elfaudit/elf_audit.h"

#include <array>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace elfaudit {

namespace {

constexpr std::size_t ELF64_EHDR_SIZE = 64;
constexpr std::size_t ELF64_SHDR_SIZE = 64;
constexpr std::size_t ELF64_PHDR_SIZE = 56;
constexpr std::size_t ELF64_SYM_SIZE = 24;

// Fixed on-disk offsets of the ELF64 header fields we consume.
constexpr std::size_t EHDR_IDENT = 0;
constexpr std::size_t EHDR_MACHINE = 18;
constexpr std::size_t EHDR_PHOFF = 32;
constexpr std::size_t EHDR_SHOFF = 40;
constexpr std::size_t EHDR_FLAGS = 48;
constexpr std::size_t EHDR_EHSIZE = 52;
constexpr std::size_t EHDR_PHENTSIZE = 54;
constexpr std::size_t EHDR_PHNUM = 56;
constexpr std::size_t EHDR_SHENTSIZE = 58;
constexpr std::size_t EHDR_SHNUM = 60;
constexpr std::size_t EHDR_SHSTRNDX = 62;

// ELF64 section header field offsets.
constexpr std::size_t SHDR_NAME = 0;
constexpr std::size_t SHDR_TYPE = 4;
constexpr std::size_t SHDR_FLAGS = 8;
constexpr std::size_t SHDR_ADDR = 16;
constexpr std::size_t SHDR_OFFSET = 24;
constexpr std::size_t SHDR_SIZE = 32;
constexpr std::size_t SHDR_LINK = 40;
constexpr std::size_t SHDR_INFO = 44;
constexpr std::size_t SHDR_ADDRALIGN = 48;
constexpr std::size_t SHDR_ENTSIZE = 56;

// ELF64 program header field offsets.
constexpr std::size_t PHDR_TYPE = 0;
constexpr std::size_t PHDR_FLAGS = 4;
constexpr std::size_t PHDR_OFFSET = 8;
constexpr std::size_t PHDR_VADDR = 16;
constexpr std::size_t PHDR_PADDR = 24;
constexpr std::size_t PHDR_FILESZ = 32;
constexpr std::size_t PHDR_MEMSZ = 40;
constexpr std::size_t PHDR_ALIGN = 48;

// ELF64 symbol entry field offsets.
constexpr std::size_t SYM_SHNDX = 6;

struct SectionHeader {
  std::uint32_t sh_name = 0;
  std::uint32_t sh_type = 0;
  std::uint64_t sh_flags = 0;
  std::uint64_t sh_addr = 0;
  std::uint64_t sh_offset = 0;
  std::uint64_t sh_size = 0;
  std::uint32_t sh_link = 0;
  std::uint32_t sh_info = 0;
  std::uint64_t sh_addralign = 0;
  std::uint64_t sh_entsize = 0;
};

struct ProgramHeader {
  std::uint32_t p_type = 0;
  std::uint32_t p_flags = 0;
  std::uint64_t p_offset = 0;
  std::uint64_t p_vaddr = 0;
  std::uint64_t p_paddr = 0;
  std::uint64_t p_filesz = 0;
  std::uint64_t p_memsz = 0;
  std::uint64_t p_align = 0;
};

struct SymbolEntry {
  std::uint32_t st_name = 0;
  std::uint8_t st_info = 0;
  std::uint8_t st_other = 0;
  std::uint16_t st_shndx = 0;
  std::uint64_t st_value = 0;
  std::uint64_t st_size = 0;
};

bool add_would_overflow(std::uint64_t base, std::uint64_t length) {
  return length > (std::numeric_limits<std::uint64_t>::max() - base);
}

bool mul_would_overflow(std::uint64_t count, std::uint64_t unit) {
  if (count == 0 || unit == 0) {
    return false;
  }
  return count > (std::numeric_limits<std::uint64_t>::max() / unit);
}

// Bounds checked, endian aware view over a caller owned byte buffer.
class ByteView {
public:
  ByteView(const std::uint8_t* data, std::size_t size, bool little_endian)
      : data_(data), size_(size), little_endian_(little_endian) {}

  bool in_bounds(std::size_t offset, std::size_t length) const {
    return length <= size_ && offset <= (size_ - length);
  }

  const std::uint8_t* at(std::size_t offset) const { return data_ + offset; }
  std::size_t size() const { return size_; }
  bool little_endian() const { return little_endian_; }

  std::uint16_t u16(std::size_t offset) const {
    std::uint16_t raw = 0;
    if (!in_bounds(offset, sizeof(raw))) {
      return 0;
    }
    std::memcpy(&raw, data_ + offset, sizeof(raw));
    return little_endian_ ? raw : byte_swap(raw);
  }

  std::uint32_t u32(std::size_t offset) const {
    std::uint32_t raw = 0;
    if (!in_bounds(offset, sizeof(raw))) {
      return 0;
    }
    std::memcpy(&raw, data_ + offset, sizeof(raw));
    return little_endian_ ? raw : byte_swap(raw);
  }

  std::uint64_t u64(std::size_t offset) const {
    std::uint64_t raw = 0;
    if (!in_bounds(offset, sizeof(raw))) {
      return 0;
    }
    std::memcpy(&raw, data_ + offset, sizeof(raw));
    return little_endian_ ? raw : byte_swap(raw);
  }

  std::uint8_t u8(std::size_t offset) const {
    if (!in_bounds(offset, 1)) {
      return 0;
    }
    return data_[offset];
  }

private:
  static std::uint16_t byte_swap(std::uint16_t value) {
    return static_cast<std::uint16_t>(
        ((value & 0x00FFu) << 8) | ((value & 0xFF00u) >> 8));
  }

  static std::uint32_t byte_swap(std::uint32_t value) {
    return ((value & 0x000000FFu) << 24) | ((value & 0x0000FF00u) << 8) |
           ((value & 0x00FF0000u) >> 8) | ((value & 0xFF000000u) >> 24);
  }

  static std::uint64_t byte_swap(std::uint64_t value) {
    std::uint64_t result = 0;
    for (unsigned int i = 0; i < 8; ++i) {
      const std::uint64_t byte = (value >> (i * 8)) & 0xFFULL;
      result |= byte << ((7 - i) * 8);
    }
    return result;
  }

  const std::uint8_t* data_;
  std::size_t size_;
  bool little_endian_;
};

} // namespace

namespace {

// Result of a single ULEB128 decode attempt. The decoder is hardened against
// 64-bit overflow and non-canonical redundant encodings.
struct UlebResult {
  bool ok = false;
  bool overflow = false;
  bool redundant = false;
  std::uint64_t value = 0;
  std::size_t consumed = 0;
};

// Decode an unsigned LEB128 integer restricted to [begin, end).
//
// AAELF / gABI ULEB128 uses the low 7 bits of every byte; bit 7 marks a
// continuation. A canonical 64-bit value needs at most 10 bytes and the final
// byte may contribute at most 1 bit. Anything wider is an overflow; a leading
// zero byte is a redundant (non-canonical) encoding.
UlebResult decode_uleb128(const std::uint8_t* begin, const std::uint8_t* end) {
  UlebResult result;
  const std::uint8_t* cursor = begin;
  std::uint64_t value = 0;
  unsigned int shift = 0;
  constexpr unsigned int kMaxBits = 64;

  if (begin == end) {
    result.overflow = true;
    return result;
  }

  // A leading 0x80 byte cannot add data and is always redundant.
  if (*cursor == 0x80) {
    result.redundant = true;
  }

  while (cursor < end) {
    const std::uint8_t byte = *cursor++;;
    const std::uint64_t chunk = static_cast<std::uint64_t>(byte & 0x7Fu);

    if (shift >= kMaxBits) {
      result.overflow = true;
      result.consumed = static_cast<std::size_t>(cursor - begin);
      return result;
    }

    if (shift == kMaxBits - 1) {
      // The final byte may only carry the single remaining bit.
      if ((chunk & 0x7Eu) != 0) {
        result.overflow = true;
        result.consumed = static_cast<std::size_t>(cursor - begin);
        return result;
      }
    } else if ((chunk << shift) >> shift != chunk) {
      result.overflow = true;
      result.consumed = static_cast<std::size_t>(cursor - begin);
      return result;
    }

    value |= (chunk << shift);
    shift += 7;

    if ((byte & 0x80u) == 0) {
      result.value = value;
      result.ok = true;
      result.consumed = static_cast<std::size_t>(cursor - begin);
      return result;
    }
  }

  // Ran out of bytes while a continuation was still pending.
  result.overflow = true;
  result.consumed = static_cast<std::size_t>(cursor - begin);
  return result;
}

} // namespace

class Auditor {
public:
  Auditor(const std::uint8_t* data, std::size_t size, const AuditPolicy& policy)
      : data_(data), size_(size), policy_(policy) {}

  AuditReport run() {
    parse_header();
    if (report_.valid_elf64) {
      parse_program_headers();
      parse_sections();
      if (!fatal_) {
        audit_symtab_shndx();
        audit_mips_abiflags();
        audit_arm_attributes();
      }
    }
    return std::move(report_);
  }

private:
  const std::uint8_t* data_;
  std::size_t size_;
  AuditPolicy policy_;
  AuditReport report_;
  bool little_endian_ = true;
  bool fatal_ = false;
  std::vector<SectionHeader> sections_;
  std::vector<ProgramHeader> program_headers_;

  ByteView view() const { return ByteView(data_, size_, little_endian_); }

  void report(Severity severity,
              AuditFindingCode code,
              std::string message,
              std::size_t offset = 0) {
    AuditFinding finding;
    finding.severity = severity;
    finding.code = code;
    finding.message = std::move(message);
    finding.offset = offset;
    report_.findings.push_back(std::move(finding));
  }

  void fail(AuditFindingCode code, std::string message,
            std::size_t offset = 0) {
    report(Severity::Error, code, std::move(message), offset);
  }

  static bool section_in_bounds(const SectionHeader& section,
                                std::size_t buffer_size) {
    if (add_would_overflow(section.sh_offset, section.sh_size)) {
      return false;
    }
    const std::uint64_t end = section.sh_offset + section.sh_size;
    return end <= buffer_size;
  }

  void parse_header() {
    if (size_ < ELF64_EHDR_SIZE) {
      fail(AuditFindingCode::BufferTruncated,
           "input is smaller than the 64-byte ELF header");
      fatal_ = true;
      return;
    }

    static constexpr std::array<std::uint8_t, 4> kMagic = {
        0x7Fu, 'E', 'L', 'F'};
    for (std::size_t i = 0; i < kMagic.size(); ++i) {
      if (data_[EHDR_IDENT + i] != kMagic[i]) {
        fail(AuditFindingCode::InvalidMagic, "ELF magic number mismatch", i);
        fatal_ = true;
        return;
      }
    }

    const std::uint8_t ei_class = data_[4];
    if (ei_class != ELFCLASS64) {
      fail(AuditFindingCode::InvalidClass,
           "EI_CLASS is not ELFCLASS64 (32-bit objects are not supported)", 4);
      fatal_ = true;
      return;
    }

    const std::uint8_t ei_data = data_[5];
    if (ei_data == ELFDATA2LSB) {
      little_endian_ = true;
      report_.endianness = Endianness::Little;
    } else if (ei_data == ELFDATA2MSB) {
      little_endian_ = false;
      report_.endianness = Endianness::Big;
    } else {
      fail(AuditFindingCode::InvalidEndianness,
           "EI_DATA is neither ELFDATA2LSB nor ELFDATA2MSB", 5);
      fatal_ = true;
      return;
    }

    const ByteView rv = view();
    const std::uint16_t machine = rv.u16(EHDR_MACHINE);
    report_.e_machine = machine;
    switch (machine) {
      case EM_MIPS:
        report_.machine = MachineType::Mips;
        break;
      case EM_ARM:
        report_.machine = MachineType::Arm32;
        break;
      case EM_AARCH64:
        report_.machine = MachineType::AArch64;
        break;
      default:
        fail(AuditFindingCode::UnsupportedMachine,
             "e_machine is not EM_MIPS, EM_ARM or EM_AARCH64", EHDR_MACHINE);
        fatal_ = true;
        return;
    }

    const std::uint16_t ehsize = rv.u16(EHDR_EHSIZE);
    if (ehsize != ELF64_EHDR_SIZE) {
      fail(AuditFindingCode::HeaderOverflow,
           "e_ehsize is not 64 for an ELF64 object", EHDR_EHSIZE);
      fatal_ = true;
      return;
    }

    report_.e_flags = rv.u32(EHDR_FLAGS);
    report_.valid_elf64 = true;
  }

  void parse_program_headers() {
    const ByteView rv = view();
    const std::uint64_t phoff = rv.u64(EHDR_PHOFF);
    const std::uint16_t phentsize = rv.u16(EHDR_PHENTSIZE);
    const std::uint16_t phnum = rv.u16(EHDR_PHNUM);

    if (phoff == 0 || phnum == 0) {
      return;
    }

    if (phentsize != ELF64_PHDR_SIZE) {
      fail(AuditFindingCode::ProgramHeaderOverflow,
           "e_phentsize is not 56 for an ELF64 object", EHDR_PHENTSIZE);
      return;
    }

    if (mul_would_overflow(phnum, ELF64_PHDR_SIZE) ||
        add_would_overflow(phoff, static_cast<std::uint64_t>(phnum) *
                                      ELF64_PHDR_SIZE)) {
      fail(AuditFindingCode::ProgramHeaderOverflow,
           "program header table extends past 64-bit address space");
      return;
    }

    const std::uint64_t table_bytes =
        static_cast<std::uint64_t>(phnum) * ELF64_PHDR_SIZE;
    if (!rv.in_bounds(static_cast<std::size_t>(phoff),
                      static_cast<std::size_t>(table_bytes))) {
      fail(AuditFindingCode::ProgramHeaderOverflow,
           "program header table is truncated by the input buffer");
      return;
    }

    program_headers_.reserve(phnum);
    for (std::uint16_t i = 0; i < phnum; ++i) {
      const std::size_t base =
          static_cast<std::size_t>(phoff) +
          static_cast<std::size_t>(i) * ELF64_PHDR_SIZE;
      ProgramHeader phdr;
      phdr.p_type = rv.u32(base + PHDR_TYPE);
      phdr.p_flags = rv.u32(base + PHDR_FLAGS);
      phdr.p_offset = rv.u64(base + PHDR_OFFSET);
      phdr.p_vaddr = rv.u64(base + PHDR_VADDR);
      phdr.p_paddr = rv.u64(base + PHDR_PADDR);
      phdr.p_filesz = rv.u64(base + PHDR_FILESZ);
      phdr.p_memsz = rv.u64(base + PHDR_MEMSZ);
      phdr.p_align = rv.u64(base + PHDR_ALIGN);
      program_headers_.push_back(phdr);
    }
  }

  SectionHeader read_section_header(const ByteView& rv, std::size_t base) const {
    SectionHeader shdr;
    shdr.sh_name = rv.u32(base + SHDR_NAME);
    shdr.sh_type = rv.u32(base + SHDR_TYPE);
    shdr.sh_flags = rv.u64(base + SHDR_FLAGS);
    shdr.sh_addr = rv.u64(base + SHDR_ADDR);
    shdr.sh_offset = rv.u64(base + SHDR_OFFSET);
    shdr.sh_size = rv.u64(base + SHDR_SIZE);
    shdr.sh_link = rv.u32(base + SHDR_LINK);
    shdr.sh_info = rv.u32(base + SHDR_INFO);
    shdr.sh_addralign = rv.u64(base + SHDR_ADDRALIGN);
    shdr.sh_entsize = rv.u64(base + SHDR_ENTSIZE);
    return shdr;
  }

  void parse_sections() {
    const ByteView rv = view();
    const std::uint64_t shoff = rv.u64(EHDR_SHOFF);
    const std::uint16_t shentsize = rv.u16(EHDR_SHENTSIZE);
    const std::uint16_t raw_shnum = rv.u16(EHDR_SHNUM);
    const std::uint16_t raw_shstrndx = rv.u16(EHDR_SHSTRNDX);

    if (shoff == 0) {
      if (raw_shnum != 0) {
        fail(AuditFindingCode::SectionTableTruncated,
             "e_shoff is zero but e_shnum claims sections exist");
      }
      return;
    }

    if (shentsize != ELF64_SHDR_SIZE) {
      fail(AuditFindingCode::SectionTableTruncated,
           "e_shentsize is not 64 for an ELF64 object", EHDR_SHENTSIZE);
      fatal_ = true;
      return;
    }

    if (!rv.in_bounds(static_cast<std::size_t>(shoff), ELF64_SHDR_SIZE)) {
      fail(AuditFindingCode::SectionTableTruncated,
           "section header table is truncated by the input buffer");
      fatal_ = true;
      return;
    }

    const SectionHeader null_section =
        read_section_header(rv, static_cast<std::size_t>(shoff));

    std::uint32_t real_shnum = raw_shnum;
    if (raw_shnum == 0) {
      // gABI extended numbering: the real count lives in shdr[0].sh_size.
      if (null_section.sh_type != SHT_NULL) {
        fail(AuditFindingCode::BadNullSection,
             "e_shnum == 0 requires shdr[0].sh_type == SHT_NULL");
        fatal_ = true;
        return;
      }
      if (null_section.sh_size == 0 ||
          null_section.sh_size >
              static_cast<std::uint64_t>(
                  std::numeric_limits<std::uint32_t>::max())) {
        fail(AuditFindingCode::SectionCountExceedsPolicy,
             "extended section count in shdr[0].sh_size is invalid");
        fatal_ = true;
        return;
      }
      real_shnum = static_cast<std::uint32_t>(null_section.sh_size);
      report_.used_extended_shnum = true;
    } else if (null_section.sh_type != SHT_NULL) {
      fail(AuditFindingCode::BadNullSection,
           "shdr[0].sh_type must be SHT_NULL");
      fatal_ = true;
      return;
    }

    if (real_shnum == 0) {
      fail(AuditFindingCode::BadNullSection,
           "section table exists but real section count is zero");
      fatal_ = true;
      return;
    }

    if (static_cast<std::uint64_t>(real_shnum) > policy_.max_sections) {
      fail(AuditFindingCode::SectionCountExceedsPolicy,
           "real section count exceeds the configured policy cap");
      fatal_ = true;
      return;
    }

    if (mul_would_overflow(real_shnum, ELF64_SHDR_SIZE) ||
        add_would_overflow(shoff, static_cast<std::uint64_t>(real_shnum) *
                                      ELF64_SHDR_SIZE)) {
      fail(AuditFindingCode::SectionTableTruncated,
           "section header table extends past 64-bit address space");
      fatal_ = true;
      return;
    }

    const std::uint64_t table_bytes =
        static_cast<std::uint64_t>(real_shnum) * ELF64_SHDR_SIZE;
    if (!rv.in_bounds(static_cast<std::size_t>(shoff),
                      static_cast<std::size_t>(table_bytes))) {
      fail(AuditFindingCode::SectionTableTruncated,
           "full section header table is truncated by the input buffer");
      fatal_ = true;
      return;
    }

    sections_.reserve(real_shnum);
    for (std::uint32_t i = 0; i < real_shnum; ++i) {
      const std::size_t base =
          static_cast<std::size_t>(shoff) +
          static_cast<std::size_t>(i) * ELF64_SHDR_SIZE;
      sections_.push_back(read_section_header(rv, base));
    }

    // Extended section name string table index.
    std::uint32_t real_shstrndx = raw_shstrndx;
    if (raw_shstrndx == SHN_XINDEX) {
      real_shstrndx = null_section.sh_link;
      report_.used_extended_shstrndx = true;
    }

    if (real_shstrndx == SHN_UNDEF) {
      report_.real_shstrndx = 0;
    } else {
      if (real_shstrndx < 1 || real_shstrndx >= real_shnum) {
        fail(AuditFindingCode::ShstrxindexInvalid,
             "section name string table index is outside [1, real_shnum)");
      } else if (sections_[real_shstrndx].sh_type != SHT_STRTAB) {
        fail(AuditFindingCode::ShstrxindexInvalid,
             "section name string table index does not point at SHT_STRTAB");
      }
      report_.real_shstrndx = real_shstrndx;
    }

    report_.real_shnum = real_shnum;

    // Validate every section payload against the physical buffer so later
    // audits can index section bytes without re-checking each time.
    for (std::uint32_t i = 0; i < real_shnum; ++i) {
      const SectionHeader& shdr = sections_[i];
      if (shdr.sh_type == SHT_NULL) {
        continue;
      }
      // SHT_NOBITS occupies no space in the file; sh_offset is conceptual.
      if (shdr.sh_type == SHT_NOBITS) {
        continue;
      }
      if (shdr.sh_size == 0) {
        continue;
      }
      if (!section_in_bounds(shdr, size_)) {
        fail(AuditFindingCode::SectionOverflow,
             "section " + std::to_string(i) +
                 " payload extends outside the input buffer");
      }
    }
  }
  bool is_symbol_table(std::uint32_t type) const {
    return type == SHT_SYMTAB || type == SHT_DYNSYM;
  }

  void audit_symtab_shndx() {
    // Map each SHT_SYMTAB_SHNDX section to the symbol table named by sh_link
    // and ensure no symbol table is referenced by more than one xindex table.
    std::vector<std::int32_t> xndx_for_sym(sections_.size(), -1);
    for (std::uint32_t i = 0; i < sections_.size(); ++i) {
      const SectionHeader& xndx = sections_[i];
      if (xndx.sh_type != SHT_SYMTAB_SHNDX) {
        continue;
      }

      if (xndx.sh_entsize != 4) {
        fail(AuditFindingCode::SymtabShndxBadEntsize,
             "SHT_SYMTAB_SHNDX section " + std::to_string(i) +
                 " must use sh_entsize == 4");
      }

      const std::uint32_t link = xndx.sh_link;
      if (link == 0 || link >= sections_.size() ||
          !is_symbol_table(sections_[link].sh_type)) {
        fail(AuditFindingCode::SymtabShndxDesync,
             "SHT_SYMTAB_SHNDX section " + std::to_string(i) +
                 " sh_link does not reference a symbol table");
        continue;
      }

      if (xndx_for_sym[link] != -1) {
        fail(AuditFindingCode::SymtabShndxMultiple,
             "symbol table section " + std::to_string(link) +
                 " is bound to more than one SHT_SYMTAB_SHNDX section");
        continue;
      }
      xndx_for_sym[link] = static_cast<std::int32_t>(i);
    }

    const ByteView rv = view();
    for (std::uint32_t sym_index = 0; sym_index < sections_.size();
         ++sym_index) {
      const SectionHeader& symtab = sections_[sym_index];
      if (!is_symbol_table(symtab.sh_type)) {
        continue;
      }

      if (symtab.sh_entsize != ELF64_SYM_SIZE) {
        fail(AuditFindingCode::SymtabShndxDesync,
             "symbol table section " + std::to_string(sym_index) +
                 " must use sh_entsize == 24");
        continue;
      }

      if (symtab.sh_size % ELF64_SYM_SIZE != 0) {
        fail(AuditFindingCode::SymtabShndxDesync,
             "symbol table section " + std::to_string(sym_index) +
                 " size is not a multiple of Elf64_Sym");
        continue;
      }

      const std::uint64_t symbol_count = symtab.sh_size / ELF64_SYM_SIZE;
      if (!section_in_bounds(symtab, size_)) {
        continue; // already reported as SectionOverflow
      }

      const std::int32_t xndx_index = xndx_for_sym[sym_index];
      const SectionHeader* xndx = nullptr;
      if (xndx_index >= 0) {
        xndx = &sections_[static_cast<std::size_t>(xndx_index)];
      }

      if (xndx != nullptr) {
        if (!section_in_bounds(*xndx, size_)) {
          xndx = nullptr;
        } else {
          const std::uint64_t xndx_count = xndx->sh_size / 4;
          if (xndx->sh_size % 4 != 0 || xndx_count != symbol_count) {
            fail(AuditFindingCode::SymtabShndxCountMismatch,
                 "SHT_SYMTAB_SHNDX entry count does not match the symbol "
                 "table entry count");
          }
        }
      }

      for (std::uint64_t slot = 0; slot < symbol_count; ++slot) {
        const std::size_t sym_base =
            static_cast<std::size_t>(symtab.sh_offset) +
            static_cast<std::size_t>(slot) * ELF64_SYM_SIZE;
        const std::uint16_t st_shndx = rv.u16(sym_base + SYM_SHNDX);

        if (st_shndx == SHN_XINDEX) {
          if (xndx == nullptr) {
            fail(AuditFindingCode::SymtabShndxMissing,
                 "symbol " + std::to_string(slot) +
                     " uses SHN_XINDEX but no SHT_SYMTAB_SHNDX is bound");
            continue;
          }

          const std::size_t xndx_base =
              static_cast<std::size_t>(xndx->sh_offset) +
              static_cast<std::size_t>(slot) * 4u;
          if (!rv.in_bounds(xndx_base, 4)) {
            fail(AuditFindingCode::SymtabShndxOutOfBounds,
                 "SHT_SYMTAB_SHNDX slot " + std::to_string(slot) +
                     " is outside its section payload");
            continue;
          }

          const std::uint32_t extended = rv.u32(xndx_base);
          if (extended < SHN_LORESERVE || extended >= report_.real_shnum) {
            fail(AuditFindingCode::SymtabShndxOutOfBounds,
                 "SHT_SYMTAB_SHNDX slot " + std::to_string(slot) +
                     " value " + std::to_string(extended) +
                     " is outside [SHN_LORESERVE, real_shnum)");
          }
        } else if (xndx != nullptr) {
          const std::size_t xndx_base =
              static_cast<std::size_t>(xndx->sh_offset) +
              static_cast<std::size_t>(slot) * 4u;
          if (rv.in_bounds(xndx_base, 4)) {
            const std::uint32_t extended = rv.u32(xndx_base);
            if (extended != 0) {
              fail(AuditFindingCode::SymtabShndxDesync,
                   "SHT_SYMTAB_SHNDX slot " + std::to_string(slot) +
                       " must be zero for a symbol whose st_shndx is not "
                       "SHN_XINDEX");
            }
          }
        }
      }
    }
  }
  // Mapping between the EF_MIPS_ARCH nibble of e_flags and the isa_level
  // stored inside .MIPS.abiflags.
  static bool mips_arch_matches_isa(std::uint32_t e_flags,
                                    std::uint8_t isa_level) {
    const std::uint32_t arch = e_flags & EF_MIPS_ARCH;
    std::uint8_t expected = 0;
    switch (arch) {
      case EF_MIPS_ARCH_1:
        expected = 1;
        break;
      case EF_MIPS_ARCH_2:
        expected = 2;
        break;
      case EF_MIPS_ARCH_3:
        expected = 3;
        break;
      case EF_MIPS_ARCH_4:
        expected = 4;
        break;
      case EF_MIPS_ARCH_5:
        expected = 5;
        break;
      case EF_MIPS_ARCH_32:
        expected = 32;
        break;
      case EF_MIPS_ARCH_64:
        expected = 64;
        break;
      case EF_MIPS_ARCH_32R2:
        expected = 33;
        break;
      case EF_MIPS_ARCH_64R2:
        expected = 65;
        break;
      case EF_MIPS_ARCH_32R6:
        expected = 32; // R6 keeps isa_level 32, revision distinguishes it
        break;
      case EF_MIPS_ARCH_64R6:
        expected = 64;
        break;
      default:
        return false;
    }
    return expected == isa_level;
  }

  static bool mips_isa_level_supported(std::uint8_t isa_level) {
    switch (isa_level) {
      case 1:
      case 2:
      case 3:
      case 4:
      case 5:
      case 32:
      case 33:
      case 64:
      case 65:
        return true;
      default:
        return false;
    }
  }

  void audit_mips_abiflags() {
    if (report_.machine != MachineType::Mips) {
      return;
    }

    const ProgramHeader* abi_phdr = nullptr;
    for (const ProgramHeader& phdr : program_headers_) {
      if (phdr.p_type == PT_MIPS_ABIFLAGS) {
        abi_phdr = &phdr;
        break;
      }
    }

    std::int32_t abi_section_index = -1;
    for (std::uint32_t i = 0; i < sections_.size(); ++i) {
      if (sections_[i].sh_type == SHT_MIPS_ABIFLAGS) {
        if (abi_section_index != -1) {
          fail(AuditFindingCode::MipsAbiflagsInvalid,
               "multiple SHT_MIPS_ABIFLAGS sections are present");
          return;
        }
        abi_section_index = static_cast<std::int32_t>(i);
      }
    }

    if (abi_section_index < 0 && abi_phdr == nullptr) {
      // MIPS64 admission requires an authoritative ABI declaration.
      fail(AuditFindingCode::MipsAbiflagsMissing,
           "MIPS64 object provides neither .MIPS.abiflags nor "
           "PT_MIPS_ABIFLAGS");
      return;
    }

    if (abi_section_index < 0) {
      fail(AuditFindingCode::MipsAbiflagsMissing,
           "PT_MIPS_ABIFLAGS exists without a matching SHT_MIPS_ABIFLAGS "
           "section");
      return;
    }

    const SectionHeader& abi_section =
        sections_[static_cast<std::size_t>(abi_section_index)];

    if (abi_section.sh_size != PT_MIPS_ABIFLAGS_SIZE) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           ".MIPS.abiflags must be exactly 24 bytes, got " +
               std::to_string(abi_section.sh_size));
      return;
    }

    if (abi_section.sh_addralign != 8) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           ".MIPS.abiflags sh_addralign must be 8");
    }

    if ((abi_section.sh_flags & (SHF_WRITE | SHF_EXECINSTR)) != 0) {
      fail(AuditFindingCode::MipsAbiflagsPermViolation,
           ".MIPS.abiflags must not be writable or executable");
    }

    if (abi_phdr != nullptr) {
      if (abi_phdr->p_offset != abi_section.sh_offset ||
          abi_phdr->p_filesz != abi_section.sh_size) {
        fail(AuditFindingCode::MipsAbiflagsPermViolation,
             "PT_MIPS_ABIFLAGS offset/size does not match the "
             ".MIPS.abiflags section");
      }
      if ((abi_phdr->p_flags & ~PF_R) != 0 ||
          (abi_phdr->p_flags & PF_R) == 0) {
        fail(AuditFindingCode::MipsAbiflagsPermViolation,
             "PT_MIPS_ABIFLAGS must carry exactly PF_R");
      }
    }

    if (!section_in_bounds(abi_section, size_)) {
      return; // SectionOverflow already reported
    }

    const ByteView rv = view();
    const std::size_t base = static_cast<std::size_t>(abi_section.sh_offset);
    MipsAbiflagsInfo info;
    info.present = true;
    info.version = rv.u16(base + 0);
    info.isa_level = rv.u8(base + 2);
    info.isa_rev = rv.u8(base + 3);
    info.gpr_size = rv.u8(base + 4);
    info.cpr1_size = rv.u8(base + 5);
    info.cpr2_size = rv.u8(base + 6);
    info.fp_abi = rv.u8(base + 7);
    info.isa_ext = rv.u32(base + 8);
    info.ases = rv.u32(base + 12);
    info.flags1 = rv.u32(base + 16);
    info.flags2 = rv.u32(base + 20);
    report_.mips_abiflags = info;

    if (info.version != 0) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           ".MIPS.abiflags version must be 0, got " +
               std::to_string(info.version));
    }
    if (info.flags2 != 0) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           ".MIPS.abiflags flags2 must be zero, got " +
               std::to_string(info.flags2));
    }
    if (info.gpr_size != AFL_REG_64) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           "MIPS64 object must declare gpr_size == AFL_REG_64 (2), got " +
               std::to_string(info.gpr_size));
    }
    if (!mips_isa_level_supported(info.isa_level)) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           "unknown MIPS isa_level " + std::to_string(info.isa_level));
    } else if (!mips_arch_matches_isa(report_.e_flags, info.isa_level)) {
      fail(AuditFindingCode::MipsAbiHeaderConflict,
           ".MIPS.abiflags isa_level " + std::to_string(info.isa_level) +
               " conflicts with EF_MIPS_ARCH in e_flags 0x" +
               std::to_string(report_.e_flags & EF_MIPS_ARCH));
    }
    if (info.fp_abi > 7) {
      fail(AuditFindingCode::MipsAbiflagsInvalid,
           "fp_abi must be in 0..7, got " + std::to_string(info.fp_abi));
    } else {
      // 0 = soft float; 3..7 are legacy / non-canonical hard float ABIs.
      const bool soft_float = info.fp_abi == 0;
      const bool legacy = info.fp_abi >= 3;
      if ((soft_float && policy_.forbid_soft_float_abi) ||
          (legacy && policy_.forbid_legacy_float_abi)) {
        fail(AuditFindingCode::MipsAbiflagsInvalid,
             "fp_abi " + std::to_string(info.fp_abi) +
                 " is forbidden by the floating point ABI policy");
      }
    }
  }
  static bool arm_tag_is_string(std::uint32_t tag) {
    switch (tag) {
      case TAG_CPU_RAW_NAME:
      case TAG_CPU_NAME:
      case TAG_COMPATIBILITY:
      case TAG_ALSO_COMPATIBLE_WITH:
      case TAG_CONFORMANCE:
        return true;
      default:
        return false;
    }
  }

  static bool arm_tag_is_known(std::uint32_t tag) {
    switch (tag) {
      case 4:
      case 5:
      case 6:
      case 7:
      case 8:
      case 9:
      case 10:
      case 11:
      case 12:
      case 13:
      case 14:
      case 15:
      case 16:
      case 17:
      case 18:
      case 19:
      case 20:
      case 21:
      case 22:
      case 23:
      case 24:
      case 25:
      case 26:
      case 27:
      case 28:
      case 29:
      case 30:
      case 32:
      case 34:
      case 36:
      case 38:
      case 42:
      case 44:
      case 46:
      case 48:
      case 50:
      case 52:
      case 54:
      case 56:
      case 58:
      case 60:
      case 62:
      case 64:
      case 65:
      case 66:
      case 67:
      case 68:
      case 70:
        return true;
      default:
        return false;
    }
  }

  // Read a NUL terminated string inside [begin, end). Returns false and leaves
  // out_len untouched when no terminator is present.
  static bool read_nul_string(const std::uint8_t* begin,
                              const std::uint8_t* end,
                              std::string* out,
                              std::size_t* out_len) {
    const std::uint8_t* nul = begin;
    while (nul < end && *nul != 0) {
      ++nul;
    }
    if (nul >= end) {
      return false;
    }
    out->assign(reinterpret_cast<const char*>(begin),
                static_cast<std::size_t>(nul - begin));
    *out_len = static_cast<std::size_t>(nul - begin) + 1;
    return true;
  }

  // Parse the attribute stream of one Tag_File sub-section.
  bool parse_aeabi_file_attributes(const std::uint8_t* begin,
                                   const std::uint8_t* end) {
    const std::uint8_t* cursor = begin;
    std::unordered_map<std::uint32_t, std::uint64_t> numeric_seen;

    while (cursor < end) {
      const UlebResult tag_result = decode_uleb128(cursor, end);
      if (!tag_result.ok) {
        fail(AuditFindingCode::ArmAttrUlebOverflow,
             "ULEB128 attribute tag overflows or is truncated");
        return false;
      }
      if (tag_result.redundant) {
        fail(AuditFindingCode::ArmAttrUlebRedundant,
             "non-canonical redundant ULEB128 attribute tag encoding");
        return false;
      }
      cursor += tag_result.consumed;
      const std::uint32_t tag =
          static_cast<std::uint32_t>(tag_result.value);

      if (!arm_tag_is_known(tag)) {
        fail(AuditFindingCode::ArmAttrUnknownTag,
             "unknown ARM attribute tag " + std::to_string(tag) +
                 " prevents safe stream resynchronization");
        return false;
      }

      ArmAttribute attribute;
      attribute.tag = tag;

      if (arm_tag_is_string(tag)) {
        std::string value;
        std::size_t length = 0;
        if (!read_nul_string(cursor, end, &value, &length)) {
          fail(AuditFindingCode::ArmAttrStringOverflow,
               "string attribute " + std::to_string(tag) +
                   " is missing its NUL terminator");
          return false;
        }
        cursor += length;
        attribute.is_string = true;
        attribute.string_value = std::move(value);
      } else {
        const UlebResult value_result = decode_uleb128(cursor, end);
        if (!value_result.ok) {
          fail(AuditFindingCode::ArmAttrUlebOverflow,
               "ULEB128 value for tag " + std::to_string(tag) +
                   " overflows or is truncated");
          return false;
        }
        if (value_result.redundant) {
          fail(AuditFindingCode::ArmAttrUlebRedundant,
               "non-canonical redundant ULEB128 value encoding for tag " +
                   std::to_string(tag));
          return false;
        }
        cursor += value_result.consumed;
        attribute.is_string = false;
        attribute.numeric_value = value_result.value;

        const auto previous = numeric_seen.find(tag);
        if (previous != numeric_seen.end()) {
          if (previous->second != value_result.value) {
            fail(AuditFindingCode::ArmAttrDuplicateConflict,
                 "conflicting duplicate value for attribute tag " +
                     std::to_string(tag));
            return false;
          }
          if (policy_.reject_benign_duplicates) {
            report(Severity::Warning,
                   AuditFindingCode::ArmAttrDuplicateConflict,
                   "duplicate attribute tag " + std::to_string(tag) +
                       " repeats the same value");
          }
        } else {
          numeric_seen.emplace(tag, value_result.value);
        }

        // Security baseline: 8-byte stack / public interface alignment must
        // be preserved and unaligned access must not be advertised.
        if (tag == TAG_ABI_ALIGN_PRESERVED ||
            tag == TAG_ABI_ALIGN_NEEDED) {
          const bool violation =
              (tag == TAG_ABI_ALIGN_PRESERVED &&
               policy_.require_stack_alignment_preserved &&
               value_result.value == 0) ||
              (tag == TAG_ABI_ALIGN_NEEDED &&
               policy_.reject_unaligned_access && value_result.value == 0);
          if (violation) {
            fail(AuditFindingCode::ArmAttrPolicyViolation,
                 "tag " + std::to_string(tag) +
                     " declares unaligned / non-preserved stack access, "
                     "violating the alignment baseline");
          }
        }
      }

      report_.arm_attributes.file_attributes.push_back(std::move(attribute));
    }

    return true;
  }

  // Parse sub-sections inside one "aeabi" vendor section.
  bool parse_aeabi_vendor_payload(const std::uint8_t* begin,
                                  const std::uint8_t* end) {
    const std::uint8_t* cursor = begin;

    while (cursor < end) {
      if (static_cast<std::size_t>(end - cursor) < 5) {
        fail(AuditFindingCode::ArmAttrStructureError,
             "aeabi sub-section header is truncated");
        return false;
      }

      const std::uint8_t sub_tag = *cursor;
      if (sub_tag != TAG_FILE && sub_tag != TAG_SECTION &&
          sub_tag != TAG_SYMBOL) {
        fail(AuditFindingCode::ArmAttrStructureError,
             "aeabi sub-section tag must be Tag_File (1), Tag_Section (2) or "
             "Tag_Symbol (3)");
        return false;
      }

      const ByteView rv = view();
      const std::uint32_t sub_length =
          rv.u32(static_cast<std::size_t>(cursor - data_) + 1);
      if (sub_length < 5) {
        fail(AuditFindingCode::ArmAttrStructureError,
             "aeabi sub-section length must be at least 5");
        return false;
      }

      if (sub_length > static_cast<std::uint64_t>(end - cursor)) {
        fail(AuditFindingCode::ArmAttrTailSmuggling,
             "aeabi sub-section length extends past its vendor section");
        return false;
      }

      const std::uint8_t* sub_end = cursor + sub_length;
      const std::uint8_t* payload = cursor + 5;

      if (sub_tag == TAG_SECTION || sub_tag == TAG_SYMBOL) {
        // A zero-terminated ULEB128 index list precedes the attribute stream.
        bool saw_terminator = false;
        const std::uint8_t* index_cursor = payload;
        while (index_cursor < sub_end) {
          const UlebResult index = decode_uleb128(index_cursor, sub_end);
          if (!index.ok) {
            fail(AuditFindingCode::ArmAttrUlebOverflow,
                 "ULEB128 target index list overflows or is truncated");
            return false;
          }
          if (index.redundant) {
            fail(AuditFindingCode::ArmAttrUlebRedundant,
                 "non-canonical redundant ULEB128 target index encoding");
            return false;
          }
          index_cursor += index.consumed;
          if (index.value == 0) {
            saw_terminator = true;
            payload = index_cursor;
            break;
          }
        }
        if (!saw_terminator) {
          fail(AuditFindingCode::ArmAttrStructureError,
               "Tag_Section/Tag_Symbol index list is missing its zero "
               "terminator");
          return false;
        }
      }

      if (sub_tag == TAG_FILE) {
        if (!parse_aeabi_file_attributes(payload, sub_end)) {
          return false;
        }
      } else if (payload > sub_end) {
        fail(AuditFindingCode::ArmAttrStructureError,
             "aeabi index list overruns its sub-section");
        return false;
      }

      cursor = sub_end;
    }

    return true;
  }

  void audit_arm_attributes() {
    if (report_.machine != MachineType::Arm32 &&
        report_.machine != MachineType::AArch64) {
      return;
    }

    std::int32_t attr_index = -1;
    for (std::uint32_t i = 0; i < sections_.size(); ++i) {
      if (sections_[i].sh_type == SHT_ARM_ATTRIBUTES) {
        if (attr_index != -1) {
          fail(AuditFindingCode::ArmAttrStructureError,
               "multiple SHT_ARM_ATTRIBUTES sections are present");
          return;
        }
        attr_index = static_cast<std::int32_t>(i);
      }
    }

    if (attr_index < 0) {
      return; // attributes are optional for this auditor
    }

    const SectionHeader& section =
        sections_[static_cast<std::size_t>(attr_index)];
    if (!section_in_bounds(section, size_)) {
      return; // SectionOverflow already reported
    }
    if (section.sh_size < 1) {
      fail(AuditFindingCode::ArmAttrStructureError,
           ".ARM.attributes section is empty");
      return;
    }

    report_.arm_attributes.present = true;
    const std::uint8_t* section_begin =
        data_ + static_cast<std::size_t>(section.sh_offset);
    const std::uint8_t* section_end = section_begin + section.sh_size;

    if (*section_begin != ARM_ATTR_FORMAT_VERSION) {
      fail(AuditFindingCode::ArmAttrStructureError,
           ".ARM.attributes format-version byte must be 'A' (0x41)");
      return;
    }

    const ByteView rv = view();
    const std::uint8_t* cursor = section_begin + 1;

    while (cursor < section_end) {
      // Guard both the 4-byte length and the NUL terminated vendor name.
      if (static_cast<std::size_t>(section_end - cursor) < 5) {
        // A complete vendor section was already consumed, so any remaining
        // sub-header bytes are hidden trailing content rather than a partial
        // first header.
        fail(AuditFindingCode::ArmAttrTailSmuggling,
             "residual bytes after the last complete vendor section (tail "
             "smuggling)");
        return;
      }

      const std::size_t length_offset =
          static_cast<std::size_t>(cursor - data_);
      const std::uint32_t section_length = rv.u32(length_offset);
      if (section_length < 5) {
        fail(AuditFindingCode::ArmAttrStructureError,
             "ARM vendor section_length must be at least 5");
        return;
      }

      if (section_length >
          static_cast<std::uint64_t>(section_end - cursor)) {
        fail(AuditFindingCode::ArmAttrTailSmuggling,
             "vendor section_length extends past the .ARM.attributes "
             "section boundary");
        return;
      }

      const std::uint8_t* vendor_end = cursor + section_length;
      const std::uint8_t* name_begin = cursor + 4;
      std::string vendor_name;
      std::size_t name_length = 0;
      if (!read_nul_string(name_begin, vendor_end, &vendor_name,
                           &name_length)) {
        fail(AuditFindingCode::ArmAttrStructureError,
             "vendor name is missing its NUL terminator");
        return;
      }

      const std::uint8_t* payload = name_begin + name_length;
      if (vendor_name == "aeabi") {
        if (!parse_aeabi_vendor_payload(payload, vendor_end)) {
          return;
        }
      }

      // Enforce strict consumption: zero progress would hang and trailing
      // bytes would be hidden from the security baseline.
      if (vendor_end <= cursor) {
        fail(AuditFindingCode::ArmAttrTailSmuggling,
             "zero-length vendor section would stall the parser");
        return;
      }
      if (vendor_end != cursor + section_length) {
        fail(AuditFindingCode::ArmAttrTailSmuggling,
             "vendor parser left unconsumed hidden bytes");
        return;
      }
      cursor = vendor_end;
    }

    if (cursor != section_end) {
      fail(AuditFindingCode::ArmAttrTailSmuggling,
           ".ARM.attributes contains trailing hidden bytes after the last "
           "vendor section");
    }
  }
};

AuditPolicy DefaultAuditPolicy() {
  AuditPolicy policy;
  return policy;
}

AuditPolicy PermissiveAuditPolicy() {
  AuditPolicy policy;
  policy.forbid_soft_float_abi = false;
  policy.forbid_legacy_float_abi = false;
  policy.require_stack_alignment_preserved = false;
  policy.reject_unaligned_access = false;
  policy.reject_benign_duplicates = false;
  policy.reject_unknown_tags = false;
  return policy;
}

bool AuditReport::passed() const {
  for (const AuditFinding& finding : findings) {
    if (finding.severity == Severity::Error) {
      return false;
    }
  }
  return true;
}

bool AuditReport::has_code(AuditFindingCode code) const {
  return first_of(code) != nullptr;
}

const AuditFinding* AuditReport::first_of(AuditFindingCode code) const {
  for (const AuditFinding& finding : findings) {
    if (finding.code == code) {
      return &finding;
    }
  }
  return nullptr;
}

AuditReport audit_elf64(const std::uint8_t* data,
                        std::size_t size,
                        const AuditPolicy& policy) {
  if (data == nullptr && size != 0) {
    AuditReport report;
    AuditFinding finding;
    finding.severity = Severity::Error;
    finding.code = AuditFindingCode::BufferTruncated;
    finding.message = "null input buffer with non-zero size";
    report.findings.push_back(finding);
    return report;
  }
  Auditor auditor(data, size, policy);
  return auditor.run();
}

AuditReport audit_elf64(const std::uint8_t* data, std::size_t size) {
  return audit_elf64(data, size, DefaultAuditPolicy());
}

AuditReport audit_elf64(const std::vector<std::uint8_t>& bytes,
                        const AuditPolicy& policy) {
  return audit_elf64(bytes.data(), bytes.size(), policy);
}

AuditReport audit_elf64(const std::vector<std::uint8_t>& bytes) {
  return audit_elf64(bytes.data(), bytes.size(), DefaultAuditPolicy());
}

const char* to_string(AuditFindingCode code) noexcept {
  switch (code) {
    case AuditFindingCode::None:
      return "NONE";
    case AuditFindingCode::BufferTruncated:
      return "BUFFER_TRUNCATED";
    case AuditFindingCode::InvalidMagic:
      return "INVALID_MAGIC";
    case AuditFindingCode::InvalidClass:
      return "INVALID_CLASS";
    case AuditFindingCode::InvalidEndianness:
      return "INVALID_ENDIANNESS";
    case AuditFindingCode::UnsupportedMachine:
      return "UNSUPPORTED_MACHINE";
    case AuditFindingCode::HeaderOverflow:
      return "HEADER_OVERFLOW";
    case AuditFindingCode::SectionTableTruncated:
      return "SECTION_TABLE_TRUNCATED";
    case AuditFindingCode::ProgramHeaderOverflow:
      return "PROGRAM_HEADER_OVERFLOW";
    case AuditFindingCode::SectionOverflow:
      return "SECTION_OVERFLOW";
    case AuditFindingCode::SectionCountExceedsPolicy:
      return "SECTION_COUNT_EXCEEDS_POLICY";
    case AuditFindingCode::BadNullSection:
      return "BAD_NULL_SECTION";
    case AuditFindingCode::ShstrxindexInvalid:
      return "SHSTRXINDEX_INVALID";
    case AuditFindingCode::SymtabShndxBadEntsize:
      return "SYMTAB_SHNDX_BAD_ENTSIZE";
    case AuditFindingCode::SymtabShndxCountMismatch:
      return "SYMTAB_SHNDX_COUNT_MISMATCH";
    case AuditFindingCode::SymtabShndxMultiple:
      return "SYMTAB_SHNDX_MULTIPLE";
    case AuditFindingCode::SymtabShndxMissing:
      return "SYMTAB_SHNDX_MISSING";
    case AuditFindingCode::SymtabShndxOutOfBounds:
      return "SYMTAB_SHNDX_OUT_OF_BOUNDS";
    case AuditFindingCode::SymtabShndxDesync:
      return "SYMTAB_SHNDX_DESYNC";
    case AuditFindingCode::MipsAbiflagsMissing:
      return "MIPS_ABIFLAGS_MISSING";
    case AuditFindingCode::MipsAbiflagsInvalid:
      return "MIPS_ABIFLAGS_INVALID";
    case AuditFindingCode::MipsAbiHeaderConflict:
      return "MIPS_ABI_HEADER_CONFLICT";
    case AuditFindingCode::MipsAbiflagsPermViolation:
      return "MIPS_ABIFLAGS_PERM_VIOLATION";
    case AuditFindingCode::ArmAttrStructureError:
      return "ARM_ATTR_STRUCTURE_ERROR";
    case AuditFindingCode::ArmAttrTailSmuggling:
      return "ARM_ATTR_TAIL_SMUGGLING";
    case AuditFindingCode::ArmAttrUlebOverflow:
      return "ARM_ATTR_ULEB_OVERFLOW";
    case AuditFindingCode::ArmAttrUlebRedundant:
      return "ARM_ATTR_ULEB_REDUNDANT";
    case AuditFindingCode::ArmAttrUnknownTag:
      return "ARM_ATTR_UNKNOWN_TAG";
    case AuditFindingCode::ArmAttrDuplicateConflict:
      return "ARM_ATTR_DUPLICATE_CONFLICT";
    case AuditFindingCode::ArmAttrPolicyViolation:
      return "ARM_ATTR_POLICY_VIOLATION";
    case AuditFindingCode::ArmAttrStringOverflow:
      return "ARM_ATTR_STRING_OVERFLOW";
  }
  return "UNKNOWN";
}

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::Note:
      return "NOTE";
    case Severity::Warning:
      return "WARNING";
    case Severity::Error:
      return "ERROR";
  }
  return "UNKNOWN";
}

const char* to_string(MachineType machine) noexcept {
  switch (machine) {
    case MachineType::Unknown:
      return "unknown";
    case MachineType::Mips:
      return "MIPS";
    case MachineType::Arm32:
      return "ARM";
    case MachineType::AArch64:
      return "AArch64";
  }
  return "unknown";
}

const char* to_string(Endianness endianness) noexcept {
  switch (endianness) {
    case Endianness::Little:
      return "little";
    case Endianness::Big:
      return "big";
  }
  return "unknown";
}

} // namespace elfaudit
