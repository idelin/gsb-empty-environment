#include "kmod_verifier/verifier.hpp"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace kmod_verifier {
namespace {

using WideInteger = __int128_t;

constexpr std::uint16_t kElfMachineX86_64 = 62U;
constexpr std::uint16_t kElfTypeRel = 1U;
constexpr std::uint16_t kElfHeaderSize = 64U;
constexpr std::uint16_t kSectionHeaderSize = 64U;
constexpr std::uint16_t kProgramHeaderSize = 56U;
constexpr std::uint64_t kSymbolEntrySize = 24U;
constexpr std::uint64_t kRelaEntrySize = 24U;

constexpr std::uint32_t kSectionNull = 0U;
constexpr std::uint32_t kSectionSymtab = 2U;
constexpr std::uint32_t kSectionStrtab = 3U;
constexpr std::uint32_t kSectionRela = 4U;
constexpr std::uint32_t kSectionNobits = 8U;

constexpr std::uint64_t kSectionFlagWrite = 0x1U;
constexpr std::uint64_t kSectionFlagAlloc = 0x2U;
constexpr std::uint64_t kSectionFlagExec = 0x4U;

constexpr std::uint16_t kSectionIndexUndefined = 0U;
constexpr std::uint16_t kSectionIndexAbsolute = 0xfff1U;
constexpr std::uint16_t kSectionIndexReserved = 0xff00U;

constexpr std::uint32_t kRelocation64 = 1U;
constexpr std::uint32_t kRelocationPc32 = 2U;
constexpr std::uint32_t kRelocationPlt32 = 4U;
constexpr std::uint32_t kRelocation32 = 10U;
constexpr std::uint32_t kRelocation32S = 11U;

constexpr std::uint32_t kNoIndex = std::numeric_limits<std::uint32_t>::max();

struct SymbolEntry {
    std::string name;
    std::uint8_t info = 0U;
    std::uint16_t section_index = 0U;
    std::uint64_t value = 0U;
    std::uint64_t size = 0U;
};

struct SymbolTable {
    std::uint32_t section_index = 0U;
    std::uint32_t string_section_index = 0U;
    std::vector<SymbolEntry> symbols;
};

enum class ExtentKind : std::uint8_t {
    ElfHeader,
    ProgramHeaders,
    SectionHeaders,
    SectionData,
};

struct FileExtent {
    std::uint64_t begin = 0U;
    std::uint64_t end = 0U;
    ExtentKind kind = ExtentKind::SectionData;
    std::uint32_t section_index = kNoIndex;
};

bool AddOverflow(std::uint64_t left, std::uint64_t right,
                 std::uint64_t& result) {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

bool MultiplyOverflow(std::uint64_t left, std::uint64_t right,
                      std::uint64_t& result) {
    if (left != 0U &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool HasRange(std::uint64_t offset, std::uint64_t length,
              std::uint64_t total_size) {
    return offset <= total_size && length <= total_size - offset;
}

std::uint16_t ReadLe16(const std::uint8_t* bytes) {
    const std::uint16_t low = static_cast<std::uint16_t>(bytes[0]);
    const std::uint16_t high = static_cast<std::uint16_t>(bytes[1]);
    return static_cast<std::uint16_t>(
        low | static_cast<std::uint16_t>(high << 8U));
}

std::uint32_t ReadLe32(const std::uint8_t* bytes) {
    std::uint32_t value = 0U;
    for (unsigned index = 0U; index < 4U; ++index) {
        value |= static_cast<std::uint32_t>(bytes[index])
                 << static_cast<unsigned>(index * 8U);
    }
    return value;
}

std::uint64_t ReadLe64(const std::uint8_t* bytes) {
    std::uint64_t value = 0U;
    for (unsigned index = 0U; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index])
                 << static_cast<unsigned>(index * 8U);
    }
    return value;
}

const std::uint8_t* At(const std::uint8_t* image, std::uint64_t offset,
                       std::uint64_t length, std::uint64_t total_size) {
    if (!HasRange(offset, length, total_size)) {
        return nullptr;
    }
    return image + static_cast<std::size_t>(offset);
}

std::int64_t SignedFromBits(std::uint64_t bits) {
    const std::uint64_t sign_bit = std::uint64_t{1U} << 63U;
    if ((bits & sign_bit) == 0U) {
        return static_cast<std::int64_t>(bits);
    }
    const std::uint64_t magnitude = (~bits) + 1U;
    if (magnitude == sign_bit) {
        return std::numeric_limits<std::int64_t>::min();
    }
    return -static_cast<std::int64_t>(magnitude);
}

bool AlignUp(std::uint64_t value, std::uint64_t alignment,
             std::uint64_t& aligned) {
    if (alignment == 0U) {
        return false;
    }
    const std::uint64_t remainder = value % alignment;
    const std::uint64_t delta =
        remainder == 0U ? 0U : alignment - remainder;
    return AddOverflow(value, delta, aligned);
}

bool ReadString(const std::uint8_t* table, std::uint64_t table_size,
                std::uint64_t offset, std::string& value) {
    value.clear();
    if (offset >= table_size) {
        return false;
    }
    const std::uint8_t* table_bytes =
        table + static_cast<std::size_t>(offset);
    const std::uint64_t remaining = table_size - offset;
    for (std::uint64_t index = 0U; index < remaining; ++index) {
        const std::uint8_t byte =
            table_bytes[static_cast<std::size_t>(index)];
        if (byte == 0U) {
            return true;
        }
        value.push_back(static_cast<char>(byte));
    }
    return false;
}

bool CheckedPowerOfTwo(std::uint64_t value) {
    return value == 0U || (value & (value - 1U)) == 0U;
}

bool Fail(VerificationReport& report, ErrorCode code,
          std::uint64_t file_offset, std::uint32_t section_index,
          std::string message) {
    report.diagnostic.code = code;
    report.diagnostic.file_offset = file_offset;
    report.diagnostic.section_index = section_index;
    report.diagnostic.message = std::move(message);
    return false;
}

Diagnostic MakeDiagnostic(ErrorCode code, std::uint64_t file_offset,
                          std::uint32_t section_index,
                          std::string message) {
    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.file_offset = file_offset;
    diagnostic.section_index = section_index;
    diagnostic.message = std::move(message);
    return diagnostic;
}

const char* ExtentKindName(ExtentKind kind) {
    switch (kind) {
        case ExtentKind::ElfHeader:
            return "ELF header";
        case ExtentKind::ProgramHeaders:
            return "program header table";
        case ExtentKind::SectionHeaders:
            return "section header table";
        case ExtentKind::SectionData:
            return "section data";
    }
    return "file extent";
}

bool ValidateStringTable(const std::uint8_t* image,
                         std::uint64_t file_size,
                         const SectionInfo& section,
                         VerificationReport& report) {
    if (section.type != kSectionStrtab) {
        return Fail(report, ErrorCode::InvalidStringTable, section.file_offset,
                    section.index,
                    "string table section has an invalid section type");
    }
    if (section.size == 0U) {
        return Fail(report, ErrorCode::InvalidStringTable, section.file_offset,
                    section.index, "string table is empty");
    }
    if (!HasRange(section.file_offset, section.size, file_size)) {
        return Fail(report, ErrorCode::InvalidStringTable, section.file_offset,
                    section.index, "string table lies outside the image");
    }
    const std::uint8_t* bytes = At(image, section.file_offset, section.size,
                                   file_size);
    if (bytes == nullptr ||
        bytes[static_cast<std::size_t>(section.size - 1U)] != 0U) {
        return Fail(report, ErrorCode::InvalidStringTable, section.file_offset,
                    section.index,
                    "string table is not NUL terminated");
    }
    return true;
}

bool ParseSymbolTable(const std::uint8_t* image, std::uint64_t file_size,
                      const std::vector<SectionInfo>& sections,
                      const SectionInfo& section, SymbolTable& table,
                      VerificationReport& report) {
    if (section.entry_size != kSymbolEntrySize ||
        section.size % kSymbolEntrySize != 0U) {
        return Fail(report, ErrorCode::InvalidSymbolTable, section.file_offset,
                    section.index,
                    "symbol table entry size or total size is invalid");
    }
    if (section.link >= sections.size()) {
        return Fail(report, ErrorCode::InvalidSymbolTable, section.file_offset,
                    section.index,
                    "symbol table string table index is out of range");
    }
    const SectionInfo& strings = sections[section.link];
    if (!ValidateStringTable(image, file_size, strings, report)) {
        return false;
    }
    if (!HasRange(strings.file_offset, strings.size, file_size)) {
        return Fail(report, ErrorCode::InvalidStringTable, strings.file_offset,
                    strings.index, "string table lies outside the image");
    }
    const std::uint8_t* string_bytes =
        At(image, strings.file_offset, strings.size, file_size);
    if (string_bytes == nullptr) {
        return Fail(report, ErrorCode::InvalidStringTable, strings.file_offset,
                    strings.index, "string table cannot be read");
    }

    const std::uint64_t symbol_count = section.size / kSymbolEntrySize;
    if (static_cast<std::uint64_t>(section.info) > symbol_count) {
        return Fail(report, ErrorCode::InvalidSymbolTable, section.file_offset,
                    section.index,
                    "symbol table sh_info exceeds the symbol count");
    }

    table.section_index = section.index;
    table.string_section_index = strings.index;
    table.symbols.clear();
    table.symbols.reserve(static_cast<std::size_t>(symbol_count));

    for (std::uint64_t index = 0U; index < symbol_count; ++index) {
        std::uint64_t entry_offset = 0U;
        if (!MultiplyOverflow(index, kSymbolEntrySize, entry_offset) ||
            !AddOverflow(section.file_offset, entry_offset, entry_offset)) {
            return Fail(report, ErrorCode::SectionRangeOverflow,
                        section.file_offset, section.index,
                        "symbol table entry offset overflows");
        }
        const std::uint8_t* entry =
            At(image, entry_offset, kSymbolEntrySize, file_size);
        if (entry == nullptr) {
            return Fail(report, ErrorCode::InvalidSymbolTable, entry_offset,
                        section.index, "symbol table entry is out of bounds");
        }

        SymbolEntry symbol;
        const std::uint32_t name_offset = ReadLe32(entry);
        if (!ReadString(string_bytes, strings.size,
                        static_cast<std::uint64_t>(name_offset),
                        symbol.name)) {
            return Fail(report, ErrorCode::InvalidSymbol, entry_offset,
                        section.index,
                        "symbol name is not NUL terminated in .strtab");
        }
        symbol.info = entry[4];
        symbol.section_index = ReadLe16(entry + 6U);
        symbol.value = ReadLe64(entry + 8U);
        symbol.size = ReadLe64(entry + 16U);

        if (symbol.section_index < kSectionIndexReserved) {
            if (static_cast<std::size_t>(symbol.section_index) >=
                sections.size()) {
                return Fail(report, ErrorCode::InvalidSymbol, entry_offset,
                            section.index,
                            "symbol section index is out of range");
            }
            const SectionInfo& target =
                sections[static_cast<std::size_t>(symbol.section_index)];
            if (symbol.value > target.size) {
                return Fail(report, ErrorCode::InvalidSymbol, entry_offset,
                            section.index,
                            "symbol value lies outside its section");
            }
            if (symbol.size != 0U &&
                target.size - symbol.value < symbol.size) {
                return Fail(report, ErrorCode::InvalidSymbol, entry_offset,
                            section.index,
                            "symbol size crosses its section boundary");
            }
        } else if (symbol.section_index != kSectionIndexAbsolute) {
            return Fail(report, ErrorCode::InvalidSymbol, entry_offset,
                        section.index,
                        "unsupported reserved symbol section index");
        }
        table.symbols.push_back(std::move(symbol));
    }
    return true;
}

bool ClassifyAllocatedSection(const SectionInfo& section,
                              PagePermission& permission,
                              std::string& message) {
    const bool writable =
        (section.flags & kSectionFlagWrite) != 0U;
    const bool executable =
        (section.flags & kSectionFlagExec) != 0U;

    if (writable && executable) {
        message = "section is both writable and executable";
        return false;
    }

    if (section.name == ".text") {
        if (!executable) {
            message = ".text must be read-only executable";
            return false;
        }
        permission = PagePermission::ReadOnlyExecutable;
        return true;
    }
    if (section.name == ".rodata" || section.name == ".ro_after_init" ||
        section.name == ".data..ro_after_init") {
        if (executable) {
            message = "read-only data section must not be executable";
            return false;
        }
        permission = PagePermission::ReadOnlyData;
        return true;
    }
    if (section.name == ".data" || section.name == ".bss") {
        if (executable) {
            message = "writable data section must not be executable";
            return false;
        }
        if (!writable) {
            message = "writable data section is missing SHF_WRITE";
            return false;
        }
        permission = PagePermission::ReadWriteData;
        return true;
    }

    if (executable) {
        permission = PagePermission::ReadOnlyExecutable;
    } else if (writable) {
        permission = PagePermission::ReadWriteData;
    } else {
        permission = PagePermission::ReadOnlyData;
    }
    return true;
}

bool RelocationWidth(std::uint32_t type, std::uint8_t& width,
                     bool& pc_relative) {
    switch (type) {
        case kRelocation64:
            width = 8U;
            pc_relative = false;
            return true;
        case kRelocationPc32:
        case kRelocationPlt32:
            width = 4U;
            pc_relative = true;
            return true;
        case kRelocation32:
        case kRelocation32S:
            width = 4U;
            pc_relative = false;
            return true;
        default:
            return false;
    }
}

bool RangeContains(WideInteger low, WideInteger high, WideInteger value) {
    return value >= low && value <= high;
}

bool CheckRelocationRange(std::uint32_t type, WideInteger value,
                          std::uint64_t& encoded) {
    switch (type) {
        case kRelocation64:
            if (!RangeContains(
                    0, static_cast<WideInteger>(
                           std::numeric_limits<std::uint64_t>::max()),
                    value)) {
                return false;
            }
            encoded = static_cast<std::uint64_t>(value);
            return true;
        case kRelocation32:
            if (!RangeContains(
                    0, static_cast<WideInteger>(
                           std::numeric_limits<std::uint32_t>::max()),
                    value)) {
                return false;
            }
            encoded = static_cast<std::uint64_t>(value);
            return true;
        case kRelocation32S:
        case kRelocationPc32:
        case kRelocationPlt32:
            if (!RangeContains(
                    static_cast<WideInteger>(
                        std::numeric_limits<std::int32_t>::min()),
                    static_cast<WideInteger>(
                        std::numeric_limits<std::int32_t>::max()),
                    value)) {
                return false;
            }
            encoded = static_cast<std::uint64_t>(
                static_cast<std::int64_t>(value));
            return true;
        default:
            return false;
    }
}

ErrorCode ResolveSymbolAddress(
    const SymbolEntry& symbol, const std::vector<SectionInfo>& sections,
    const std::vector<const VmaMapping*>& layout_by_section,
    const std::map<std::string, std::uint64_t>& exports,
    std::uint64_t& address, std::string& message) {
    if (symbol.section_index == kSectionIndexUndefined) {
        const auto found = exports.find(symbol.name);
        if (found == exports.end()) {
            message = "undefined kernel symbol '" + symbol.name +
                      "' is not in the authorized export whitelist";
            return ErrorCode::UnauthorizedKernelSymbol;
        }
        address = found->second;
        return ErrorCode::None;
    }
    if (symbol.section_index == kSectionIndexAbsolute) {
        address = symbol.value;
        return ErrorCode::None;
    }
    if (static_cast<std::size_t>(symbol.section_index) >= sections.size()) {
        message = "symbol section index is out of range";
        return ErrorCode::InvalidSymbolIndex;
    }
    const SectionInfo& target =
        sections[static_cast<std::size_t>(symbol.section_index)];
    if ((target.flags & kSectionFlagAlloc) == 0U) {
        message = "symbol '" + symbol.name +
                  "' points to a non-loadable section";
        return ErrorCode::InvalidRelocationTarget;
    }
    const VmaMapping* mapping =
        layout_by_section[static_cast<std::size_t>(symbol.section_index)];
    if (mapping == nullptr) {
        message = "symbol '" + symbol.name +
                  "' points to a section missing from the layout";
        return ErrorCode::InvalidRelocationTarget;
    }
    if (!AddOverflow(mapping->virtual_address, symbol.value, address)) {
        message = "symbol address overflows 64 bits";
        return ErrorCode::AddressOverflow;
    }
    return ErrorCode::None;
}

}  // namespace

const char* ErrorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "None";
        case ErrorCode::InvalidArgument:
            return "InvalidArgument";
        case ErrorCode::TruncatedImage:
            return "TruncatedImage";
        case ErrorCode::InvalidElfIdentification:
            return "InvalidElfIdentification";
        case ErrorCode::UnsupportedElfClass:
            return "UnsupportedElfClass";
        case ErrorCode::UnsupportedElfData:
            return "UnsupportedElfData";
        case ErrorCode::UnsupportedElfVersion:
            return "UnsupportedElfVersion";
        case ErrorCode::UnsupportedElfType:
            return "UnsupportedElfType";
        case ErrorCode::UnsupportedMachine:
            return "UnsupportedMachine";
        case ErrorCode::InvalidElfHeader:
            return "InvalidElfHeader";
        case ErrorCode::InvalidSectionHeaderTable:
            return "InvalidSectionHeaderTable";
        case ErrorCode::UnsupportedExtendedSectionIndex:
            return "UnsupportedExtendedSectionIndex";
        case ErrorCode::InvalidSectionHeader:
            return "InvalidSectionHeader";
        case ErrorCode::SectionRangeOverflow:
            return "SectionRangeOverflow";
        case ErrorCode::SectionOutOfBounds:
            return "SectionOutOfBounds";
        case ErrorCode::OverlappingFileRanges:
            return "OverlappingFileRanges";
        case ErrorCode::InvalidSectionAlignment:
            return "InvalidSectionAlignment";
        case ErrorCode::InvalidSectionNameTable:
            return "InvalidSectionNameTable";
        case ErrorCode::InvalidSectionName:
            return "InvalidSectionName";
        case ErrorCode::MissingSymbolTable:
            return "MissingSymbolTable";
        case ErrorCode::InvalidSymbolTable:
            return "InvalidSymbolTable";
        case ErrorCode::InvalidStringTable:
            return "InvalidStringTable";
        case ErrorCode::InvalidSymbol:
            return "InvalidSymbol";
        case ErrorCode::InvalidSymbolIndex:
            return "InvalidSymbolIndex";
        case ErrorCode::InvalidRelocationSection:
            return "InvalidRelocationSection";
        case ErrorCode::InvalidRelocationEntry:
            return "InvalidRelocationEntry";
        case ErrorCode::UnsupportedRelocationType:
            return "UnsupportedRelocationType";
        case ErrorCode::InvalidRelocationTarget:
            return "InvalidRelocationTarget";
        case ErrorCode::RelocationOffsetOutOfBounds:
            return "RelocationOffsetOutOfBounds";
        case ErrorCode::RelocationIntoReadOnlyData:
            return "RelocationIntoReadOnlyData";
        case ErrorCode::UnauthorizedKernelSymbol:
            return "UnauthorizedKernelSymbol";
        case ErrorCode::RelocationOverflow:
            return "RelocationOverflow";
        case ErrorCode::WritableExecutableSection:
            return "WritableExecutableSection";
        case ErrorCode::MissingAllocatedSection:
            return "MissingAllocatedSection";
        case ErrorCode::PagePermissionConflict:
            return "PagePermissionConflict";
        case ErrorCode::InvalidPageLayout:
            return "InvalidPageLayout";
        case ErrorCode::AddressOverflow:
            return "AddressOverflow";
    }
    return "Unknown";
}

Diagnostic ValidatePageIsolation(
    const std::vector<VmaMapping>& mappings) {
    struct PageInterval {
        std::uint64_t begin = 0U;
        std::uint64_t end = 0U;
        PagePermission permission = PagePermission::ReadOnlyData;
        std::uint32_t section_index = 0U;
        std::string section_name;
    };

    std::vector<PageInterval> intervals;
    intervals.reserve(mappings.size());

    for (const VmaMapping& mapping : mappings) {
        if (mapping.executable && mapping.writable) {
            return MakeDiagnostic(
                ErrorCode::WritableExecutableSection, mapping.virtual_address,
                mapping.section_index,
                "VMA '" + mapping.section_name +
                    "' is both writable and executable");
        }
        if (!mapping.readable) {
            return MakeDiagnostic(
                ErrorCode::InvalidPageLayout, mapping.virtual_address,
                mapping.section_index,
                "kernel module VMA must be readable");
        }

        const bool expected_writable =
            mapping.permission == PagePermission::ReadWriteData;
        const bool expected_executable =
            mapping.permission == PagePermission::ReadOnlyExecutable;
        if (mapping.permission != PagePermission::ReadOnlyExecutable &&
            mapping.permission != PagePermission::ReadOnlyData &&
            mapping.permission != PagePermission::ReadWriteData) {
            return MakeDiagnostic(
                ErrorCode::InvalidPageLayout, mapping.virtual_address,
                mapping.section_index,
                "VMA has an unknown permission class");
        }
        if (mapping.writable != expected_writable ||
            mapping.executable != expected_executable) {
            return MakeDiagnostic(
                ErrorCode::InvalidPageLayout, mapping.virtual_address,
                mapping.section_index,
                "VMA flags do not match its declared permission class");
        }
        if (mapping.virtual_address % kPageSize != 0U ||
            mapping.mapped_size % kPageSize != 0U) {
            return MakeDiagnostic(
                ErrorCode::InvalidPageLayout, mapping.virtual_address,
                mapping.section_index,
                "VMA address and mapped size must be 4KB aligned");
        }
        if (mapping.virtual_size > mapping.mapped_size) {
            return MakeDiagnostic(
                ErrorCode::InvalidPageLayout, mapping.virtual_address,
                mapping.section_index,
                "VMA virtual size exceeds its mapped size");
        }
        if (mapping.mapped_size == 0U) {
            continue;
        }

        std::uint64_t end = 0U;
        if (!AddOverflow(mapping.virtual_address, mapping.mapped_size, end)) {
            return MakeDiagnostic(
                ErrorCode::AddressOverflow, mapping.virtual_address,
                mapping.section_index, "VMA address range overflows 64 bits");
        }
        PageInterval interval;
        interval.begin = mapping.virtual_address;
        interval.end = end;
        interval.permission = mapping.permission;
        interval.section_index = mapping.section_index;
        interval.section_name = mapping.section_name;
        intervals.push_back(std::move(interval));
    }

    std::sort(intervals.begin(), intervals.end(),
              [](const PageInterval& left, const PageInterval& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.end < right.end;
              });

    for (std::size_t index = 1U; index < intervals.size(); ++index) {
        const PageInterval& previous = intervals[index - 1U];
        const PageInterval& current = intervals[index];
        if (current.begin >= previous.end) {
            continue;
        }
        if (current.permission != previous.permission) {
            return MakeDiagnostic(
                ErrorCode::PagePermissionConflict, current.begin,
                current.section_index,
                "sections '" + previous.section_name + "' and '" +
                    current.section_name +
                    "' with different permissions share a 4KB page");
        }
        return MakeDiagnostic(
            ErrorCode::InvalidPageLayout, current.begin,
            current.section_index,
            "VMA ranges overlap: '" + previous.section_name + "' and '" +
                current.section_name + "'");
    }
    return Diagnostic{};
}

VerificationReport VerifyElf64Relocatable(
    const std::uint8_t* image, std::size_t image_size,
    const VerificationOptions& options) {
    VerificationReport report;
    if (image == nullptr) {
        Fail(report, ErrorCode::InvalidArgument, 0U, 0U,
             "ELF image pointer is null");
        return report;
    }
    const std::uint64_t file_size = static_cast<std::uint64_t>(image_size);
    if (file_size < kElfHeaderSize) {
        Fail(report, ErrorCode::TruncatedImage, 0U, 0U,
             "image is smaller than an ELF64 header");
        return report;
    }

    if (image[0] != 0x7fU || image[1] != 'E' || image[2] != 'L' ||
        image[3] != 'F') {
        Fail(report, ErrorCode::InvalidElfIdentification, 0U, 0U,
             "ELF magic is invalid");
        return report;
    }
    if (image[4] != 2U) {
        Fail(report, ErrorCode::UnsupportedElfClass, 4U, 0U,
             "only ELFCLASS64 is supported");
        return report;
    }
    if (image[5] != 1U) {
        Fail(report, ErrorCode::UnsupportedElfData, 5U, 0U,
             "only little-endian ELF64 is supported");
        return report;
    }
    if (image[6] != 1U || ReadLe32(image + 20U) != 1U) {
        Fail(report, ErrorCode::UnsupportedElfVersion, 6U, 0U,
             "unsupported ELF version");
        return report;
    }
    if (ReadLe16(image + 16U) != kElfTypeRel) {
        Fail(report, ErrorCode::UnsupportedElfType, 16U, 0U,
             "ELF image is not ET_REL");
        return report;
    }
    if (ReadLe16(image + 18U) != kElfMachineX86_64) {
        Fail(report, ErrorCode::UnsupportedMachine, 18U, 0U,
             "ELF image is not x86-64");
        return report;
    }

    const std::uint16_t elf_header_size = ReadLe16(image + 52U);
    const std::uint16_t program_header_size = ReadLe16(image + 54U);
    const std::uint16_t program_header_count = ReadLe16(image + 56U);
    const std::uint16_t section_header_size = ReadLe16(image + 58U);
    const std::uint16_t section_count = ReadLe16(image + 60U);
    const std::uint16_t section_name_index = ReadLe16(image + 62U);
    const std::uint64_t program_header_offset = ReadLe64(image + 32U);
    const std::uint64_t section_header_offset = ReadLe64(image + 40U);

    if (elf_header_size != kElfHeaderSize ||
        section_header_size != kSectionHeaderSize) {
        Fail(report, ErrorCode::InvalidElfHeader, 52U, 0U,
             "unexpected ELF or section header size");
        return report;
    }
    if (section_count == 0U) {
        Fail(report, ErrorCode::UnsupportedExtendedSectionIndex, 60U, 0U,
             "extended section counts are not supported");
        return report;
    }
    if (section_name_index == 0xffffU ||
        section_name_index >= section_count) {
        Fail(report, ErrorCode::InvalidSectionHeaderTable, 62U, 0U,
             "section name string table index is invalid");
        return report;
    }

    std::uint64_t section_table_bytes = 0U;
    if (!MultiplyOverflow(section_count, kSectionHeaderSize,
                          section_table_bytes) ||
        !HasRange(section_header_offset, section_table_bytes, file_size)) {
        Fail(report, ErrorCode::InvalidSectionHeaderTable,
             section_header_offset, 0U,
             "section header table is out of bounds or overflows");
        return report;
    }

    std::uint64_t program_table_bytes = 0U;
    if (program_header_count != 0U) {
        if (program_header_size < kProgramHeaderSize) {
            Fail(report, ErrorCode::InvalidElfHeader, 54U, 0U,
                 "program header size is too small");
            return report;
        }
        if (!MultiplyOverflow(program_header_count, program_header_size,
                              program_table_bytes) ||
            !HasRange(program_header_offset, program_table_bytes,
                      file_size)) {
            Fail(report, ErrorCode::InvalidElfHeader,
                 program_header_offset, 0U,
                 "program header table is out of bounds or overflows");
            return report;
        }
    }

    std::vector<SectionInfo> sections;
    sections.reserve(static_cast<std::size_t>(section_count));
    std::vector<FileExtent> extents;
    extents.push_back(FileExtent{0U, kElfHeaderSize, ExtentKind::ElfHeader,
                                 kNoIndex});
    if (program_table_bytes != 0U) {
        std::uint64_t program_end = 0U;
        AddOverflow(program_header_offset, program_table_bytes, program_end);
        extents.push_back(FileExtent{program_header_offset, program_end,
                                     ExtentKind::ProgramHeaders, kNoIndex});
    }
    {
        std::uint64_t section_table_end = 0U;
        AddOverflow(section_header_offset, section_table_bytes,
                    section_table_end);
        extents.push_back(FileExtent{section_header_offset,
                                     section_table_end,
                                     ExtentKind::SectionHeaders, kNoIndex});
    }

    for (std::uint32_t index = 0U; index < section_count; ++index) {
        std::uint64_t entry_offset = 0U;
        if (!MultiplyOverflow(index, kSectionHeaderSize, entry_offset) ||
            !AddOverflow(section_header_offset, entry_offset,
                         entry_offset)) {
            Fail(report, ErrorCode::SectionRangeOverflow,
                 section_header_offset, index,
                 "section header entry offset overflows");
            return report;
        }
        const std::uint8_t* entry =
            At(image, entry_offset, kSectionHeaderSize, file_size);
        if (entry == nullptr) {
            Fail(report, ErrorCode::InvalidSectionHeaderTable, entry_offset,
                 index, "section header entry is out of bounds");
            return report;
        }

        SectionInfo section;
        section.index = index;
        section.type = ReadLe32(entry + 4U);
        section.flags = ReadLe64(entry + 8U);
        section.address = ReadLe64(entry + 16U);
        section.file_offset = ReadLe64(entry + 24U);
        section.size = ReadLe64(entry + 32U);
        section.link = ReadLe32(entry + 40U);
        section.info = ReadLe32(entry + 44U);
        section.alignment = ReadLe64(entry + 48U);
        section.entry_size = ReadLe64(entry + 56U);

        if (!CheckedPowerOfTwo(section.alignment)) {
            Fail(report, ErrorCode::InvalidSectionAlignment, entry_offset + 48U,
                 index, "section alignment is not a power of two");
            return report;
        }
        if (section.file_offset > file_size) {
            Fail(report, ErrorCode::SectionOutOfBounds, entry_offset + 24U,
                 index, "section offset is beyond the image");
            return report;
        }
        std::uint64_t section_end = 0U;
        if (!AddOverflow(section.file_offset, section.size, section_end)) {
            Fail(report, ErrorCode::SectionRangeOverflow,
                 entry_offset + 24U, index,
                 "section offset plus size overflows 64 bits");
            return report;
        }
        if (section.type != kSectionNobits &&
            !HasRange(section.file_offset, section.size, file_size)) {
            Fail(report, ErrorCode::SectionOutOfBounds, entry_offset + 24U,
                 index, "section data lies outside the image");
            return report;
        }
        if (section.type != kSectionNobits && section.size != 0U) {
            extents.push_back(FileExtent{section.file_offset, section_end,
                                         ExtentKind::SectionData, index});
        }
        if ((section.flags & kSectionFlagWrite) != 0U &&
            (section.flags & kSectionFlagExec) != 0U) {
            Fail(report, ErrorCode::WritableExecutableSection,
                 entry_offset + 8U, index,
                 "section has both SHF_WRITE and SHF_EXECINSTR");
            return report;
        }
        sections.push_back(std::move(section));
    }

    std::sort(extents.begin(), extents.end(),
              [](const FileExtent& left, const FileExtent& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.end < right.end;
              });
    for (std::size_t index = 1U; index < extents.size(); ++index) {
        const FileExtent& previous = extents[index - 1U];
        const FileExtent& current = extents[index];
        if (current.begin < previous.end) {
            Fail(report, ErrorCode::OverlappingFileRanges, current.begin,
                 current.section_index,
                 std::string("overlapping ") + ExtentKindName(previous.kind) +
                     " and " + ExtentKindName(current.kind));
            return report;
        }
    }

    const SectionInfo& section_names =
        sections[static_cast<std::size_t>(section_name_index)];
    if (!ValidateStringTable(image, file_size, section_names, report)) {
        return report;
    }
    const std::uint8_t* section_name_bytes =
        At(image, section_names.file_offset, section_names.size, file_size);
    if (section_name_bytes == nullptr) {
        Fail(report, ErrorCode::InvalidSectionNameTable,
             section_names.file_offset, section_names.index,
             "section name string table cannot be read");
        return report;
    }
    for (SectionInfo& section : sections) {
        const std::uint64_t name_offset = ReadLe32(
            At(image, section_header_offset +
                          static_cast<std::uint64_t>(section.index) *
                              kSectionHeaderSize,
               kSectionHeaderSize, file_size));
        if (!ReadString(section_name_bytes, section_names.size, name_offset,
                        section.name)) {
            Fail(report, ErrorCode::InvalidSectionName,
                 section_header_offset +
                     static_cast<std::uint64_t>(section.index) *
                         kSectionHeaderSize,
                 section.index,
                 "section name is not NUL terminated in .shstrtab");
            return report;
        }
    }
    report.sections = sections;

    bool has_symtab = false;
    bool has_strtab = false;
    bool has_allocated_section = false;
    std::vector<SymbolTable> symbol_tables;
    std::vector<std::uint32_t> symbol_table_by_section(
        sections.size(), kNoIndex);

    for (const SectionInfo& section : sections) {
        if (section.type == kSectionStrtab) {
            if (!ValidateStringTable(image, file_size, section, report)) {
                return report;
            }
            if (section.name == ".strtab") {
                has_strtab = true;
            }
        }
        if ((section.flags & kSectionFlagAlloc) != 0U) {
            has_allocated_section = true;
            PagePermission permission = PagePermission::ReadOnlyData;
            std::string message;
            if (!ClassifyAllocatedSection(section, permission, message)) {
                Fail(report, ErrorCode::InvalidSectionHeader,
                     section.file_offset, section.index, std::move(message));
                return report;
            }
            (void)permission;
        }
        if (section.type == kSectionSymtab) {
            has_symtab = true;
            SymbolTable table;
            if (!ParseSymbolTable(image, file_size, sections, section, table,
                                  report)) {
                return report;
            }
            symbol_table_by_section[static_cast<std::size_t>(section.index)] =
                static_cast<std::uint32_t>(symbol_tables.size());
            symbol_tables.push_back(std::move(table));
        }
    }
    if (!has_symtab) {
        Fail(report, ErrorCode::MissingSymbolTable, section_header_offset, 0U,
             "no SHT_SYMTAB section was found");
        return report;
    }
    if (!has_strtab) {
        Fail(report, ErrorCode::InvalidStringTable, section_header_offset, 0U,
             "no .strtab string table was found");
        return report;
    }
    if (!has_allocated_section) {
        Fail(report, ErrorCode::MissingAllocatedSection,
             section_header_offset, 0U,
             "module has no SHF_ALLOC section");
        return report;
    }

    std::vector<VmaMapping> layout;
    layout.reserve(sections.size());
    std::uint64_t cursor = 0U;
    if (!AlignUp(options.base_address, kPageSize, cursor)) {
        Fail(report, ErrorCode::AddressOverflow, 0U, 0U,
             "module base address cannot be aligned");
        return report;
    }
    const PagePermission permission_order[] = {
        PagePermission::ReadOnlyExecutable,
        PagePermission::ReadOnlyData,
        PagePermission::ReadWriteData,
    };
    for (PagePermission requested : permission_order) {
        for (const SectionInfo& section : sections) {
            if ((section.flags & kSectionFlagAlloc) == 0U) {
                continue;
            }
            PagePermission permission = PagePermission::ReadOnlyData;
            std::string message;
            if (!ClassifyAllocatedSection(section, permission, message)) {
                Fail(report, ErrorCode::InvalidSectionHeader,
                     section.file_offset, section.index, std::move(message));
                return report;
            }
            if (permission != requested) {
                continue;
            }

            if (!AlignUp(cursor, kPageSize, cursor)) {
                Fail(report, ErrorCode::AddressOverflow, 0U, section.index,
                     "VMA base address overflows");
                return report;
            }
            std::uint64_t mapped_size = 0U;
            if (!AlignUp(section.size, kPageSize, mapped_size)) {
                Fail(report, ErrorCode::AddressOverflow, 0U, section.index,
                     "VMA mapped size overflows");
                return report;
            }

            VmaMapping mapping;
            mapping.section_index = section.index;
            mapping.section_name = section.name;
            mapping.permission = permission;
            mapping.virtual_address = cursor;
            mapping.virtual_size = section.size;
            mapping.mapped_size = mapped_size;
            mapping.file_offset = section.file_offset;
            mapping.readable = true;
            mapping.writable =
                permission == PagePermission::ReadWriteData;
            mapping.executable =
                permission == PagePermission::ReadOnlyExecutable;
            layout.push_back(std::move(mapping));

            if (!AddOverflow(cursor, mapped_size, cursor)) {
                Fail(report, ErrorCode::AddressOverflow, 0U, section.index,
                     "VMA address cursor overflows");
                return report;
            }
        }
    }

    Diagnostic page_diagnostic = ValidatePageIsolation(layout);
    if (!page_diagnostic.ok()) {
        report.diagnostic = std::move(page_diagnostic);
        return report;
    }
    report.layout = layout;

    std::vector<const VmaMapping*> layout_by_section(
        sections.size(), nullptr);
    for (const VmaMapping& mapping : report.layout) {
        layout_by_section[static_cast<std::size_t>(mapping.section_index)] =
            &mapping;
    }

    for (const SectionInfo& relocation_section : sections) {
        if (relocation_section.type != kSectionRela) {
            continue;
        }
        if (relocation_section.entry_size != kRelaEntrySize ||
            relocation_section.size % kRelaEntrySize != 0U) {
            Fail(report, ErrorCode::InvalidRelocationSection,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "SHT_RELA entry size or total size is invalid");
            return report;
        }
        if (relocation_section.link >= sections.size() ||
            sections[static_cast<std::size_t>(relocation_section.link)].type !=
                kSectionSymtab) {
            Fail(report, ErrorCode::InvalidRelocationSection,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "SHT_RELA sh_link does not reference a symbol table");
            return report;
        }
        if (relocation_section.info >= sections.size()) {
            Fail(report, ErrorCode::InvalidRelocationTarget,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "SHT_RELA sh_info target section is out of range");
            return report;
        }

        const SectionInfo& target =
            sections[static_cast<std::size_t>(relocation_section.info)];
        if ((target.flags & kSectionFlagAlloc) == 0U ||
            target.type == kSectionNull) {
            Fail(report, ErrorCode::InvalidRelocationTarget,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "relocation target section is not loadable");
            return report;
        }
        const VmaMapping* target_mapping =
            layout_by_section[static_cast<std::size_t>(target.index)];
        if (target_mapping == nullptr) {
            Fail(report, ErrorCode::InvalidRelocationTarget,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "relocation target section has no VMA mapping");
            return report;
        }
        if (target_mapping->permission == PagePermission::ReadOnlyData) {
            Fail(report, ErrorCode::RelocationIntoReadOnlyData,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "relocation writes into read-only data section '" +
                     target.name + "'");
            return report;
        }

        const std::uint32_t symbol_table_index =
            symbol_table_by_section
                [static_cast<std::size_t>(relocation_section.link)];
        if (symbol_table_index == kNoIndex ||
            static_cast<std::size_t>(symbol_table_index) >=
                symbol_tables.size()) {
            Fail(report, ErrorCode::InvalidRelocationSection,
                 relocation_section.file_offset,
                 relocation_section.index,
                 "relocation symbol table was not parsed");
            return report;
        }
        const SymbolTable& symbols =
            symbol_tables[static_cast<std::size_t>(symbol_table_index)];

        const std::uint64_t relocation_count =
            relocation_section.size / kRelaEntrySize;
        for (std::uint64_t index = 0U; index < relocation_count; ++index) {
            std::uint64_t relative_offset = 0U;
            std::uint64_t entry_offset = 0U;
            if (!MultiplyOverflow(index, kRelaEntrySize,
                                  relative_offset) ||
                !AddOverflow(relocation_section.file_offset,
                             relative_offset, entry_offset)) {
                Fail(report, ErrorCode::SectionRangeOverflow,
                     relocation_section.file_offset,
                     relocation_section.index,
                     "relocation entry offset overflows");
                return report;
            }
            const std::uint8_t* entry =
                At(image, entry_offset, kRelaEntrySize, file_size);
            if (entry == nullptr) {
                Fail(report, ErrorCode::InvalidRelocationEntry, entry_offset,
                     relocation_section.index,
                     "relocation entry is out of bounds");
                return report;
            }

            const std::uint64_t relocation_offset = ReadLe64(entry);
            const std::uint64_t relocation_info = ReadLe64(entry + 8U);
            const std::int64_t addend =
                SignedFromBits(ReadLe64(entry + 16U));
            const std::uint32_t symbol_index =
                static_cast<std::uint32_t>(relocation_info >> 32U);
            const std::uint32_t relocation_type =
                static_cast<std::uint32_t>(
                    relocation_info & 0xffffffffULL);

            std::uint8_t width = 0U;
            bool pc_relative = false;
            if (!RelocationWidth(relocation_type, width, pc_relative)) {
                Fail(report, ErrorCode::UnsupportedRelocationType,
                     entry_offset + 8U, relocation_section.index,
                     "unsupported x86-64 relocation type " +
                         std::to_string(relocation_type));
                return report;
            }
            if (relocation_offset > target.size ||
                static_cast<std::uint64_t>(width) >
                    target.size - relocation_offset) {
                Fail(report, ErrorCode::RelocationOffsetOutOfBounds,
                     entry_offset, relocation_section.index,
                     "r_offset plus write width crosses the target section "
                     "boundary");
                return report;
            }
            if (symbol_index >= symbols.symbols.size()) {
                Fail(report, ErrorCode::InvalidSymbolIndex, entry_offset + 8U,
                     relocation_section.index,
                     "relocation symbol index is out of range");
                return report;
            }

            const SymbolEntry& symbol =
                symbols.symbols[static_cast<std::size_t>(symbol_index)];
            std::uint64_t symbol_address = 0U;
            std::string message;
            const ErrorCode symbol_error = ResolveSymbolAddress(
                symbol, sections, layout_by_section,
                options.authorized_exports, symbol_address, message);
            if (symbol_error != ErrorCode::None) {
                Fail(report, symbol_error,
                     entry_offset + 8U, relocation_section.index,
                     std::move(message));
                return report;
            }

            std::uint64_t place_address = 0U;
            if (!AddOverflow(target_mapping->virtual_address,
                             relocation_offset, place_address)) {
                Fail(report, ErrorCode::AddressOverflow, entry_offset,
                     relocation_section.index,
                     "relocation place address overflows 64 bits");
                return report;
            }

            const WideInteger wide_symbol =
                static_cast<WideInteger>(symbol_address);
            const WideInteger wide_addend =
                static_cast<WideInteger>(addend);
            const WideInteger wide_place =
                static_cast<WideInteger>(place_address);
            const WideInteger computed =
                pc_relative
                    ? wide_symbol + wide_addend - wide_place
                    : wide_symbol + wide_addend;

            std::uint64_t encoded = 0U;
            if (!CheckRelocationRange(relocation_type, computed, encoded)) {
                Fail(report, ErrorCode::RelocationOverflow,
                     entry_offset + 16U, relocation_section.index,
                     "relocation value does not fit its 32/64-bit field");
                return report;
            }

            RelocationInfo relocation;
            relocation.relocation_section_index = relocation_section.index;
            relocation.target_section_index = target.index;
            relocation.symbol_index = symbol_index;
            relocation.type = relocation_type;
            relocation.offset = relocation_offset;
            relocation.addend = addend;
            relocation.computed_value = encoded;
            relocation.width = width;
            relocation.pc_relative = pc_relative;
            relocation.target_section_name = target.name;
            relocation.symbol_name = symbol.name;
            report.relocations.push_back(std::move(relocation));
        }
    }

    return report;
}

VerificationReport VerifyElf64Relocatable(
    const std::vector<std::uint8_t>& image,
    const VerificationOptions& options) {
    return VerifyElf64Relocatable(image.data(), image.size(), options);
}

}  // namespace kmod_verifier
