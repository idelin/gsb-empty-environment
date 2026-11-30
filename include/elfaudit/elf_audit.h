// elf_audit.h - Embeddable static security audit interface for untrusted
// ELF64 relocatable / shared objects (MIPS64, AArch64, ARM).
//
// The library is self-contained (zero third-party dependencies), uses C++17
// only and never performs dynamic allocation based on attacker controlled
// counts without an explicit policy cap.

#ifndef ELFAUDIT_ELF_AUDIT_H
#define ELFAUDIT_ELF_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace elfaudit {

// ---------------------------------------------------------------------------
// ELF / gABI constants (only those required by the auditor).
// ---------------------------------------------------------------------------

constexpr int ELFCLASS64 = 2;
constexpr int ELFDATA2LSB = 1;
constexpr int ELFDATA2MSB = 2;

constexpr std::uint16_t EM_MIPS = 8;
constexpr std::uint16_t EM_ARM = 40;
constexpr std::uint16_t EM_AARCH64 = 183;

constexpr std::uint32_t SHT_NULL = 0;
constexpr std::uint32_t SHT_NOBITS = 8;
constexpr std::uint32_t SHT_STRTAB = 3;
constexpr std::uint32_t SHT_SYMTAB = 2;
constexpr std::uint32_t SHT_DYNSYM = 11;
constexpr std::uint32_t SHT_SYMTAB_SHNDX = 18;

constexpr std::uint32_t SHT_MIPS_ABIFLAGS = 0x7000002Au;
constexpr std::uint32_t SHT_ARM_ATTRIBUTES = 0x70000003u;

constexpr std::uint64_t SHF_WRITE = 0x1u;
constexpr std::uint64_t SHF_ALLOC = 0x2u;
constexpr std::uint64_t SHF_EXECINSTR = 0x4u;

constexpr std::uint16_t SHN_UNDEF = 0;
constexpr std::uint16_t SHN_LORESERVE = 0xFF00u;
constexpr std::uint16_t SHN_XINDEX = 0xFFFFu;

constexpr std::uint32_t PT_MIPS_ABIFLAGS = 0x70000003u;
constexpr std::uint32_t PF_X = 0x1u;
constexpr std::uint32_t PF_W = 0x2u;
constexpr std::uint32_t PF_R = 0x4u;

// MIPS .MIPS.abiflags (Elf_Internal_ABIFlags_v0, 24 bytes on disk).
constexpr std::uint8_t AFL_REG_NONE = 0;
constexpr std::uint8_t AFL_REG_32 = 1;
constexpr std::uint8_t AFL_REG_64 = 2;
constexpr std::uint32_t PT_MIPS_ABIFLAGS_SIZE = 24;

// MIPS e_flags architecture field (EF_MIPS_ARCH).
constexpr std::uint32_t EF_MIPS_ARCH = 0xF0000000u;
constexpr std::uint32_t EF_MIPS_ARCH_1 = 0x00000000u;
constexpr std::uint32_t EF_MIPS_ARCH_2 = 0x10000000u;
constexpr std::uint32_t EF_MIPS_ARCH_3 = 0x20000000u;
constexpr std::uint32_t EF_MIPS_ARCH_4 = 0x30000000u;
constexpr std::uint32_t EF_MIPS_ARCH_5 = 0x40000000u;
constexpr std::uint32_t EF_MIPS_ARCH_32 = 0x50000000u;
constexpr std::uint32_t EF_MIPS_ARCH_64 = 0x60000000u;
constexpr std::uint32_t EF_MIPS_ARCH_32R2 = 0x70000000u;
constexpr std::uint32_t EF_MIPS_ARCH_64R2 = 0x80000000u;
constexpr std::uint32_t EF_MIPS_ARCH_32R6 = 0x90000000u;
constexpr std::uint32_t EF_MIPS_ARCH_64R6 = 0xA0000000u;

// ARM attributes (AAELF / ARM IHI 0045).
constexpr std::uint8_t ARM_ATTR_FORMAT_VERSION = 'A'; // 0x41
constexpr std::uint8_t TAG_FILE = 1;
constexpr std::uint8_t TAG_SECTION = 2;
constexpr std::uint8_t TAG_SYMBOL = 3;

// ARM EABI attribute tags referenced by the auditor.
constexpr std::uint32_t TAG_CPU_RAW_NAME = 4;
constexpr std::uint32_t TAG_CPU_NAME = 5;
constexpr std::uint32_t TAG_CPU_ARCH = 6;
constexpr std::uint32_t TAG_ARM_ISA_USE = 8;
constexpr std::uint32_t TAG_THUMB_ISA_USE = 9;
constexpr std::uint32_t TAG_FP_ARCH = 10;
constexpr std::uint32_t TAG_ABI_PCS_R9_USE = 18;
constexpr std::uint32_t TAG_ABI_PCS_RW_DATA = 19;
constexpr std::uint32_t TAG_ABI_PCS_RO_DATA = 20;
constexpr std::uint32_t TAG_ABI_FP_ROUNDING = 21;
constexpr std::uint32_t TAG_ABI_FP_DENORMAL = 22;
constexpr std::uint32_t TAG_ABI_FP_EXCEPTIONS = 23;
constexpr std::uint32_t TAG_ABI_ALIGN_PRESERVED = 24; // task baseline tag
constexpr std::uint32_t TAG_ABI_ALIGN_NEEDED = 25;
constexpr std::uint32_t TAG_COMPATIBILITY = 32;
constexpr std::uint32_t TAG_ALSO_COMPATIBLE_WITH = 65;
constexpr std::uint32_t TAG_CONFORMANCE = 67;

// ---------------------------------------------------------------------------
// Machine classification.
// ---------------------------------------------------------------------------

enum class MachineType {
  Unknown,
  Mips,
  Arm32,
  AArch64,
};

enum class Endianness {
  Little,
  Big,
};

// ---------------------------------------------------------------------------
// Finding model.
// ---------------------------------------------------------------------------

enum class Severity {
  Note,
  Warning,
  Error,
};

// Stable finding codes used by admission / gating callers. The names after the
// double underscore are part of the public ABI and must not be renamed.
enum class AuditFindingCode {
  None,

  // Generic structural problems.
  BufferTruncated,
  InvalidMagic,
  InvalidClass,
  InvalidEndianness,
  UnsupportedMachine,
  HeaderOverflow,
  SectionTableTruncated,
  ProgramHeaderOverflow,
  SectionOverflow,
  SectionCountExceedsPolicy,
  BadNullSection,
  ShstrxindexInvalid,

  // Symbol extended section index (SHT_SYMTAB_SHNDX) problems.
  SymtabShndxBadEntsize,
  SymtabShndxCountMismatch,
  SymtabShndxMultiple,
  SymtabShndxMissing,
  SymtabShndxOutOfBounds,
  SymtabShndxDesync,

  // MIPS .MIPS.abiflags problems.
  MipsAbiflagsMissing,
  MipsAbiflagsInvalid,
  MipsAbiHeaderConflict,
  MipsAbiflagsPermViolation,

  // ARM .ARM.attributes problems.
  ArmAttrStructureError,
  ArmAttrTailSmuggling,
  ArmAttrUlebOverflow,
  ArmAttrUlebRedundant,
  ArmAttrUnknownTag,
  ArmAttrDuplicateConflict,
  ArmAttrPolicyViolation,
  ArmAttrStringOverflow,
};

struct AuditFinding {
  Severity severity = Severity::Error;
  AuditFindingCode code = AuditFindingCode::None;
  std::string message;
  std::size_t offset = 0;
};

// ---------------------------------------------------------------------------
// Caller controlled security baseline.
// ---------------------------------------------------------------------------

struct AuditPolicy {
  // Hard cap on the real number of sections (gABI extended count included).
  std::uint32_t max_sections = 65536;

  // Reject MIPS soft-float / legacy float ABIs (fp_abi 0 and 3..7).
  bool forbid_soft_float_abi = true;
  bool forbid_legacy_float_abi = true;

  // ARM stack alignment baseline: Tag_ABI_align_preserved (24) must be
  // non-zero (8-byte alignment preserved) when present.
  bool require_stack_alignment_preserved = true;

  // Reject attributes indicating unaligned access is permitted (value 0).
  bool reject_unaligned_access = true;

  // Reject duplicate attributes even when the repeated value is identical.
  bool reject_benign_duplicates = false;

  // Reject unknown attribute tags instead of attempting to resync.
  bool reject_unknown_tags = true;
};

AuditPolicy DefaultAuditPolicy();
AuditPolicy PermissiveAuditPolicy();

// ---------------------------------------------------------------------------
// Parsed metadata exposed to the caller.
// ---------------------------------------------------------------------------

struct MipsAbiflagsInfo {
  bool present = false;
  std::uint16_t version = 0;
  std::uint8_t isa_level = 0;
  std::uint8_t isa_rev = 0;
  std::uint8_t gpr_size = 0;
  std::uint8_t cpr1_size = 0;
  std::uint8_t cpr2_size = 0;
  std::uint8_t fp_abi = 0;
  std::uint32_t isa_ext = 0;
  std::uint32_t ases = 0;
  std::uint32_t flags1 = 0;
  std::uint32_t flags2 = 0;
};

struct ArmAttribute {
  std::uint32_t tag = 0;
  bool is_string = false;
  std::uint64_t numeric_value = 0;
  std::string string_value;
};

struct ArmAttributesInfo {
  bool present = false;
  // Flattened attributes from every Tag_File sub-section, in parse order.
  std::vector<ArmAttribute> file_attributes;
};

struct AuditReport {
  bool valid_elf64 = false;
  MachineType machine = MachineType::Unknown;
  Endianness endianness = Endianness::Little;
  std::uint16_t e_machine = 0;
  std::uint32_t e_flags = 0;
  std::uint32_t real_shnum = 0;
  std::uint32_t real_shstrndx = 0;
  bool used_extended_shnum = false;
  bool used_extended_shstrndx = false;

  MipsAbiflagsInfo mips_abiflags;
  ArmAttributesInfo arm_attributes;

  std::vector<AuditFinding> findings;

  // True when no Error-severity finding was emitted.
  bool passed() const;
  bool has_code(AuditFindingCode code) const;
  const AuditFinding* first_of(AuditFindingCode code) const;
};

// ---------------------------------------------------------------------------
// Entry points.
//
// audit_elf64 never throws on malformed input: every structural problem is
// reported through AuditReport::findings. The pointer / size pair only has to
// remain valid for the duration of the call.
// ---------------------------------------------------------------------------

AuditReport audit_elf64(const std::uint8_t* data, std::size_t size);
AuditReport audit_elf64(const std::uint8_t* data,
                        std::size_t size,
                        const AuditPolicy& policy);

// Convenience overloads for owning byte buffers.
AuditReport audit_elf64(const std::vector<std::uint8_t>& bytes);
AuditReport audit_elf64(const std::vector<std::uint8_t>& bytes,
                        const AuditPolicy& policy);

const char* to_string(AuditFindingCode code) noexcept;
const char* to_string(Severity severity) noexcept;
const char* to_string(MachineType machine) noexcept;
const char* to_string(Endianness endianness) noexcept;

} // namespace elfaudit

#endif // ELFAUDIT_ELF_AUDIT_H
