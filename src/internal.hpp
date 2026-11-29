#ifndef OAT_AUDIT_INTERNAL_HPP_
#define OAT_AUDIT_INTERNAL_HPP_

#include "oat_audit/oat_audit.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oat_audit::internal {

constexpr std::uint64_t kPageSize = 4096;
constexpr std::uint64_t kElfHeaderSize = 64;
constexpr std::uint64_t kElfProgramHeaderSize = 56;
constexpr std::uint64_t kElfSectionHeaderSize = 64;
constexpr std::uint64_t kElfSymbolSize = 24;

constexpr std::uint32_t kElfShfWrite = 0x1U;
constexpr std::uint32_t kElfShfAlloc = 0x2U;
constexpr std::uint32_t kElfShfExecInstr = 0x4U;
constexpr std::uint32_t kElfShtNoBits = 8U;
constexpr std::uint32_t kElfShtDynSym = 11U;
constexpr std::uint32_t kElfShtStrtab = 3U;
constexpr std::uint32_t kElfPtLoad = 1U;
constexpr std::uint32_t kElfPfX = 0x1U;
constexpr std::uint32_t kElfPfW = 0x2U;
constexpr std::uint32_t kElfPfR = 0x4U;
constexpr std::uint16_t kElfEtExec = 2U;
constexpr std::uint16_t kElfEtDyn = 3U;
constexpr std::uint16_t kElfShnUndef = 0U;
constexpr std::uint16_t kElfShnXIndex = 0xffffU;

constexpr std::uint32_t kOatHeaderSize = 76;
constexpr std::uint32_t kOatDexFileSize = 24;
constexpr std::uint32_t kOatChecksumOffset = 8;
constexpr std::uint32_t kOatInstructionSetOffset = 12;
constexpr std::uint32_t kOatDexFileCountOffset = 20;
constexpr std::uint32_t kOatDexFilesOffsetField = 24;
constexpr std::uint32_t kOatExecutableOffsetField = 28;
constexpr std::uint32_t kOatKeyValueStoreSizeOffset = 72;

constexpr std::uint32_t kDexHeaderSize = 0x70;
constexpr std::uint32_t kDexClassDefSize = 32;
constexpr std::uint32_t kMaxUleb128Bytes = 5;

struct BinaryReader {
  const std::uint8_t* data;
  std::size_t size;

  [[nodiscard]] bool Contains(std::uint64_t offset,
                              std::uint64_t length) const noexcept {
    if (offset > size) {
      return false;
    }
    const auto size64 = static_cast<std::uint64_t>(size);
    return length <= size64 - offset;
  }

  [[nodiscard]] std::uint8_t U8(std::uint64_t offset) const noexcept {
    return data[static_cast<std::size_t>(offset)];
  }

  [[nodiscard]] std::uint16_t U16(std::uint64_t offset) const noexcept {
    const auto p = static_cast<std::size_t>(offset);
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[p]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data[p + 1U]) << 8U));
  }

  [[nodiscard]] std::uint32_t U32(std::uint64_t offset) const noexcept {
    const auto p = static_cast<std::size_t>(offset);
    return static_cast<std::uint32_t>(data[p]) |
           (static_cast<std::uint32_t>(data[p + 1U]) << 8U) |
           (static_cast<std::uint32_t>(data[p + 2U]) << 16U) |
           (static_cast<std::uint32_t>(data[p + 3U]) << 24U);
  }

  [[nodiscard]] std::uint64_t U64(std::uint64_t offset) const noexcept {
    const std::uint64_t low = U32(offset);
    const std::uint64_t high = U32(offset + 4U);
    return low | (high << 32U);
  }
};

struct AuditContext {
  AuditReport report;
  const AuditPolicy& policy;
  BinaryReader reader;

  void Add(ErrorCode code, std::uint64_t offset, std::string detail) {
    report.issues.push_back(AuditIssue{code, offset, std::move(detail)});
  }
};

struct ElfSection {
  std::uint32_t name_offset = 0;
  std::uint32_t type = 0;
  std::uint64_t flags = 0;
  std::uint64_t address = 0;
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
  std::uint32_t link = 0;
  std::uint32_t info = 0;
  std::uint64_t alignment = 0;
  std::uint64_t entry_size = 0;
  std::string name;
};

struct ElfSegment {
  std::uint32_t type = 0;
  std::uint32_t flags = 0;
  std::uint64_t offset = 0;
  std::uint64_t virtual_address = 0;
  std::uint64_t physical_address = 0;
  std::uint64_t file_size = 0;
  std::uint64_t memory_size = 0;
  std::uint64_t alignment = 0;
};

struct ElfImage {
  std::vector<ElfSection> sections;
  std::vector<ElfSegment> segments;
  std::size_t oatdata_section = 0;
  std::size_t oatexec_section = 0;
  std::size_t oatlastword_section = 0;
  std::uint64_t oatdata_offset = 0;
  std::uint64_t oatexec_offset = 0;
  std::uint64_t oatlastword_offset = 0;
};

// Parses and validates the ELF container. Returns false only when the image is
// too malformed to continue safely into OAT parsing.
[[nodiscard]] bool ParseElf(AuditContext& context, ElfImage& image);

// Adler-32 incremental helper used for OAT header checksums that need a
// zeroed checksum field.
class Adler32State {
 public:
  void Update(const std::uint8_t* data, std::size_t size) noexcept;
  [[nodiscard]] std::uint32_t value() const noexcept;

 private:
  std::uint32_t a_ = 1;
  std::uint32_t b_ = 0;
};

[[nodiscard]] std::string AsciiRange(const BinaryReader& reader,
                                     std::uint64_t offset,
                                     std::uint64_t length);

[[nodiscard]] bool IsAsciiByte(std::uint8_t value) noexcept;

}  // namespace oat_audit::internal

#endif  // OAT_AUDIT_INTERNAL_HPP_
