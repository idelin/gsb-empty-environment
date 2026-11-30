#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace kmod_verifier {

inline constexpr std::uint64_t kPageSize = 4096U;

enum class ErrorCode : std::uint8_t {
    None = 0,
    InvalidArgument,
    TruncatedImage,
    InvalidElfIdentification,
    UnsupportedElfClass,
    UnsupportedElfData,
    UnsupportedElfVersion,
    UnsupportedElfType,
    UnsupportedMachine,
    InvalidElfHeader,
    InvalidSectionHeaderTable,
    UnsupportedExtendedSectionIndex,
    InvalidSectionHeader,
    SectionRangeOverflow,
    SectionOutOfBounds,
    OverlappingFileRanges,
    InvalidSectionAlignment,
    InvalidSectionNameTable,
    InvalidSectionName,
    MissingSymbolTable,
    InvalidSymbolTable,
    InvalidStringTable,
    InvalidSymbol,
    InvalidSymbolIndex,
    InvalidRelocationSection,
    InvalidRelocationEntry,
    UnsupportedRelocationType,
    InvalidRelocationTarget,
    RelocationOffsetOutOfBounds,
    RelocationIntoReadOnlyData,
    UnauthorizedKernelSymbol,
    RelocationOverflow,
    WritableExecutableSection,
    MissingAllocatedSection,
    PagePermissionConflict,
    InvalidPageLayout,
    AddressOverflow,
};

struct Diagnostic {
    ErrorCode code = ErrorCode::None;
    std::uint64_t file_offset = 0U;
    std::uint32_t section_index = 0U;
    std::string message;

    [[nodiscard]] bool ok() const noexcept {
        return code == ErrorCode::None;
    }
};

enum class PagePermission : std::uint8_t {
    ReadOnlyExecutable = 0,
    ReadOnlyData = 1,
    ReadWriteData = 2,
};

struct SectionInfo {
    std::uint32_t index = 0U;
    std::string name;
    std::uint32_t type = 0U;
    std::uint64_t flags = 0U;
    std::uint64_t address = 0U;
    std::uint64_t file_offset = 0U;
    std::uint64_t size = 0U;
    std::uint32_t link = 0U;
    std::uint32_t info = 0U;
    std::uint64_t alignment = 0U;
    std::uint64_t entry_size = 0U;
};

struct VmaMapping {
    std::uint32_t section_index = 0U;
    std::string section_name;
    PagePermission permission = PagePermission::ReadOnlyData;
    std::uint64_t virtual_address = 0U;
    std::uint64_t virtual_size = 0U;
    std::uint64_t mapped_size = 0U;
    std::uint64_t file_offset = 0U;
    bool readable = true;
    bool writable = false;
    bool executable = false;
};

struct RelocationInfo {
    std::uint32_t relocation_section_index = 0U;
    std::uint32_t target_section_index = 0U;
    std::uint32_t symbol_index = 0U;
    std::uint32_t type = 0U;
    std::uint64_t offset = 0U;
    std::int64_t addend = 0;
    std::uint64_t computed_value = 0U;
    std::uint8_t width = 0U;
    bool pc_relative = false;
    std::string target_section_name;
    std::string symbol_name;
};

struct VerificationOptions {
    std::uint64_t base_address = 0xffffffffc0000000ULL;
    std::map<std::string, std::uint64_t> authorized_exports;
};

struct VerificationReport {
    Diagnostic diagnostic;
    std::vector<SectionInfo> sections;
    std::vector<VmaMapping> layout;
    std::vector<RelocationInfo> relocations;

    [[nodiscard]] bool ok() const noexcept {
        return diagnostic.ok();
    }
};

[[nodiscard]] const char* ErrorCodeName(ErrorCode code) noexcept;

// Revalidates page alignment, W^X flags, and cross-permission page sharing.
// It is safe to call this again immediately before installing page tables.
[[nodiscard]] Diagnostic ValidatePageIsolation(
    const std::vector<VmaMapping>& mappings);

[[nodiscard]] VerificationReport VerifyElf64Relocatable(
    const std::uint8_t* image,
    std::size_t image_size,
    const VerificationOptions& options = VerificationOptions{});

[[nodiscard]] VerificationReport VerifyElf64Relocatable(
    const std::vector<std::uint8_t>& image,
    const VerificationOptions& options = VerificationOptions{});

}  // namespace kmod_verifier
