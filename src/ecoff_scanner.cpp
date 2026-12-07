#include "ecoff_scan/ecoff_scanner.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace ecoff_scan {

namespace {

constexpr std::uint32_t kMipsFileHeaderSize = 20;
constexpr std::uint32_t kAlphaFileHeaderSize = 24;
constexpr std::uint32_t kMipsSectionHeaderSize = 40;
constexpr std::uint32_t kAlphaSectionHeaderSize = 64;
constexpr std::uint32_t kMipsRelocationSize = 8;
constexpr std::uint32_t kAlphaRelocationSize = 16;
constexpr std::uint32_t kLineEntrySize = 8;
constexpr std::uint32_t kClassicSymbolHeaderSize = 96;
constexpr std::uint32_t kLocalSymbolSize = 12;
constexpr std::uint32_t kAuxiliaryEntrySize = 4;
constexpr std::uint32_t kExternalSymbolSize = 16;
constexpr std::uint16_t kClassicSymbolMagic = 0x7009;
constexpr std::uint16_t kAlphaSymbolMagic = 0x1992;

std::uint16_t decode_u16(const std::uint8_t *bytes, Endianness endian) {
    if (endian == Endianness::Little) {
        return static_cast<std::uint16_t>(bytes[0] |
                                           (static_cast<std::uint16_t>(bytes[1]) << 8));
    }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[0]) << 8) |
                                      bytes[1]);
}

std::uint32_t decode_u32(const std::uint8_t *bytes, Endianness endian) {
    if (endian == Endianness::Little) {
        return static_cast<std::uint32_t>(bytes[0]) |
               (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) |
               (static_cast<std::uint32_t>(bytes[3]) << 24);
    }
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           static_cast<std::uint32_t>(bytes[3]);
}

std::uint64_t decode_u64(const std::uint8_t *bytes, Endianness endian) {
    std::uint64_t value = 0;
    if (endian == Endianness::Little) {
        for (int i = 7; i >= 0; --i) {
            value = (value << 8) | bytes[i];
        }
    } else {
        for (int i = 0; i < 8; ++i) {
            value = (value << 8) | bytes[i];
        }
    }
    return value;
}

bool checked_mul(std::uint64_t left, std::uint64_t right, std::uint64_t &result) {
    if (right != 0 && left > std::numeric_limits<std::uint64_t>::max() / right) {
        return false;
    }
    result = left * right;
    return true;
}

bool checked_add(std::uint64_t left, std::uint64_t right, std::uint64_t &result) {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

class Reader {
public:
    Reader(const std::uint8_t *data, std::size_t size, Endianness endian)
        : data_(data), size_(size), endian_(endian) {}

    std::size_t size() const { return size_; }
    Endianness endian() const { return endian_; }

    bool in_bounds(std::uint64_t offset, std::uint64_t length) const {
        return offset <= static_cast<std::uint64_t>(size_) &&
               length <= static_cast<std::uint64_t>(size_) - offset;
    }

    bool read_bytes(std::uint64_t offset, void *destination, std::size_t length) const {
        if (!in_bounds(offset, static_cast<std::uint64_t>(length))) {
            return false;
        }
        std::memcpy(destination, data_ + static_cast<std::size_t>(offset), length);
        return true;
    }

    bool get_u16(std::uint64_t offset, std::uint16_t &value) const {
        std::uint8_t bytes[2]{};
        if (!read_bytes(offset, bytes, sizeof(bytes))) {
            return false;
        }
        value = decode_u16(bytes, endian_);
        return true;
    }

    bool get_u32(std::uint64_t offset, std::uint32_t &value) const {
        std::uint8_t bytes[4]{};
        if (!read_bytes(offset, bytes, sizeof(bytes))) {
            return false;
        }
        value = decode_u32(bytes, endian_);
        return true;
    }

    bool get_u64(std::uint64_t offset, std::uint64_t &value) const {
        std::uint8_t bytes[8]{};
        if (!read_bytes(offset, bytes, sizeof(bytes))) {
            return false;
        }
        value = decode_u64(bytes, endian_);
        return true;
    }

    bool get_u32_as_u64(std::uint64_t offset, std::uint64_t &value) const {
        std::uint32_t temporary = 0;
        if (!get_u32(offset, temporary)) {
            return false;
        }
        value = temporary;
        return true;
    }

private:
    const std::uint8_t *data_;
    std::size_t size_;
    Endianness endian_;
};

struct MagicCandidate {
    std::uint16_t value;
    ContainerProfile profile;
    Endianness endian;
    const char *family;
};

constexpr MagicCandidate kMagicCandidates[] = {
    {0x0160, ContainerProfile::MipsClassic32, Endianness::Big, "MIPS big-endian"},
    {0x0162, ContainerProfile::MipsClassic32, Endianness::Little, "MIPS little-endian"},
    {0x0163, ContainerProfile::MipsClassic32, Endianness::Big, "MIPS ISA2 big-endian"},
    {0x0166, ContainerProfile::MipsClassic32, Endianness::Little, "MIPS ISA2 little-endian"},
    {0x0168, ContainerProfile::MipsClassic32, Endianness::Big, "MIPS ISA3 big-endian"},
    {0x0169, ContainerProfile::MipsClassic32, Endianness::Little, "MIPS ISA3 little-endian"},
    {0x0180, ContainerProfile::MipsClassic32, Endianness::Big, "MIPS legacy big-endian"},
    {0x0180, ContainerProfile::MipsClassic32, Endianness::Little, "MIPS legacy little-endian"},
    {0x0183, ContainerProfile::Tru64Alpha64, Endianness::Little, "Tru64/DEC Alpha ECOFF"},
    {0x0185, ContainerProfile::Tru64Alpha64, Endianness::Little, "NetBSD/Alpha ECOFF"},
    {0x0188, ContainerProfile::Tru64Alpha64, Endianness::Little, "Compressed Alpha ECOFF"},
};

struct MagicMatch {
    MagicCandidate candidate;
    std::uint16_t decoded;
};

std::optional<MagicMatch> detect_magic(const std::uint8_t *data, std::size_t size) {
    if (data == nullptr || size < 2) {
        return std::nullopt;
    }
    for (Endianness endian : {Endianness::Little, Endianness::Big}) {
        const std::uint16_t decoded = decode_u16(data, endian);
        for (const MagicCandidate &candidate : kMagicCandidates) {
            if (candidate.value == decoded && candidate.endian == endian) {
                return MagicMatch{candidate, decoded};
            }
        }
    }
    return std::nullopt;
}

bool known_optional_magic(std::uint16_t magic) {
    return magic >= 0x0107 && magic <= 0x010b;
}

void add_finding(ScanReport &report, IssueCode code, Severity severity,
                 std::string message, ByteRange range = {},
                 std::uint32_t section_index = kNoIndex,
                 std::uint32_t record_index = kNoIndex,
                 std::string evidence = {}) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.code_name = issue_code_name(code);
    finding.message = std::move(message);
    finding.range = range;
    finding.section_index = section_index;
    finding.record_index = record_index;
    finding.evidence = std::move(evidence);
    report.findings.push_back(std::move(finding));
}

std::string hex_u16(std::uint16_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << std::setw(4) << std::setfill('0') << value;
    return stream.str();
}

struct OwnedRange {
    ByteRange range;
    std::string owner;
    std::uint32_t section_index = kNoIndex;
};

void detect_overlapping_ranges(ScanReport &report, std::vector<OwnedRange> ranges,
                              IssueCode code, Severity severity,
                              const char *label) {
    std::sort(ranges.begin(), ranges.end(), [](const OwnedRange &left, const OwnedRange &right) {
        if (left.range.offset != right.range.offset) {
            return left.range.offset < right.range.offset;
        }
        return left.range.size > right.range.size;
    });

    const OwnedRange *widest_previous = nullptr;
    for (const OwnedRange &current : ranges) {
        const std::uint64_t current_end = current.range.offset + current.range.size;
        if (widest_previous != nullptr) {
            const std::uint64_t previous_end =
                widest_previous->range.offset + widest_previous->range.size;
            if (current.range.offset < previous_end) {
                std::ostringstream message;
                message << label << " intervals overlap: '" << widest_previous->owner
                        << "' [" << widest_previous->range.offset << ", " << previous_end
                        << ") and '" << current.owner << "' [" << current.range.offset << ", "
                        << current_end << ")";
                add_finding(report, code, severity, message.str(), current.range,
                             current.section_index);
            }
        }
        if (widest_previous == nullptr || current_end >
                                              widest_previous->range.offset +
                                                  widest_previous->range.size) {
            widest_previous = &current;
        }
    }
}

bool declare_byte_range(ScanReport &report, const Reader &reader, std::uint64_t offset,
                        std::uint64_t length, IssueCode overflow_code,
                        IssueCode out_of_bounds_code, const std::string &label,
                        std::uint32_t section_index, ByteRange &range, bool &bounded) {
    (void)overflow_code;
    range = ByteRange{offset, length};
    bounded = false;
    std::uint64_t end = 0;
    if (!checked_add(offset, length, end) || end > reader.size()) {
        add_finding(report, out_of_bounds_code, Severity::Error,
                    label + " is truncated or extends beyond the image", range, section_index);
        return false;
    }
    bounded = true;
    return true;
}

bool declare_count_range(ScanReport &report, const Reader &reader, std::uint64_t offset,
                         std::uint64_t count, std::uint64_t stride, IssueCode overflow_code,
                         IssueCode out_of_bounds_code, const std::string &label,
                         std::uint32_t section_index, ByteRange &range, bool &bounded) {
    std::uint64_t length = 0;
    if (!checked_mul(count, stride, length)) {
        add_finding(report, overflow_code, Severity::Critical,
                    label + " count * record size overflows 64-bit range",
                    ByteRange{offset, 0}, section_index);
        range = ByteRange{offset, count};
        bounded = false;
        return false;
    }
    return declare_byte_range(report, reader, offset, length, overflow_code,
                              out_of_bounds_code, label, section_index, range, bounded);
}

void parse_optional_header(ScanReport &report, const Reader &reader) {
    const FileHeaderInfo &header = report.header;
    if (header.optional_header_size == 0) {
        return;
    }

    const std::uint64_t offset = header.file_header_size;
    std::uint16_t optional_magic = 0;
    if (!reader.get_u16(offset, optional_magic)) {
        add_finding(report, IssueCode::TruncatedOptionalHeader, Severity::Error,
                    "optional header magic is not fully present", ByteRange{offset, 2});
    } else if (!known_optional_magic(optional_magic)) {
        add_finding(report, IssueCode::InvalidOptionalMagic, Severity::Error,
                    "optional header has unsupported magic " + hex_u16(optional_magic),
                    ByteRange{offset, 2});
    }

    std::uint64_t optional_end = 0;
    if (!checked_add(offset, header.optional_header_size, optional_end) ||
        optional_end > reader.size()) {
        add_finding(report, IssueCode::OptionalHeaderOutOfBounds, Severity::Error,
                    "optional header declared size extends beyond image",
                    ByteRange{offset, header.optional_header_size});
    }
}

std::string section_name_from_bytes(const std::array<char, 8> &bytes) {
    std::string name;
    name.reserve(bytes.size());
    for (char value : bytes) {
        if (value == '\0') {
            break;
        }
        name.push_back(value);
    }
    return name;
}

void validate_section_ranges(ScanReport &report, const Reader &reader, SectionInfo &section,
                            std::uint32_t index) {
    const std::string label = "section '" + section.name + "'";

    if (section.raw_offset != 0 && section.size != 0) {
        declare_byte_range(report, reader, section.raw_offset, section.size,
                           IssueCode::CountProductOverflow,
                           IssueCode::SectionRawRangeOutOfBounds,
                           label + " raw data range", index, section.raw_range,
                           section.raw_range_bounded);
    }

    if (section.relocation_count != 0) {
        const std::uint64_t stride = report.header.profile == ContainerProfile::Tru64Alpha64
                                          ? kAlphaRelocationSize
                                          : kMipsRelocationSize;
        if (section.relocation_offset == 0) {
            add_finding(report, IssueCode::SectionRelocationRangeOutOfBounds, Severity::Error,
                        label + " relocation count is nonzero but pointer is zero",
                        ByteRange{0, 0}, index);
        }
        declare_count_range(report, reader, section.relocation_offset,
                            section.relocation_count, stride, IssueCode::CountProductOverflow,
                            IssueCode::SectionRelocationRangeOutOfBounds,
                            label + " relocation table", index, section.relocation_range,
                            section.relocation_range_bounded);
    }

    if (section.line_count != 0) {
        if (section.line_offset == 0) {
            add_finding(report, IssueCode::SectionLineRangeOutOfBounds, Severity::Error,
                        label + " line count is nonzero but pointer is zero",
                        ByteRange{0, 0}, index);
        }
        declare_count_range(report, reader, section.line_offset, section.line_count,
                            kLineEntrySize, IssueCode::CountProductOverflow,
                            IssueCode::SectionLineRangeOutOfBounds,
                            label + " line-number table", index, section.line_range,
                            section.line_range_bounded);
    }
}

void parse_sections(ScanReport &report, const Reader &reader) {
    const FileHeaderInfo &header = report.header;
    const std::uint32_t record_size =
        header.profile == ContainerProfile::Tru64Alpha64 ? kAlphaSectionHeaderSize
                                                        : kMipsSectionHeaderSize;
    const std::uint64_t table_offset =
        static_cast<std::uint64_t>(header.file_header_size) + header.optional_header_size;

    std::uint64_t table_bytes = 0;
    const bool product_ok =
        checked_mul(header.section_count, record_size, table_bytes);
    std::uint64_t table_end = 0;
    const bool end_ok = product_ok && checked_add(table_offset, table_bytes, table_end);
    if (!product_ok || !end_ok || table_end > reader.size()) {
        add_finding(report, IssueCode::TruncatedSectionTable, Severity::Error,
                    "section table is truncated or its count/size product is invalid",
                    ByteRange{table_offset, table_bytes});
    }

    report.sections.reserve(std::min<std::size_t>(header.section_count, 65536));
    for (std::uint32_t index = 0; index < header.section_count; ++index) {
        const std::uint64_t offset = table_offset + static_cast<std::uint64_t>(index) * record_size;
        SectionInfo section;
        section.name_bytes.fill('\0');
        if (!reader.read_bytes(offset, section.name_bytes.data(), section.name_bytes.size())) {
            add_finding(report, IssueCode::TruncatedSectionTable, Severity::Error,
                        "section header " + std::to_string(index) + " is not fully present",
                        ByteRange{offset, record_size}, index);
            break;
        }
        section.name = section_name_from_bytes(section.name_bytes);

        if (header.profile == ContainerProfile::MipsClassic32) {
            std::uint32_t value32 = 0;
            reader.get_u32(offset + 8, value32);
            section.physical_address = value32;
            reader.get_u32(offset + 12, value32);
            section.virtual_address = value32;
            reader.get_u32(offset + 16, value32);
            section.size = value32;
            reader.get_u32(offset + 20, value32);
            section.raw_offset = value32;
            reader.get_u32(offset + 24, value32);
            section.relocation_offset = value32;
            reader.get_u32(offset + 28, value32);
            section.line_offset = value32;
            std::uint16_t value16 = 0;
            reader.get_u16(offset + 32, value16);
            section.relocation_count = value16;
            reader.get_u16(offset + 34, value16);
            section.line_count = value16;
            reader.get_u32(offset + 36, value32);
            section.flags = value32;
        } else {
            reader.get_u64(offset + 8, section.physical_address);
            reader.get_u64(offset + 16, section.virtual_address);
            reader.get_u64(offset + 24, section.size);
            reader.get_u64(offset + 32, section.raw_offset);
            reader.get_u64(offset + 40, section.relocation_offset);
            reader.get_u64(offset + 48, section.line_offset);
            reader.get_u16(offset + 56, section.relocation_count);
            reader.get_u16(offset + 58, section.line_count);
            reader.get_u32(offset + 60, section.flags);
        }

        report.sections.push_back(section);
        validate_section_ranges(report, reader, report.sections.back(), index);
    }
}

void detect_section_overlaps(ScanReport &report) {
    if (!report.options.detect_interval_overlaps) {
        return;
    }
    std::vector<OwnedRange> intervals;
    intervals.reserve(report.sections.size() * 3);
    for (std::uint32_t index = 0; index < report.sections.size(); ++index) {
        const SectionInfo &section = report.sections[index];
        const std::string prefix = "section " + section.name;
        if (section.raw_range_bounded && section.raw_range.size != 0) {
            intervals.push_back({section.raw_range, prefix + " raw data", index});
        }
        if (section.relocation_range_bounded && section.relocation_range.size != 0) {
            intervals.push_back({section.relocation_range, prefix + " relocation table",
                                 index});
        }
        if (section.line_range_bounded && section.line_range.size != 0) {
            intervals.push_back({section.line_range, prefix + " line table",
                                 index});
        }
    }
    detect_overlapping_ranges(report, std::move(intervals),
                              IssueCode::SectionIntervalOverlap, Severity::Critical,
                              "Section file interval");
}

bool validate_hdrr_count_range(ScanReport &report, const Reader &reader,
                               std::uint64_t offset, std::uint64_t count,
                               std::uint64_t stride, const char *label,
                               ByteRange &range, bool &bounded) {
    return declare_count_range(report, reader, offset, count, stride,
                               IssueCode::CountProductOverflow,
                               IssueCode::HdrrSubtableRangeOutOfBounds, label,
                               kNoIndex, range, bounded);
}

bool validate_hdrr_byte_range(ScanReport &report, const Reader &reader,
                              std::uint64_t offset, std::uint64_t length,
                              const char *label, ByteRange &range, bool &bounded) {
    return declare_byte_range(report, reader, offset, length,
                               IssueCode::CountProductOverflow,
                               IssueCode::HdrrSubtableRangeOutOfBounds, label,
                               kNoIndex, range, bounded);
}

struct HdrrRanges {
    ByteRange line;
    ByteRange dense;
    ByteRange procedure;
    ByteRange symbols;
    ByteRange options;
    ByteRange auxiliaries;
    ByteRange local_strings;
    ByteRange external_strings;
    ByteRange file_descriptors;
    ByteRange relative_files;
    ByteRange external_symbols;
    bool line_bounded = false;
    bool dense_bounded = false;
    bool procedure_bounded = false;
    bool symbols_bounded = false;
    bool options_bounded = false;
    bool auxiliaries_bounded = false;
    bool local_strings_bounded = false;
    bool external_strings_bounded = false;
    bool file_descriptors_bounded = false;
    bool relative_files_bounded = false;
    bool external_symbols_bounded = false;
};

bool parse_classic_symbol_header(ScanReport &report, const Reader &reader,
                                SymbolHeaderInfo &header) {
    if (!reader.in_bounds(header.offset, kClassicSymbolHeaderSize)) {
        add_finding(report, IssueCode::SymbolHeaderTruncated, Severity::Error,
                    "HDRR requires 96 bytes and is truncated",
                    ByteRange{header.offset, kClassicSymbolHeaderSize});
        return false;
    }

    header.wire_size = kClassicSymbolHeaderSize;
    reader.get_u16(header.offset + 0, header.magic);
    reader.get_u16(header.offset + 2, header.version);
    reader.get_u32(header.offset + 4, header.line_count);
    reader.get_u32_as_u64(header.offset + 8, header.line_bytes);
    reader.get_u32_as_u64(header.offset + 12, header.line_offset);
    reader.get_u32(header.offset + 16, header.dense_count);
    reader.get_u32_as_u64(header.offset + 20, header.dense_offset);
    reader.get_u32(header.offset + 24, header.procedure_count);
    reader.get_u32_as_u64(header.offset + 28, header.procedure_offset);
    reader.get_u32(header.offset + 32, header.local_symbol_count);
    reader.get_u32_as_u64(header.offset + 36, header.local_symbol_offset);
    reader.get_u32(header.offset + 40, header.optimization_count);
    reader.get_u32_as_u64(header.offset + 44, header.optimization_offset);
    reader.get_u32(header.offset + 48, header.auxiliary_count);
    reader.get_u32_as_u64(header.offset + 52, header.auxiliary_offset);
    reader.get_u32(header.offset + 56, header.local_string_count);
    reader.get_u32_as_u64(header.offset + 60, header.local_string_offset);
    reader.get_u32(header.offset + 64, header.external_string_count);
    reader.get_u32_as_u64(header.offset + 68, header.external_string_offset);
    reader.get_u32(header.offset + 72, header.file_descriptor_count);
    reader.get_u32_as_u64(header.offset + 76, header.file_descriptor_offset);
    reader.get_u32(header.offset + 80, header.relative_file_count);
    reader.get_u32_as_u64(header.offset + 84, header.relative_file_offset);
    reader.get_u32(header.offset + 88, header.external_symbol_count);
    reader.get_u32_as_u64(header.offset + 92, header.external_symbol_offset);
    return true;
}

bool parse_alpha_symbol_header(ScanReport &report, const Reader &reader,
                              SymbolHeaderInfo &header) {
    constexpr std::uint32_t kAlphaHdrSize = 144;
    if (!reader.in_bounds(header.offset, kAlphaHdrSize)) {
        add_finding(report, IssueCode::SymbolHeaderTruncated, Severity::Error,
                    "Alpha HDRR requires its 144-byte external layout and is truncated",
                    ByteRange{header.offset, kAlphaHdrSize});
        return false;
    }

    header.wire_size = kAlphaHdrSize;
    reader.get_u16(header.offset + 0, header.magic);
    reader.get_u16(header.offset + 2, header.version);
    reader.get_u32(header.offset + 4, header.line_count);
    reader.get_u32(header.offset + 8, header.dense_count);
    reader.get_u32(header.offset + 12, header.procedure_count);
    reader.get_u32(header.offset + 16, header.local_symbol_count);
    reader.get_u32(header.offset + 20, header.optimization_count);
    reader.get_u64(header.offset + 24, header.line_bytes);
    reader.get_u64(header.offset + 32, header.line_offset);
    reader.get_u64(header.offset + 40, header.dense_offset);
    reader.get_u64(header.offset + 48, header.procedure_offset);
    reader.get_u64(header.offset + 56, header.local_symbol_offset);
    reader.get_u64(header.offset + 64, header.optimization_offset);
    reader.get_u32(header.offset + 72, header.auxiliary_count);
    reader.get_u64(header.offset + 76, header.auxiliary_offset);
    reader.get_u32(header.offset + 84, header.local_string_count);
    reader.get_u64(header.offset + 88, header.local_string_offset);
    reader.get_u32(header.offset + 96, header.external_string_count);
    reader.get_u64(header.offset + 100, header.external_string_offset);
    reader.get_u32(header.offset + 108, header.file_descriptor_count);
    reader.get_u32(header.offset + 112, header.relative_file_count);
    reader.get_u64(header.offset + 116, header.file_descriptor_offset);
    reader.get_u64(header.offset + 124, header.relative_file_offset);
    reader.get_u32(header.offset + 132, header.external_symbol_count);
    reader.get_u64(header.offset + 136, header.external_symbol_offset);
    return true;
}

bool parse_symbol_header(ScanReport &report, const Reader &reader, HdrrRanges &ranges) {
    const std::uint64_t offset = report.header.symbol_header_offset;
    if (offset == 0) {
        add_finding(report, IssueCode::HdrrOffsetOutOfBounds, Severity::Error,
                    "file header has no HDRR pointer");
        return false;
    }

    std::uint16_t magic = 0;
    if (!reader.get_u16(offset, magic)) {
        add_finding(report, IssueCode::SymbolHeaderTruncated, Severity::Error,
                    "HDRR magic is not fully present", ByteRange{offset, 2});
        return false;
    }

    const bool alpha = report.header.profile == ContainerProfile::Tru64Alpha64;
    const std::uint16_t expected_magic = alpha ? kAlphaSymbolMagic : kClassicSymbolMagic;
    if (magic != expected_magic && magic != kClassicSymbolMagic &&
        magic != kAlphaSymbolMagic) {
        add_finding(report, IssueCode::InvalidSymbolHeaderMagic, Severity::Critical,
                    "HDRR magic is unsupported: " + hex_u16(magic), ByteRange{offset, 2});
        return false;
    }
    if (magic != expected_magic) {
        add_finding(report, IssueCode::InvalidSymbolHeaderMagic, Severity::Warning,
                    "HDRR magic " + hex_u16(magic) + " differs from profile expected " +
                        hex_u16(expected_magic),
                    ByteRange{offset, 2});
    }

    SymbolHeaderInfo header;
    header.offset = offset;
    header.magic = magic;
    const bool parsed = alpha ? parse_alpha_symbol_header(report, reader, header)
                              : parse_classic_symbol_header(report, reader, header);
    if (!parsed) {
        return false;
    }
    report.symbol_header = header;

    if (!alpha && report.header.symbol_header_size_field != 0 &&
        report.header.symbol_header_size_field != kClassicSymbolHeaderSize) {
        add_finding(report, IssueCode::SymbolHeaderSizeMismatch, Severity::Warning,
                    "f_nsyms/symbolic-header size field is " +
                        std::to_string(report.header.symbol_header_size_field) +
                        " but fixed HDRR wire size is 96",
                    ByteRange{offset, kClassicSymbolHeaderSize});
    }

    const SymbolHeaderInfo &h = *report.symbol_header;
    validate_hdrr_byte_range(report, reader, h.line_offset, h.line_bytes,
                             "HDRR line-information bytes", ranges.line,
                             ranges.line_bounded);
    validate_hdrr_count_range(report, reader, h.dense_offset, h.dense_count, 4,
                              "HDRR dense-number table", ranges.dense, ranges.dense_bounded);
    validate_hdrr_count_range(report, reader, h.procedure_offset, h.procedure_count, 64,
                             "HDRR procedure-descriptor table", ranges.procedure,
                             ranges.procedure_bounded);
    validate_hdrr_count_range(report, reader, h.local_symbol_offset,
                             h.local_symbol_count, kLocalSymbolSize,
                             "HDRR local-symbol table", ranges.symbols,
                             ranges.symbols_bounded);
    validate_hdrr_count_range(report, reader, h.optimization_offset,
                             h.optimization_count, 12,
                             "HDRR optimization-symbol table", ranges.options,
                             ranges.options_bounded);
    validate_hdrr_count_range(report, reader, h.auxiliary_offset, h.auxiliary_count,
                             kAuxiliaryEntrySize, "HDRR auxiliary-symbol table",
                             ranges.auxiliaries, ranges.auxiliaries_bounded);
    validate_hdrr_byte_range(report, reader, h.local_string_offset,
                             h.local_string_count, "HDRR local string table",
                             ranges.local_strings, ranges.local_strings_bounded);
    validate_hdrr_byte_range(report, reader, h.external_string_offset,
                             h.external_string_count, "HDRR external string table",
                             ranges.external_strings, ranges.external_strings_bounded);
    validate_hdrr_count_range(report, reader, h.file_descriptor_offset,
                             h.file_descriptor_count, 72, "HDRR file-descriptor table",
                             ranges.file_descriptors, ranges.file_descriptors_bounded);
    validate_hdrr_count_range(report, reader, h.relative_file_offset,
                             h.relative_file_count, 4, "HDRR relative-file table",
                             ranges.relative_files, ranges.relative_files_bounded);
    validate_hdrr_count_range(report, reader, h.external_symbol_offset,
                             h.external_symbol_count, kExternalSymbolSize,
                             "HDRR external-symbol table", ranges.external_symbols,
                             ranges.external_symbols_bounded);
    return true;
}

void detect_hdrr_overlaps(ScanReport &report, const HdrrRanges &ranges) {
    if (!report.options.detect_interval_overlaps || !report.symbol_header.has_value()) {
        return;
    }
    std::vector<OwnedRange> intervals;
    if (ranges.line_bounded) intervals.push_back({ranges.line, "HDRR line table"});
    if (ranges.dense_bounded) intervals.push_back({ranges.dense, "HDRR dense-number table"});
    if (ranges.procedure_bounded)
        intervals.push_back({ranges.procedure, "HDRR procedure table"});
    if (ranges.symbols_bounded) intervals.push_back({ranges.symbols, "HDRR local symbols"});
    if (ranges.options_bounded) intervals.push_back({ranges.options, "HDRR options"});
    if (ranges.auxiliaries_bounded)
        intervals.push_back({ranges.auxiliaries, "HDRR auxiliary table"});
    if (ranges.local_strings_bounded)
        intervals.push_back({ranges.local_strings, "HDRR local strings"});
    if (ranges.external_strings_bounded)
        intervals.push_back({ranges.external_strings, "HDRR external strings"});
    if (ranges.file_descriptors_bounded)
        intervals.push_back({ranges.file_descriptors, "HDRR file descriptors"});
    if (ranges.relative_files_bounded)
        intervals.push_back({ranges.relative_files, "HDRR relative files"});
    if (ranges.external_symbols_bounded)
        intervals.push_back({ranges.external_symbols, "HDRR external symbols"});
    detect_overlapping_ranges(report, std::move(intervals),
                              IssueCode::HdrrSubtableOverlap, Severity::Error,
                              "HDRR subtable");
}

std::uint32_t symbol_aux_index(const Reader &reader, std::uint64_t record_offset,
                               Endianness endian) {
    std::uint32_t bits = 0;
    reader.get_u32(record_offset + 8, bits);
    return endian == Endianness::Little ? bits >> 12 : bits & 0x000fffffu;
}

void validate_symbol_references(ScanReport &report, const Reader &reader,
                                const HdrrRanges &ranges) {
    const SymbolHeaderInfo &h = *report.symbol_header;
    const Endianness endian = reader.endian();

    if (ranges.symbols_bounded) {
        for (std::uint32_t index = 0; index < h.local_symbol_count; ++index) {
            const std::uint64_t offset =
                h.local_symbol_offset + static_cast<std::uint64_t>(index) * kLocalSymbolSize;
            std::uint32_t string_index = 0;
            reader.get_u32(offset, string_index);
            if (h.local_string_count != 0 && string_index > h.local_string_count) {
                add_finding(report, IssueCode::StringIndexOutOfRange, Severity::Error,
                            "local symbol " + std::to_string(index) +
                                " has string index outside local string table",
                            ByteRange{offset, kLocalSymbolSize}, kNoIndex, index);
            }
            const std::uint32_t aux_index = symbol_aux_index(reader, offset, endian);
            if (h.auxiliary_count == 0 || aux_index >= h.auxiliary_count) {
                add_finding(report, IssueCode::SymbolIndexOutOfRange, Severity::Error,
                            "local symbol " + std::to_string(index) +
                                " references auxiliary entry " + std::to_string(aux_index) +
                                " but HDRR declares " + std::to_string(h.auxiliary_count),
                            ByteRange{offset + 8, 4}, kNoIndex, index);
            }
        }
    }

    if (ranges.external_symbols_bounded) {
        for (std::uint32_t index = 0; index < h.external_symbol_count; ++index) {
            const std::uint64_t record_offset =
                h.external_symbol_offset +
                static_cast<std::uint64_t>(index) * kExternalSymbolSize;
            std::uint32_t string_index = 0;
            reader.get_u32(record_offset + 4, string_index);
            if (h.external_string_count != 0 && string_index > h.external_string_count) {
                add_finding(report, IssueCode::StringIndexOutOfRange, Severity::Error,
                            "external symbol " + std::to_string(index) +
                                " has string index outside external string table",
                            ByteRange{record_offset + 4, 4}, kNoIndex, index);
            }
            std::uint32_t first_word = 0;
            reader.get_u32(record_offset, first_word);
            const std::uint32_t file_index =
                endian == Endianness::Little ? first_word >> 8 : first_word & 0x00ffffffu;
            if (h.file_descriptor_count != 0 && file_index >= h.file_descriptor_count) {
                add_finding(report, IssueCode::ExternalSymbolIndexOutOfRange,
                            Severity::Error,
                            "external symbol " + std::to_string(index) +
                                " references file descriptor " + std::to_string(file_index) +
                                " but HDRR declares " +
                                    std::to_string(h.file_descriptor_count),
                            ByteRange{record_offset, 4}, kNoIndex, index);
            }
            const std::uint32_t aux_index =
                symbol_aux_index(reader, record_offset + 4, endian);
            if (h.auxiliary_count == 0 || aux_index >= h.auxiliary_count) {
                add_finding(report, IssueCode::ExternalSymbolIndexOutOfRange,
                            Severity::Error,
                            "external symbol " + std::to_string(index) +
                                " references auxiliary entry " + std::to_string(aux_index) +
                                " but HDRR declares " + std::to_string(h.auxiliary_count),
                            ByteRange{record_offset + 12, 4}, kNoIndex, index);
            }
        }
    }

    if (ranges.auxiliaries_bounded) {
        for (std::uint32_t index = 0; index < h.auxiliary_count; ++index) {
            const std::uint64_t offset =
                h.auxiliary_offset + static_cast<std::uint64_t>(index) * kAuxiliaryEntrySize;
            std::uint32_t word = 0;
            reader.get_u32(offset, word);
            const std::uint32_t rndx_index =
                endian == Endianness::Little ? word >> 12 : word & 0x000fffffu;
            if (rndx_index < h.local_symbol_count &&
                !ranges.symbols_bounded) {
                add_finding(report, IssueCode::AuxiliaryRecordTruncated, Severity::Error,
                            "auxiliary RNDXR references an unbounded local-symbol table",
                            ByteRange{offset, 4}, kNoIndex, index);
            }
        }
    }
}

void validate_relocation_references(ScanReport &report, const Reader &reader) {
    const SymbolHeaderInfo *h = report.symbol_header ? &*report.symbol_header : nullptr;
    std::uint64_t inspected = 0;
    const Endianness endian = reader.endian();

    for (std::uint32_t section_index = 0; section_index < report.sections.size();
         ++section_index) {
        const SectionInfo &section = report.sections[section_index];
        if (!section.relocation_range_bounded) {
            continue;
        }
        const std::uint32_t stride =
            report.header.profile == ContainerProfile::Tru64Alpha64
                ? kAlphaRelocationSize
                : kMipsRelocationSize;

        for (std::uint32_t record_index = 0; record_index < section.relocation_count;
             ++record_index) {
            if (inspected >= report.options.max_relocation_records) {
                add_finding(report, IssueCode::ReferenceGraphLimit, Severity::Warning,
                            "relocation reference inspection reached configured record cap");
                return;
            }
            const std::uint64_t offset = section.relocation_offset +
                                          static_cast<std::uint64_t>(record_index) * stride;
            ++inspected;

            std::uint64_t target_address = 0;
            if (report.header.profile == ContainerProfile::Tru64Alpha64) {
                reader.get_u64(offset, target_address);
            } else {
                std::uint32_t value = 0;
                reader.get_u32(offset, value);
                target_address = value;
            }

            if (section.size != 0) {
                const bool section_relative = target_address < section.size;
                std::uint64_t virtual_end = 0;
                const bool virtual_range_ok =
                    checked_add(section.virtual_address, section.size, virtual_end);
                const bool virtual_absolute =
                    virtual_range_ok && target_address >= section.virtual_address &&
                    target_address < virtual_end;
                if (!section_relative && !virtual_absolute) {
                    add_finding(report, IssueCode::RelocationTargetOutOfSection,
                                Severity::Warning,
                                "relocation target 0x" +
                                    [&] { std::ostringstream s; s << std::hex << target_address; return s.str(); }() +
                                    " is outside section '" + section.name + "'",
                                ByteRange{offset, stride}, section_index, record_index);
                }
            }

            std::uint32_t symbol_index = 0;
            bool external_reference = false;
            if (report.header.profile == ContainerProfile::Tru64Alpha64) {
                reader.get_u32(offset + 8, symbol_index);
            } else {
                std::uint32_t bits = 0;
                reader.get_u32(offset + 4, bits);
                if (endian == Endianness::Little) {
                    symbol_index = bits & 0x00ffffffu;
                    external_reference = (bits >> 28) & 1u;
                } else {
                    symbol_index = bits >> 8;
                    external_reference = (bits >> 3) & 1u;
                }
            }

            if (h != nullptr) {
                const std::uint32_t limit = external_reference ? h->external_symbol_count
                                                               : h->local_symbol_count;
                if (limit != 0 && symbol_index >= limit) {
                    add_finding(report, IssueCode::RelocationSymbolIndexOutOfRange,
                                Severity::Error,
                                "relocation references symbol index " +
                                    std::to_string(symbol_index) + " outside " +
                                    (external_reference ? "external" : "local") +
                                    " symbol table (count " + std::to_string(limit) + ")",
                                ByteRange{offset, stride}, section_index, record_index);
                }
            }
        }
    }
}

std::string graph_node_name(std::size_t node, std::size_t local_count,
                            std::size_t aux_base, std::size_t external_base) {
    std::ostringstream stream;
    if (node < local_count) {
        stream << "local-symbol#" << node;
    } else if (node < aux_base) {
        stream << "auxiliary#" << (node - local_count);
    } else if (node < external_base) {
        stream << "external-symbol#" << (node - aux_base);
    } else {
        stream << "node#" << node;
    }
    return stream.str();
}

void detect_reference_cycles(ScanReport &report, const Reader &reader,
                             const HdrrRanges &ranges) {
    if (!report.options.analyze_reference_graph || !report.symbol_header.has_value()) {
        return;
    }
    const SymbolHeaderInfo &h = *report.symbol_header;
    const std::size_t local_count = h.local_symbol_count;
    const std::size_t aux_count = h.auxiliary_count;
    const std::size_t external_count = h.external_symbol_count;
    const std::size_t aux_base = local_count;
    const std::size_t external_base = aux_base + aux_count;
    const std::size_t node_count = external_base + external_count;

    if (node_count > report.options.max_graph_nodes) {
        add_finding(report, IssueCode::ReferenceGraphLimit, Severity::Warning,
                    "symbol/auxiliary graph has " + std::to_string(node_count) +
                        " nodes and exceeds configured limit " +
                        std::to_string(report.options.max_graph_nodes));
        return;
    }
    if (node_count == 0 || !ranges.symbols_bounded || !ranges.auxiliaries_bounded ||
        !ranges.external_symbols_bounded) {
        return;
    }

    const Endianness endian = reader.endian();
    auto neighbor_at = [&](std::size_t node, unsigned stage) -> std::optional<std::size_t> {
        if (node < local_count) {
            if (stage != 0) return std::nullopt;
            const std::uint64_t offset =
                h.local_symbol_offset + node * kLocalSymbolSize;
            const std::uint32_t aux_index = symbol_aux_index(reader, offset, endian);
            if (aux_index >= aux_count) return std::nullopt;
            return aux_base + aux_index;
        }
        if (node < external_base) {
            const std::uint32_t aux_index = static_cast<std::uint32_t>(node - local_count);
            const std::uint64_t offset = h.auxiliary_offset + aux_index * kAuxiliaryEntrySize;
            std::uint32_t word = 0;
            reader.get_u32(offset, word);
            if (stage == 0) {
                if (word < local_count) return static_cast<std::size_t>(word);
                return std::nullopt;
            }
            if (stage == 1) {
                const std::uint32_t rndx_index =
                    endian == Endianness::Little ? word >> 12 : word & 0x000fffffu;
                if (rndx_index < local_count) return static_cast<std::size_t>(rndx_index);
                return std::nullopt;
            }
            if (stage == 2) {
                const std::uint32_t rfd =
                    endian == Endianness::Little ? word & 0x00000fffu : word >> 20;
                const std::uint32_t external_index =
                    endian == Endianness::Little ? word >> 12 : word & 0x000fffffu;
                if (rfd == 0x0fffu && external_index < external_count) {
                    return external_base + external_index;
                }
            }
            return std::nullopt;
        }
        const std::uint32_t external_index =
            static_cast<std::uint32_t>(node - external_base);
        if (stage != 0) return std::nullopt;
        const std::uint64_t offset =
            h.external_symbol_offset + external_index * kExternalSymbolSize + 4;
        const std::uint32_t aux_index = symbol_aux_index(reader, offset, endian);
        if (aux_index >= aux_count) return std::nullopt;
        return aux_base + aux_index;
    };

    auto stage_count = [&](std::size_t node) -> unsigned {
        if (node < local_count) return 1;
        if (node < external_base) return 3;
        return 1;
    };

    std::vector<std::uint8_t> color(node_count, 0);
    std::vector<std::size_t> path;
    std::vector<unsigned> next_stage;
    report.graph_nodes_visited = node_count;

    for (std::size_t start = 0; start < node_count; ++start) {
        if (color[start] != 0) continue;
        color[start] = 1;
        path.push_back(start);
        next_stage.push_back(0);

        while (!path.empty()) {
            const std::size_t node = path.back();
            unsigned &stage = next_stage.back();
            std::optional<std::size_t> next;
            while (stage < stage_count(node)) {
                const unsigned current_stage = stage++;
                ++report.graph_edges_visited;
                next = neighbor_at(node, current_stage);
                if (next.has_value()) break;
            }

            if (!next.has_value()) {
                color[node] = 2;
                path.pop_back();
                next_stage.pop_back();
                continue;
            }

            const std::size_t target = *next;
            if (color[target] == 0) {
                color[target] = 1;
                path.push_back(target);
                next_stage.push_back(0);
            } else if (color[target] == 1) {
                report.reference_cycle_found = true;
                auto begin = std::find(path.begin(), path.end(), target);
                std::ostringstream chain;
                if (begin != path.end()) {
                    for (auto it = begin; it != path.end(); ++it) {
                        if (it != begin) chain << " -> ";
                        chain << graph_node_name(*it, local_count, aux_base, external_base);
                    }
                    chain << " -> "
                          << graph_node_name(target, local_count, aux_base, external_base);
                }
                add_finding(report, IssueCode::ReferenceCycle, Severity::Critical,
                            "symbol/auxiliary reference graph contains a cycle; traversal "
                            "was bounded and stopped: " + chain.str());
                return;
            }
        }
    }
}

void finalize_report(ScanReport &report);

ScanReport scan_impl(const std::uint8_t *data, std::size_t size,
                     const ScanOptions &options) {
    ScanReport report;
    report.options = options;
    report.input_size = size;

    if (data == nullptr || size == 0) {
        add_finding(report, IssueCode::EmptyImage, Severity::Critical,
                    "ECOFF image is empty");
        finalize_report(report);
        return report;
    }
    if (options.max_input_bytes != 0 &&
        static_cast<std::uint64_t>(size) > options.max_input_bytes) {
        add_finding(report, IssueCode::InputTooLarge, Severity::Critical,
                    "image exceeds configured maximum input size",
                    ByteRange{0, size});
        finalize_report(report);
        return report;
    }

    const std::optional<MagicMatch> magic_match = detect_magic(data, size);
    if (!magic_match.has_value()) {
        Reader little_probe(data, size, Endianness::Little);
        Reader big_probe(data, size, Endianness::Big);
        std::uint16_t little_decode = 0;
        std::uint16_t big_decode = 0;
        little_probe.get_u16(0, little_decode);
        big_probe.get_u16(0, big_decode);
        std::ostringstream evidence;
        evidence << "available prefix bytes:";
        for (std::size_t i = 0; i < size && i < 4; ++i) {
            evidence << ' ' << std::hex << std::setw(2) << std::setfill('0')
                     << static_cast<unsigned>(data[i]);
        }
        add_finding(report, IssueCode::InvalidFileMagic, Severity::Critical,
                    "not a supported Tru64/MIPS ECOFF magic; observed little-endian "
                    "decode " +
                        hex_u16(little_decode) +
                        " and big-endian decode " +
                        hex_u16(big_decode),
                    ByteRange{0, size >= 2 ? 2U : static_cast<std::uint64_t>(size)},
                    kNoIndex, kNoIndex, evidence.str());
        finalize_report(report);
        return report;
    }

    const MagicCandidate &magic = magic_match->candidate;
    report.header.magic = magic_match->decoded;
    report.header.endian = magic.endian;
    report.header.profile = magic.profile;
    report.header.target_family = magic.family;
    report.header.file_header_size = magic.profile == ContainerProfile::Tru64Alpha64
                                         ? kAlphaFileHeaderSize
                                         : kMipsFileHeaderSize;

    Reader reader(data, size, magic.endian);
    if (size < report.header.file_header_size) {
        add_finding(report, IssueCode::TruncatedFileHeader, Severity::Critical,
                    "file header requires " +
                        std::to_string(report.header.file_header_size) + " bytes",
                    ByteRange{0, size});
        finalize_report(report);
        return report;
    }

    reader.get_u16(2, report.header.section_count);
    reader.get_u32(4, report.header.timestamp);
    if (magic.profile == ContainerProfile::Tru64Alpha64) {
        reader.get_u64(8, report.header.symbol_header_offset);
        reader.get_u32(16, report.header.symbol_header_size_field);
        reader.get_u16(20, report.header.optional_header_size);
        reader.get_u16(22, report.header.flags);
    } else {
        std::uint32_t symbol_pointer = 0;
        reader.get_u32(8, symbol_pointer);
        report.header.symbol_header_offset = symbol_pointer;
        reader.get_u32(12, report.header.symbol_header_size_field);
        reader.get_u16(16, report.header.optional_header_size);
        reader.get_u16(18, report.header.flags);
    }

    parse_optional_header(report, reader);
    parse_sections(report, reader);
    detect_section_overlaps(report);

    HdrrRanges hdrr_ranges;
    const bool hdrr_ok = parse_symbol_header(report, reader, hdrr_ranges);
    if (hdrr_ok) {
        detect_hdrr_overlaps(report, hdrr_ranges);
        validate_symbol_references(report, reader, hdrr_ranges);
        validate_relocation_references(report, reader);
        detect_reference_cycles(report, reader, hdrr_ranges);
    }

    finalize_report(report);
    return report;
}

void finalize_report(ScanReport &report) {
    report.completed = true;
    bool has_error = false;
    bool has_warning = false;
    for (const Finding &finding : report.findings) {
        if (finding.severity >= Severity::Error) has_error = true;
        if (finding.severity == Severity::Warning) has_warning = true;
    }
    if (report.reference_cycle_found) has_error = true;
    if (has_error || (report.options.reject_on_warnings && has_warning)) {
        report.verdict = Verdict::Rejected;
    } else if (has_warning) {
        report.verdict = Verdict::Suspicious;
    } else {
        report.verdict = Verdict::Clean;
    }
}

} // namespace

const char *issue_code_name(IssueCode code) {
    switch (code) {
        case IssueCode::EmptyImage: return "EMPTY_IMAGE";
        case IssueCode::InputTooLarge: return "INPUT_TOO_LARGE";
        case IssueCode::FileReadFailed: return "FILE_READ_FAILED";
        case IssueCode::TruncatedFileHeader: return "TRUNCATED_FILE_HEADER";
        case IssueCode::InvalidFileMagic: return "INVALID_FILE_MAGIC";
        case IssueCode::TruncatedOptionalHeader: return "TRUNCATED_OPTIONAL_HEADER";
        case IssueCode::InvalidOptionalMagic: return "INVALID_OPTIONAL_MAGIC";
        case IssueCode::OptionalHeaderOutOfBounds: return "OPTIONAL_HEADER_OUT_OF_BOUNDS";
        case IssueCode::TruncatedSectionTable: return "TRUNCATED_SECTION_TABLE";
        case IssueCode::CountProductOverflow: return "COUNT_PRODUCT_OVERFLOW";
        case IssueCode::SectionRawRangeOutOfBounds: return "SECTION_RAW_RANGE_OUT_OF_BOUNDS";
        case IssueCode::SectionRelocationRangeOutOfBounds:
            return "SECTION_RELOCATION_RANGE_OUT_OF_BOUNDS";
        case IssueCode::SectionLineRangeOutOfBounds: return "SECTION_LINE_RANGE_OUT_OF_BOUNDS";
        case IssueCode::SectionIntervalOverlap: return "SECTION_INTERVAL_OVERLAP";
        case IssueCode::RelocationTargetOutOfSection: return "RELOCATION_TARGET_OUT_OF_SECTION";
        case IssueCode::RelocationSymbolIndexOutOfRange:
            return "RELOCATION_SYMBOL_INDEX_OUT_OF_RANGE";
        case IssueCode::SymbolHeaderTruncated: return "SYMBOL_HEADER_TRUNCATED";
        case IssueCode::InvalidSymbolHeaderMagic: return "INVALID_SYMBOL_HEADER_MAGIC";
        case IssueCode::SymbolHeaderSizeMismatch: return "SYMBOL_HEADER_SIZE_MISMATCH";
        case IssueCode::HdrrOffsetOutOfBounds: return "HDRR_OFFSET_OUT_OF_BOUNDS";
        case IssueCode::HdrrSubtableRangeOutOfBounds:
            return "HDRR_SUBTABLE_RANGE_OUT_OF_BOUNDS";
        case IssueCode::HdrrSubtableOverlap: return "HDRR_SUBTABLE_OVERLAP";
        case IssueCode::StringIndexOutOfRange: return "STRING_INDEX_OUT_OF_RANGE";
        case IssueCode::SymbolRecordTruncated: return "SYMBOL_RECORD_TRUNCATED";
        case IssueCode::AuxiliaryRecordTruncated: return "AUXILIARY_RECORD_TRUNCATED";
        case IssueCode::ExternalSymbolRecordTruncated:
            return "EXTERNAL_SYMBOL_RECORD_TRUNCATED";
        case IssueCode::SymbolIndexOutOfRange: return "SYMBOL_INDEX_OUT_OF_RANGE";
        case IssueCode::AuxiliaryIndexOutOfRange: return "AUXILIARY_INDEX_OUT_OF_RANGE";
        case IssueCode::ExternalSymbolIndexOutOfRange:
            return "EXTERNAL_SYMBOL_INDEX_OUT_OF_RANGE";
        case IssueCode::ReferenceCycle: return "REFERENCE_CYCLE";
        case IssueCode::ReferenceGraphLimit: return "REFERENCE_GRAPH_LIMIT";
        case IssueCode::InternalScanError: return "INTERNAL_SCAN_ERROR";
    }
    return "UNKNOWN_ISSUE";
}

const char *severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARNING";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

const char *verdict_name(Verdict verdict) {
    switch (verdict) {
        case Verdict::Clean: return "CLEAN";
        case Verdict::Suspicious: return "SUSPICIOUS";
        case Verdict::Rejected: return "REJECTED";
    }
    return "UNKNOWN";
}

bool ScanReport::has_issue(IssueCode code) const {
    for (const Finding &finding : findings) {
        if (finding.code == code) return true;
    }
    return false;
}

std::vector<const Finding *> ScanReport::findings_by_severity(Severity severity) const {
    std::vector<const Finding *> result;
    for (const Finding &finding : findings) {
        if (finding.severity == severity) result.push_back(&finding);
    }
    return result;
}

std::size_t ScanReport::count_severity(Severity severity) const {
    std::size_t count = 0;
    for (const Finding &finding : findings) {
        if (finding.severity == severity) ++count;
    }
    return count;
}

std::string format_scan_report(const ScanReport &report) {
    std::ostringstream output;
    output << "ECOFF scan verdict: " << verdict_name(report.verdict) << '\n';
    output << "input_size=" << report.input_size
           << " magic=" << hex_u16(report.header.magic)
           << " profile=" << (report.header.profile == ContainerProfile::Tru64Alpha64
                                   ? "Tru64Alpha64"
                                   : "MipsClassic32")
           << " endian=" << (report.header.endian == Endianness::Little ? "little" : "big")
           << " sections=" << report.sections.size() << '\n';
    for (const Finding &finding : report.findings) {
        output << '[' << severity_name(finding.severity) << "] "
               << finding.code_name << ": " << finding.message;
        if (finding.section_index != kNoIndex) {
            output << " (section=" << finding.section_index << ')';
        }
        if (finding.record_index != kNoIndex) {
            output << " (record=" << finding.record_index << ')';
        }
        output << '\n';
    }
    return output.str();
}

bool looks_like_ecoff(const std::uint8_t *data, std::size_t size) {
    return detect_magic(data, size).has_value();
}

ScanReport scan_ecoff(const std::uint8_t *data, std::size_t size,
                      const ScanOptions &options) {
    try {
        return scan_impl(data, size, options);
    } catch (const std::exception &error) {
        ScanReport report;
        report.options = options;
        report.input_size = size;
        add_finding(report, IssueCode::InternalScanError, Severity::Critical,
                    std::string("scanner exception: ") + error.what());
        finalize_report(report);
        return report;
    }
}

ScanReport scan_ecoff(const std::vector<std::uint8_t> &image,
                      const ScanOptions &options) {
    if (image.empty()) {
        return scan_ecoff(static_cast<const std::uint8_t *>(nullptr), 0, options);
    }
    return scan_ecoff(image.data(), image.size(), options);
}

ScanReport scan_ecoff_file(const std::string &path, const ScanOptions &options) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.good()) {
        ScanReport report;
        report.options = options;
        add_finding(report, IssueCode::FileReadFailed, Severity::Critical,
                    "cannot open ECOFF image: " + path);
        finalize_report(report);
        return report;
    }

    const std::streamoff stream_size = input.tellg();
    if (stream_size < 0) {
        ScanReport report;
        report.options = options;
        add_finding(report, IssueCode::FileReadFailed, Severity::Critical,
                    "cannot determine ECOFF image size: " + path);
        finalize_report(report);
        return report;
    }

    const std::uint64_t size = static_cast<std::uint64_t>(stream_size);
    if (options.max_input_bytes != 0 && size > options.max_input_bytes) {
        ScanReport report;
        report.options = options;
        report.input_size = static_cast<std::size_t>(size);
        add_finding(report, IssueCode::InputTooLarge, Severity::Critical,
                    "image exceeds configured maximum input size", ByteRange{0, size});
        finalize_report(report);
        return report;
    }
    if (size > std::numeric_limits<std::size_t>::max()) {
        ScanReport report;
        report.options = options;
        add_finding(report, IssueCode::InputTooLarge, Severity::Critical,
                    "image is too large for the host address space");
        finalize_report(report);
        return report;
    }

    std::vector<std::uint8_t> image(static_cast<std::size_t>(size));
    input.seekg(0, std::ios::beg);
    if (size != 0 &&
        !input.read(reinterpret_cast<char *>(image.data()),
                    static_cast<std::streamsize>(image.size()))) {
        ScanReport report;
        report.options = options;
        report.input_size = image.size();
        add_finding(report, IssueCode::FileReadFailed, Severity::Critical,
                    "failed reading ECOFF image: " + path);
        finalize_report(report);
        return report;
    }
    return scan_ecoff(image, options);
}

} // namespace ecoff_scan
