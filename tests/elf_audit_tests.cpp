// Unit tests for the ELF64 static security auditor.
//
// The tests synthesize attacker controlled ELF64 images in memory; no external
// toolchain or third-party test framework is required.

#include "elfaudit/elf_audit.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace {

using elfaudit::AuditFindingCode;
using elfaudit::AuditPolicy;
using elfaudit::AuditReport;

// ---------------------------------------------------------------------------
// Minimal registration based test harness.
// ---------------------------------------------------------------------------

struct TestCase {
  const char* name;
  std::function<void()> fn;
};

std::vector<TestCase>& test_registry() {
  static std::vector<TestCase> registry;
  return registry;
}

#define TEST(name)                                                           \
  static void name();                                                        \
  namespace {                                                                \
  struct Registrar_##name {                                                  \
    Registrar_##name() {                                                     \
      test_registry().push_back(TestCase{#name, name});                      \
    }                                                                        \
  };                                                                         \
  static Registrar_##name registrar_##name;                                  \
  }                                                                          \
  static void name()

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #condition,         \
                   __FILE__, __LINE__);                                      \
      std::abort();                                                          \
    }                                                                        \
  } while (0)

// ---------------------------------------------------------------------------
// Endian aware byte emitters / readers.
// ---------------------------------------------------------------------------

void put_u8(std::vector<std::uint8_t>& out, std::uint8_t value) {
  out.push_back(value);
}

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t value,
             bool little_endian) {
  if (little_endian) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  } else {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t value,
             bool little_endian) {
  for (int i = 0; i < 4; ++i) {
    const int shift = little_endian ? (i * 8) : ((3 - i) * 8);
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
  }
}

void put_u64(std::vector<std::uint8_t>& out, std::uint64_t value,
             bool little_endian) {
  for (int i = 0; i < 8; ++i) {
    const int shift = little_endian ? (i * 8) : ((7 - i) * 8);
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
  }
}

void patch_u16(std::vector<std::uint8_t>& out, std::size_t offset,
               std::uint16_t value, bool little_endian) {
  if (little_endian) {
    out[offset] = static_cast<std::uint8_t>(value & 0xFFu);
    out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  } else {
    out[offset] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[offset + 1] = static_cast<std::uint8_t>(value & 0xFFu);
  }
}

void patch_u32(std::vector<std::uint8_t>& out, std::size_t offset,
               std::uint32_t value, bool little_endian) {
  for (int i = 0; i < 4; ++i) {
    const int shift = little_endian ? (i * 8) : ((3 - i) * 8);
    out[offset + static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((value >> shift) & 0xFFu);
  }
}

void patch_u64(std::vector<std::uint8_t>& out, std::size_t offset,
               std::uint64_t value, bool little_endian) {
  for (int i = 0; i < 8; ++i) {
    const int shift = little_endian ? (i * 8) : ((7 - i) * 8);
    out[offset + static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((value >> shift) & 0xFFu);
  }
}

std::uint64_t read_le_u64(const std::vector<std::uint8_t>& out,
                          std::size_t offset) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(
                 out[offset + static_cast<std::size_t>(i)])
             << (i * 8);
  }
  return value;
}

void append_uleb128(std::vector<std::uint8_t>& out, std::uint64_t value) {
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
    value >>= 7;
    if (value != 0) {
      byte |= 0x80u;
    }
    out.push_back(byte);
  } while (value != 0);
}

void append_nul_string(std::vector<std::uint8_t>& out,
                       const std::string& value) {
  out.insert(out.end(), value.begin(), value.end());
  out.push_back(0);
}

} // namespace
namespace {

struct SectionSpec {
  std::string name;
  std::uint32_t type = 0;
  std::uint64_t flags = 0;
  std::uint64_t addr = 0;
  std::vector<std::uint8_t> data;
  std::uint32_t link = 0;
  std::uint32_t info = 0;
  std::uint64_t addralign = 1;
  std::uint64_t entsize = 0;
};

struct ProgramHeaderSpec {
  std::uint32_t type = 0;
  std::uint32_t flags = 0;
  std::uint64_t offset = 0;
  std::uint64_t vaddr = 0;
  std::uint64_t paddr = 0;
  std::uint64_t filesz = 0;
  std::uint64_t memsz = 0;
  std::uint64_t align = 8;
};

// Builds a well-formed ELF64 image that tests then mutate to model attacker
// behaviour. Index 0 is the mandatory SHT_NULL section; the builder appends
// its own SHT_STRTAB section name table as the final section.
class ElfBuilder {
public:
  ElfBuilder(std::uint16_t machine, bool little_endian)
      : machine_(machine), little_endian_(little_endian) {}

  void set_e_flags(std::uint32_t flags) { e_flags_ = flags; }
  void set_force_xindex_count(bool value) { force_xindex_count_ = value; }
  void set_force_xindex_shstrndx(bool value) {
    force_xindex_shstrndx_ = value;
  }

  // Returns the section index usable in sh_link / sh_info (section 0 is the
  // implicit NULL section).
  std::size_t add_section(SectionSpec spec) {
    sections_.push_back(std::move(spec));
    return sections_.size();
  }

  void add_program_header(ProgramHeaderSpec spec) {
    phdrs_.push_back(spec);
  }

  std::vector<std::uint8_t> build() const {
    std::vector<std::uint8_t> shstrtab;
    shstrtab.push_back(0);
    std::vector<std::uint32_t> name_offsets(sections_.size(), 0);
    for (std::size_t i = 0; i < sections_.size(); ++i) {
      name_offsets[i] = static_cast<std::uint32_t>(shstrtab.size());
      shstrtab.insert(shstrtab.end(), sections_[i].name.begin(),
                      sections_[i].name.end());
      shstrtab.push_back(0);
    }

    // Logical sections: [NULL][user sections...][shstrtab].
    const std::size_t user_count = sections_.size();
    const std::size_t total_sections = user_count + 2;
    const std::size_t shstrndx = total_sections - 1;

    std::vector<std::uint64_t> payload_offsets(user_count, 0);
    std::size_t cursor = 64;
    if (!phdrs_.empty()) {
      cursor += phdrs_.size() * 56;
    }
    for (std::size_t i = 0; i < user_count; ++i) {
      cursor = align_up(cursor, 8);
      payload_offsets[i] = cursor;
      cursor += sections_[i].data.size();
    }
    cursor = align_up(cursor, 8);
    const std::size_t shoff = cursor;
    const std::size_t table_end = shoff + total_sections * 64;
    const std::size_t shstrtab_offset = align_up(table_end, 8);

    std::vector<std::uint8_t> elf;
    elf.assign(shstrtab_offset + shstrtab.size(), 0);

    elf[0] = 0x7Fu;
    elf[1] = 'E';
    elf[2] = 'L';
    elf[3] = 'F';
    elf[4] = static_cast<std::uint8_t>(elfaudit::ELFCLASS64);
    elf[5] = static_cast<std::uint8_t>(little_endian_
                                            ? elfaudit::ELFDATA2LSB
                                            : elfaudit::ELFDATA2MSB);
    elf[6] = 1;
    patch_u16(elf, 18, machine_, little_endian_);
    patch_u32(elf, 20, 1, little_endian_);
    patch_u32(elf, 48, e_flags_, little_endian_);
    patch_u16(elf, 52, 64, little_endian_);

    if (!phdrs_.empty()) {
      patch_u64(elf, 32, 64, little_endian_);
      patch_u16(elf, 54, 56, little_endian_);
      patch_u16(elf, 56, static_cast<std::uint16_t>(phdrs_.size()),
                little_endian_);
    }

    patch_u64(elf, 40, shoff, little_endian_);
    patch_u16(elf, 58, 64, little_endian_);

    const bool xindex_count =
        force_xindex_count_ || total_sections > 0xFF00u;
    const bool xindex_shstrndx = force_xindex_shstrndx_;
    patch_u16(elf, 60,
              xindex_count ? 0
                           : static_cast<std::uint16_t>(total_sections),
              little_endian_);
    patch_u16(elf, 62,
              xindex_shstrndx ? elfaudit::SHN_XINDEX
                              : static_cast<std::uint16_t>(shstrndx),
              little_endian_);

    for (std::size_t i = 0; i < phdrs_.size(); ++i) {
      write_program_header(elf, 64 + i * 56, phdrs_[i]);
    }

    for (std::size_t i = 0; i < user_count; ++i) {
      std::memcpy(elf.data() + payload_offsets[i], sections_[i].data.data(),
                  sections_[i].data.size());
    }

    for (std::size_t i = 0; i < total_sections; ++i) {
      const std::size_t base = shoff + i * 64;
      if (i == 0) {
        if (xindex_count) {
          patch_u64(elf, base + 32, total_sections, little_endian_);
        }
        if (xindex_shstrndx) {
          patch_u32(elf, base + 40, static_cast<std::uint32_t>(shstrndx),
                    little_endian_);
        }
        continue;
      }

      if (i == total_sections - 1) {
        patch_u32(elf, base + 0, 0, little_endian_);
        patch_u32(elf, base + 4, elfaudit::SHT_STRTAB, little_endian_);
        patch_u64(elf, base + 24, shstrtab_offset, little_endian_);
        patch_u64(elf, base + 32, shstrtab.size(), little_endian_);
        patch_u64(elf, base + 48, 1, little_endian_);
        continue;
      }

      const SectionSpec& spec = sections_[i - 1];
      patch_u32(elf, base + 0, name_offsets[i - 1], little_endian_);
      patch_u32(elf, base + 4, spec.type, little_endian_);
      patch_u64(elf, base + 8, spec.flags, little_endian_);
      patch_u64(elf, base + 16, spec.addr, little_endian_);
      patch_u64(elf, base + 24, payload_offsets[i - 1], little_endian_);
      patch_u64(elf, base + 32, spec.data.size(), little_endian_);
      patch_u32(elf, base + 40, spec.link, little_endian_);
      patch_u32(elf, base + 44, spec.info, little_endian_);
      patch_u64(elf, base + 48, spec.addralign, little_endian_);
      patch_u64(elf, base + 56, spec.entsize, little_endian_);
    }

    std::memcpy(elf.data() + shstrtab_offset, shstrtab.data(),
                shstrtab.size());
    return elf;
  }

private:
  std::uint16_t machine_;
  bool little_endian_;
  std::uint32_t e_flags_ = 0;
  bool force_xindex_count_ = false;
  bool force_xindex_shstrndx_ = false;
  std::vector<SectionSpec> sections_;
  std::vector<ProgramHeaderSpec> phdrs_;

  static std::size_t align_up(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
  }

  void write_program_header(std::vector<std::uint8_t>& out, std::size_t base,
                            const ProgramHeaderSpec& phdr) const {
    patch_u32(out, base + 0, phdr.type, little_endian_);
    patch_u32(out, base + 4, phdr.flags, little_endian_);
    patch_u64(out, base + 8, phdr.offset, little_endian_);
    patch_u64(out, base + 16, phdr.vaddr, little_endian_);
    patch_u64(out, base + 24, phdr.paddr, little_endian_);
    patch_u64(out, base + 32, phdr.filesz, little_endian_);
    patch_u64(out, base + 40, phdr.memsz, little_endian_);
    patch_u64(out, base + 48, phdr.align, little_endian_);
  }
};

} // namespace
namespace {

struct TestSymbol {
  std::uint32_t name = 0;
  std::uint8_t info = 0;
  std::uint8_t other = 0;
  std::uint16_t shndx = 0;
  std::uint64_t value = 0;
  std::uint64_t size = 0;
};

std::vector<std::uint8_t> make_symtab(
    const std::vector<TestSymbol>& symbols, bool little_endian) {
  std::vector<std::uint8_t> out;
  out.reserve(symbols.size() * 24);
  for (const TestSymbol& symbol : symbols) {
    put_u32(out, symbol.name, little_endian);
    put_u8(out, symbol.info);
    put_u8(out, symbol.other);
    put_u16(out, symbol.shndx, little_endian);
    put_u64(out, symbol.value, little_endian);
    put_u64(out, symbol.size, little_endian);
  }
  return out;
}

std::vector<std::uint8_t> make_xndx(
    const std::vector<std::uint32_t>& values, bool little_endian) {
  std::vector<std::uint8_t> out;
  out.reserve(values.size() * 4);
  for (std::uint32_t value : values) {
    put_u32(out, value, little_endian);
  }
  return out;
}

struct TestMipsAbiflags {
  std::uint16_t version = 0;
  std::uint8_t isa_level = 64;
  std::uint8_t isa_rev = 0;
  std::uint8_t gpr_size = elfaudit::AFL_REG_64;
  std::uint8_t cpr1_size = elfaudit::AFL_REG_64;
  std::uint8_t cpr2_size = elfaudit::AFL_REG_NONE;
  std::uint8_t fp_abi = 1;
  std::uint32_t isa_ext = 0;
  std::uint32_t ases = 0;
  std::uint32_t flags1 = 0;
  std::uint32_t flags2 = 0;
};

std::vector<std::uint8_t> make_mips_abiflags(
    const TestMipsAbiflags& abi, bool little_endian) {
  std::vector<std::uint8_t> out;
  out.reserve(24);
  put_u16(out, abi.version, little_endian);
  put_u8(out, abi.isa_level);
  put_u8(out, abi.isa_rev);
  put_u8(out, abi.gpr_size);
  put_u8(out, abi.cpr1_size);
  put_u8(out, abi.cpr2_size);
  put_u8(out, abi.fp_abi);
  put_u32(out, abi.isa_ext, little_endian);
  put_u32(out, abi.ases, little_endian);
  put_u32(out, abi.flags1, little_endian);
  put_u32(out, abi.flags2, little_endian);
  return out;
}

// Build a minimal valid .ARM.attributes payload: 'A' + aeabi vendor section
// + Tag_File sub-section with numeric and string attributes.
std::vector<std::uint8_t> make_valid_arm_attributes(bool little_endian) {
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_NAME);
  append_nul_string(file_stream, "Cortex-A53");
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  append_uleb128(file_stream, 7);
  append_uleb128(file_stream, elfaudit::TAG_ARM_ISA_USE);
  append_uleb128(file_stream, 0);
  append_uleb128(file_stream, elfaudit::TAG_THUMB_ISA_USE);
  append_uleb128(file_stream, 1);
  append_uleb128(file_stream, elfaudit::TAG_ABI_ALIGN_PRESERVED);
  append_uleb128(file_stream, 1);
  append_uleb128(file_stream, elfaudit::TAG_ABI_ALIGN_NEEDED);
  append_uleb128(file_stream, 1);
  append_uleb128(file_stream, elfaudit::TAG_CONFORMANCE);
  append_nul_string(file_stream, "2.10");

  std::vector<std::uint8_t> subsection;
  subsection.push_back(elfaudit::TAG_FILE);
  put_u32(subsection, static_cast<std::uint32_t>(file_stream.size() + 5),
          little_endian);
  subsection.insert(subsection.end(), file_stream.begin(), file_stream.end());

  std::vector<std::uint8_t> vendor;
  append_nul_string(vendor, "aeabi");
  vendor.insert(vendor.end(), subsection.begin(), subsection.end());

  std::vector<std::uint8_t> out;
  out.push_back(elfaudit::ARM_ATTR_FORMAT_VERSION);
  put_u32(out, static_cast<std::uint32_t>(vendor.size() + 4),
          little_endian);
  out.insert(out.end(), vendor.begin(), vendor.end());
  return out;
}

std::vector<std::uint8_t> wrap_aeabi_file(
    const std::vector<std::uint8_t>& file_stream, bool little_endian) {
  std::vector<std::uint8_t> subsection;
  subsection.push_back(elfaudit::TAG_FILE);
  put_u32(subsection, static_cast<std::uint32_t>(file_stream.size() + 5),
          little_endian);
  subsection.insert(subsection.end(), file_stream.begin(), file_stream.end());

  std::vector<std::uint8_t> vendor;
  append_nul_string(vendor, "aeabi");
  vendor.insert(vendor.end(), subsection.begin(), subsection.end());

  std::vector<std::uint8_t> payload;
  payload.push_back(elfaudit::ARM_ATTR_FORMAT_VERSION);
  put_u32(payload, static_cast<std::uint32_t>(vendor.size() + 4),
          little_endian);
  payload.insert(payload.end(), vendor.begin(), vendor.end());
  return payload;
}

const AuditReport& require_pass(const AuditReport& report) {
  if (!report.passed()) {
    for (const auto& finding : report.findings) {
      std::fprintf(stderr, "unexpected finding [%s] %s\n",
                   elfaudit::to_string(finding.code),
                   finding.message.c_str());
    }
  }
  CHECK(report.passed());
  return report;
}

void require_code(const AuditReport& report, AuditFindingCode code) {
  if (!report.has_code(code)) {
    std::fprintf(stderr, "expected finding %s, got:\n",
                 elfaudit::to_string(code));
    for (const auto& finding : report.findings) {
      std::fprintf(stderr, "  [%s] %s\n", elfaudit::to_string(finding.code),
                   finding.message.c_str());
    }
  }
  CHECK(report.has_code(code));
  CHECK(!report.passed());
}

} // namespace
// ---------------------------------------------------------------------------
// Structural / header tests.
// ---------------------------------------------------------------------------

TEST(RejectsTruncatedBuffer) {
  std::vector<std::uint8_t> tiny = {0x7Fu, 'E', 'L', 'F'};
  require_code(elfaudit::audit_elf64(tiny),
               AuditFindingCode::BufferTruncated);
}

TEST(RejectsBadMagic) {
  ElfBuilder builder(elfaudit::EM_AARCH64, true);
  std::vector<std::uint8_t> elf = builder.build();
  elf[0] = 0x00;
  require_code(elfaudit::audit_elf64(elf), AuditFindingCode::InvalidMagic);
}

TEST(RejectsElf32Class) {
  ElfBuilder builder(elfaudit::EM_AARCH64, true);
  std::vector<std::uint8_t> elf = builder.build();
  elf[4] = 1; // ELFCLASS32
  require_code(elfaudit::audit_elf64(elf), AuditFindingCode::InvalidClass);
}

TEST(RejectsBadEndianness) {
  ElfBuilder builder(elfaudit::EM_AARCH64, true);
  std::vector<std::uint8_t> elf = builder.build();
  elf[5] = 9;
  require_code(elfaudit::audit_elf64(elf),
               AuditFindingCode::InvalidEndianness);
}

TEST(RejectsUnsupportedMachine) {
  ElfBuilder builder(elfaudit::EM_AARCH64, true);
  std::vector<std::uint8_t> elf = builder.build();
  patch_u16(elf, 18, 0x00F3, true); // EM_RISCV
  require_code(elfaudit::audit_elf64(elf),
               AuditFindingCode::UnsupportedMachine);
}

TEST(AcceptsAarch64MinimalObject) {
  ElfBuilder builder(elfaudit::EM_AARCH64, true);
  SectionSpec text;
  text.name = ".text";
  text.type = 1; // SHT_PROGBITS
  text.flags = elfaudit::SHF_ALLOC | elfaudit::SHF_EXECINSTR;
  text.data = std::vector<std::uint8_t>(16, 0x1Fu);
  text.addralign = 4;
  builder.add_section(text);
  const AuditReport report = elfaudit::audit_elf64(builder.build());
  require_pass(report);
  CHECK(report.machine == elfaudit::MachineType::AArch64);
}

TEST(AcceptsNoBitsSectionWithoutFilePayload) {
  ElfBuilder builder(elfaudit::EM_AARCH64, true);
  SectionSpec bss;
  bss.name = ".bss";
  bss.type = elfaudit::SHT_NOBITS;
  bss.flags = elfaudit::SHF_ALLOC | elfaudit::SHF_WRITE;
  bss.data.clear(); // no on-disk payload despite a conceptual size
  bss.addralign = 8;
  builder.add_section(bss);
  const AuditReport report = elfaudit::audit_elf64(builder.build());
  require_pass(report);
}

TEST(AcceptsArm32BigEndianObject) {
  ElfBuilder builder(elfaudit::EM_ARM, false);
  SectionSpec note;
  note.name = ".note";
  note.type = 7; // SHT_NOTE
  note.data = std::vector<std::uint8_t>(12, 0);
  builder.add_section(note);
  const AuditReport report = elfaudit::audit_elf64(builder.build());
  require_pass(report);
  CHECK(report.endianness == elfaudit::Endianness::Big);
}

// ---------------------------------------------------------------------------
// MIPS64 happy path, including extended section numbering.
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> build_mips_small(bool little_endian) {
  ElfBuilder builder(elfaudit::EM_MIPS, little_endian);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);

  SectionSpec strtab;
  strtab.name = ".strtab";
  strtab.type = elfaudit::SHT_STRTAB;
  strtab.data = std::vector<std::uint8_t>{0, 'a', 0};
  const std::size_t strtab_index = builder.add_section(strtab);

  const std::vector<TestSymbol> symbols = {
      TestSymbol{}, TestSymbol{1, 0x10, 0, 1, 0x1000, 8}};
  SectionSpec symtab;
  symtab.name = ".symtab";
  symtab.type = elfaudit::SHT_SYMTAB;
  symtab.data = make_symtab(symbols, little_endian);
  symtab.link = static_cast<std::uint32_t>(strtab_index);
  symtab.entsize = 24;
  symtab.addralign = 8;
  builder.add_section(symtab);

  SectionSpec flags;
  flags.name = ".MIPS.abiflags";
  flags.type = elfaudit::SHT_MIPS_ABIFLAGS;
  flags.data = make_mips_abiflags(TestMipsAbiflags{}, little_endian);
  flags.addralign = 8;
  builder.add_section(flags);

  return builder.build();
}

TEST(AcceptsMips64LittleEndianSmall) {
  const AuditReport report = elfaudit::audit_elf64(build_mips_small(true));
  require_pass(report);
  CHECK(report.machine == elfaudit::MachineType::Mips);
  CHECK(report.mips_abiflags.present);
  CHECK(report.mips_abiflags.isa_level == 64);
  CHECK(report.mips_abiflags.gpr_size == elfaudit::AFL_REG_64);
}

TEST(AcceptsMips64BigEndianSmall) {
  const AuditReport report = elfaudit::audit_elf64(build_mips_small(false));
  require_pass(report);
  CHECK(report.endianness == elfaudit::Endianness::Big);
}

std::vector<std::uint8_t> build_mips_xindex(bool little_endian,
                                            std::uint32_t forced_xndx,
                                            bool use_forced,
                                            bool omit_xndx) {
  ElfBuilder builder(elfaudit::EM_MIPS, little_endian);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);
  builder.set_force_xindex_count(true);
  builder.set_force_xindex_shstrndx(true);

  SectionSpec strtab;
  strtab.name = ".strtab";
  strtab.type = elfaudit::SHT_STRTAB;
  strtab.data = std::vector<std::uint8_t>{0, 'a', 0};
  const std::size_t strtab_index = builder.add_section(strtab);

  constexpr std::size_t kPaddingCount = 0xFF00 - 4;
  for (std::size_t i = 0; i < kPaddingCount; ++i) {
    SectionSpec padding;
    padding.name = ".pad";
    padding.type = 8; // SHT_NOBITS placeholder, empty payload
    builder.add_section(padding);
  }

  const std::uint32_t target_section = 0xFF01;
  const std::vector<TestSymbol> symbols = {
      TestSymbol{},
      TestSymbol{1, 0x10, 0, elfaudit::SHN_XINDEX, 0x2000, 16},
      TestSymbol{2, 0x10, 0, 1, 0x2010, 8},
  };
  SectionSpec symtab;
  symtab.name = ".symtab";
  symtab.type = elfaudit::SHT_SYMTAB;
  symtab.data = make_symtab(symbols, little_endian);
  symtab.link = static_cast<std::uint32_t>(strtab_index);
  symtab.entsize = 24;
  symtab.addralign = 8;
  const std::size_t symtab_index = builder.add_section(symtab);

  if (!omit_xndx) {
    const std::vector<std::uint32_t> xndx_values = {
        0, use_forced ? forced_xndx : target_section, 0};
    SectionSpec xndx;
    xndx.name = ".symtab_shndx";
    xndx.type = elfaudit::SHT_SYMTAB_SHNDX;
    xndx.data = make_xndx(xndx_values, little_endian);
    xndx.link = static_cast<std::uint32_t>(symtab_index);
    xndx.entsize = 4;
    xndx.addralign = 4;
    builder.add_section(xndx);
  }

  SectionSpec flags;
  flags.name = ".MIPS.abiflags";
  flags.type = elfaudit::SHT_MIPS_ABIFLAGS;
  flags.data = make_mips_abiflags(TestMipsAbiflags{}, little_endian);
  flags.addralign = 8;
  builder.add_section(flags);

  return builder.build();
}

TEST(AcceptsMips64ExtendedShnumAndSymtabShndxLittle) {
  const AuditReport report =
      elfaudit::audit_elf64(build_mips_xindex(true, 0, false, false));
  require_pass(report);
  CHECK(report.used_extended_shnum);
  CHECK(report.used_extended_shstrndx);
  CHECK(report.real_shnum > elfaudit::SHN_LORESERVE);
}

TEST(AcceptsMips64ExtendedShnumAndSymtabShndxBig) {
  const AuditReport report =
      elfaudit::audit_elf64(build_mips_xindex(false, 0, false, false));
  require_pass(report);
  CHECK(report.endianness == elfaudit::Endianness::Big);
}

TEST(RejectsSymtabShndxIndexAboveRealShnum) {
  const std::vector<std::uint8_t> elf =
      build_mips_xindex(true, 0xFFFFFFFFu, true, false);
  require_code(elfaudit::audit_elf64(elf),
               AuditFindingCode::SymtabShndxOutOfBounds);
}

TEST(RejectsForgedXindexPointingAtLowSectionNumber) {
  // An extended index below SHN_LORESERVE is reserved and therefore illegal.
  const std::vector<std::uint8_t> elf =
      build_mips_xindex(true, 0x10, true, false);
  require_code(elfaudit::audit_elf64(elf),
               AuditFindingCode::SymtabShndxOutOfBounds);
}

TEST(RejectsSymtabShndxDesyncOnPlainSymbol) {
  ElfBuilder builder(elfaudit::EM_MIPS, true);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);

  SectionSpec strtab;
  strtab.name = ".strtab";
  strtab.type = elfaudit::SHT_STRTAB;
  strtab.data = std::vector<std::uint8_t>{0, 'a', 0};
  const std::size_t strtab_index = builder.add_section(strtab);

  const std::vector<TestSymbol> symbols = {
      TestSymbol{}, TestSymbol{1, 0x10, 0, 2, 0x1000, 8}};
  SectionSpec symtab;
  symtab.name = ".symtab";
  symtab.type = elfaudit::SHT_SYMTAB;
  symtab.data = make_symtab(symbols, true);
  symtab.link = static_cast<std::uint32_t>(strtab_index);
  symtab.entsize = 24;
  symtab.addralign = 8;
  const std::size_t symtab_index = builder.add_section(symtab);

  SectionSpec xndx;
  xndx.name = ".symtab_shndx";
  xndx.type = elfaudit::SHT_SYMTAB_SHNDX;
  xndx.data = make_xndx(std::vector<std::uint32_t>{0, 0xDEADBEEFu}, true);
  xndx.link = static_cast<std::uint32_t>(symtab_index);
  xndx.entsize = 4;
  builder.add_section(xndx);

  SectionSpec flags;
  flags.name = ".MIPS.abiflags";
  flags.type = elfaudit::SHT_MIPS_ABIFLAGS;
  flags.data = make_mips_abiflags(TestMipsAbiflags{}, true);
  flags.addralign = 8;
  builder.add_section(flags);

  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::SymtabShndxDesync);
}

TEST(RejectsMissingSymtabShndxSection) {
  const std::vector<std::uint8_t> elf =
      build_mips_xindex(true, 0, false, true);
  require_code(elfaudit::audit_elf64(elf),
               AuditFindingCode::SymtabShndxMissing);
}

TEST(RejectsSymtabShndxBadEntsize) {
  ElfBuilder builder(elfaudit::EM_MIPS, true);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);

  SectionSpec strtab;
  strtab.name = ".strtab";
  strtab.type = elfaudit::SHT_STRTAB;
  strtab.data = std::vector<std::uint8_t>{0};
  const std::size_t strtab_index = builder.add_section(strtab);

  SectionSpec symtab;
  symtab.name = ".dynsym";
  symtab.type = elfaudit::SHT_DYNSYM;
  symtab.data = make_symtab(std::vector<TestSymbol>{TestSymbol{}}, true);
  symtab.link = static_cast<std::uint32_t>(strtab_index);
  symtab.entsize = 24;
  const std::size_t symtab_index = builder.add_section(symtab);

  SectionSpec xndx;
  xndx.name = ".dynsym_shndx";
  xndx.type = elfaudit::SHT_SYMTAB_SHNDX;
  xndx.data = make_xndx(std::vector<std::uint32_t>{0}, true);
  xndx.link = static_cast<std::uint32_t>(symtab_index);
  xndx.entsize = 8; // must be 4
  builder.add_section(xndx);

  SectionSpec flags;
  flags.name = ".MIPS.abiflags";
  flags.type = elfaudit::SHT_MIPS_ABIFLAGS;
  flags.data = make_mips_abiflags(TestMipsAbiflags{}, true);
  flags.addralign = 8;
  builder.add_section(flags);

  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::SymtabShndxBadEntsize);
}

TEST(RejectsSymtabShndxCountMismatch) {
  ElfBuilder builder(elfaudit::EM_MIPS, true);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);

  SectionSpec strtab;
  strtab.name = ".strtab";
  strtab.type = elfaudit::SHT_STRTAB;
  strtab.data = std::vector<std::uint8_t>{0};
  const std::size_t strtab_index = builder.add_section(strtab);

  SectionSpec symtab;
  symtab.name = ".symtab";
  symtab.type = elfaudit::SHT_SYMTAB;
  symtab.data = make_symtab(
      std::vector<TestSymbol>{TestSymbol{}, TestSymbol{}}, true);
  symtab.link = static_cast<std::uint32_t>(strtab_index);
  symtab.entsize = 24;
  const std::size_t symtab_index = builder.add_section(symtab);

  SectionSpec xndx;
  xndx.name = ".symtab_shndx";
  xndx.type = elfaudit::SHT_SYMTAB_SHNDX;
  xndx.data = make_xndx(std::vector<std::uint32_t>{0}, true);
  xndx.link = static_cast<std::uint32_t>(symtab_index);
  xndx.entsize = 4;
  builder.add_section(xndx);

  SectionSpec flags;
  flags.name = ".MIPS.abiflags";
  flags.type = elfaudit::SHT_MIPS_ABIFLAGS;
  flags.data = make_mips_abiflags(TestMipsAbiflags{}, true);
  flags.addralign = 8;
  builder.add_section(flags);

  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::SymtabShndxCountMismatch);
}

TEST(RejectsMultipleSymtabShndxForOneSymbolTable) {
  ElfBuilder builder(elfaudit::EM_MIPS, true);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);

  SectionSpec strtab;
  strtab.name = ".strtab";
  strtab.type = elfaudit::SHT_STRTAB;
  strtab.data = std::vector<std::uint8_t>{0};
  const std::size_t strtab_index = builder.add_section(strtab);

  SectionSpec symtab;
  symtab.name = ".symtab";
  symtab.type = elfaudit::SHT_SYMTAB;
  symtab.data = make_symtab(std::vector<TestSymbol>{TestSymbol{}}, true);
  symtab.link = static_cast<std::uint32_t>(strtab_index);
  symtab.entsize = 24;
  const std::size_t symtab_index = builder.add_section(symtab);

  for (int copy = 0; copy < 2; ++copy) {
    SectionSpec xndx;
    xndx.name = copy == 0 ? ".shndx0" : ".shndx1";
    xndx.type = elfaudit::SHT_SYMTAB_SHNDX;
    xndx.data = make_xndx(std::vector<std::uint32_t>{0}, true);
    xndx.link = static_cast<std::uint32_t>(symtab_index);
    xndx.entsize = 4;
    builder.add_section(xndx);
  }

  SectionSpec flags;
  flags.name = ".MIPS.abiflags";
  flags.type = elfaudit::SHT_MIPS_ABIFLAGS;
  flags.data = make_mips_abiflags(TestMipsAbiflags{}, true);
  flags.addralign = 8;
  builder.add_section(flags);

  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::SymtabShndxMultiple);
}
namespace {

ElfBuilder mips_builder() {
  ElfBuilder builder(elfaudit::EM_MIPS, true);
  builder.set_e_flags(elfaudit::EF_MIPS_ARCH_64);
  return builder;
}

void add_abiflags(ElfBuilder& builder,
                  const TestMipsAbiflags& abi = TestMipsAbiflags{},
                  std::uint64_t flags = 0,
                  std::uint64_t addralign = 8,
                  std::size_t data_override = 24) {
  SectionSpec section;
  section.name = ".MIPS.abiflags";
  section.type = elfaudit::SHT_MIPS_ABIFLAGS;
  section.flags = flags;
  section.addralign = addralign;
  if (data_override == 24) {
    section.data = make_mips_abiflags(abi, true);
  } else {
    section.data = std::vector<std::uint8_t>(data_override, 0);
  }
  builder.add_section(section);
}

} // namespace
TEST(RejectsMissingMipsAbiflags) {
  ElfBuilder builder = mips_builder();
  SectionSpec text;
  text.name = ".text";
  text.type = 1;
  text.flags = elfaudit::SHF_ALLOC;
  text.data = std::vector<std::uint8_t>(8, 0);
  builder.add_section(text);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsMissing);
}

TEST(RejectsMipsAbiflagsWrongLength) {
  ElfBuilder builder = mips_builder();
  add_abiflags(builder, TestMipsAbiflags{}, 0, 8, 20);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsInvalid);
}

TEST(RejectsMipsAbiflagsWrongAlignment) {
  ElfBuilder builder = mips_builder();
  add_abiflags(builder, TestMipsAbiflags{}, 0, 4);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsInvalid);
}

TEST(RejectsWritableOrExecutableMipsAbiflags) {
  ElfBuilder builder = mips_builder();
  add_abiflags(builder, TestMipsAbiflags{},
               elfaudit::SHF_WRITE | elfaudit::SHF_EXECINSTR);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsPermViolation);
}

TEST(RejectsMipsIsaLevelConflictWithEFlags) {
  ElfBuilder builder = mips_builder();
  TestMipsAbiflags abi;
  abi.isa_level = 32; // e_flags says EF_MIPS_ARCH_64 -> isa 64
  add_abiflags(builder, abi);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiHeaderConflict);
}

TEST(RejectsMipsAbiflagsBadVersionAndFlags2) {
  ElfBuilder builder = mips_builder();
  TestMipsAbiflags abi;
  abi.version = 7;
  abi.flags2 = 0xBADF00Du;
  add_abiflags(builder, abi);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsInvalid);
}

TEST(RejectsMipsAbiflagsSoftFloatAbi) {
  ElfBuilder builder = mips_builder();
  TestMipsAbiflags abi;
  abi.fp_abi = 0;
  add_abiflags(builder, abi);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsInvalid);
}

TEST(RejectsMipsAbiflagsLegacyFloatAbi) {
  ElfBuilder builder = mips_builder();
  TestMipsAbiflags abi;
  abi.fp_abi = 5;
  add_abiflags(builder, abi);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::MipsAbiflagsInvalid);
}

TEST(PermissivePolicyAllowsSoftFloatAbi) {
  ElfBuilder builder = mips_builder();
  TestMipsAbiflags abi;
  abi.fp_abi = 0;
  add_abiflags(builder, abi);
  const AuditReport report = elfaudit::audit_elf64(
      builder.build(), elfaudit::PermissiveAuditPolicy());
  require_pass(report);
}
namespace {

// The abiflags section is the first (index 1) user section in these builders.
void sync_mips_program_header(std::vector<std::uint8_t>& elf) {
  const std::size_t shoff = static_cast<std::size_t>(read_le_u64(elf, 40));
  const std::size_t section_hdr = shoff + 64; // user section index 1
  const std::uint64_t section_offset = read_le_u64(elf, section_hdr + 24);
  const std::uint64_t section_size = read_le_u64(elf, section_hdr + 32);
  patch_u64(elf, 64 + 8, section_offset, true);  // p_offset
  patch_u64(elf, 64 + 32, section_size, true);   // p_filesz
}

} // namespace
TEST(RejectsExecutableMipsAbiflagsProgramHeader) {
  ElfBuilder builder = mips_builder();
  add_abiflags(builder);

  ProgramHeaderSpec phdr;
  phdr.type = elfaudit::PT_MIPS_ABIFLAGS;
  phdr.flags = elfaudit::PF_R | elfaudit::PF_X; // over-privileged
  phdr.filesz = 24;
  builder.add_program_header(phdr);

  std::vector<std::uint8_t> elf = builder.build();
  sync_mips_program_header(elf);
  require_code(elfaudit::audit_elf64(elf),
               AuditFindingCode::MipsAbiflagsPermViolation);
}

TEST(AcceptsReadOnlyMipsAbiflagsProgramHeader) {
  ElfBuilder builder = mips_builder();
  add_abiflags(builder);

  ProgramHeaderSpec phdr;
  phdr.type = elfaudit::PT_MIPS_ABIFLAGS;
  phdr.flags = elfaudit::PF_R;
  phdr.filesz = 24;
  builder.add_program_header(phdr);

  std::vector<std::uint8_t> elf = builder.build();
  sync_mips_program_header(elf);
  require_pass(elfaudit::audit_elf64(elf));
}
namespace {

ElfBuilder arm_builder(std::uint16_t machine) {
  return ElfBuilder(machine, true);
}

void add_arm_attributes(ElfBuilder& builder,
                        const std::vector<std::uint8_t>& payload) {
  SectionSpec section;
  section.name = ".ARM.attributes";
  section.type = elfaudit::SHT_ARM_ATTRIBUTES;
  section.data = payload;
  section.addralign = 1;
  builder.add_section(section);
}

} // namespace
TEST(AcceptsValidArmAttributesAarch64) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  add_arm_attributes(builder, make_valid_arm_attributes(true));
  const AuditReport report = elfaudit::audit_elf64(builder.build());
  require_pass(report);
  CHECK(report.arm_attributes.present);
  bool found_cpu_name = false;
  bool found_conformance = false;
  for (const auto& attr : report.arm_attributes.file_attributes) {
    if (attr.tag == elfaudit::TAG_CPU_NAME && attr.is_string &&
        attr.string_value == "Cortex-A53") {
      found_cpu_name = true;
    }
    if (attr.tag == elfaudit::TAG_CONFORMANCE && attr.is_string &&
        attr.string_value == "2.10") {
      found_conformance = true;
    }
  }
  CHECK(found_cpu_name);
  CHECK(found_conformance);
}

TEST(AcceptsValidArmAttributesArm32BigEndian) {
  ElfBuilder builder(elfaudit::EM_ARM, false);
  add_arm_attributes(builder, make_valid_arm_attributes(false));
  const AuditReport report = elfaudit::audit_elf64(builder.build());
  require_pass(report);
  CHECK(report.endianness == elfaudit::Endianness::Big);
}

TEST(RejectsArmAttributesBadFormatVersion) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> payload = make_valid_arm_attributes(true);
  payload[0] = 'B';
  add_arm_attributes(builder, payload);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrStructureError);
}

TEST(RejectsArmAttributesVendorLengthOverflow) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> payload;
  payload.push_back(elfaudit::ARM_ATTR_FORMAT_VERSION);
  put_u32(payload, 0x00100000u, true); // beyond parent section
  append_nul_string(payload, "aeabi");
  add_arm_attributes(builder, payload);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrTailSmuggling);
}

TEST(RejectsArmAttributesSubsectionLengthOverflow) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> subsection;
  subsection.push_back(elfaudit::TAG_FILE);
  put_u32(subsection, 0x00010000u, true); // beyond vendor section
  append_uleb128(subsection, elfaudit::TAG_CPU_ARCH);
  append_uleb128(subsection, 7);

  std::vector<std::uint8_t> vendor;
  append_nul_string(vendor, "aeabi");
  vendor.insert(vendor.end(), subsection.begin(), subsection.end());

  std::vector<std::uint8_t> payload;
  payload.push_back(elfaudit::ARM_ATTR_FORMAT_VERSION);
  put_u32(payload, static_cast<std::uint32_t>(vendor.size() + 4), true);
  payload.insert(payload.end(), vendor.begin(), vendor.end());
  add_arm_attributes(builder, payload);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrTailSmuggling);
}

TEST(RejectsArmAttributesTrailingHiddenBytes) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> payload = make_valid_arm_attributes(true);
  payload.push_back(0x7E); // hidden byte after a fully consumed section
  add_arm_attributes(builder, payload);
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrTailSmuggling);
}

TEST(RejectsArmAttributesUleb128Overflow) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  for (int i = 0; i < 11; ++i) {
    file_stream.push_back(0x80u); // guaranteed to overflow 64 bits
  }
  file_stream.push_back(0x01u);
  add_arm_attributes(builder, wrap_aeabi_file(file_stream, true));
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrUlebOverflow);
}

TEST(RejectsArmAttributesRedundantUleb128) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  file_stream.push_back(0x80u); // redundant leading zero
  file_stream.push_back(0x07u);
  add_arm_attributes(builder, wrap_aeabi_file(file_stream, true));
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrUlebRedundant);
}

TEST(RejectsArmAttributesUnknownTag) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, 200); // unknown tag
  append_uleb128(file_stream, 1);
  add_arm_attributes(builder, wrap_aeabi_file(file_stream, true));
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrUnknownTag);
}

TEST(RejectsArmAttributesDuplicateConflict) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  append_uleb128(file_stream, 7);
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  append_uleb128(file_stream, 8); // conflicting second value
  add_arm_attributes(builder, wrap_aeabi_file(file_stream, true));
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrDuplicateConflict);
}

TEST(RejectsArmAttributesStackAlignmentViolation) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  append_uleb128(file_stream, 7);
  append_uleb128(file_stream, elfaudit::TAG_ABI_ALIGN_PRESERVED);
  append_uleb128(file_stream, 0); // alignment not preserved
  add_arm_attributes(builder, wrap_aeabi_file(file_stream, true));
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrPolicyViolation);
}

TEST(AcceptsTagSectionWithUlebIndexList) {
  ElfBuilder builder = arm_builder(elfaudit::EM_ARM);

  std::vector<std::uint8_t> section_stream;
  append_uleb128(section_stream, 3);
  append_uleb128(section_stream, 9);
  append_uleb128(section_stream, 0); // index list terminator
  append_uleb128(section_stream, elfaudit::TAG_CPU_ARCH);
  append_uleb128(section_stream, 6);

  std::vector<std::uint8_t> section_sub;
  section_sub.push_back(elfaudit::TAG_SECTION);
  put_u32(section_sub,
          static_cast<std::uint32_t>(section_stream.size() + 5), true);
  section_sub.insert(section_sub.end(), section_stream.begin(),
                     section_stream.end());

  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_ARCH);
  append_uleb128(file_stream, 6);
  std::vector<std::uint8_t> payload = wrap_aeabi_file(file_stream, true);

  // Splice Tag_Section after the Tag_File inside the same vendor section and
  // fix the enclosing vendor section_length (4-byte field right after 'A').
  payload.insert(payload.end(), section_sub.begin(), section_sub.end());
  patch_u32(payload, 1, static_cast<std::uint32_t>(payload.size() - 1), true);

  add_arm_attributes(builder, payload);
  require_pass(elfaudit::audit_elf64(builder.build()));
}

TEST(RejectsStringAttributeWithoutNulTerminator) {
  ElfBuilder builder = arm_builder(elfaudit::EM_AARCH64);
  std::vector<std::uint8_t> file_stream;
  append_uleb128(file_stream, elfaudit::TAG_CPU_NAME);
  file_stream.push_back('x');
  file_stream.push_back('y'); // no NUL
  add_arm_attributes(builder, wrap_aeabi_file(file_stream, true));
  require_code(elfaudit::audit_elf64(builder.build()),
               AuditFindingCode::ArmAttrStringOverflow);
}
int main() {
  for (const TestCase& test : test_registry()) {
    test.fn();
    std::printf("[ PASS ] %s\n", test.name);
  }
  std::printf("All %zu tests passed.\n", test_registry().size());
  return 0;
}
