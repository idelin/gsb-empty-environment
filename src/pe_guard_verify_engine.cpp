// pe_guard_verify_engine.cpp
//
// Core verification pipeline: structural parsing, load config decoding,
// guard table walks, target classification and .pdata/export cross checks.

#include "pe_guard_verify.hpp"
#include "pe_guard_pe_structs.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <string>

namespace peguard {

using detail::ByteReader;
using detail::DataDirectory;
using detail::DosHeader;
using detail::ExportDirectory;
using detail::FileHeader;
using detail::kDosSignature;
using detail::kPeSignature;
using detail::LoadConfigDirectory64;
using detail::NtHeaders64;
using detail::OptionalHeader64;
using detail::RuntimeFunctionEntry;
using detail::SectionHeader;

namespace {

constexpr std::uint32_t kMaxSectionCount = 96u;
constexpr std::uint32_t kLoadConfigMinSize = 0x94u;

struct Context {
    ByteReader reader;
    VerifyReport report;
    VerifyPolicy policy;
    OptionalHeader64 optional{};
    std::vector<SectionInfo> sections;
    const DataDirectory* load_config_dir = nullptr;
    const DataDirectory* import_dir = nullptr;
    const DataDirectory* export_dir = nullptr;
    const DataDirectory* exception_dir = nullptr;
    std::set<std::uint32_t> cf_targets;

    Context(const std::uint8_t* data, std::size_t size, VerifyPolicy p)
        : reader(data, size), policy(std::move(p)) {}

    void add(IssueSeverity severity, IssueCode code, std::uint32_t rva,
             std::string message) {
        report.issues.push_back(
            Issue{severity, code, rva, std::move(message)});
    }

    void error(IssueCode code, std::uint32_t rva, std::string message) {
        add(IssueSeverity::kError, code, rva, std::move(message));
    }

    void warning(IssueCode code, std::uint32_t rva, std::string message) {
        add(IssueSeverity::kWarning, code, rva, std::move(message));
    }

    bool fail(IssueCode code, std::uint32_t rva, std::string message) {
        error(code, rva, std::move(message));
        return false;
    }
};

std::string section_display_name(const char raw[8]) {
    std::size_t length = 0;
    while (length < 8u && raw[length] != '\0') {
        ++length;
    }
    return std::string(raw, length);
}

// RVA -> file offset. Returns false when the RVA does not fall inside a
// section's initialized virtual span or the mapped bytes exceed the file.
bool rva_to_offset(const Context& ctx, std::uint32_t rva,
                   std::uint32_t length, std::size_t& offset) {
    for (const SectionInfo& section : ctx.sections) {
        if (section.raw_size == 0u || rva < section.virtual_address) {
            continue;
        }
        std::uint64_t relative =
            static_cast<std::uint64_t>(rva) - section.virtual_address;
        if (relative >= section.raw_size) {
            continue;
        }
        std::uint64_t end = relative + length;
        if (end > section.raw_size) {
            return false;
        }
        offset = static_cast<std::size_t>(section.raw_offset) +
                 static_cast<std::size_t>(relative);
        return true;
    }
    return false;
}

const SectionInfo* find_section(const Context& ctx, std::uint32_t rva) {
    for (const SectionInfo& section : ctx.sections) {
        if (section.raw_size == 0u) {
            continue;
        }
        if (rva >= section.virtual_address &&
            rva < (section.virtual_address + section.raw_size)) {
            return &section;
        }
    }
    return nullptr;
}

// Classifies an RVA by virtual span (including zero-raw BSS), independent of
// whether the address has initialized raw bytes.
const SectionInfo* find_virtual_section(const Context& ctx,
                                        std::uint32_t rva) {
    for (const SectionInfo& section : ctx.sections) {
        std::uint32_t span = section.virtual_size;
        if (span == 0u) {
            continue;
        }
        std::uint64_t end64 =
            static_cast<std::uint64_t>(section.virtual_address) + span;
        if (end64 > (std::numeric_limits<std::uint32_t>::max)()) {
            continue;
        }
        if (rva >= section.virtual_address &&
            rva < (section.virtual_address + span)) {
            return &section;
        }
    }
    return nullptr;
}

// Converts a full 64-bit virtual address (as stored in the load config
// directory) into an RVA, rejecting forged pointers outside the image span.
bool va_to_rva(Context& ctx, std::uint64_t va, std::uint32_t& rva) {
    if (va == 0u) {
        rva = 0u;
        return true;
    }
    std::uint64_t base = ctx.optional.image_base;
    std::uint64_t image_size = ctx.optional.size_of_image;
    if (va < base) {
        return false;
    }
    std::uint64_t delta = va - base;
    if (delta >= image_size) {
        return false;
    }
    rva = static_cast<std::uint32_t>(delta);
    return true;
}

bool inside_directory(const DataDirectory* directory, std::uint32_t rva) {
    if (directory == nullptr || directory->virtual_address == 0u) {
        return false;
    }
    std::uint64_t end =
        static_cast<std::uint64_t>(directory->virtual_address) +
        directory->size;
    return rva >= directory->virtual_address &&
           static_cast<std::uint64_t>(rva) < end;
}

// Validates one indirect-call / longjmp / EH-continuation target RVA.
bool validate_guard_target(Context& ctx, std::uint32_t rva,
                           IssueCode not_executable_code) {
    const SectionInfo* section = find_virtual_section(ctx, rva);
    if (section == nullptr) {
        ctx.error(IssueCode::kGuardTargetInSectionHole, rva,
                  "guard target RVA does not fall inside any section");
        return false;
    }
    if (section->is_writable()) {
        ctx.error(IssueCode::kGuardTargetWritableSection, rva,
                  "guard target resolves into a writable section");
        return false;
    }
    if (inside_directory(ctx.import_dir, rva)) {
        ctx.error(IssueCode::kGuardTargetInsideImportDirectory, rva,
                  "guard target resolves into the import directory");
        return false;
    }
    if (!section->is_executable()) {
        ctx.error(not_executable_code, rva,
                  "guard target is outside an executable section");
        return false;
    }
    return true;
}

bool parse_headers(Context& ctx) {
    const ByteReader& reader = ctx.reader;
    if (reader.size() < sizeof(DosHeader)) {
        return ctx.fail(IssueCode::kInputTooSmall, 0u,
                        "image smaller than an IMAGE_DOS_HEADER");
    }

    DosHeader dos{};
    if (!reader.read_struct(0u, dos) ||
        dos.e_magic != static_cast<std::uint16_t>(kDosSignature)) {
        return ctx.fail(IssueCode::kInvalidDosSignature, 0u,
                        "missing MZ signature");
    }

    if (dos.e_lfanew < 0 ||
        !reader.in_bounds(static_cast<std::size_t>(dos.e_lfanew),
                          sizeof(NtHeaders64))) {
        return ctx.fail(IssueCode::kElfNewHeaderOutOfBounds, 0u,
                        "e_lfanew points outside the image");
    }

    std::size_t nt_offset = static_cast<std::size_t>(dos.e_lfanew);
    NtHeaders64 nt{};
    if (!reader.read_struct(nt_offset, nt) || nt.signature != kPeSignature) {
        return ctx.fail(IssueCode::kInvalidPeSignature, 0u,
                        "missing PE\\0\\0 signature");
    }

    const FileHeader& file = nt.file_header;
    if (file.machine != kImageFileMachineAmd64 &&
        file.machine != kImageFileMachineArm64) {
        return ctx.fail(IssueCode::kUnsupportedMachine, 0u,
                        "only PE32+ x64/ARM64 images are supported");
    }

    if (nt.optional_header.magic != kImageNtOptionalHdr64Magic) {
        return ctx.fail(IssueCode::kInvalidOptionalHeaderMagic, 0u,
                        "optional header magic is not PE32+ (0x20B)");
    }

    if (file.size_of_optional_header <
        static_cast<std::uint16_t>(sizeof(OptionalHeader64))) {
        return ctx.fail(IssueCode::kTruncatedOptionalHeader, 0u,
                        "SizeOfOptionalHeader cannot hold the PE32+ header");
    }

    if (nt.optional_header.number_of_rva_and_sizes <
        kMinDataDirectoryCount) {
        return ctx.fail(IssueCode::kDataDirectoryOutOfBounds, 0u,
                        "fewer than 16 data directories declared");
    }

    if (file.number_of_sections > kMaxSectionCount) {
        return ctx.fail(IssueCode::kTooManySections, 0u,
                        "section count exceeds the supported limit");
    }

    std::uint64_t table_bytes =
        static_cast<std::uint64_t>(file.number_of_sections) *
        sizeof(SectionHeader);
    std::uint64_t table_end64 =
        nt_offset + offsetof(NtHeaders64, optional_header) +
        file.size_of_optional_header + table_bytes;
    if (table_end64 > reader.size()) {
        return ctx.fail(IssueCode::kSectionTableOutOfBounds, 0u,
                        "section table runs past the end of the file");
    }

    ctx.optional = nt.optional_header;
    ctx.report.image_base = nt.optional_header.image_base;
    ctx.report.size_of_image = nt.optional_header.size_of_image;
    return true;
}

bool parse_sections(Context& ctx) {
    const ByteReader& reader = ctx.reader;
    DosHeader dos{};
    reader.read_struct(0u, dos);
    std::size_t nt_offset = static_cast<std::size_t>(dos.e_lfanew);

    FileHeader file{};
    reader.read_struct(nt_offset + offsetof(NtHeaders64, file_header), file);

    std::size_t section_offset =
        nt_offset + offsetof(NtHeaders64, optional_header) +
        file.size_of_optional_header;

    for (std::uint16_t index = 0; index < file.number_of_sections; ++index) {
        SectionHeader header{};
        std::size_t at =
            section_offset +
            static_cast<std::size_t>(index) * sizeof(header);
        if (!reader.read_struct(at, header)) {
            ctx.error(IssueCode::kSectionTableOutOfBounds, 0u,
                      "section header is truncated");
            return false;
        }
        SectionInfo info;
        info.name = section_display_name(header.name);
        info.virtual_address = header.virtual_address;
        info.virtual_size = header.virtual_size;
        info.raw_offset = header.pointer_to_raw_data;
        info.raw_size = header.size_of_raw_data;
        info.characteristics = header.characteristics;
        ctx.sections.push_back(info);
    }

    std::vector<SectionInfo> virtual_ordered = ctx.sections;
    std::sort(virtual_ordered.begin(), virtual_ordered.end(),
              [](const SectionInfo& a, const SectionInfo& b) {
                  return a.virtual_address < b.virtual_address;
              });
    for (std::size_t i = 1u; i < virtual_ordered.size(); ++i) {
        const SectionInfo& previous = virtual_ordered[i - 1u];
        const SectionInfo& current = virtual_ordered[i];
        if (previous.virtual_size > 0u &&
            current.virtual_address <
                previous.virtual_address + previous.virtual_size) {
            ctx.error(IssueCode::kSectionVirtualOverlap,
                      current.virtual_address,
                      "sections overlap in virtual address space");
        }
    }

    std::vector<SectionInfo> raw_ordered = ctx.sections;
    std::sort(raw_ordered.begin(), raw_ordered.end(),
              [](const SectionInfo& a, const SectionInfo& b) {
                  return a.raw_offset < b.raw_offset;
              });
    for (std::size_t i = 1u; i < raw_ordered.size(); ++i) {
        const SectionInfo& previous = raw_ordered[i - 1u];
        const SectionInfo& current = raw_ordered[i];
        if (previous.raw_size > 0u && current.raw_offset > 0u &&
            current.raw_offset < previous.raw_offset + previous.raw_size) {
            ctx.error(IssueCode::kSectionRawOverlap, current.raw_offset,
                      "sections overlap in raw file space");
        }
    }

    for (const SectionInfo& section : ctx.sections) {
        if (section.raw_size > 0u) {
            std::uint64_t end =
                static_cast<std::uint64_t>(section.raw_offset) +
                section.raw_size;
            if (end > reader.size()) {
                ctx.error(IssueCode::kRvaRangeOutOfBounds,
                          section.virtual_address,
                          "section raw data runs past the end of the file");
            }
        }
    }
    ctx.report.sections = ctx.sections;
    return !ctx.report.has_error();
}

bool select_directories(Context& ctx) {
    const OptionalHeader64& optional = ctx.optional;
    auto directory_at = [&](std::uint32_t index) -> const DataDirectory* {
        if (index >= optional.number_of_rva_and_sizes) {
            return nullptr;
        }
        return &optional.data_directory[index];
    };
    ctx.load_config_dir = directory_at(kDirEntryLoadConfig);
    ctx.import_dir = directory_at(kDirEntryImport);
    ctx.export_dir = directory_at(kDirEntryExport);
    ctx.exception_dir = directory_at(kDirEntryException);

    if (ctx.load_config_dir == nullptr ||
        ctx.load_config_dir->virtual_address == 0u ||
        ctx.load_config_dir->size == 0u) {
        ctx.error(IssueCode::kLoadConfigMissing, 0u,
                  "IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG is absent");
        return false;
    }
    return true;
}

void check_dll_characteristics(Context& ctx) {
    std::uint16_t flags = ctx.optional.dll_characteristics;
    if ((flags & kImageDllCharacteristicGuardCf) == 0u) {
        ctx.error(IssueCode::kMissingGuardCf, 0u,
                  "DllCharacteristics lacks IMAGE_DLLCHARACTERISTICS_GUARD_CF");
    }
    if (ctx.policy.require_high_entropy_va &&
        (flags & kImageDllCharacteristicHighEntropyVa) == 0u) {
        ctx.error(IssueCode::kMissingHighEntropyVa, 0u,
                  "DllCharacteristics lacks HIGH_ENTROPY_VA");
    }
    if (ctx.policy.require_dynamic_base &&
        (flags & kImageDllCharacteristicDynamicBase) == 0u) {
        ctx.error(IssueCode::kMissingDynamicBase, 0u,
                  "DllCharacteristics lacks DYNAMIC_BASE");
    }
    if (ctx.policy.require_nx_compat &&
        (flags & kImageDllCharacteristicNxCompat) == 0u) {
        ctx.error(IssueCode::kMissingNxCompat, 0u,
                  "DllCharacteristics lacks NX_COMPAT");
    }
}

bool parse_load_config(Context& ctx,
                       LoadConfigDirectory64& load_config) {
    const DataDirectory& directory = *ctx.load_config_dir;
    std::size_t mapped_offset = 0u;
    if (!rva_to_offset(ctx, directory.virtual_address, directory.size,
                       mapped_offset)) {
        ctx.error(IssueCode::kRvaRangeOutOfBounds, directory.virtual_address,
                  "load config directory is not fully mapped into the file");
        return false;
    }

    // The directory must hold at least the CFG-era header (through GuardFlags).
    if (directory.size < kLoadConfigMinSize) {
        ctx.error(IssueCode::kLoadConfigTruncated, directory.virtual_address,
                  "load config directory is smaller than the CFG header");
        return false;
    }

    std::uint32_t declared_size = 0u;
    if (!ctx.reader.read_u32(mapped_offset, declared_size)) {
        ctx.error(IssueCode::kLoadConfigTruncated, directory.virtual_address,
                  "cannot read the load config Size field");
        return false;
    }
    if (declared_size < kLoadConfigMinSize) {
        ctx.error(IssueCode::kLoadConfigTruncated, directory.virtual_address,
                  "declared load config Size predates the CFG fields");
        return false;
    }
    if (static_cast<std::uint64_t>(declared_size) > directory.size) {
        ctx.error(IssueCode::kLoadConfigSizeMismatch,
                  directory.virtual_address,
                  "declared load config Size exceeds the directory size");
        return false;
    }

    std::size_t readable = (std::min)(
        static_cast<std::size_t>(declared_size),
        static_cast<std::size_t>(directory.size));
    if (readable < sizeof(LoadConfigDirectory64)) {
        // Older toolchains legitimately emit smaller headers; zero-fill the
        // tail so optional fields read as zero while the declared prefix is
        // still fully validated below.
        LoadConfigDirectory64 partial{};
        std::memcpy(&partial, ctx.reader.data() + mapped_offset, readable);
        load_config = partial;
    } else {
        std::memcpy(&load_config, ctx.reader.data() + mapped_offset,
                    sizeof(LoadConfigDirectory64));
    }
    return true;
}

bool convert_table_va(Context& ctx, std::uint64_t va, std::uint32_t& rva,
                      IssueCode missing_code) {
    if (!va_to_rva(ctx, va, rva)) {
        ctx.error(IssueCode::kVaOutsideImage, 0u,
                  "guard table VA does not fall inside [ImageBase, ImageBase "
                  "+ SizeOfImage)");
        return false;
    }
    if (rva == 0u) {
        ctx.error(missing_code, 0u, "promised guard table pointer is null");
        return false;
    }
    return true;
}

struct WalkResult {
    bool readable = false;
    bool sorted = true;
    std::uint32_t table_rva = 0u;
    std::uint32_t table_size = 0u;
};

// Walks one RVA table (CFG GFIDS, longjmp or EH continuation). The GFIDS
// table may carry an XFG extra stride (4, 8 or 12 bytes per element); every
// padding slot is scanned so a forged stride cannot smuggle an extra RVA past
// the declared element count.
WalkResult walk_rva_table(Context& ctx, const char* table_name,
                          std::uint64_t table_va, std::uint64_t entry_count,
                          std::uint32_t extra_stride, bool record_targets,
                          IssueCode target_code) {
    WalkResult result;
    std::uint32_t table_rva = 0u;
    if (!convert_table_va(ctx, table_va, table_rva,
                          IssueCode::kGuardTablePointerMissing)) {
        return result;
    }
    result.table_rva = table_rva;

    std::uint64_t element_stride64 =
        static_cast<std::uint64_t>(4u) + extra_stride;
    std::uint64_t table_size64 = 0u;
    if (entry_count >
        (std::numeric_limits<std::uint32_t>::max)() / element_stride64) {
        ctx.error(IssueCode::kIntegerOverflow, table_rva,
                  std::string(table_name) + " count overflows 32-bit size");
        return result;
    }
    table_size64 = entry_count * element_stride64;
    if (table_size64 > (std::numeric_limits<std::uint32_t>::max)()) {
        ctx.error(IssueCode::kIntegerOverflow, table_rva,
                  std::string(table_name) + " size exceeds 32-bit range");
        return result;
    }
    auto table_size = static_cast<std::uint32_t>(table_size64);
    result.table_size = table_size;

    std::size_t file_offset = 0u;
    if (!rva_to_offset(ctx, table_rva, table_size, file_offset)) {
        ctx.error(IssueCode::kGuardTableOutOfBounds, table_rva,
                  std::string(table_name) +
                      " is not fully mapped into a section's raw data");
        return result;
    }
    result.readable = true;

    std::uint32_t previous = 0u;
    bool have_previous = false;
    for (std::uint64_t index = 0u; index < entry_count; ++index) {
        std::size_t element_offset =
            file_offset + static_cast<std::size_t>(
                              index * element_stride64);
        std::uint32_t rva = 0u;
        if (!ctx.reader.read_u32(element_offset, rva)) {
            ctx.error(IssueCode::kGuardTableOutOfBounds, table_rva,
                      std::string(table_name) + " element is truncated");
            result.readable = false;
            return result;
        }
        if (have_previous && rva <= previous) {
            result.sorted = false;
            if (rva == previous) {
                ctx.error(IssueCode::kGuardRvaDuplicate, rva,
                          std::string(table_name) + " contains a duplicate RVA");
            } else {
                ctx.error(IssueCode::kGuardRvaUnsorted, rva,
                          std::string(table_name) + " RVAs are not strictly "
                                                    "increasing");
            }
        }
        previous = rva;
        have_previous = true;

        validate_guard_target(ctx, rva, target_code);
        if (record_targets) {
            ctx.cf_targets.insert(rva);
        }

        // XFG type-hash padding must never encode an in-image RVA.
        for (std::uint32_t padding = 4u;
             padding < static_cast<std::uint32_t>(element_stride64);
             padding += 4u) {
            std::uint32_t hidden = 0u;
            if (!ctx.reader.read_u32(element_offset + padding, hidden)) {
                ctx.error(IssueCode::kGuardTableOutOfBounds, table_rva,
                          std::string(table_name) +
                              " stride padding is truncated");
                return result;
            }
            if (hidden != 0u &&
                hidden < ctx.optional.size_of_image &&
                find_section(ctx, hidden) != nullptr) {
                ctx.error(IssueCode::kHiddenTargetInStridePadding, hidden,
                          std::string(table_name) +
                              " stride padding encodes an in-image RVA");
            }
        }
    }
    return result;
}

void verify_guard_tables(Context& ctx,
                         const LoadConfigDirectory64& load_config) {
    std::uint32_t flags = load_config.guard_flags;
    ctx.report.guard_flags = flags;
    std::uint32_t extra_stride =
        (flags & kImageGuardCfFunctionTableSizeMask) >>
        kImageGuardCfFunctionTableSizeShift;
    ctx.report.extra_stride = extra_stride;
    ctx.report.xfg_enabled = (flags & kImageGuardXfgEnabled) != 0u;
    ctx.report.export_suppression_enabled =
        (flags & kImageGuardCfEnableExportSuppression) != 0u;

    if ((flags & kImageGuardCfInstrumented) == 0u) {
        ctx.error(IssueCode::kMissingGuardInstrumented, 0u,
                  "GuardFlags lacks IMAGE_GUARD_CF_INSTRUMENTED");
    }

    bool function_table_promised =
        (flags & kImageGuardCfFunctionTablePresent) != 0u;
    if (!function_table_promised) {
        ctx.error(IssueCode::kMissingGuardFunctionTable, 0u,
                  "GuardFlags lacks IMAGE_GUARD_CF_FUNCTION_TABLE_PRESENT");
    }

    // Extra stride nibble: legal values are 1..3 (XFG element sizes 8/12/16);
    // any other non-zero value is a forged stride.
    if (extra_stride != 0u && (extra_stride < 1u || extra_stride > 3u)) {
        ctx.error(IssueCode::kInvalidGuardStride, 0u,
                  "GuardFlags function-table size nibble is not 0..3");
        return;
    }
    if (extra_stride != 0u && !ctx.report.xfg_enabled) {
        ctx.warning(IssueCode::kInvalidGuardStride, 0u,
                    "extra GFIDS stride is set but XFG_ENABLED is clear");
    }

    if (function_table_promised) {
        if (load_config.guard_cf_function_table == 0u) {
            ctx.error(IssueCode::kGuardTablePointerMissing, 0u,
                      "GuardCFFunctionTable VA is null");
        } else {
            GuardTableInfo& info = ctx.report.cf_function_table;
            info.present = true;
            info.element_stride = 4u + (extra_stride * 4u);
            info.entry_count = load_config.guard_cf_function_count;
            WalkResult walked = walk_rva_table(
                ctx, "GuardCFFunctionTable",
                load_config.guard_cf_function_table,
                load_config.guard_cf_function_count, extra_stride * 4u, true,
                IssueCode::kGuardTargetNotExecutable);
            info.table_rva = walked.table_rva;
            info.table_size = walked.table_size;
            if (walked.readable) {
                const SectionInfo* section =
                    find_section(ctx, walked.table_rva);
                if (section != nullptr) {
                    std::uint32_t span =
                        (std::max)(section->virtual_size, section->raw_size);
                    std::uint64_t available =
                        static_cast<std::uint64_t>(span) -
                        (walked.table_rva - section->virtual_address);
                    if (walked.table_size > available) {
                        ctx.warning(
                            IssueCode::kGuardTableSizeInconsistent,
                            walked.table_rva,
                            "GFIDS byte size exceeds the containing section");
                    }
                }
            }
        }
    }

    bool long_jump_promised =
        (flags & kImageGuardCfLongJumpTablePresent) != 0u;
    if (long_jump_promised) {
        if (load_config.guard_long_jump_target_table == 0u) {
            ctx.error(IssueCode::kGuardTablePointerMissing, 0u,
                      "GuardLongJumpTargetTable VA is null");
        } else {
            GuardTableInfo& info = ctx.report.long_jump_table;
            info.present = true;
            info.element_stride = 4u;
            info.entry_count = load_config.guard_long_jump_target_count;
            WalkResult walked = walk_rva_table(
                ctx, "GuardLongJumpTargetTable",
                load_config.guard_long_jump_target_table,
                load_config.guard_long_jump_target_count, 0u, false,
                IssueCode::kGuardTargetNotExecutable);
            info.table_rva = walked.table_rva;
            info.table_size = walked.table_size;
        }
    } else if (load_config.guard_long_jump_target_table != 0u ||
               load_config.guard_long_jump_target_count != 0u) {
        ctx.error(IssueCode::kGuardFlagsMismatch, 0u,
                  "longjmp table exists without LONGJUMP_TABLE_PRESENT");
    }

    bool eh_promised =
        (flags & kImageGuardEhContinuationTablePresent) != 0u;
    if (eh_promised) {
        if (load_config.guard_eh_continuation_table == 0u) {
            ctx.error(IssueCode::kGuardTablePointerMissing, 0u,
                      "GuardEHContinuationTable VA is null");
        } else {
            GuardTableInfo& info = ctx.report.eh_continuation_table;
            info.present = true;
            info.element_stride = 4u;
            info.entry_count = load_config.guard_eh_continuation_count;
            WalkResult walked = walk_rva_table(
                ctx, "GuardEHContinuationTable",
                load_config.guard_eh_continuation_table,
                load_config.guard_eh_continuation_count, 0u, false,
                IssueCode::kGuardTargetNotExecutable);
            info.table_rva = walked.table_rva;
            info.table_size = walked.table_size;
        }
    } else if (load_config.guard_eh_continuation_table != 0u ||
               load_config.guard_eh_continuation_count != 0u) {
        ctx.error(IssueCode::kGuardFlagsMismatch, 0u,
                  "EH continuation table exists without "
                  "EH_CONTINUATION_TABLE_PRESENT");
    }

    bool suppression_flag =
        (flags & kImageGuardCfExportSuppressionInfoPresent) != 0u;
    bool suppression_enabled =
        (flags & kImageGuardCfEnableExportSuppression) != 0u;
    bool suppression_table =
        load_config.guard_cf_suppressed_export_table != 0u;
    if (suppression_flag != suppression_table) {
        ctx.error(IssueCode::kExportSuppressionFlagConflict, 0u,
                  "EXPORT_SUPPRESSION_INFO_PRESENT does not match the "
                  "suppressed export table pointer");
    }
    if (suppression_enabled && !suppression_flag) {
        ctx.error(IssueCode::kExportSuppressionFlagConflict, 0u,
                  "export suppression enabled without its info table");
    }
    if (suppression_table) {
        std::uint32_t table_rva = 0u;
        if (!va_to_rva(ctx, load_config.guard_cf_suppressed_export_table,
                       table_rva)) {
            ctx.error(IssueCode::kExportSuppressionTableInvalid, 0u,
                      "suppressed export table VA is outside the image");
        } else {
            std::size_t unused = 0u;
            if (!rva_to_offset(ctx, table_rva, 4u, unused)) {
                ctx.error(IssueCode::kExportSuppressionTableInvalid,
                          table_rva,
                          "suppressed export table is not mapped into a "
                          "section");
            }
        }
    }

    // Pointer variables referenced by the guard runtime must themselves be
    // mapped inside the image.
    std::uint64_t runtime_pointers[] = {
        load_config.guard_cf_check_function_pointer,
        load_config.guard_cf_dispatch_function_pointer,
        load_config.security_cookie,
        load_config.guard_xfg_check_function_pointer,
        load_config.guard_xfg_dispatch_function_pointer,
    };
    for (std::uint64_t pointer_va : runtime_pointers) {
        if (pointer_va == 0u) {
            continue;
        }
        std::uint32_t pointer_rva = 0u;
        if (!va_to_rva(ctx, pointer_va, pointer_rva)) {
            ctx.error(IssueCode::kVaOutsideImage, 0u,
                      "guard runtime pointer VA is outside the image");
            continue;
        }
        std::size_t unused = 0u;
        if (!rva_to_offset(ctx, pointer_rva, 8u, unused)) {
            ctx.error(IssueCode::kRvaRangeOutOfBounds, pointer_rva,
                      "guard runtime pointer is not mapped into raw data");
        }
    }
}

void verify_exception_directory(Context& ctx) {
    const DataDirectory* directory = ctx.exception_dir;
    if (directory == nullptr || directory->virtual_address == 0u) {
        return;
    }
    if (directory->size == 0u ||
        (directory->size % kRuntimeFunctionEntrySize) != 0u) {
        ctx.error(IssueCode::kPdataSizeInvalid, directory->virtual_address,
                  ".pdata size is not a non-zero multiple of "
                  "RUNTIME_FUNCTION (12 bytes)");
        return;
    }

    std::size_t offset = 0u;
    if (!rva_to_offset(ctx, directory->virtual_address, directory->size,
                       offset)) {
        ctx.error(IssueCode::kRvaRangeOutOfBounds,
                  directory->virtual_address,
                  ".pdata directory is not fully mapped into the file");
        return;
    }

    std::uint32_t count = directory->size / kRuntimeFunctionEntrySize;
    for (std::uint32_t index = 0u; index < count; ++index) {
        RuntimeFunctionEntry entry{};
        std::size_t at =
            offset + static_cast<std::size_t>(index) * sizeof(entry);
        if (!ctx.reader.read_struct(at, entry)) {
            ctx.error(IssueCode::kPdataEntryOutOfBounds,
                      directory->virtual_address,
                      "RUNTIME_FUNCTION entry is truncated");
            return;
        }
        const SectionInfo* section =
            find_virtual_section(ctx, entry.begin_rva);
        if (section == nullptr || !section->is_executable() ||
            section->is_writable()) {
            ctx.error(IssueCode::kPdataTargetNotExecutable,
                      entry.begin_rva,
                      ".pdata function begin is not in an executable "
                      "read-only section");
        }
        if (entry.end_rva <= entry.begin_rva) {
            ctx.error(IssueCode::kPdataEntryOutOfBounds, entry.begin_rva,
                      ".pdata function end does not exceed its begin RVA");
        }
        if (ctx.policy.require_pdata_in_guard_table &&
            ctx.cf_targets.find(entry.begin_rva) == ctx.cf_targets.end()) {
            ctx.error(IssueCode::kPdataTargetNotInGuardTable,
                      entry.begin_rva,
                      ".pdata function is missing from the CFG function "
                      "table (undeclared executable region)");
        }
        if (entry.unwind_info_rva != 0u) {
            std::size_t unused = 0u;
            if (!rva_to_offset(ctx, entry.unwind_info_rva, 1u, unused)) {
                ctx.error(IssueCode::kPdataEntryOutOfBounds,
                          entry.unwind_info_rva,
                          ".pdata unwind info RVA is not mapped into raw "
                          "data");
            }
        }
    }
}

void verify_export_directory(Context& ctx) {
    const DataDirectory* directory = ctx.export_dir;
    if (directory == nullptr || directory->virtual_address == 0u) {
        return;
    }

    std::size_t export_offset = 0u;
    if (!rva_to_offset(ctx, directory->virtual_address,
                       static_cast<std::uint32_t>(sizeof(ExportDirectory)),
                       export_offset)) {
        ctx.error(IssueCode::kExportDirectoryInvalid,
                  directory->virtual_address,
                  "export directory is not fully mapped into the file");
        return;
    }

    ExportDirectory exports{};
    if (!ctx.reader.read_struct(export_offset, exports)) {
        ctx.error(IssueCode::kExportDirectoryInvalid,
                  directory->virtual_address, "export directory is truncated");
        return;
    }

    std::uint64_t table_bytes64 =
        static_cast<std::uint64_t>(exports.number_of_functions) * 4u;
    if (table_bytes64 > (std::numeric_limits<std::uint32_t>::max)()) {
        ctx.error(IssueCode::kIntegerOverflow,
                  exports.address_of_functions,
                  "export function table size overflows 32 bits");
        return;
    }
    auto table_size = static_cast<std::uint32_t>(table_bytes64);
    std::size_t table_offset = 0u;
    if (!rva_to_offset(ctx, exports.address_of_functions, table_size,
                       table_offset)) {
        ctx.error(IssueCode::kExportDirectoryInvalid,
                  exports.address_of_functions,
                  "export function pointer table is not fully mapped");
        return;
    }

    for (std::uint32_t index = 0u; index < exports.number_of_functions;
         ++index) {
        std::uint32_t rva = 0u;
        if (!ctx.reader.read_u32(
                table_offset + static_cast<std::size_t>(index) * 4u, rva)) {
            ctx.error(IssueCode::kExportDirectoryInvalid,
                      exports.address_of_functions,
                      "export function table entry is truncated");
            return;
        }
        if (rva == 0u) {
            continue;
        }
        // Forwarders live inside the export directory itself.
        if (inside_directory(directory, rva)) {
            continue;
        }
        const SectionInfo* section = find_virtual_section(ctx, rva);
        if (section == nullptr || !section->is_executable() ||
            section->is_writable()) {
            ctx.error(IssueCode::kExportTargetNotExecutable, rva,
                      "exported function is not in an executable read-only "
                      "section");
            continue;
        }
        if (ctx.policy.require_exports_in_guard_table &&
            ctx.cf_targets.find(rva) == ctx.cf_targets.end()) {
            ctx.error(IssueCode::kExportTargetNotInGuardTable, rva,
                      "exported function is missing from the CFG function "
                      "table");
        }
    }
}

void verify_entry_point(Context& ctx) {
    std::uint32_t entry = ctx.optional.address_of_entry_point;
    if (entry == 0u) {
        return;
    }
    const SectionInfo* section = find_virtual_section(ctx, entry);
    if (section == nullptr || !section->is_executable()) {
        if (ctx.policy.require_executable_entry_point) {
            ctx.error(IssueCode::kAddressOfEntryPointInvalid, entry,
                      "AddressOfEntryPoint is not inside an executable "
                      "section");
        }
    }
}

void run_verification(Context& ctx) {
    if (!parse_headers(ctx) || !parse_sections(ctx) ||
        !select_directories(ctx)) {
        return;
    }

    check_dll_characteristics(ctx);

    LoadConfigDirectory64 load_config{};
    if (!parse_load_config(ctx, load_config)) {
        return;
    }

    verify_guard_tables(ctx, load_config);
    verify_exception_directory(ctx);
    verify_export_directory(ctx);
    verify_entry_point(ctx);
}

}  // namespace

VerifyReport verify_pe32_guard(const std::uint8_t* data, std::size_t size,
                               const VerifyPolicy& policy) {
    static const std::uint8_t empty = 0u;
    Context ctx(data != nullptr ? data : &empty, data != nullptr ? size : 0u,
                policy);
    if (data == nullptr || size == 0u) {
        ctx.error(IssueCode::kInputTooSmall, 0u, "empty image input");
        ctx.report.valid = false;
        return ctx.report;
    }
    run_verification(ctx);
    ctx.report.valid = !ctx.report.has_error();
    return ctx.report;
}

}  // namespace peguard
