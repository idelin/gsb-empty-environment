#include "macho_audit/audit.hpp"

#include "detail/sha256.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace macho_audit {
namespace {

constexpr std::uint32_t kFatMagic = 0xCAFEBABEU;
constexpr std::uint32_t kFatMagic64 = 0xCAFEBABFU;
constexpr std::uint32_t kMachMagic64 = 0xFEEDFACFU;

constexpr std::uint32_t kLcSegment64 = 0x19U;
constexpr std::uint32_t kLcCodeSignature = 0x1DU;

constexpr std::uint32_t kCsMagicEmbeddedSignature = 0xFADE0CC0U;
constexpr std::uint32_t kCsMagicCodeDirectory = 0xFADE0C02U;
constexpr std::uint32_t kCsMagicRequirements = 0xFADE0C01U;
constexpr std::uint32_t kCsMagicEntitlements = 0xFADE7171U;
constexpr std::uint32_t kCsMagicDerEntitlements = 0xFADE7172U;

constexpr std::uint32_t kCsSlotCodeDirectory = 0U;
constexpr std::uint32_t kCsSlotRequirements = 2U;
constexpr std::uint32_t kCsSlotEntitlements = 5U;
constexpr std::uint32_t kCsSlotDerEntitlements = 7U;

constexpr std::uint32_t kCdVersionMinimum = 0x20001U;
constexpr std::uint32_t kCdVersionScatter = 0x20100U;
constexpr std::uint32_t kCdVersionTeamId = 0x20200U;
constexpr std::uint32_t kCdVersionCodeLimit64 = 0x20300U;
constexpr std::uint32_t kCdVersionExecSegment = 0x20400U;
constexpr std::uint32_t kCdVersionRuntime = 0x20500U;
constexpr std::uint32_t kCdVersionLinkage = 0x20600U;

constexpr std::uint8_t kCdHashTypeSha256 = 2U;
constexpr std::uint32_t kCdHashSizeSha256 = 32U;
constexpr std::uint8_t kCdPageSizeMinimumExponent = 12U;
constexpr std::uint8_t kCdPageSizeMaximumExponent = 16U;

constexpr std::uint32_t kCsAdhoc = 0x00000002U;
constexpr std::uint32_t kCsHard = 0x00000100U;
constexpr std::uint32_t kCsKill = 0x00000200U;

constexpr std::uint32_t kMaxFatArchitectures = 1024U;

struct SliceRef {
    std::uint32_t cpu_type{0};
    std::uint32_t cpu_subtype{0};
    std::uint64_t offset{0};
    std::uint64_t size{0};
    std::uint32_t architecture{0};
    bool fat{false};
};

struct SegmentRef {
    std::string name;
    std::uint64_t file_offset{0};
    std::uint64_t file_size{0};
    std::uint64_t command_offset{0};
};

struct BlobRef {
    std::uint32_t type{0};
    std::uint32_t magic{0};
    std::uint32_t offset{0};
    std::uint32_t length{0};
    std::uint64_t absolute_offset{0};
    std::uint32_t index{0};
};

struct Span {
    std::uint64_t begin{0};
    std::uint64_t end{0};
    std::uint32_t index{0};
};

struct CodeDirectoryFields {
    std::uint32_t length{0};
    std::uint32_t version{0};
    std::uint32_t flags{0};
    std::uint32_t hash_offset{0};
    std::uint32_t identifier_offset{0};
    std::uint32_t special_slots{0};
    std::uint32_t code_slots{0};
    std::uint32_t code_limit_32{0};
    std::uint8_t hash_size{0};
    std::uint8_t hash_type{0};
    std::uint8_t page_size_exponent{0};
    std::uint64_t code_limit_64{0};
    bool has_code_limit_64{false};
};

[[nodiscard]] bool fits(std::uint64_t offset, std::uint64_t length,
                        std::uint64_t limit) noexcept {
    return offset <= limit && length <= limit - offset;
}

[[nodiscard]] std::uint32_t minimum_code_directory_length(
    std::uint32_t version) noexcept {
    if (version >= kCdVersionLinkage) {
        return 108U;
    }
    if (version >= kCdVersionRuntime) {
        return 96U;
    }
    if (version >= kCdVersionExecSegment) {
        return 88U;
    }
    if (version >= kCdVersionCodeLimit64) {
        return 64U;
    }
    if (version >= kCdVersionTeamId) {
        return 52U;
    }
    if (version >= kCdVersionScatter) {
        return 48U;
    }
    return 44U;
}

[[nodiscard]] bool is_xml_space(std::uint8_t value) noexcept {
    return value == 0x20U || value == 0x09U || value == 0x0aU ||
           value == 0x0dU;
}

[[nodiscard]] bool bytes_start_with(const std::uint8_t* data,
                                    std::size_t size,
                                    const char* text,
                                    std::size_t text_size) noexcept {
    return text_size <= size &&
           std::memcmp(data, text, text_size) == 0;
}

[[nodiscard]] bool find_bytes(const std::uint8_t* data, std::size_t size,
                              const char* needle,
                              std::size_t needle_size,
                              std::size_t start,
                              std::size_t& found) noexcept {
    if (needle_size == 0 || start > size || needle_size > size - start) {
        return false;
    }
    for (std::size_t index = start; index <= size - needle_size; ++index) {
        if (std::memcmp(data + index, needle, needle_size) == 0) {
            found = index;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool xml_entitlement_is_true(const std::uint8_t* data,
                                           std::size_t size) noexcept {
    constexpr char kKey[] = "get-task-allow";
    constexpr std::size_t kKeySize = sizeof(kKey) - 1;

    std::size_t search_from = 0;
    std::size_t key_offset = 0;
    while (find_bytes(data, size, kKey, kKeySize, search_from, key_offset)) {
        std::size_t cursor = key_offset + kKeySize;
        while (cursor < size && is_xml_space(data[cursor])) {
            ++cursor;
        }
        constexpr char kKeyEnd[] = "</key>";
        constexpr std::size_t kKeyEndSize = sizeof(kKeyEnd) - 1;
        if (bytes_start_with(data + cursor, size - cursor, kKeyEnd,
                             kKeyEndSize)) {
            cursor += kKeyEndSize;
            while (cursor < size && is_xml_space(data[cursor])) {
                ++cursor;
            }
            constexpr char kTrueOpen[] = "<true";
            constexpr std::size_t kTrueOpenSize = sizeof(kTrueOpen) - 1;
            if (bytes_start_with(data + cursor, size - cursor, kTrueOpen,
                                 kTrueOpenSize)) {
                cursor += kTrueOpenSize;
                while (cursor < size && is_xml_space(data[cursor])) {
                    ++cursor;
                }
                if (cursor < size && data[cursor] == static_cast<std::uint8_t>('>')) {
                    return true;
                }
                if (cursor + 1 < size &&
                    data[cursor] == static_cast<std::uint8_t>('/') &&
                    data[cursor + 1] == static_cast<std::uint8_t>('>')) {
                    return true;
                }
            }
        }
        search_from = key_offset + 1;
    }
    return false;
}

[[nodiscard]] bool der_entitlement_is_true(const std::uint8_t* data,
                                           std::size_t size) noexcept {
    constexpr char kKey[] = "get-task-allow";
    constexpr std::size_t kKeySize = sizeof(kKey) - 1;
    std::size_t key_offset = 0;
    if (!find_bytes(data, size, kKey, kKeySize, 0, key_offset)) {
        return false;
    }
    const std::size_t search_end =
        std::min(size, key_offset + kKeySize + 256U);
    for (std::size_t index = key_offset + kKeySize; index + 2 < search_end;
         ++index) {
        if (data[index] == 0x01U && data[index + 1] == 0x01U &&
            (data[index + 2] == 0xffU || data[index + 2] == 0x01U)) {
            return true;
        }
    }
    return false;
}

class Auditor {
public:
    Auditor(const std::uint8_t* data, std::size_t size,
            const AuditOptions& options)
        : data_(data), size_(size), options_(options) {}

    [[nodiscard]] AuditReport run();

private:
    bool read_be32(std::uint64_t offset,
                   std::uint32_t& value) const noexcept;
    bool read_be64(std::uint64_t offset,
                   std::uint64_t& value) const noexcept;
    bool read_le32(std::uint64_t offset,
                   std::uint32_t& value) const noexcept;

    [[nodiscard]] const std::uint8_t* at(std::uint64_t offset) const noexcept;
    void add_issue(IssueCode code, std::uint64_t offset,
                   std::uint32_t architecture, std::string detail);

    void parse_fat(std::uint32_t magic);
    void check_fat_overlaps();
    void audit_slice(const SliceRef& slice);
    void audit_signature(const SliceRef& slice,
                         const ArchitectureReport& report,
                         std::uint64_t signature_offset,
                         std::uint64_t signature_size);
    void audit_code_directory(const SliceRef& slice,
                              std::uint64_t signature_relative,
                              const BlobRef& code_directory,
                              const std::vector<BlobRef>& blobs);

    const std::uint8_t* data_{nullptr};
    std::size_t size_{0};
    const AuditOptions& options_;
    AuditReport report_;
    std::vector<SliceRef> slices_;
    std::vector<Span> fat_spans_;
};

const std::uint8_t* Auditor::at(std::uint64_t offset) const noexcept {
    return data_ + static_cast<std::size_t>(offset);
}

bool Auditor::read_be32(std::uint64_t offset,
                        std::uint32_t& value) const noexcept {
    if (!fits(offset, 4U, static_cast<std::uint64_t>(size_))) {
        return false;
    }
    const std::uint8_t* bytes = at(offset);
    value = (static_cast<std::uint32_t>(bytes[0]) << 24U) |
            (static_cast<std::uint32_t>(bytes[1]) << 16U) |
            (static_cast<std::uint32_t>(bytes[2]) << 8U) |
            static_cast<std::uint32_t>(bytes[3]);
    return true;
}

bool Auditor::read_be64(std::uint64_t offset,
                        std::uint64_t& value) const noexcept {
    if (!fits(offset, 8U, static_cast<std::uint64_t>(size_))) {
        return false;
    }
    const std::uint8_t* bytes = at(offset);
    value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value = (value << 8U) | static_cast<std::uint64_t>(bytes[index]);
    }
    return true;
}

bool Auditor::read_le32(std::uint64_t offset,
                        std::uint32_t& value) const noexcept {
    if (!fits(offset, 4U, static_cast<std::uint64_t>(size_))) {
        return false;
    }
    const std::uint8_t* bytes = at(offset);
    value = static_cast<std::uint32_t>(bytes[0]) |
            (static_cast<std::uint32_t>(bytes[1]) << 8U) |
            (static_cast<std::uint32_t>(bytes[2]) << 16U) |
            (static_cast<std::uint32_t>(bytes[3]) << 24U);
    return true;
}

void Auditor::add_issue(IssueCode code, std::uint64_t offset,
                        std::uint32_t architecture, std::string detail) {
    report_.issues.push_back(
        Issue{code, Severity::error, offset, architecture, std::move(detail)});
}

AuditReport Auditor::run() {
    if (data_ == nullptr || size_ == 0) {
        add_issue(IssueCode::invalid_input, 0, kGlobalArchitecture,
                  "input buffer is empty");
        return std::move(report_);
    }

    std::uint32_t magic_be = 0;
    if (!read_be32(0, magic_be)) {
        add_issue(IssueCode::invalid_input, 0, kGlobalArchitecture,
                  "input is shorter than a 32-bit magic");
        return std::move(report_);
    }

    if (magic_be == kFatMagic || magic_be == kFatMagic64) {
        parse_fat(magic_be);
    } else {
        std::uint32_t magic_le = 0;
        if (read_le32(0, magic_le) && magic_le == kMachMagic64) {
            ArchitectureReport architecture;
            architecture.file_size = static_cast<std::uint64_t>(size_);
            report_.architectures.push_back(architecture);
            slices_.push_back(SliceRef{0, 0, 0,
                                       static_cast<std::uint64_t>(size_), 0,
                                       false});
        } else {
            add_issue(IssueCode::mach_magic_invalid, 0, kGlobalArchitecture,
                      "input is neither FAT_MAGIC/FAT_MAGIC_64 nor "
                      "little-endian MH_MAGIC_64");
        }
    }

    for (const SliceRef& slice : slices_) {
        audit_slice(slice);
    }
    return std::move(report_);
}

void Auditor::parse_fat(std::uint32_t magic) {
    if (size_ < 8) {
        add_issue(IssueCode::fat_header_truncated, 0, kGlobalArchitecture,
                  "fat_header requires 8 bytes");
        return;
    }

    std::uint32_t count = 0;
    if (!read_be32(4, count)) {
        add_issue(IssueCode::fat_header_truncated, 4, kGlobalArchitecture,
                  "fat_header.nfat_arch is truncated");
        return;
    }
    if (count == 0 || count > kMaxFatArchitectures) {
        add_issue(IssueCode::fat_architecture_count_invalid, 4,
                  kGlobalArchitecture,
                  "invalid nfat_arch=" + std::to_string(count));
        return;
    }

    constexpr std::uint64_t kFatArchSize = 32U;
    const std::uint64_t table_end =
        8U + static_cast<std::uint64_t>(count) * kFatArchSize;
    if (!fits(8U, static_cast<std::uint64_t>(count) * kFatArchSize,
              static_cast<std::uint64_t>(size_))) {
        add_issue(IssueCode::fat_architecture_table_truncated, 8,
                  kGlobalArchitecture,
                  "fat_arch table extends beyond input");
        return;
    }

    const bool fat64 = magic == kFatMagic64;
    std::set<std::pair<std::uint32_t, std::uint32_t>> architecture_keys;
    const std::uint64_t file_size = static_cast<std::uint64_t>(size_);

    for (std::uint32_t index = 0; index < count; ++index) {
        const std::uint64_t base =
            8U + static_cast<std::uint64_t>(index) * kFatArchSize;
        std::uint32_t cpu_type = 0;
        std::uint32_t cpu_subtype = 0;
        std::uint32_t align = 0;
        std::uint64_t slice_offset = 0;
        std::uint64_t slice_size = 0;
        if (fat64) {
            read_be32(base, cpu_type);
            read_be32(base + 4U, cpu_subtype);
            read_be64(base + 8U, slice_offset);
            read_be64(base + 16U, slice_size);
            read_be32(base + 24U, align);
        } else {
            std::uint32_t offset32 = 0;
            std::uint32_t size32 = 0;
            read_be32(base, cpu_type);
            read_be32(base + 4U, cpu_subtype);
            read_be32(base + 8U, offset32);
            read_be32(base + 12U, size32);
            read_be32(base + 16U, align);
            slice_offset = offset32;
            slice_size = size32;
        }

        ArchitectureReport architecture;
        architecture.cpu_type = cpu_type;
        architecture.cpu_subtype = cpu_subtype;
        architecture.file_offset = slice_offset;
        architecture.file_size = slice_size;
        architecture.fat_slice = true;
        report_.architectures.push_back(architecture);

        if (slice_size == 0 || !fits(slice_offset, slice_size, file_size)) {
            add_issue(IssueCode::fat_slice_out_of_bounds, base,
                      index,
                      "slice [offset=" + std::to_string(slice_offset) +
                          ", size=" + std::to_string(slice_size) +
                          "] is outside the input");
            continue;
        }

        if (align >= 63U) {
            add_issue(IssueCode::fat_slice_alignment_invalid, base + 16U,
                      index,
                      "2^align exponent " + std::to_string(align) +
                          " is unsupported");
        } else {
            const std::uint64_t alignment = UINT64_C(1) << align;
            if (slice_offset % alignment != 0) {
                add_issue(IssueCode::fat_slice_alignment_invalid, base + 8U,
                          index,
                          "slice offset " + std::to_string(slice_offset) +
                              " is not aligned to 2^" +
                              std::to_string(align));
            }
        }

        if (!architecture_keys
                 .insert({cpu_type, cpu_subtype})
                 .second) {
            add_issue(IssueCode::fat_duplicate_architecture, base, index,
                      "duplicate (cputype=" + std::to_string(cpu_type) +
                          ", cpusubtype=" + std::to_string(cpu_subtype) +
                          ") fat slice");
        }

        fat_spans_.push_back(
            Span{slice_offset, slice_offset + slice_size, index});
        slices_.push_back(
            SliceRef{cpu_type, cpu_subtype, slice_offset, slice_size, index,
                     true});
    }

    if (table_end > file_size) {
        add_issue(IssueCode::fat_architecture_table_truncated, 8,
                  kGlobalArchitecture,
                  "fat_arch table extends beyond input");
    }
    check_fat_overlaps();
}

void Auditor::check_fat_overlaps() {
    std::sort(fat_spans_.begin(), fat_spans_.end(),
              [](const Span& left, const Span& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.end < right.end;
              });
    for (std::size_t index = 1; index < fat_spans_.size(); ++index) {
        const Span& previous = fat_spans_[index - 1];
        const Span& current = fat_spans_[index];
        if (current.begin < previous.end) {
            add_issue(IssueCode::fat_slice_overlap, current.begin,
                      current.index,
                      "slice overlaps architecture " +
                          std::to_string(previous.index) + " in [" +
                          std::to_string(previous.begin) + ", " +
                          std::to_string(previous.end) + ")");
        }
    }
}

void Auditor::audit_slice(const SliceRef& slice) {
    ArchitectureReport& report = report_.architectures[slice.architecture];
    const std::uint64_t slice_absolute = slice.offset;
    if (slice.size < 32U) {
        add_issue(IssueCode::mach_header_truncated, slice_absolute,
                  slice.architecture,
                  "Mach-O slice is shorter than mach_header_64");
        return;
    }

    std::uint32_t magic = 0;
    if (!read_le32(slice_absolute, magic)) {
        add_issue(IssueCode::mach_header_truncated, slice_absolute,
                  slice.architecture, "cannot read MH_MAGIC_64");
        return;
    }
    if (magic != kMachMagic64) {
        add_issue(IssueCode::mach_magic_invalid, slice_absolute,
                  slice.architecture,
                  "slice does not begin with little-endian MH_MAGIC_64");
        return;
    }

    std::uint32_t cpu_type = 0;
    std::uint32_t cpu_subtype = 0;
    std::uint32_t ncmds = 0;
    std::uint32_t sizeofcmds = 0;
    read_le32(slice_absolute + 4U, cpu_type);
    read_le32(slice_absolute + 8U, cpu_subtype);
    read_le32(slice_absolute + 16U, ncmds);
    read_le32(slice_absolute + 20U, sizeofcmds);
    report.header_parsed = true;

    if (slice.fat &&
        (cpu_type != slice.cpu_type || cpu_subtype != slice.cpu_subtype)) {
        add_issue(IssueCode::fat_architecture_mismatch, slice_absolute,
                  slice.architecture,
                  "fat_arch declares (cputype=" +
                      std::to_string(slice.cpu_type) +
                      ", cpusubtype=" + std::to_string(slice.cpu_subtype) +
                      ") but Mach header contains (cputype=" +
                      std::to_string(cpu_type) +
                      ", cpusubtype=" + std::to_string(cpu_subtype) + ")");
    }
    if (!slice.fat) {
        report.cpu_type = cpu_type;
        report.cpu_subtype = cpu_subtype;
    }

    if (!fits(32U, sizeofcmds, slice.size)) {
        add_issue(IssueCode::mach_load_commands_out_of_bounds,
                  slice_absolute + 32U, slice.architecture,
                  "sizeofcmds=" + std::to_string(sizeofcmds) +
                      " exceeds the Mach-O slice");
        return;
    }
    const std::uint64_t commands_begin = 32U;
    const std::uint64_t commands_end =
        32U + static_cast<std::uint64_t>(sizeofcmds);
    if (ncmds > sizeofcmds / 8U) {
        add_issue(IssueCode::load_command_count_mismatch,
                  slice_absolute + 16U, slice.architecture,
                  "ncmds=" + std::to_string(ncmds) +
                      " cannot fit in sizeofcmds=" +
                      std::to_string(sizeofcmds));
        return;
    }

    std::vector<SegmentRef> segments;
    bool signature_found = false;
    bool signature_valid = false;
    bool signature_duplicate = false;
    std::uint64_t signature_offset = 0;
    std::uint64_t signature_size = 0;
    std::uint64_t command_cursor = commands_begin;

    for (std::uint32_t index = 0; index < ncmds; ++index) {
        if (!fits(command_cursor, 8U, commands_end)) {
            add_issue(IssueCode::load_command_truncated,
                      slice_absolute + command_cursor, slice.architecture,
                      "load command " + std::to_string(index) +
                          " header is truncated");
            break;
        }
        std::uint32_t command = 0;
        std::uint32_t command_size = 0;
        read_le32(slice_absolute + command_cursor, command);
        read_le32(slice_absolute + command_cursor + 4U, command_size);
        if (command_size < 8U || command_size % 8U != 0U) {
            add_issue(IssueCode::load_command_size_invalid,
                      slice_absolute + command_cursor, slice.architecture,
                      "load command " + std::to_string(index) + " has size " +
                          std::to_string(command_size) +
                          " (must be >=8 and a multiple of 8)");
            break;
        }
        if (!fits(command_cursor, command_size, commands_end)) {
            add_issue(IssueCode::load_command_truncated,
                      slice_absolute + command_cursor, slice.architecture,
                      "load command " + std::to_string(index) +
                          " extends beyond sizeofcmds");
            break;
        }

        if (command == kLcSegment64) {
            if (command_size < 72U) {
                add_issue(IssueCode::segment_command_invalid,
                          slice_absolute + command_cursor,
                          slice.architecture,
                          "LC_SEGMENT_64 is shorter than 72 bytes");
            } else {
                std::uint64_t file_offset = 0;
                std::uint64_t file_size = 0;
                std::uint32_t section_count = 0;
                read_le32(slice_absolute + command_cursor + 64U,
                          section_count);
                const std::uint64_t expected_size =
                    72U + static_cast<std::uint64_t>(section_count) * 80U;
                if (expected_size != command_size) {
                    add_issue(IssueCode::segment_command_invalid,
                              slice_absolute + command_cursor,
                              slice.architecture,
                              "LC_SEGMENT_64 cmdsize=" +
                                  std::to_string(command_size) +
                                  " does not match nsects=" +
                                  std::to_string(section_count));
                }

                std::string name;
                const std::uint8_t* name_bytes =
                    at(slice_absolute + command_cursor + 8U);
                for (std::size_t name_index = 0; name_index < 16U;
                     ++name_index) {
                    if (name_bytes[name_index] == 0U) {
                        break;
                    }
                    name.push_back(
                        static_cast<char>(name_bytes[name_index]));
                }

                std::uint32_t file_offset_low = 0;
                std::uint32_t file_offset_high = 0;
                std::uint32_t file_size_low = 0;
                std::uint32_t file_size_high = 0;
                read_le32(slice_absolute + command_cursor + 40U,
                          file_offset_low);
                read_le32(slice_absolute + command_cursor + 44U,
                          file_offset_high);
                read_le32(slice_absolute + command_cursor + 48U,
                          file_size_low);
                read_le32(slice_absolute + command_cursor + 52U,
                          file_size_high);
                file_offset =
                    (static_cast<std::uint64_t>(file_offset_high) << 32U) |
                    static_cast<std::uint64_t>(file_offset_low);
                file_size =
                    (static_cast<std::uint64_t>(file_size_high) << 32U) |
                    static_cast<std::uint64_t>(file_size_low);

                bool segment_bounds_ok = true;
                if (file_offset > slice.size) {
                    segment_bounds_ok = false;
                } else if (file_size > 0U &&
                           !fits(file_offset, file_size, slice.size)) {
                    segment_bounds_ok = false;
                }
                if (!segment_bounds_ok) {
                    add_issue(IssueCode::segment_out_of_bounds,
                              slice_absolute + command_cursor,
                              slice.architecture,
                              "segment " + name + " range [fileoff=" +
                                  std::to_string(file_offset) +
                                  ", filesize=" +
                                  std::to_string(file_size) +
                                  "] exceeds the slice");
                }

                segments.push_back(SegmentRef{
                    name, file_offset, file_size,
                    slice_absolute + command_cursor});
            }
        } else if (command == kLcCodeSignature) {
            if (command_size != 16U) {
                add_issue(IssueCode::code_signature_invalid,
                          slice_absolute + command_cursor,
                          slice.architecture,
                          "LC_CODE_SIGNATURE cmdsize must be 16");
            } else {
                std::uint32_t data_offset = 0;
                std::uint32_t data_size = 0;
                read_le32(slice_absolute + command_cursor + 8U, data_offset);
                read_le32(slice_absolute + command_cursor + 12U, data_size);
                if (signature_found) {
                    signature_duplicate = true;
                    add_issue(IssueCode::code_signature_duplicate,
                              slice_absolute + command_cursor,
                              slice.architecture,
                              "more than one LC_CODE_SIGNATURE");
                } else {
                    signature_found = true;
                    if (data_size == 0U ||
                        !fits(data_offset, data_size, slice.size)) {
                        add_issue(IssueCode::code_signature_out_of_bounds,
                                  slice_absolute + command_cursor,
                                  slice.architecture,
                                  "LC_CODE_SIGNATURE [dataoff=" +
                                      std::to_string(data_offset) +
                                      ", datasize=" +
                                      std::to_string(data_size) +
                                      "] exceeds the slice");
                    } else {
                        signature_valid = true;
                        signature_offset = data_offset;
                        signature_size = data_size;
                    }
                }
            }
        }

        command_cursor += command_size;
    }

    if (command_cursor != commands_end) {
        add_issue(IssueCode::load_command_count_mismatch,
                  slice_absolute + command_cursor, slice.architecture,
                  "sum of load command sizes does not exactly equal "
                  "sizeofcmds");
    }

    std::vector<Span> segment_spans;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        const SegmentRef& segment = segments[index];
        if (segment.file_size > 0U &&
            fits(segment.file_offset, segment.file_size, slice.size)) {
            segment_spans.push_back(
                Span{segment.file_offset,
                     segment.file_offset + segment.file_size,
                     static_cast<std::uint32_t>(index)});
        }
    }
    std::sort(segment_spans.begin(), segment_spans.end(),
              [](const Span& left, const Span& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.end < right.end;
              });
    for (std::size_t index = 1; index < segment_spans.size(); ++index) {
        const Span& previous = segment_spans[index - 1];
        const Span& current = segment_spans[index];
        if (current.begin < previous.end) {
            add_issue(IssueCode::segment_overlap,
                      segments[current.index].command_offset,
                      slice.architecture,
                      "segment " + segments[current.index].name +
                          " overlaps segment " +
                          segments[previous.index].name + " in [" +
                          std::to_string(previous.begin) + ", " +
                          std::to_string(previous.end) + ")");
        }
    }

    const SegmentRef* linkedit = nullptr;
    std::size_t linkedit_count = 0;
    for (const SegmentRef& segment : segments) {
        if (segment.name == "__LINKEDIT") {
            ++linkedit_count;
            if (linkedit == nullptr) {
                linkedit = &segment;
            }
        }
    }
    if (linkedit_count == 0U) {
        add_issue(IssueCode::linkedit_missing, slice_absolute,
                  slice.architecture, "__LINKEDIT segment is missing");
    } else if (linkedit_count > 1U) {
        add_issue(IssueCode::linkedit_duplicate, slice_absolute,
                  slice.architecture,
                  "multiple __LINKEDIT segments are ambiguous");
    }

    if (!signature_found) {
        add_issue(IssueCode::code_signature_missing, slice_absolute,
                  slice.architecture,
                  "LC_CODE_SIGNATURE is required");
        return;
    }
    if (signature_duplicate || !signature_valid) {
        return;
    }
    if (linkedit != nullptr) {
        const bool contained_by_linkedit =
            linkedit->file_size > 0U &&
            signature_offset >= linkedit->file_offset &&
            fits(signature_offset - linkedit->file_offset, signature_size,
                 linkedit->file_size);
        if (!contained_by_linkedit ||
            !fits(signature_offset, signature_size, slice.size)) {
            add_issue(IssueCode::linkedit_excludes_code_signature,
                      slice_absolute + signature_offset,
                      slice.architecture,
                      "LC_CODE_SIGNATURE range is not fully contained in "
                      "__LINKEDIT");
        }
    }

    report.signature_offset = slice_absolute + signature_offset;
    report.signature_size = signature_size;
    audit_signature(slice, report, signature_offset, signature_size);
}

void Auditor::audit_signature(const SliceRef& slice,
                              const ArchitectureReport&,
                              std::uint64_t signature_offset,
                              std::uint64_t signature_size) {
    const std::uint64_t signature_absolute = slice.offset + signature_offset;
    if (signature_size < 12U) {
        add_issue(IssueCode::superblob_truncated, signature_absolute,
                  slice.architecture,
                  "CS_SuperBlob header requires 12 bytes");
        return;
    }

    std::uint32_t magic = 0;
    std::uint32_t length = 0;
    std::uint32_t count = 0;
    read_be32(signature_absolute, magic);
    read_be32(signature_absolute + 4U, length);
    read_be32(signature_absolute + 8U, count);
    if (magic != kCsMagicEmbeddedSignature) {
        add_issue(IssueCode::superblob_magic_invalid, signature_absolute,
                  slice.architecture,
                  "expected CS_SuperBlob magic 0xFADE0CC0");
        return;
    }
    if (length < 12U || length > signature_size) {
        add_issue(IssueCode::superblob_length_invalid,
                  signature_absolute + 4U, slice.architecture,
                  "CS_SuperBlob length=" + std::to_string(length) +
                      " is outside LC_CODE_SIGNATURE datasize=" +
                      std::to_string(signature_size));
        return;
    }

    const std::uint64_t index_table_end =
        12U + static_cast<std::uint64_t>(count) * 8U;
    if (index_table_end > length) {
        add_issue(IssueCode::superblob_length_invalid,
                  signature_absolute + 8U, slice.architecture,
                  "BlobIndex table for count=" + std::to_string(count) +
                      " exceeds CS_SuperBlob length=" +
                      std::to_string(length));
        return;
    }

    std::vector<BlobRef> blobs;
    std::vector<Span> blob_spans;
    std::set<std::uint32_t> blob_types;
    for (std::uint32_t index = 0; index < count; ++index) {
        const std::uint64_t entry =
            signature_absolute + 12U +
            static_cast<std::uint64_t>(index) * 8U;
        std::uint32_t type = 0;
        std::uint32_t offset = 0;
        read_be32(entry, type);
        read_be32(entry + 4U, offset);

        if (offset < index_table_end ||
            !fits(offset, 8U, static_cast<std::uint64_t>(length))) {
            add_issue(IssueCode::superblob_index_invalid, entry + 4U,
                      slice.architecture,
                      "BlobIndex[" + std::to_string(index) +
                          "] offset=" + std::to_string(offset) +
                          " is outside the CS_SuperBlob payload");
            continue;
        }

        const std::uint64_t blob_absolute =
            signature_absolute + static_cast<std::uint64_t>(offset);
        std::uint32_t blob_magic = 0;
        std::uint32_t blob_length = 0;
        read_be32(blob_absolute, blob_magic);
        read_be32(blob_absolute + 4U, blob_length);
        if (blob_length < 8U) {
            add_issue(IssueCode::blob_header_invalid,
                      blob_absolute + 4U, slice.architecture,
                      "blob type=" + std::to_string(type) +
                          " has invalid length=" +
                          std::to_string(blob_length));
            continue;
        }
        if (!fits(offset, blob_length,
                  static_cast<std::uint64_t>(length))) {
            add_issue(IssueCode::blob_out_of_bounds,
                      blob_absolute + 4U, slice.architecture,
                      "blob type=" + std::to_string(type) +
                          " length=" + std::to_string(blob_length) +
                          " exceeds CS_SuperBlob");
            continue;
        }

        if (!blob_types.insert(type).second) {
            add_issue(IssueCode::blob_type_duplicate, entry,
                      slice.architecture,
                      "duplicate CS_SuperBlob type=" + std::to_string(type));
        }
        blobs.push_back(BlobRef{type, blob_magic, offset, blob_length,
                                blob_absolute, index});
        blob_spans.push_back(
            Span{offset, offset + static_cast<std::uint64_t>(blob_length),
                 index});
    }

    std::sort(blob_spans.begin(), blob_spans.end(),
              [](const Span& left, const Span& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.end < right.end;
              });
    for (std::size_t index = 1; index < blob_spans.size(); ++index) {
        const Span& previous = blob_spans[index - 1];
        const Span& current = blob_spans[index];
        if (current.begin < previous.end) {
            add_issue(IssueCode::blob_overlap,
                      signature_absolute + current.begin,
                      slice.architecture,
                      "CS_SuperBlob blob overlaps another blob in [" +
                          std::to_string(previous.begin) + ", " +
                          std::to_string(previous.end) + ")");
        }
    }

    const BlobRef* code_directory = nullptr;
    for (const BlobRef& blob : blobs) {
        if (blob.type == kCsSlotCodeDirectory) {
            if (code_directory == nullptr) {
                code_directory = &blob;
            }
            if (blob.magic != kCsMagicCodeDirectory) {
                add_issue(IssueCode::blob_magic_invalid,
                          blob.absolute_offset, slice.architecture,
                          "CSSLOT_CODEDIRECTORY does not use 0xFADE0C02");
            }
        } else if (blob.type == kCsSlotRequirements &&
                   blob.magic != kCsMagicRequirements) {
            add_issue(IssueCode::blob_magic_invalid,
                      blob.absolute_offset, slice.architecture,
                      "CSSLOT_REQUIREMENTS does not use 0xFADE0C01");
        } else if (blob.type == kCsSlotEntitlements &&
                   blob.magic != kCsMagicEntitlements) {
            add_issue(IssueCode::blob_magic_invalid,
                      blob.absolute_offset, slice.architecture,
                      "CSSLOT_ENTITLEMENTS does not use 0xFADE7171");
        } else if (blob.type == kCsSlotDerEntitlements &&
                   blob.magic != kCsMagicDerEntitlements) {
            add_issue(IssueCode::blob_magic_invalid,
                      blob.absolute_offset, slice.architecture,
                      "CSSLOT_ENTITLEMENTS_DER does not use 0xFADE7172");
        }
    }

    if (code_directory == nullptr) {
        add_issue(IssueCode::code_directory_missing, signature_absolute,
                  slice.architecture,
                  "CS_SuperBlob has no CSSLOT_CODEDIRECTORY");
        return;
    }

    audit_code_directory(slice, signature_offset, *code_directory, blobs);
}

void Auditor::audit_code_directory(
    const SliceRef& slice, std::uint64_t signature_relative,
    const BlobRef& code_directory,
    const std::vector<BlobRef>& blobs) {
    ArchitectureReport& report = report_.architectures[slice.architecture];
    const std::uint64_t cd_absolute = code_directory.absolute_offset;

    if (code_directory.length < 44U) {
        add_issue(IssueCode::code_directory_invalid, cd_absolute,
                  slice.architecture,
                  "CodeDirectory is shorter than the version 0x20001 header");
        return;
    }

    CodeDirectoryFields fields;
    read_be32(cd_absolute + 4U, fields.length);
    read_be32(cd_absolute + 8U, fields.version);
    read_be32(cd_absolute + 12U, fields.flags);
    read_be32(cd_absolute + 16U, fields.hash_offset);
    read_be32(cd_absolute + 20U, fields.identifier_offset);
    read_be32(cd_absolute + 24U, fields.special_slots);
    read_be32(cd_absolute + 28U, fields.code_slots);
    read_be32(cd_absolute + 32U, fields.code_limit_32);
    fields.hash_size = *at(cd_absolute + 36U);
    fields.hash_type = *at(cd_absolute + 37U);
    fields.page_size_exponent = *at(cd_absolute + 39U);

    if (fields.length != code_directory.length) {
        add_issue(IssueCode::code_directory_invalid, cd_absolute + 4U,
                  slice.architecture,
                  "CodeDirectory length field=" +
                      std::to_string(fields.length) +
                      " differs from enclosing blob length=" +
                      std::to_string(code_directory.length));
        return;
    }
    if (fields.version < kCdVersionMinimum ||
        fields.version > kCdVersionLinkage) {
        add_issue(IssueCode::code_directory_version_unsupported,
                  cd_absolute + 8U, slice.architecture,
                  "unsupported CodeDirectory version 0x" +
                      std::to_string(fields.version));
        return;
    }

    const std::uint32_t minimum_length =
        minimum_code_directory_length(fields.version);
    if (fields.length < minimum_length) {
        add_issue(IssueCode::code_directory_invalid, cd_absolute + 4U,
                  slice.architecture,
                  "CodeDirectory version 0x" +
                      std::to_string(fields.version) +
                      " requires at least " +
                      std::to_string(minimum_length) + " bytes");
        return;
    }
    if (fields.version >= kCdVersionCodeLimit64) {
        fields.has_code_limit_64 = true;
        read_be64(cd_absolute + 56U, fields.code_limit_64);
    }

    if (fields.hash_type != kCdHashTypeSha256 ||
        fields.hash_size != kCdHashSizeSha256) {
        add_issue(IssueCode::code_directory_hash_unsupported,
                  cd_absolute + 36U, slice.architecture,
                  "only SHA-256 (hashType=2, hashSize=32) is supported; got "
                  "hashType=" +
                      std::to_string(fields.hash_type) + ", hashSize=" +
                      std::to_string(fields.hash_size));
    }
    if (fields.page_size_exponent < kCdPageSizeMinimumExponent ||
        fields.page_size_exponent > kCdPageSizeMaximumExponent) {
        add_issue(IssueCode::code_directory_page_size_invalid,
                  cd_absolute + 39U, slice.architecture,
                  "pageSize exponent must be in [12,16], got " +
                      std::to_string(fields.page_size_exponent));
    }
    if (fields.special_slots > 7U) {
        add_issue(IssueCode::code_directory_invalid, cd_absolute + 24U,
                  slice.architecture,
                  "nSpecialSlots exceeds the supported -1..-7 range");
    }

    if (fields.identifier_offset < minimum_length ||
        fields.identifier_offset >= fields.length) {
        add_issue(IssueCode::code_directory_identifier_invalid,
                  cd_absolute + 20U, slice.architecture,
                  "identOffset is outside the CodeDirectory");
    } else {
        std::size_t identifier_length = 0;
        bool terminated = false;
        for (std::uint32_t index = fields.identifier_offset;
             index < fields.length; ++index) {
            if (*at(cd_absolute + index) == 0U) {
                terminated = true;
                break;
            }
            ++identifier_length;
        }
        if (!terminated || identifier_length == 0U) {
            add_issue(IssueCode::code_directory_identifier_invalid,
                      cd_absolute + fields.identifier_offset,
                      slice.architecture,
                      "CodeDirectory identifier is empty or not NUL-terminated");
        }
    }

    if (fields.version >= kCdVersionTeamId) {
        std::uint32_t team_offset = 0;
        read_be32(cd_absolute + 48U, team_offset);
        if (team_offset != 0U) {
            if (team_offset < minimum_length ||
                team_offset >= fields.length) {
                add_issue(IssueCode::code_directory_identifier_invalid,
                          cd_absolute + 48U, slice.architecture,
                          "teamOffset is outside the CodeDirectory");
            } else {
                bool terminated = false;
                for (std::uint32_t index = team_offset;
                     index < fields.length; ++index) {
                    if (*at(cd_absolute + index) == 0U) {
                        terminated = true;
                        break;
                    }
                }
                if (!terminated) {
                    add_issue(IssueCode::code_directory_identifier_invalid,
                              cd_absolute + team_offset, slice.architecture,
                              "team identifier is not NUL-terminated");
                }
            }
        }
    }

    const std::uint64_t hash_size = fields.hash_size;
    const std::uint64_t special_bytes =
        static_cast<std::uint64_t>(fields.special_slots) * hash_size;
    const std::uint64_t code_bytes =
        static_cast<std::uint64_t>(fields.code_slots) * hash_size;
    bool slot_bounds_ok = true;
    const bool special_slots_fit =
        fields.hash_offset >= special_bytes &&
        static_cast<std::uint64_t>(fields.hash_offset) - special_bytes >=
            minimum_length;
    if (!special_slots_fit) {
        slot_bounds_ok = false;
        add_issue(IssueCode::code_directory_slot_bounds,
                  cd_absolute + 16U, slice.architecture,
                  "special hash slots precede the CodeDirectory header");
    }
    if (fields.hash_offset > fields.length ||
        code_bytes > static_cast<std::uint64_t>(fields.length) -
                         std::min<std::uint64_t>(fields.hash_offset,
                                                 fields.length)) {
        slot_bounds_ok = false;
        add_issue(IssueCode::code_directory_slot_bounds,
                  cd_absolute + 16U, slice.architecture,
                  "code hash slots extend beyond the CodeDirectory");
    }

    std::uint64_t effective_code_limit = fields.code_limit_32;
    const bool code_limit_32_set =
        fields.code_limit_32 != 0U &&
        fields.code_limit_32 != UINT32_MAX;
    const bool code_limit_64_set =
        fields.has_code_limit_64 && fields.code_limit_64 != 0U;
    if (fields.has_code_limit_64) {
        if (code_limit_32_set && code_limit_64_set &&
            static_cast<std::uint64_t>(fields.code_limit_32) !=
                fields.code_limit_64) {
            add_issue(IssueCode::code_limit_mismatch,
                      cd_absolute + 56U, slice.architecture,
                      "codeLimit=" + std::to_string(fields.code_limit_32) +
                          " and codeLimit64=" +
                          std::to_string(fields.code_limit_64) +
                          " disagree");
        }
        if (fields.code_limit_32 == UINT32_MAX && !code_limit_64_set) {
            add_issue(IssueCode::code_limit_mismatch,
                      cd_absolute + 32U, slice.architecture,
                      "codeLimit32 is the 64-bit sentinel but codeLimit64=0");
        }
        if (code_limit_64_set) {
            effective_code_limit = fields.code_limit_64;
        }
    }
    report.code_limit = effective_code_limit;

    if (code_limit_32_set &&
        static_cast<std::uint64_t>(fields.code_limit_32) <
            signature_relative) {
        add_issue(IssueCode::code_limit_unsigned_gap,
                  cd_absolute + 32U, slice.architecture,
                  "codeLimit=" + std::to_string(fields.code_limit_32) +
                      " leaves unsigned payload before LC_CODE_SIGNATURE at " +
                      std::to_string(signature_relative));
    }
    if (code_limit_64_set && fields.code_limit_64 < signature_relative) {
        add_issue(IssueCode::code_limit_unsigned_gap,
                  cd_absolute + 56U, slice.architecture,
                  "codeLimit64=" + std::to_string(fields.code_limit_64) +
                      " leaves unsigned payload before LC_CODE_SIGNATURE at " +
                      std::to_string(signature_relative));
    }
    if (effective_code_limit != signature_relative) {
        const IssueCode code =
            effective_code_limit < signature_relative
                ? IssueCode::code_limit_unsigned_gap
                : IssueCode::code_limit_mismatch;
        add_issue(code, cd_absolute + 32U, slice.architecture,
                  "effective codeLimit=" +
                      std::to_string(effective_code_limit) +
                      " must exactly equal LC_CODE_SIGNATURE offset=" +
                      std::to_string(signature_relative));
    }

    const std::uint32_t page_size =
        fields.page_size_exponent >= kCdPageSizeMinimumExponent &&
                fields.page_size_exponent <= kCdPageSizeMaximumExponent
            ? (UINT32_C(1) << fields.page_size_exponent)
            : 0U;
    report.page_size = page_size;
    report.code_slots = fields.code_slots;
    report.special_slots = fields.special_slots;

    std::uint64_t expected_code_slots = 0;
    if (page_size != 0U) {
        expected_code_slots = effective_code_limit / page_size;
        if (effective_code_limit % page_size != 0U) {
            ++expected_code_slots;
        }
    }
    const bool slot_count_ok =
        page_size != 0U && expected_code_slots <= UINT32_MAX &&
        static_cast<std::uint64_t>(fields.code_slots) ==
            expected_code_slots;
    if (!slot_count_ok) {
        add_issue(IssueCode::code_slot_count_mismatch,
                  cd_absolute + 28U, slice.architecture,
                  "nCodeSlots=" + std::to_string(fields.code_slots) +
                      " but codeLimit=" +
                      std::to_string(effective_code_limit) +
                      " and pageSize=" + std::to_string(page_size) +
                      " require " + std::to_string(expected_code_slots));
    }

    std::array<const BlobRef*, 8> special_blobs{};
    for (const BlobRef& blob : blobs) {
        if (blob.type >= 1U && blob.type <= 7U) {
            if (special_blobs[blob.type] == nullptr) {
                special_blobs[blob.type] = &blob;
            }
            if (blob.type > fields.special_slots) {
                add_issue(IssueCode::special_slot_missing,
                          blob.absolute_offset, slice.architecture,
                          "blob type=" + std::to_string(blob.type) +
                              " has no corresponding negative hash slot");
            }
        }
    }

    const bool hash_layout_ok =
        fields.hash_type == kCdHashTypeSha256 &&
        fields.hash_size == kCdHashSizeSha256 && slot_bounds_ok &&
        fields.special_slots <= 7U;
    if (hash_layout_ok) {
        for (std::uint32_t slot = 1; slot <= fields.special_slots; ++slot) {
            const std::uint64_t slot_offset =
                static_cast<std::uint64_t>(fields.hash_offset) -
                static_cast<std::uint64_t>(slot) * hash_size;
            const std::uint8_t* expected_slot =
                at(cd_absolute + slot_offset);
            const BlobRef* blob = special_blobs[slot];
            if (blob == nullptr) {
                if (!detail::all_zero(expected_slot,
                                      static_cast<std::size_t>(hash_size))) {
                    add_issue(IssueCode::special_slot_orphaned,
                              cd_absolute + slot_offset, slice.architecture,
                              "special slot -" + std::to_string(slot) +
                                  " is non-zero but no matching blob exists");
                }
                continue;
            }

            const detail::Digest actual =
                detail::sha256(at(blob->absolute_offset),
                               static_cast<std::size_t>(blob->length));
            if (std::memcmp(expected_slot, actual.data(), actual.size()) !=
                0) {
                detail::Digest stored{};
                std::memcpy(stored.data(), expected_slot, stored.size());
                add_issue(IssueCode::special_hash_mismatch,
                          cd_absolute + slot_offset, slice.architecture,
                          "special slot -" + std::to_string(slot) +
                              " (blob type=" + std::to_string(blob->type) +
                              ") expected=" +
                              detail::hex(actual) + " stored=" +
                              detail::hex(stored));
            }
        }
    }

    const bool code_hashes_ready =
        hash_layout_ok && slot_count_ok && page_size != 0U &&
        effective_code_limit == signature_relative &&
        effective_code_limit <= slice.size;
    if (code_hashes_ready) {
        const std::uint64_t pages_to_check =
            std::min<std::uint64_t>(fields.code_slots, expected_code_slots);
        for (std::uint64_t slot = 0; slot < pages_to_check; ++slot) {
            const std::uint64_t page_offset = slot * page_size;
            if (page_offset >= effective_code_limit) {
                break;
            }
            const std::uint64_t page_length =
                std::min<std::uint64_t>(
                    page_size, effective_code_limit - page_offset);
            if (!fits(page_offset, page_length, slice.size)) {
                add_issue(IssueCode::page_hash_mismatch,
                          slice.offset + page_offset, slice.architecture,
                          "page [" + std::to_string(page_offset) + ", " +
                              std::to_string(page_offset + page_length) +
                              ") exceeds the Mach-O slice");
                continue;
            }
            const std::uint64_t slot_offset =
                static_cast<std::uint64_t>(fields.hash_offset) +
                slot * hash_size;
            const std::uint8_t* expected_slot =
                at(cd_absolute + slot_offset);
            const detail::Digest actual =
                detail::sha256(at(slice.offset + page_offset),
                               static_cast<std::size_t>(page_length));
            if (std::memcmp(expected_slot, actual.data(), actual.size()) !=
                0) {
                detail::Digest stored{};
                std::memcpy(stored.data(), expected_slot, stored.size());
                add_issue(IssueCode::page_hash_mismatch,
                          cd_absolute + slot_offset, slice.architecture,
                          "code page " + std::to_string(slot) + " [" +
                              std::to_string(page_offset) + ", " +
                              std::to_string(page_offset + page_length) +
                              ") expected=" + detail::hex(actual) +
                              " stored=" + detail::hex(stored));
            }
        }
    }

    if (options_.require_hard_flag && (fields.flags & kCsHard) == 0U) {
        add_issue(IssueCode::hardened_flag_missing, cd_absolute + 12U,
                  slice.architecture,
                  "CodeDirectory is missing the CS_HARD flag");
    }
    if (options_.require_kill_flag && (fields.flags & kCsKill) == 0U) {
        add_issue(IssueCode::kill_flag_missing, cd_absolute + 12U,
                  slice.architecture,
                  "CodeDirectory is missing the CS_KILL flag");
    }
    if (options_.reject_adhoc && (fields.flags & kCsAdhoc) != 0U) {
        add_issue(IssueCode::adhoc_signature, cd_absolute + 12U,
                  slice.architecture,
                  "CodeDirectory has CS_ADHOC enabled");
    }

    if (options_.reject_get_task_allow) {
        const BlobRef* xml_blob = special_blobs[kCsSlotEntitlements];
        if (xml_blob != nullptr && xml_blob->length > 8U) {
            const std::uint8_t* payload =
                at(xml_blob->absolute_offset + 8U);
            const std::size_t payload_size =
                static_cast<std::size_t>(xml_blob->length - 8U);
            if (xml_entitlement_is_true(payload, payload_size)) {
                add_issue(IssueCode::get_task_allow_enabled,
                          xml_blob->absolute_offset, slice.architecture,
                          "XML entitlements grant get-task-allow=true");
            }
        }
        const BlobRef* der_blob = special_blobs[kCsSlotDerEntitlements];
        if (der_blob != nullptr && der_blob->length > 8U) {
            const std::uint8_t* payload =
                at(der_blob->absolute_offset + 8U);
            const std::size_t payload_size =
                static_cast<std::size_t>(der_blob->length - 8U);
            if (der_entitlement_is_true(payload, payload_size)) {
                add_issue(IssueCode::get_task_allow_enabled,
                          der_blob->absolute_offset, slice.architecture,
                          "DER entitlements grant get-task-allow=true");
            }
        }
    }

    report.signature_parsed = true;
}

}  // namespace

const char* to_string(IssueCode code) noexcept {
    switch (code) {
        case IssueCode::invalid_input:
            return "invalid_input";
        case IssueCode::fat_header_truncated:
            return "fat_header_truncated";
        case IssueCode::fat_architecture_count_invalid:
            return "fat_architecture_count_invalid";
        case IssueCode::fat_architecture_table_truncated:
            return "fat_architecture_table_truncated";
        case IssueCode::fat_slice_out_of_bounds:
            return "fat_slice_out_of_bounds";
        case IssueCode::fat_slice_alignment_invalid:
            return "fat_slice_alignment_invalid";
        case IssueCode::fat_slice_overlap:
            return "fat_slice_overlap";
        case IssueCode::fat_duplicate_architecture:
            return "fat_duplicate_architecture";
        case IssueCode::fat_architecture_mismatch:
            return "fat_architecture_mismatch";
        case IssueCode::mach_header_truncated:
            return "mach_header_truncated";
        case IssueCode::mach_magic_invalid:
            return "mach_magic_invalid";
        case IssueCode::mach_load_commands_out_of_bounds:
            return "mach_load_commands_out_of_bounds";
        case IssueCode::load_command_truncated:
            return "load_command_truncated";
        case IssueCode::load_command_size_invalid:
            return "load_command_size_invalid";
        case IssueCode::load_command_count_mismatch:
            return "load_command_count_mismatch";
        case IssueCode::segment_command_invalid:
            return "segment_command_invalid";
        case IssueCode::segment_out_of_bounds:
            return "segment_out_of_bounds";
        case IssueCode::segment_overlap:
            return "segment_overlap";
        case IssueCode::linkedit_missing:
            return "linkedit_missing";
        case IssueCode::linkedit_duplicate:
            return "linkedit_duplicate";
        case IssueCode::code_signature_missing:
            return "code_signature_missing";
        case IssueCode::code_signature_duplicate:
            return "code_signature_duplicate";
        case IssueCode::code_signature_invalid:
            return "code_signature_invalid";
        case IssueCode::code_signature_out_of_bounds:
            return "code_signature_out_of_bounds";
        case IssueCode::linkedit_excludes_code_signature:
            return "linkedit_excludes_code_signature";
        case IssueCode::superblob_truncated:
            return "superblob_truncated";
        case IssueCode::superblob_magic_invalid:
            return "superblob_magic_invalid";
        case IssueCode::superblob_length_invalid:
            return "superblob_length_invalid";
        case IssueCode::superblob_index_invalid:
            return "superblob_index_invalid";
        case IssueCode::blob_out_of_bounds:
            return "blob_out_of_bounds";
        case IssueCode::blob_header_invalid:
            return "blob_header_invalid";
        case IssueCode::blob_overlap:
            return "blob_overlap";
        case IssueCode::blob_type_duplicate:
            return "blob_type_duplicate";
        case IssueCode::blob_magic_invalid:
            return "blob_magic_invalid";
        case IssueCode::code_directory_missing:
            return "code_directory_missing";
        case IssueCode::code_directory_invalid:
            return "code_directory_invalid";
        case IssueCode::code_directory_version_unsupported:
            return "code_directory_version_unsupported";
        case IssueCode::code_directory_hash_unsupported:
            return "code_directory_hash_unsupported";
        case IssueCode::code_directory_page_size_invalid:
            return "code_directory_page_size_invalid";
        case IssueCode::code_directory_slot_bounds:
            return "code_directory_slot_bounds";
        case IssueCode::code_directory_identifier_invalid:
            return "code_directory_identifier_invalid";
        case IssueCode::code_limit_mismatch:
            return "code_limit_mismatch";
        case IssueCode::code_limit_unsigned_gap:
            return "code_limit_unsigned_gap";
        case IssueCode::code_slot_count_mismatch:
            return "code_slot_count_mismatch";
        case IssueCode::page_hash_mismatch:
            return "page_hash_mismatch";
        case IssueCode::special_slot_missing:
            return "special_slot_missing";
        case IssueCode::special_hash_mismatch:
            return "special_hash_mismatch";
        case IssueCode::special_slot_orphaned:
            return "special_slot_orphaned";
        case IssueCode::hardened_flag_missing:
            return "hardened_flag_missing";
        case IssueCode::kill_flag_missing:
            return "kill_flag_missing";
        case IssueCode::adhoc_signature:
            return "adhoc_signature";
        case IssueCode::get_task_allow_enabled:
            return "get_task_allow_enabled";
    }
    return "unknown";
}

bool AuditReport::ok() const noexcept {
    return std::none_of(
        issues.begin(), issues.end(), [](const Issue& issue) {
            return issue.severity == Severity::error;
        });
}

std::size_t AuditReport::error_count() const noexcept {
    return static_cast<std::size_t>(std::count_if(
        issues.begin(), issues.end(), [](const Issue& issue) {
            return issue.severity == Severity::error;
        }));
}

AuditReport audit_bytes(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options) {
    Auditor auditor(data, size, options);
    return auditor.run();
}

}  // namespace macho_audit
