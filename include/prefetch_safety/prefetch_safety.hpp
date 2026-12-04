#ifndef PREFETCH_SAFETY_PREFETCH_SAFETY_HPP
#define PREFETCH_SAFETY_PREFETCH_SAFETY_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace prefetch_safety {

enum class Severity {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3
};

enum class FindingCode {
    InputTooShort,
    FileReadError,
    UnsupportedVersion,
    BadSignature,
    DeclaredSizeMismatch,
    DescriptorTruncated,
    SectionRangeOutOfBounds,
    SectionsOverlap,
    VolumeCountInconsistent,
    StringTableAlignment,
    StringTableNotTerminated,
    StringOffsetMisaligned,
    StringOffsetOutOfBounds,
    StringLengthInvalid,
    StringTerminatorMismatch,
    StringEmbeddedNul,
    InvalidUtf16Surrogate,
    ChainIndexOutOfRange,
    ChainCycle,
    TrailingData,
    CompressedMamContainer
};

struct Finding {
    Severity severity = Severity::Error;
    FindingCode code = FindingCode::SectionRangeOutOfBounds;
    std::string section;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::string message;
};

struct SectionAnalysis {
    std::string name;
    std::uint32_t offset_field = 0;
    std::uint32_t count_or_size_field = 0;
    std::uint32_t secondary_field = 0;
    std::uint64_t entry_count = 0;
    std::uint32_t record_size = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    bool bounds_ok = false;
    bool overlap = false;
    std::vector<std::string> overlaps_with;
};

struct FilenameEntry {
    std::size_t metric_index = 0;
    std::uint32_t section_relative_offset = 0;
    std::uint32_t character_count = 0;
    std::u16string text;
    bool valid = false;
};

struct ChainNode {
    std::size_t index = 0;
    std::uint32_t next_index = 0;
    std::uint32_t block_load_count = 0;
    std::uint8_t unknown_byte = 0;
    std::uint8_t sample_duration_ms = 0;
};

struct Report {
    std::uint32_t version = 0;
    std::uint32_t signature = 0;
    std::uint64_t actual_size = 0;
    std::uint32_t declared_file_size = 0;
    std::u16string executable_name;
    bool compressed_mam = false;
    std::vector<Finding> findings;
    std::vector<SectionAnalysis> sections;
    std::vector<FilenameEntry> filenames;
    std::vector<ChainNode> chain_nodes;
    std::vector<std::vector<std::size_t>> chain_cycles;
    std::uint64_t trailing_offset = 0;
    std::uint64_t trailing_size = 0;
    std::vector<std::uint8_t> trailing_preview;

    bool has_severity_at_least(Severity minimum) const;
    bool has_code(FindingCode code) const;
    bool clean() const { return findings.empty(); }
};

Report analyze(const std::vector<std::uint8_t>& bytes);
Report analyze(const std::uint8_t* data, std::size_t size);
Report analyze_file(const std::string& path);

std::string severity_to_string(Severity severity);
std::string finding_code_to_string(FindingCode code);
std::string to_utf8(const std::u16string& value);
std::string to_text_report(const Report& report);
std::string to_json_report(const Report& report);

}  // namespace prefetch_safety

#endif
