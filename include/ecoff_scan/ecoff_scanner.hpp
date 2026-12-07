#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ecoff_scan {

inline constexpr std::uint32_t kNoIndex = 0xffffffffu;

enum class Endianness : std::uint8_t { Little, Big };
enum class ContainerProfile : std::uint8_t { MipsClassic32, Tru64Alpha64 };
enum class Severity : std::uint8_t { Info, Warning, Error, Critical };
enum class Verdict : std::uint8_t { Clean, Suspicious, Rejected };

enum class IssueCode : std::uint16_t {
    EmptyImage = 1,
    InputTooLarge,
    FileReadFailed,
    TruncatedFileHeader,
    InvalidFileMagic,
    TruncatedOptionalHeader,
    InvalidOptionalMagic,
    OptionalHeaderOutOfBounds,
    TruncatedSectionTable,
    CountProductOverflow,
    SectionRawRangeOutOfBounds,
    SectionRelocationRangeOutOfBounds,
    SectionLineRangeOutOfBounds,
    SectionIntervalOverlap,
    RelocationTargetOutOfSection,
    RelocationSymbolIndexOutOfRange,
    SymbolHeaderTruncated,
    InvalidSymbolHeaderMagic,
    SymbolHeaderSizeMismatch,
    HdrrOffsetOutOfBounds,
    HdrrSubtableRangeOutOfBounds,
    HdrrSubtableOverlap,
    StringIndexOutOfRange,
    SymbolRecordTruncated,
    AuxiliaryRecordTruncated,
    ExternalSymbolRecordTruncated,
    SymbolIndexOutOfRange,
    AuxiliaryIndexOutOfRange,
    ExternalSymbolIndexOutOfRange,
    ReferenceCycle,
    ReferenceGraphLimit,
    InternalScanError,
};

struct ByteRange { std::uint64_t offset = 0; std::uint64_t size = 0; };

struct Finding {
    IssueCode code = IssueCode::InternalScanError;
    Severity severity = Severity::Error;
    std::string code_name;
    std::string message;
    ByteRange range;
    std::uint32_t section_index = kNoIndex;
    std::uint32_t record_index = kNoIndex;
    std::string evidence;
};

struct FileHeaderInfo {
    std::uint16_t magic = 0;
    std::uint16_t section_count = 0;
    std::uint32_t timestamp = 0;
    std::uint64_t symbol_header_offset = 0;
    std::uint32_t symbol_header_size_field = 0;
    std::uint16_t optional_header_size = 0;
    std::uint16_t flags = 0;
    Endianness endian = Endianness::Little;
    ContainerProfile profile = ContainerProfile::MipsClassic32;
    std::uint32_t file_header_size = 20;
    std::string target_family;
};

struct SectionInfo {
    std::array<char, 8> name_bytes{};
    std::string name;
    std::uint64_t physical_address = 0;
    std::uint64_t virtual_address = 0;
    std::uint64_t size = 0;
    std::uint64_t raw_offset = 0;
    std::uint64_t relocation_offset = 0;
    std::uint64_t line_offset = 0;
    std::uint16_t relocation_count = 0;
    std::uint16_t line_count = 0;
    std::uint32_t flags = 0;
    ByteRange raw_range;
    ByteRange relocation_range;
    ByteRange line_range;
    bool raw_range_bounded = false;
    bool relocation_range_bounded = false;
    bool line_range_bounded = false;
};

struct SymbolHeaderInfo {
    std::uint64_t offset = 0;
    std::uint64_t wire_size = 0;
    std::uint16_t magic = 0;
    std::uint16_t version = 0;
    std::uint32_t line_count = 0;
    std::uint64_t line_bytes = 0;
    std::uint64_t line_offset = 0;
    std::uint32_t dense_count = 0;
    std::uint64_t dense_offset = 0;
    std::uint32_t procedure_count = 0;
    std::uint64_t procedure_offset = 0;
    std::uint32_t local_symbol_count = 0;
    std::uint64_t local_symbol_offset = 0;
    std::uint32_t optimization_count = 0;
    std::uint64_t optimization_offset = 0;
    std::uint32_t auxiliary_count = 0;
    std::uint64_t auxiliary_offset = 0;
    std::uint32_t local_string_count = 0;
    std::uint64_t local_string_offset = 0;
    std::uint32_t external_string_count = 0;
    std::uint64_t external_string_offset = 0;
    std::uint32_t file_descriptor_count = 0;
    std::uint64_t file_descriptor_offset = 0;
    std::uint32_t relative_file_count = 0;
    std::uint64_t relative_file_offset = 0;
    std::uint32_t external_symbol_count = 0;
    std::uint64_t external_symbol_offset = 0;
};

struct ScanOptions {
    std::uint64_t max_input_bytes = 256ULL * 1024ULL * 1024ULL;
    std::size_t max_graph_nodes = 2'000'000;
    std::uint64_t max_relocation_records = 1'000'000;
    bool detect_interval_overlaps = true;
    bool analyze_reference_graph = true;
    bool reject_on_warnings = false;
};

struct ScanReport {
    bool completed = false;
    Verdict verdict = Verdict::Rejected;
    std::size_t input_size = 0;
    ScanOptions options;
    FileHeaderInfo header;
    std::vector<SectionInfo> sections;
    std::optional<SymbolHeaderInfo> symbol_header;
    std::vector<Finding> findings;
    std::uint64_t graph_nodes_visited = 0;
    std::uint64_t graph_edges_visited = 0;
    bool reference_cycle_found = false;
    bool has_issue(IssueCode code) const;
    std::vector<const Finding *> findings_by_severity(Severity severity) const;
    std::size_t count_severity(Severity severity) const;
};

ScanReport scan_ecoff(const std::uint8_t *data, std::size_t size,
                      const ScanOptions &options = {});
ScanReport scan_ecoff(const std::vector<std::uint8_t> &image,
                      const ScanOptions &options = {});
ScanReport scan_ecoff_file(const std::string &path,
                           const ScanOptions &options = {});

const char *issue_code_name(IssueCode code);
const char *severity_name(Severity severity);
const char *verdict_name(Verdict verdict);
std::string format_scan_report(const ScanReport &report);
bool looks_like_ecoff(const std::uint8_t *data, std::size_t size);

} // namespace ecoff_scan
