#include "prefetch_safety/prefetch_safety.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <utility>

namespace prefetch_safety {
namespace {

constexpr std::uint32_t kSccaSignature = 0x41434353u;
constexpr std::size_t kDescriptorOffset = 0x54;
constexpr std::size_t kDescriptorEnd = 0x78;
constexpr std::uint32_t kEndOfChain = 0xffffffffu;
constexpr std::size_t kTrailingPreviewLimit = 64;

struct VersionProfile {
    std::uint32_t version;
    std::size_t metrics_record_size;
    std::size_t metrics_filename_offset_field;
    std::size_t metrics_filename_count_field;
    std::size_t chain_record_size;
};

const VersionProfile* profile_for_version(std::uint32_t version) {
    static const VersionProfile profiles[] = {
        {17, 20, 8, 12, 12},
        {23, 32, 12, 16, 12},
        {26, 32, 12, 16, 12},
        {30, 32, 12, 16, 12},
    };
    for (const VersionProfile& profile : profiles) {
        if (profile.version == version) {
            return &profile;
        }
    }
    return nullptr;
}

std::uint16_t read_le16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>(pointer[0]) |
           (static_cast<std::uint16_t>(pointer[1]) << 8);
}

std::uint32_t read_le32(const std::uint8_t* pointer) {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

void add_finding(Report& report, Severity severity, FindingCode code,
                 std::string section, std::uint64_t offset, std::uint64_t size,
                 std::string message) {
    report.findings.push_back(Finding{severity, code, std::move(section), offset,
                                      size, std::move(message)});
}

std::u16string decode_utf16le_prefix(const std::uint8_t* pointer,
                                      std::size_t byte_length) {
    std::u16string result;
    const std::size_t code_units = byte_length / 2;
    result.reserve(code_units);
    for (std::size_t index = 0; index < code_units; ++index) {
        const char16_t code_unit = static_cast<char16_t>(read_le16(pointer + index * 2));
        if (code_unit == 0) {
            break;
        }
        result.push_back(code_unit);
    }
    return result;
}

bool is_high_surrogate(std::uint16_t value) {
    return value >= 0xd800u && value <= 0xdbffu;
}

bool is_low_surrogate(std::uint16_t value) {
    return value >= 0xdc00u && value <= 0xdfffu;
}

void validate_utf16_run(Report& report, const std::vector<std::uint8_t>& data,
                       std::uint64_t section_offset, std::size_t run_start,
                       std::size_t code_unit_count) {
    for (std::size_t index = 0; index < code_unit_count; ++index) {
        const std::size_t absolute = static_cast<std::size_t>(section_offset) +
                                      (run_start + index) * 2;
        const std::uint16_t code_unit = read_le16(data.data() + absolute);
        if (is_high_surrogate(code_unit)) {
            if (index + 1 >= code_unit_count) {
                add_finding(report, Severity::Warning,
                            FindingCode::InvalidUtf16Surrogate, "filename_strings",
                            section_offset + static_cast<std::uint64_t>(run_start + index) * 2,
                            2, "unpaired high UTF-16 surrogate");
            } else {
                const std::uint16_t next = read_le16(data.data() + absolute + 2);
                if (!is_low_surrogate(next)) {
                    add_finding(report, Severity::Warning,
                                FindingCode::InvalidUtf16Surrogate, "filename_strings",
                                section_offset + static_cast<std::uint64_t>(run_start + index) * 2,
                                4, "high UTF-16 surrogate is not followed by a low surrogate");
                }
            }
        } else if (is_low_surrogate(code_unit)) {
            add_finding(report, Severity::Warning,
                        FindingCode::InvalidUtf16Surrogate, "filename_strings",
                        section_offset + static_cast<std::uint64_t>(run_start + index) * 2,
                        2, "unpaired low UTF-16 surrogate");
        }
    }
}

void validate_string_table(Report& report, const std::vector<std::uint8_t>& data,
                           const SectionAnalysis& strings) {
    if (!strings.bounds_ok) {
        return;
    }

    const std::uint64_t offset = strings.offset;
    const std::size_t byte_length = static_cast<std::size_t>(strings.size);
    if (offset % 2 != 0) {
        add_finding(report, Severity::Error, FindingCode::StringTableAlignment,
                    "filename_strings", offset, strings.size,
                    "filename string table offset is not aligned to a UTF-16LE code unit");
    }
    if (byte_length % 2 != 0) {
        add_finding(report, Severity::Error, FindingCode::StringTableAlignment,
                    "filename_strings", offset + byte_length - 1, 1,
                    "filename string table size is not a multiple of two");
        return;
    }

    const std::uint8_t* base = data.data() + offset;
    const std::size_t code_unit_count = byte_length / 2;
    std::size_t run_start = 0;
    for (std::size_t index = 0; index < code_unit_count; ++index) {
        const std::uint16_t code_unit = read_le16(base + index * 2);
        if (code_unit == 0) {
            validate_utf16_run(report, data, offset, run_start, index - run_start);
            run_start = index + 1;
        }
    }

    if (run_start < code_unit_count) {
        add_finding(report, Severity::Error, FindingCode::StringTableNotTerminated,
                    "filename_strings", offset + run_start * 2,
                    (code_unit_count - run_start) * 2,
                    "filename string table ends without a UTF-16LE NUL terminator");
    }
}

void validate_metric_strings(Report& report, const std::vector<std::uint8_t>& data,
                             const VersionProfile& profile,
                             const SectionAnalysis& metrics,
                             const SectionAnalysis& strings,
                             std::uint32_t metric_count) {
    if (!metrics.bounds_ok || !strings.bounds_ok) {
        return;
    }

    const std::uint8_t* metric_base = data.data() + metrics.offset;
    const std::uint8_t* string_base = data.data() + strings.offset;

    for (std::uint32_t index = 0; index < metric_count; ++index) {
        const std::size_t record_offset = static_cast<std::size_t>(index) *
                                          profile.metrics_record_size;
        const std::uint32_t relative_offset =
            read_le32(metric_base + record_offset + profile.metrics_filename_offset_field);
        const std::uint32_t character_count =
            read_le32(metric_base + record_offset + profile.metrics_filename_count_field);

        FilenameEntry entry;
        entry.metric_index = index;
        entry.section_relative_offset = relative_offset;
        entry.character_count = character_count;

        const std::uint64_t required_bytes =
            (static_cast<std::uint64_t>(character_count) + 1) * 2;
        const bool offset_in_range = relative_offset <= strings.size;
        const bool length_in_range =
            offset_in_range &&
            static_cast<std::uint64_t>(relative_offset) + required_bytes <= strings.size;

        if (relative_offset % 2 != 0) {
            add_finding(report, Severity::Error, FindingCode::StringOffsetMisaligned,
                        "file_metrics", metrics.offset + record_offset +
                            profile.metrics_filename_offset_field,
                        4,
                        "metric " + std::to_string(index) +
                            " filename offset is not UTF-16LE aligned");
        }

        if (!offset_in_range || !length_in_range) {
            add_finding(report, Severity::Error, FindingCode::StringOffsetOutOfBounds,
                        "file_metrics",
                        strings.offset + relative_offset, required_bytes,
                        "metric " + std::to_string(index) +
                            " filename range exceeds the filename strings section");
            report.filenames.push_back(std::move(entry));
            continue;
        }

        const std::size_t text_byte_offset =
            static_cast<std::size_t>(relative_offset);
        bool embedded_nul = false;
        entry.text.reserve(character_count);
        for (std::uint32_t character = 0; character < character_count; ++character) {
            const std::uint16_t code_unit =
                read_le16(string_base + text_byte_offset + character * 2);
            if (code_unit == 0) {
                embedded_nul = true;
                break;
            }
            entry.text.push_back(static_cast<char16_t>(code_unit));
        }

        if (embedded_nul) {
            add_finding(report, Severity::Error, FindingCode::StringEmbeddedNul,
                        "filename_strings",
                        strings.offset + relative_offset +
                            static_cast<std::uint64_t>(entry.text.size()) * 2,
                        2,
                        "metric " + std::to_string(index) +
                            " filename contains an embedded NUL before its declared length");
        }

        const std::uint16_t terminator =
            read_le16(string_base + text_byte_offset +
                      static_cast<std::size_t>(character_count) * 2);
        if (terminator != 0) {
            add_finding(report, Severity::Error, FindingCode::StringTerminatorMismatch,
                        "filename_strings",
                        strings.offset + relative_offset +
                            static_cast<std::uint64_t>(character_count) * 2,
                        2,
                        "metric " + std::to_string(index) +
                            " filename is not followed by a UTF-16LE NUL terminator");
        }

        entry.valid = relative_offset % 2 == 0 && terminator == 0 && !embedded_nul;
        report.filenames.push_back(std::move(entry));
    }
}

void validate_trace_chains(Report& report, const std::vector<std::uint8_t>& data,
                           const VersionProfile& profile,
                           const SectionAnalysis& chains,
                           std::uint32_t chain_count) {
    if (!chains.bounds_ok) {
        return;
    }

    const std::uint8_t* base = data.data() + chains.offset;
    report.chain_nodes.reserve(chain_count);
    for (std::uint32_t index = 0; index < chain_count; ++index) {
        const std::size_t record_offset = static_cast<std::size_t>(index) *
                                          profile.chain_record_size;
        ChainNode node;
        node.index = index;
        node.next_index = read_le32(base + record_offset);
        node.block_load_count = read_le32(base + record_offset + 4);
        node.unknown_byte = base[record_offset + 8];
        node.sample_duration_ms = base[record_offset + 9];
        report.chain_nodes.push_back(node);

        if (node.next_index != kEndOfChain && node.next_index >= chain_count) {
            add_finding(report, Severity::Error, FindingCode::ChainIndexOutOfRange,
                        "trace_chains", chains.offset + record_offset, 4,
                        "trace chain entry " + std::to_string(index) +
                            " references out-of-range next index " +
                            std::to_string(node.next_index) + " (count=" +
                            std::to_string(chain_count) + ")");
        }
    }

    const std::size_t node_count = report.chain_nodes.size();
    std::vector<std::uint8_t> state(node_count, 0);
    std::vector<std::size_t> path;
    std::vector<int> path_position(node_count, -1);

    for (std::size_t start = 0; start < node_count; ++start) {
        if (state[start] != 0) {
            continue;
        }

        std::vector<std::size_t> stack;
        stack.push_back(start);
        while (!stack.empty()) {
            const std::size_t current = stack.back();
            if (state[current] == 0) {
                state[current] = 1;
                path_position[current] = static_cast<int>(path.size());
                path.push_back(current);
            }

            const std::uint32_t next = report.chain_nodes[current].next_index;
            if (next == kEndOfChain || next >= node_count) {
                state[current] = 2;
                path_position[current] = -1;
                if (!path.empty() && path.back() == current) {
                    path.pop_back();
                }
                stack.pop_back();
                continue;
            }

            const std::size_t next_node = static_cast<std::size_t>(next);
            if (state[next_node] == 0) {
                stack.push_back(next_node);
                continue;
            }

            if (state[next_node] == 1 && path_position[next_node] >= 0) {
                const std::size_t cycle_start =
                    static_cast<std::size_t>(path_position[next_node]);
                std::vector<std::size_t> cycle(path.begin() + cycle_start, path.end());
                report.chain_cycles.push_back(cycle);

                std::string indices;
                for (std::size_t i = 0; i < cycle.size(); ++i) {
                    if (i != 0) {
                        indices += ", ";
                    }
                    indices += std::to_string(cycle[i]);
                }
                add_finding(report, Severity::Error, FindingCode::ChainCycle,
                            "trace_chains",
                            chains.offset + cycle.front() * profile.chain_record_size,
                            cycle.size() * profile.chain_record_size,
                            "trace chain linked list contains a cycle: [" + indices + "]");
            }

            state[current] = 2;
            path_position[current] = -1;
            if (!path.empty() && path.back() == current) {
                path.pop_back();
            }
            stack.pop_back();
        }
    }
}

std::string json_escape(const std::string& value) {
    std::ostringstream output;
    output << '"';
    for (const char raw : value) {
        const auto character = static_cast<unsigned char>(raw);
        switch (character) {
            case '"': output << "\\\""; break;
            case '\\': output << "\\\\"; break;
            case '\b': output << "\\b"; break;
            case '\f': output << "\\f"; break;
            case '\n': output << "\\n"; break;
            case '\r': output << "\\r"; break;
            case '\t': output << "\\t"; break;
            default:
                if (character < 0x20) {
                    output << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                           << static_cast<unsigned>(character) << std::dec
                           << std::setfill(' ');
                } else {
                    output << raw;
                }
                break;
        }
    }
    output << '"';
    return output.str();
}

std::string finding_code_json(FindingCode code) {
    return json_escape(finding_code_to_string(code));
}

std::string severity_json(Severity severity) {
    return json_escape(severity_to_string(severity));
}

}  // namespace

bool Report::has_severity_at_least(Severity minimum) const {
    return std::any_of(findings.begin(), findings.end(),
                       [minimum](const Finding& finding) {
                           return static_cast<int>(finding.severity) >=
                                  static_cast<int>(minimum);
                       });
}

bool Report::has_code(FindingCode code) const {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const Finding& finding) { return finding.code == code; });
}

std::string severity_to_string(Severity severity) {
    switch (severity) {
        case Severity::Info: return "info";
        case Severity::Warning: return "warning";
        case Severity::Error: return "error";
        case Severity::Critical: return "critical";
    }
    return "unknown";
}

std::string finding_code_to_string(FindingCode code) {
    switch (code) {
        case FindingCode::InputTooShort: return "input_too_short";
        case FindingCode::FileReadError: return "file_read_error";
        case FindingCode::UnsupportedVersion: return "unsupported_version";
        case FindingCode::BadSignature: return "bad_signature";
        case FindingCode::DeclaredSizeMismatch: return "declared_size_mismatch";
        case FindingCode::DescriptorTruncated: return "descriptor_truncated";
        case FindingCode::SectionRangeOutOfBounds: return "section_range_out_of_bounds";
        case FindingCode::SectionsOverlap: return "sections_overlap";
        case FindingCode::VolumeCountInconsistent: return "volume_count_inconsistent";
        case FindingCode::StringTableAlignment: return "string_table_alignment";
        case FindingCode::StringTableNotTerminated: return "string_table_not_terminated";
        case FindingCode::StringOffsetMisaligned: return "string_offset_misaligned";
        case FindingCode::StringOffsetOutOfBounds: return "string_offset_out_of_bounds";
        case FindingCode::StringLengthInvalid: return "string_length_invalid";
        case FindingCode::StringTerminatorMismatch: return "string_terminator_mismatch";
        case FindingCode::StringEmbeddedNul: return "string_embedded_nul";
        case FindingCode::InvalidUtf16Surrogate: return "invalid_utf16_surrogate";
        case FindingCode::ChainIndexOutOfRange: return "chain_index_out_of_range";
        case FindingCode::ChainCycle: return "chain_cycle";
        case FindingCode::TrailingData: return "trailing_data";
        case FindingCode::CompressedMamContainer: return "compressed_mam_container";
    }
    return "unknown";
}

std::string to_utf8(const std::u16string& value) {
    std::string result;
    result.reserve(value.size() * 2);

    auto append_code_point = [&result](std::uint32_t code_point) {
        if (code_point < 0x80) {
            result.push_back(static_cast<char>(code_point));
        } else if (code_point < 0x800) {
            result.push_back(static_cast<char>(0xc0 | (code_point >> 6)));
            result.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
        } else if (code_point < 0x10000) {
            result.push_back(static_cast<char>(0xe0 | (code_point >> 12)));
            result.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
        } else {
            result.push_back(static_cast<char>(0xf0 | (code_point >> 18)));
            result.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
        }
    };

    for (std::size_t index = 0; index < value.size();) {
        const std::uint16_t code_unit = static_cast<std::uint16_t>(value[index]);
        if (is_high_surrogate(code_unit) && index + 1 < value.size()) {
            const std::uint16_t low = static_cast<std::uint16_t>(value[index + 1]);
            if (is_low_surrogate(low)) {
                const std::uint32_t code_point =
                    0x10000u + (static_cast<std::uint32_t>(code_unit - 0xd800u) << 10) +
                    static_cast<std::uint32_t>(low - 0xdc00u);
                append_code_point(code_point);
                index += 2;
                continue;
            }
        }
        if (code_unit >= 0xd800u && code_unit <= 0xdfffu) {
            append_code_point(0xfffd);
        } else {
            append_code_point(code_unit);
        }
        ++index;
    }
    return result;
}

Report analyze(const std::vector<std::uint8_t>& bytes) {
    Report report;
    const std::size_t size = bytes.size();
    report.actual_size = size;

    if (size < 8) {
        add_finding(report, Severity::Critical, FindingCode::InputTooShort, "header", 0,
                    size, "SCCA header requires at least version and signature fields");
        return report;
    }
    report.version = read_le32(bytes.data());
    report.signature = read_le32(bytes.data() + 4);

    if (size >= 4 && bytes[0] == 'M' && bytes[1] == 'A' && bytes[2] == 'M') {
        report.compressed_mam = true;
        add_finding(report, Severity::Warning, FindingCode::CompressedMamContainer,
                    "container", 0, std::min<std::size_t>(size, 16),
                    "input is a MAM/Xpress-Huffman Prefetch container; decompress it before SCCA section analysis");
        return report;
    }

    const VersionProfile* profile = profile_for_version(report.version);
    if (profile == nullptr) {
        add_finding(report, Severity::Error, FindingCode::UnsupportedVersion, "header", 0,
                    4, "unsupported Prefetch format version " +
                           std::to_string(report.version) + " (supported: 17, 23, 26, 30)");
    }

    const bool signature_valid = bytes[4] == 'S' && bytes[5] == 'C' &&
                                 bytes[6] == 'C' && bytes[7] == 'A';
    if (!signature_valid || report.signature != kSccaSignature) {
        add_finding(report, Severity::Critical, FindingCode::BadSignature, "header", 4, 4,
                    "expected SCCA magic at offset 4");
    }

    if (size >= 16) {
        report.declared_file_size = read_le32(bytes.data() + 12);
        if (static_cast<std::uint64_t>(report.declared_file_size) != size) {
            add_finding(report, Severity::Error, FindingCode::DeclaredSizeMismatch,
                        "header", 12, 4,
                        "header declared size " +
                            std::to_string(report.declared_file_size) +
                            " does not match actual input size " + std::to_string(size));
        }
    }

    if (size >= 0x4c) {
        report.executable_name = decode_utf16le_prefix(bytes.data() + 0x10, 60);
    }

    if (size < kDescriptorEnd) {
        add_finding(report, Severity::Error, FindingCode::DescriptorTruncated, "file_information",
                    kDescriptorOffset, size > kDescriptorOffset ? size - kDescriptorOffset : 0,
                    "section descriptor array is truncated before offset 0x78");
        return report;
    }

    if (profile == nullptr) {
        return report;
    }

    const std::uint32_t metrics_offset = read_le32(bytes.data() + 0x54);
    const std::uint32_t metrics_count = read_le32(bytes.data() + 0x58);
    const std::uint32_t chains_offset = read_le32(bytes.data() + 0x5c);
    const std::uint32_t chains_count = read_le32(bytes.data() + 0x60);
    const std::uint32_t strings_offset = read_le32(bytes.data() + 0x64);
    const std::uint32_t strings_size = read_le32(bytes.data() + 0x68);
    const std::uint32_t volumes_offset = read_le32(bytes.data() + 0x6c);
    const std::uint32_t volume_count = read_le32(bytes.data() + 0x70);
    const std::uint32_t volume_size = read_le32(bytes.data() + 0x74);

    report.sections.resize(4);
    report.sections[0].name = "file_metrics";
    report.sections[0].offset_field = metrics_offset;
    report.sections[0].count_or_size_field = metrics_count;
    report.sections[0].entry_count = metrics_count;
    report.sections[0].record_size = static_cast<std::uint32_t>(profile->metrics_record_size);
    report.sections[0].offset = metrics_offset;
    report.sections[0].size =
        static_cast<std::uint64_t>(metrics_count) * profile->metrics_record_size;

    report.sections[1].name = "trace_chains";
    report.sections[1].offset_field = chains_offset;
    report.sections[1].count_or_size_field = chains_count;
    report.sections[1].entry_count = chains_count;
    report.sections[1].record_size = static_cast<std::uint32_t>(profile->chain_record_size);
    report.sections[1].offset = chains_offset;
    report.sections[1].size =
        static_cast<std::uint64_t>(chains_count) * profile->chain_record_size;

    report.sections[2].name = "filename_strings";
    report.sections[2].offset_field = strings_offset;
    report.sections[2].count_or_size_field = strings_size;
    report.sections[2].offset = strings_offset;
    report.sections[2].size = strings_size;

    report.sections[3].name = "volumes_information";
    report.sections[3].offset_field = volumes_offset;
    report.sections[3].count_or_size_field = volume_size;
    report.sections[3].secondary_field = volume_count;
    report.sections[3].entry_count = volume_count;
    report.sections[3].offset = volumes_offset;
    report.sections[3].size = volume_size;

    for (SectionAnalysis& section : report.sections) {
        if (section.offset > size || section.size > size - section.offset) {
            section.bounds_ok = false;
            add_finding(report, Severity::Error, FindingCode::SectionRangeOutOfBounds,
                        section.name, section.offset, section.size,
                        section.name + " interval [" + std::to_string(section.offset) + ", " +
                            std::to_string(section.offset + section.size) +
                            ") is outside file size " + std::to_string(size));
        } else {
            section.bounds_ok = true;
        }
    }

    for (std::size_t first = 0; first < report.sections.size(); ++first) {
        for (std::size_t second = first + 1; second < report.sections.size(); ++second) {
            SectionAnalysis& left = report.sections[first];
            SectionAnalysis& right = report.sections[second];
            const std::uint64_t start = std::max(left.offset, right.offset);
            const std::uint64_t left_end = left.offset + left.size;
            const std::uint64_t right_end = right.offset + right.size;
            const std::uint64_t end = std::min(left_end, right_end);
            if (start < end) {
                left.overlap = true;
                right.overlap = true;
                left.overlaps_with.push_back(right.name);
                right.overlaps_with.push_back(left.name);
                add_finding(report, Severity::Error, FindingCode::SectionsOverlap,
                            left.name + "+" + right.name, start, end - start,
                            "sections " + left.name + " and " + right.name +
                                " overlap on [" + std::to_string(start) + ", " +
                                std::to_string(end) + ")");
            }
        }
    }

    if (volume_count != 0 && volume_size < static_cast<std::uint64_t>(volume_count) * 40u) {
        add_finding(report, Severity::Warning, FindingCode::VolumeCountInconsistent,
                    "volumes_information", volumes_offset, volume_size,
                    "volume count " + std::to_string(volume_count) +
                        " is inconsistent with declared volume section size " +
                        std::to_string(volume_size));
    }

    validate_string_table(report, bytes, report.sections[2]);
    validate_metric_strings(report, bytes, *profile, report.sections[0],
                            report.sections[2], metrics_count);
    validate_trace_chains(report, bytes, *profile, report.sections[1], chains_count);

    std::uint64_t accounted_end = 0;
    bool has_valid_section = false;
    for (const SectionAnalysis& section : report.sections) {
        if (section.bounds_ok) {
            has_valid_section = true;
            accounted_end = std::max(accounted_end, section.offset + section.size);
        }
    }
    if (has_valid_section && size > accounted_end) {
        report.trailing_offset = accounted_end;
        report.trailing_size = static_cast<std::uint64_t>(size) - accounted_end;
        const std::size_t preview_length =
            static_cast<std::size_t>(std::min<std::uint64_t>(report.trailing_size,
                                                              kTrailingPreviewLimit));
        report.trailing_preview.assign(bytes.begin() + static_cast<std::ptrdiff_t>(accounted_end),
                                       bytes.begin() +
                                           static_cast<std::ptrdiff_t>(accounted_end) +
                                           static_cast<std::ptrdiff_t>(preview_length));
        add_finding(report, Severity::Critical, FindingCode::TrailingData, "tail",
                    accounted_end, report.trailing_size,
                    std::to_string(report.trailing_size) +
                        " unexpected bytes follow the highest declared section; possible hidden payload");
    }

    return report;
}

Report analyze(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr) {
        return analyze(std::vector<std::uint8_t>{});
    }
    const std::vector<std::uint8_t> bytes(data, data + size);
    return analyze(bytes);
}

Report analyze_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input.good()) {
        Report report;
        add_finding(report, Severity::Critical, FindingCode::FileReadError, "input", 0, 0,
                    "cannot open Prefetch file: " + path);
        return report;
    }

    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                          std::istreambuf_iterator<char>());
    if (input.bad()) {
        Report report;
        add_finding(report, Severity::Critical, FindingCode::FileReadError, "input", 0, 0,
                    "failed while reading Prefetch file: " + path);
        return report;
    }
    return analyze(bytes);
}

std::string to_text_report(const Report& report) {
    std::ostringstream output;
    output << "Prefetch SCCA security analysis\n";
    output << "  version: " << report.version << '\n';
    output << "  signature: 0x" << std::hex << std::setw(8) << std::setfill('0')
           << report.signature << std::dec << std::setfill(' ') << '\n';
    output << "  actual_size: " << report.actual_size << '\n';
    output << "  declared_size: " << report.declared_file_size << '\n';
    output << "  executable: " << to_utf8(report.executable_name) << '\n';
    if (report.compressed_mam) {
        output << "  container: MAM/Xpress-Huffman (decompression required)\n";
    }

    output << "  sections:\n";
    for (const SectionAnalysis& section : report.sections) {
        output << "    - " << section.name << " offset=" << section.offset
               << " size=" << section.size << " entries=" << section.entry_count
               << " bounds=" << (section.bounds_ok ? "ok" : "invalid")
               << " overlap=" << (section.overlap ? "yes" : "no") << '\n';
    }

    if (!report.filenames.empty()) {
        output << "  filenames:\n";
        for (const FilenameEntry& filename : report.filenames) {
            output << "    [" << filename.metric_index << "] "
                   << to_utf8(filename.text) << (filename.valid ? "" : " (invalid)") << '\n';
        }
    }

    if (!report.chain_cycles.empty()) {
        output << "  chain cycles:\n";
        for (const auto& cycle : report.chain_cycles) {
            output << "    -";
            for (std::size_t index : cycle) {
                output << ' ' << index;
            }
            output << '\n';
        }
    }

    if (report.trailing_size != 0) {
        output << "  trailing payload: offset=" << report.trailing_offset
               << " size=" << report.trailing_size << '\n';
    }

    output << "  findings (" << report.findings.size() << "):\n";
    for (const Finding& finding : report.findings) {
        output << "    [" << severity_to_string(finding.severity) << "] "
               << finding_code_to_string(finding.code) << " " << finding.section
               << " @" << finding.offset << " +" << finding.size << ": "
               << finding.message << '\n';
    }
    if (report.findings.empty()) {
        output << "  no security findings\n";
    }
    return output.str();
}

std::string to_json_report(const Report& report) {
    std::ostringstream output;
    output << "{\n";
    output << "  \"version\": " << report.version << ",\n";
    output << "  \"signature\": " << report.signature << ",\n";
    output << "  \"actual_size\": " << report.actual_size << ",\n";
    output << "  \"declared_file_size\": " << report.declared_file_size << ",\n";
    output << "  \"executable_name\": " << json_escape(to_utf8(report.executable_name)) << ",\n";
    output << "  \"compressed_mam\": " << (report.compressed_mam ? "true" : "false") << ",\n";
    output << "  \"trailing_offset\": " << report.trailing_offset << ",\n";
    output << "  \"trailing_size\": " << report.trailing_size << ",\n";

    output << "  \"sections\": [";
    for (std::size_t i = 0; i < report.sections.size(); ++i) {
        const SectionAnalysis& section = report.sections[i];
        if (i != 0) {
            output << ',';
        }
        output << "\n    {\"name\": " << json_escape(section.name)
               << ", \"offset\": " << section.offset
               << ", \"size\": " << section.size
               << ", \"entry_count\": " << section.entry_count
               << ", \"record_size\": " << section.record_size
               << ", \"bounds_ok\": " << (section.bounds_ok ? "true" : "false")
               << ", \"overlap\": " << (section.overlap ? "true" : "false")
               << ", \"overlaps_with\": [";
        for (std::size_t j = 0; j < section.overlaps_with.size(); ++j) {
            if (j != 0) {
                output << ", ";
            }
            output << json_escape(section.overlaps_with[j]);
        }
        output << "]}";
    }
    output << (report.sections.empty() ? "" : "\n  ") << "],\n";

    output << "  \"filenames\": [";
    for (std::size_t i = 0; i < report.filenames.size(); ++i) {
        const FilenameEntry& filename = report.filenames[i];
        if (i != 0) {
            output << ',';
        }
        output << "\n    {\"metric_index\": " << filename.metric_index
               << ", \"relative_offset\": " << filename.section_relative_offset
               << ", \"character_count\": " << filename.character_count
               << ", \"path\": " << json_escape(to_utf8(filename.text))
               << ", \"valid\": " << (filename.valid ? "true" : "false") << '}';
    }
    output << (report.filenames.empty() ? "" : "\n  ") << "],\n";

    output << "  \"chain_cycles\": [";
    for (std::size_t i = 0; i < report.chain_cycles.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        output << '[';
        for (std::size_t j = 0; j < report.chain_cycles[i].size(); ++j) {
            if (j != 0) {
                output << ", ";
            }
            output << report.chain_cycles[i][j];
        }
        output << ']';
    }
    output << "],\n";

    output << "  \"findings\": [";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const Finding& finding = report.findings[i];
        if (i != 0) {
            output << ',';
        }
        output << "\n    {\"severity\": " << severity_json(finding.severity)
               << ", \"code\": " << finding_code_json(finding.code)
               << ", \"section\": " << json_escape(finding.section)
               << ", \"offset\": " << finding.offset
               << ", \"size\": " << finding.size
               << ", \"message\": " << json_escape(finding.message) << '}';
    }
    output << (report.findings.empty() ? "" : "\n  ") << "]\n";
    output << "}\n";
    return output.str();
}

}  // namespace prefetch_safety
