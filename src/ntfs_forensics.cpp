#include "ntfs_forensics.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string_view>

namespace ntfs_forensics {
namespace {

constexpr std::uint64_t kBootSectorSize = 512;
constexpr std::uint64_t kMftRecordHeaderSize = 48;
constexpr std::uint64_t kRecordReferenceMask = 0x0000FFFFFFFFFFFFULL;
constexpr std::uint16_t kRecordFlagInUse = 0x0001U;
constexpr std::uint16_t kRecordFlagDirectory = 0x0002U;

bool range_ok(std::uint64_t offset, std::uint64_t length,
              std::uint64_t total) {
    return offset <= total && length <= total - offset;
}

bool ranges_overlap(std::uint64_t first_offset, std::uint64_t first_length,
                    std::uint64_t second_offset,
                    std::uint64_t second_length) {
    if (first_length == 0U || second_length == 0U) {
        return false;
    }
    return first_offset < second_offset + second_length &&
           second_offset < first_offset + first_length;
}

bool checked_add_u64(std::uint64_t left, std::uint64_t right,
                     std::uint64_t& result) {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

bool checked_mul_u64(std::uint64_t left, std::uint64_t right,
                     std::uint64_t& result) {
    if (left != 0U &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool checked_add_i64(std::int64_t left, std::int64_t right,
                     std::int64_t& result) {
    if (right > 0 &&
        left > std::numeric_limits<std::int64_t>::max() - right) {
        return false;
    }
    if (right < 0 &&
        left < std::numeric_limits<std::int64_t>::min() - right) {
        return false;
    }
    result = left + right;
    return true;
}

bool is_power_of_two(std::uint64_t value) {
    return value != 0U && (value & (value - 1U)) == 0U;
}

std::uint16_t load_u16(const std::uint8_t* bytes, std::uint64_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U));
}

std::uint32_t load_u32(const std::uint8_t* bytes, std::uint64_t offset) {
    std::uint32_t value = 0;
    for (std::uint32_t index = 0; index < 4U; ++index) {
        value |= static_cast<std::uint32_t>(bytes[offset + index])
                 << (index * 8U);
    }
    return value;
}

std::uint64_t load_u64(const std::uint8_t* bytes, std::uint64_t offset) {
    std::uint64_t value = 0;
    for (std::uint32_t index = 0; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(bytes[offset + index])
                 << (index * 8U);
    }
    return value;
}

std::uint64_t load_unsigned(const std::uint8_t* bytes, std::size_t length) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < length; ++index) {
        const std::uint32_t shift =
            static_cast<std::uint32_t>(index * static_cast<std::size_t>(8U));
        value |= static_cast<std::uint64_t>(bytes[index]) << shift;
    }
    return value;
}

std::int64_t sign_extend(std::uint64_t value, std::size_t byte_count) {
    if (byte_count < 8U) {
        const std::uint32_t bits =
            static_cast<std::uint32_t>(byte_count * 8U);
        const std::uint64_t sign_bit = std::uint64_t{1} << (bits - 1U);
        if ((value & sign_bit) != 0U) {
            value |= std::numeric_limits<std::uint64_t>::max()
                     << bits;
        }
    }
    std::int64_t signed_value = 0;
    static_assert(sizeof(signed_value) == sizeof(value),
                  "unexpected integer width");
    std::memcpy(&signed_value, &value, sizeof(value));
    return signed_value;
}

std::u16string read_utf16_value(const std::uint8_t* bytes,
                                std::uint64_t offset,
                                std::uint32_t unit_count) {
    std::u16string text;
    text.reserve(unit_count);
    for (std::uint32_t index = 0; index < unit_count; ++index) {
        const std::uint64_t byte_offset =
            offset + static_cast<std::uint64_t>(index) * 2U;
        text.push_back(static_cast<char16_t>(load_u16(bytes, byte_offset)));
    }
    return text;
}

void append_utf8_codepoint(std::string& output, std::uint32_t codepoint) {
    if (codepoint <= 0x7FU) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFU) {
        output.push_back(
            static_cast<char>(0xC0U | ((codepoint >> 6U) & 0x1FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0xFFFFU) {
        output.push_back(
            static_cast<char>(0xE0U | ((codepoint >> 12U) & 0x0FU)));
        output.push_back(
            static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
        output.push_back(
            static_cast<char>(0xF0U | ((codepoint >> 18U) & 0x07U)));
        output.push_back(
            static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
        output.push_back(
            static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    }
}

std::string utf16_string_to_utf8(const std::u16string& text) {
    std::vector<std::uint16_t> units;
    units.reserve(text.size());
    for (const char16_t unit : text) {
        units.push_back(static_cast<std::uint16_t>(unit));
    }
    return utf16le_to_utf8(units.data(), units.size());
}

bool ascii_iequals(const std::string& left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        char lhs = left[index];
        const char rhs = right[index];
        if (lhs >= 'A' && lhs <= 'Z') {
            lhs = static_cast<char>(lhs - 'A' + 'a');
        }
        char normalized_rhs = rhs;
        if (normalized_rhs >= 'A' && normalized_rhs <= 'Z') {
            normalized_rhs =
                static_cast<char>(normalized_rhs - 'A' + 'a');
        }
        if (lhs != normalized_rhs) {
            return false;
        }
    }
    return true;
}

Result<std::vector<std::uint8_t>> read_virtual_bytes(
    ByteView image, const Runlist& runlist, std::uint64_t logical_offset,
    std::uint64_t length, const BootSector& boot,
    std::uint64_t& first_physical_offset) {
    if (length == 0U) {
        return Result<std::vector<std::uint8_t>>::success(
            std::vector<std::uint8_t>{});
    }
    if (logical_offset >
        std::numeric_limits<std::uint64_t>::max() - length) {
        return Result<std::vector<std::uint8_t>>::failure(
            StatusCode::ArithmeticOverflow,
            "logical MFT stream range overflows", logical_offset);
    }

    const std::uint64_t cluster_size = boot.cluster_size;
    if (cluster_size == 0U) {
        return Result<std::vector<std::uint8_t>>::failure(
            StatusCode::InvalidRecordHeader, "cluster size is zero", 0);
    }

    std::vector<std::uint8_t> output(static_cast<std::size_t>(length));
    std::uint64_t copied = 0;
    first_physical_offset = 0;
    bool first_physical_set = false;

    while (copied < length) {
        std::uint64_t position = 0;
        if (!checked_add_u64(logical_offset, copied, position)) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::ArithmeticOverflow,
                "logical MFT stream position overflows", logical_offset);
        }

        const std::uint64_t vcn = position / cluster_size;
        const std::uint64_t intra_cluster = position % cluster_size;
        const DataRun* containing_run = nullptr;
        for (const DataRun& run : runlist.runs) {
            std::uint64_t run_end_vcn = 0;
            if (!checked_add_u64(run.vcn, run.cluster_count,
                                 run_end_vcn)) {
                return Result<std::vector<std::uint8_t>>::failure(
                    StatusCode::RunlistMathOverflow,
                    "MFT run VCN range overflows", run.vcn);
            }
            if (vcn >= run.vcn && vcn < run_end_vcn) {
                containing_run = &run;
                break;
            }
        }
        if (containing_run == nullptr) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::MftRecordOutOfBounds,
                "MFT record lies outside the $MFT data runs", position);
        }
        if (containing_run->sparse()) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::MftDataStreamMissing,
                "MFT data stream contains a sparse run", position);
        }

        const std::uint64_t run_delta = vcn - containing_run->vcn;
        if (run_delta >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::RunlistMathOverflow,
                "MFT run LCN adjustment overflows", position);
        }
        std::int64_t lcn = 0;
        if (!checked_add_i64(containing_run->lcn,
                             static_cast<std::int64_t>(run_delta), lcn) ||
            lcn < 0) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::RunlistNegativeLcn,
                "MFT run resolves to a negative LCN", position);
        }

        std::uint64_t physical = 0;
        if (!checked_mul_u64(static_cast<std::uint64_t>(lcn), cluster_size,
                             physical) ||
            !checked_add_u64(physical, intra_cluster, physical)) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::ArithmeticOverflow,
                "MFT physical offset overflows", position);
        }
        if (!first_physical_set) {
            first_physical_offset = physical;
            first_physical_set = true;
        }

        const std::uint64_t chunk =
            std::min<std::uint64_t>(length - copied,
                                    cluster_size - intra_cluster);
        if (!range_ok(physical, chunk,
                      static_cast<std::uint64_t>(image.size)) ||
            !range_ok(physical, chunk, boot.volume_size)) {
            return Result<std::vector<std::uint8_t>>::failure(
                StatusCode::MftRecordOutOfBounds,
                "MFT record is outside the image", physical);
        }
        std::memcpy(output.data() + static_cast<std::size_t>(copied),
                    image.data + static_cast<std::size_t>(physical),
                    static_cast<std::size_t>(chunk));
        copied += chunk;
    }
    return Result<std::vector<std::uint8_t>>::success(std::move(output));
}

struct StreamSegment {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::size_t stream_index = 0;
    std::size_t run_index = 0;
};

struct StreamRef {
    const MftRecord* record = nullptr;
    const DataStream* stream = nullptr;
};

std::string stream_display_name(const DataStream& stream) {
    return stream.name.empty() ? "<unnamed>" : stream.name;
}

void audit_cross_linked_clusters(AnalysisReport& report) {
    std::vector<StreamRef> streams;
    for (const MftRecord& record : report.records) {
        for (const DataStream& stream : record.data_streams) {
            if (!stream.non_resident) {
                continue;
            }
            StreamRef ref;
            ref.record = &record;
            ref.stream = &stream;
            streams.push_back(ref);
        }
    }

    std::vector<StreamSegment> segments;
    for (std::size_t stream_index = 0; stream_index < streams.size();
         ++stream_index) {
        const DataStream& stream = *streams[stream_index].stream;
        for (std::size_t run_index = 0; run_index < stream.runs.size();
             ++run_index) {
            const DataRun& run = stream.runs[run_index];
            if (run.sparse() || run.cluster_count == 0U) {
                continue;
            }
            StreamSegment segment;
            segment.start = static_cast<std::uint64_t>(run.lcn);
            segment.end = run.end_lcn_exclusive();
            segment.stream_index = stream_index;
            segment.run_index = run_index;
            segments.push_back(segment);
        }
    }

    std::sort(segments.begin(), segments.end(),
              [](const StreamSegment& left, const StreamSegment& right) {
                  if (left.start != right.start) {
                      return left.start < right.start;
                  }
                  if (left.end != right.end) {
                      return left.end < right.end;
                  }
                  if (left.stream_index != right.stream_index) {
                      return left.stream_index < right.stream_index;
                  }
                  return left.run_index < right.run_index;
              });

    std::set<std::pair<std::size_t, std::size_t>> reported_pairs;
    std::vector<std::size_t> active;
    for (std::size_t segment_index = 0;
         segment_index < segments.size(); ++segment_index) {
        const StreamSegment& current = segments[segment_index];
        active.erase(
            std::remove_if(
                active.begin(), active.end(),
                [&segments, &current](std::size_t index) {
                    return segments[index].end <= current.start;
                }),
            active.end());

        for (const std::size_t active_index : active) {
            const StreamSegment& previous = segments[active_index];
            const std::uint64_t overlap_start =
                std::max(previous.start, current.start);
            const std::uint64_t overlap_end =
                std::min(previous.end, current.end);
            if (overlap_start >= overlap_end) {
                continue;
            }

            const std::size_t low_index =
                std::min(previous.stream_index, current.stream_index);
            const std::size_t high_index =
                std::max(previous.stream_index, current.stream_index);
            if (!reported_pairs
                     .insert(std::make_pair(low_index, high_index))
                     .second) {
                continue;
            }

            const StreamRef& low = streams[low_index];
            const StreamRef& high = streams[high_index];
            const StreamSegment& low_segment =
                low_index == previous.stream_index ? previous : current;
            const StreamSegment& high_segment =
                high_index == previous.stream_index ? previous : current;
            ClusterOverlap overlap;
            overlap.first_mft_number = low.record->number;
            overlap.second_mft_number = high.record->number;
            overlap.first_stream_name = stream_display_name(*low.stream);
            overlap.second_stream_name = stream_display_name(*high.stream);
            overlap.first_lcn = static_cast<std::uint64_t>(
                low.stream->runs[low_segment.run_index].lcn);
            overlap.second_lcn = static_cast<std::uint64_t>(
                high.stream->runs[high_segment.run_index].lcn);
            overlap.first_cluster_count =
                low.stream->runs[low_segment.run_index].cluster_count;
            overlap.second_cluster_count =
                high.stream->runs[high_segment.run_index].cluster_count;
            overlap.overlap_first_lcn = overlap_start;
            overlap.overlap_cluster_count = overlap_end - overlap_start;
            report.cluster_overlaps.push_back(overlap);

            Finding finding;
            finding.kind = FindingKind::CrossLinkedClusters;
            finding.severity = Severity::Critical;
            finding.mft_number = overlap.first_mft_number;
            finding.related_mft_number = overlap.second_mft_number;
            finding.stream_name = overlap.first_stream_name;
            finding.first_cluster = overlap.overlap_first_lcn;
            finding.cluster_count = overlap.overlap_cluster_count;
            std::ostringstream message;
            message << "cross-linked clusters: MFT " << overlap.first_mft_number
                    << " stream \"" << overlap.first_stream_name
                    << "\" and MFT " << overlap.second_mft_number
                    << " stream \"" << overlap.second_stream_name
                    << "\" overlap at LCN " << overlap.overlap_first_lcn
                    << " for " << overlap.overlap_cluster_count
                    << " cluster(s)";
            finding.message = message.str();
            report.findings.push_back(std::move(finding));
        }
        active.push_back(segment_index);
    }
}

std::string canonical_cycle_key(std::vector<std::uint64_t> cycle) {
    if (cycle.empty()) {
        return {};
    }
    std::size_t minimum_index = 0;
    for (std::size_t index = 1; index < cycle.size(); ++index) {
        if (cycle[index] < cycle[minimum_index]) {
            minimum_index = index;
        }
    }
    std::ostringstream key;
    for (std::size_t offset = 0; offset < cycle.size(); ++offset) {
        const std::size_t index =
            (minimum_index + offset) % cycle.size();
        key << cycle[index] << ',';
    }
    return key.str();
}

void audit_directory_cycles(AnalysisReport& report) {
    std::map<std::uint64_t, const MftRecord*> records_by_number;
    for (const MftRecord& record : report.records) {
        records_by_number[record.number] = &record;
    }

    std::map<std::uint64_t, bool> directory;
    for (const std::pair<const std::uint64_t, const MftRecord*>& entry :
         records_by_number) {
        bool is_directory = entry.second->directory;
        for (const FileName& name : entry.second->file_names) {
            is_directory = is_directory || name.is_directory();
        }
        directory[entry.first] = is_directory;
    }

    std::map<std::uint64_t, std::vector<std::uint64_t>> edges;
    for (const std::pair<const std::uint64_t, const MftRecord*>& entry :
         records_by_number) {
        if (!directory[entry.first]) {
            continue;
        }
        std::set<std::uint64_t> unique_parents;
        for (const FileName& name : entry.second->file_names) {
            const std::uint64_t parent = name.parent_record;
            if (entry.first == 5U && parent == 5U) {
                continue;
            }
            unique_parents.insert(parent);
        }
        edges[entry.first] =
            std::vector<std::uint64_t>(unique_parents.begin(),
                                       unique_parents.end());
    }

    enum class VisitState : std::uint8_t {
        Unvisited = 0,
        Visiting = 1,
        Done = 2
    };
    struct Frame {
        std::uint64_t node = 0;
        std::size_t next_edge = 0;
    };
    std::map<std::uint64_t, VisitState> state;
    std::vector<std::uint64_t> path;
    std::set<std::string> reported_cycles;

    for (const std::pair<const std::uint64_t, bool>& entry : directory) {
        if (!entry.second || state[entry.first] != VisitState::Unvisited) {
            continue;
        }
        std::vector<Frame> frames;
        state[entry.first] = VisitState::Visiting;
        path.push_back(entry.first);
        Frame initial;
        initial.node = entry.first;
        frames.push_back(initial);

        while (!frames.empty()) {
            Frame& frame = frames.back();
            const auto edge_iter = edges.find(frame.node);
            if (edge_iter == edges.end() ||
                frame.next_edge >= edge_iter->second.size()) {
                state[frame.node] = VisitState::Done;
                path.pop_back();
                frames.pop_back();
                continue;
            }

            const std::uint64_t parent =
                edge_iter->second[frame.next_edge];
            ++frame.next_edge;
            const auto parent_record = records_by_number.find(parent);
            if (parent_record == records_by_number.end() ||
                !directory[parent]) {
                continue;
            }
            const VisitState parent_state = state[parent];
            if (parent_state == VisitState::Unvisited) {
                state[parent] = VisitState::Visiting;
                path.push_back(parent);
                Frame next;
                next.node = parent;
                frames.push_back(next);
                continue;
            }
            if (parent_state != VisitState::Visiting) {
                continue;
            }

            const auto cycle_start =
                std::find(path.begin(), path.end(), parent);
            if (cycle_start == path.end()) {
                continue;
            }
            std::vector<std::uint64_t> cycle(cycle_start, path.end());
            if (cycle.size() == 1U && cycle.front() == 5U) {
                continue;
            }
            const std::string key = canonical_cycle_key(cycle);
            if (!reported_cycles.insert(key).second) {
                continue;
            }
            DirectoryCycle directory_cycle;
            directory_cycle.mft_numbers = cycle;
            report.directory_cycles.push_back(directory_cycle);

            Finding finding;
            finding.kind = FindingKind::DirectoryCycle;
            finding.severity = Severity::Critical;
            finding.mft_number = cycle.front();
            std::ostringstream message;
            message << "directory parent cycle:";
            for (const std::uint64_t number : cycle) {
                message << ' ' << number << " ->";
            }
            message << ' ' << cycle.front();
            finding.message = message.str();
            report.findings.push_back(std::move(finding));
        }
    }
}

void collect_named_streams(AnalysisReport& report) {
    for (const MftRecord& record : report.records) {
        const FileName* primary_name = record.primary_file_name();
        const std::string file_name =
            primary_name != nullptr ? primary_name->name
                                    : std::string("<unnamed>");
        for (const DataStream& stream : record.data_streams) {
            if (!stream.named()) {
                continue;
            }
            NamedDataStreamFinding finding;
            finding.mft_number = record.number;
            finding.file_name = file_name;
            finding.stream_name = stream.name;
            finding.stream_name_utf16 = stream.name_utf16;
            finding.zone_identifier =
                ascii_iequals(stream.name, "Zone.Identifier");
            finding.non_resident = stream.non_resident;
            finding.has_allocated_clusters =
                stream.has_allocated_clusters();
            finding.first_lcn = stream.first_lcn();
            finding.last_lcn_inclusive = stream.last_lcn_inclusive();
            finding.cluster_count = stream.cluster_count;
            finding.runs = stream.runs;
            report.named_data_streams.push_back(finding);

            Finding issue;
            issue.kind = FindingKind::NamedAlternateDataStream;
            issue.severity = finding.zone_identifier ? Severity::Medium
                                                     : Severity::Critical;
            issue.mft_number = record.number;
            issue.stream_name = stream.name;
            issue.first_cluster = finding.first_lcn;
            issue.cluster_count = stream.cluster_count;
            std::ostringstream message;
            message << "named alternate data stream \"" << stream.name
                    << "\" on MFT " << record.number << " (\""
                    << file_name << "\")";
            if (finding.has_allocated_clusters) {
                message << " clusters " << finding.first_lcn << '-'
                        << finding.last_lcn_inclusive;
            } else if (!finding.non_resident) {
                message << " (resident)";
            } else {
                message << " (sparse)";
            }
            issue.message = message.str();
            report.findings.push_back(std::move(issue));
        }
    }
}

}

std::uint64_t DataRun::end_lcn_exclusive() const noexcept {
    if (sparse()) {
        return 0U;
    }
    const std::uint64_t start = static_cast<std::uint64_t>(lcn);
    if (cluster_count >
        std::numeric_limits<std::uint64_t>::max() - start) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return start + cluster_count;
}

bool DataStream::has_allocated_clusters() const noexcept {
    for (const DataRun& run : runs) {
        if (!run.sparse() && run.cluster_count != 0U) {
            return true;
        }
    }
    return false;
}

std::uint64_t DataStream::first_lcn() const {
    std::uint64_t first = std::numeric_limits<std::uint64_t>::max();
    for (const DataRun& run : runs) {
        if (!run.sparse() && run.cluster_count != 0U) {
            first = std::min(first, static_cast<std::uint64_t>(run.lcn));
        }
    }
    return first == std::numeric_limits<std::uint64_t>::max() ? 0U : first;
}

std::uint64_t DataStream::last_lcn_inclusive() const {
    std::uint64_t last = 0;
    bool found = false;
    for (const DataRun& run : runs) {
        if (!run.sparse() && run.cluster_count != 0U) {
            std::uint64_t run_end = run.end_lcn_exclusive();
            if (run_end != 0U) {
                --run_end;
            }
            last = found ? std::max(last, run_end) : run_end;
            found = true;
        }
    }
    return found ? last : 0U;
}

const FileName* MftRecord::primary_file_name() const noexcept {
    return file_names.empty() ? nullptr : &file_names.front();
}

bool AnalysisReport::has_critical_findings() const noexcept {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Critical) {
            return true;
        }
    }
    return false;
}

std::string utf16le_to_utf8(const std::uint16_t* code_units,
                            std::size_t code_unit_count) {
    if (code_units == nullptr || code_unit_count == 0U) {
        return {};
    }
    std::string output;
    output.reserve(code_unit_count);
    for (std::size_t index = 0; index < code_unit_count; ++index) {
        const std::uint32_t first =
            static_cast<std::uint32_t>(code_units[index]);
        if (first >= 0xD800U && first <= 0xDBFFU) {
            if (index + 1U < code_unit_count) {
                const std::uint32_t second =
                    static_cast<std::uint32_t>(code_units[index + 1U]);
                if (second >= 0xDC00U && second <= 0xDFFFU) {
                    const std::uint32_t codepoint =
                        0x10000U + ((first - 0xD800U) << 10U) +
                        (second - 0xDC00U);
                    append_utf8_codepoint(output, codepoint);
                    ++index;
                    continue;
                }
            }
            append_utf8_codepoint(output, 0xFFFDU);
        } else if (first >= 0xDC00U && first <= 0xDFFFU) {
            append_utf8_codepoint(output, 0xFFFDU);
        } else {
            append_utf8_codepoint(output, first);
        }
    }
    return output;
}

Result<BootSector> parse_boot_sector(ByteView image) {
    if (image.data == nullptr || image.size == 0U) {
        return Result<BootSector>::failure(StatusCode::EmptyImage,
                                           "image is empty", 0);
    }
    if (static_cast<std::uint64_t>(image.size) < kBootSectorSize) {
        return Result<BootSector>::failure(
            StatusCode::BootSectorTooSmall,
            "image is smaller than a 512-byte NTFS boot sector",
            static_cast<std::uint64_t>(image.size));
    }

    const std::uint8_t* bytes = image.data;
    static constexpr char kExpectedOem[] = "NTFS    ";
    for (std::size_t index = 0; index < 8U; ++index) {
        if (bytes[3U + index] !=
            static_cast<std::uint8_t>(kExpectedOem[index])) {
            return Result<BootSector>::failure(
                StatusCode::InvalidOemId,
                "NTFS OEM identifier is missing or corrupt", 3U + index);
        }
    }

    BootSector boot;
    boot.bytes_per_sector = load_u16(bytes, 0x0BU);
    boot.sectors_per_cluster = bytes[0x0DU];
    boot.total_sectors = load_u64(bytes, 0x28U);
    boot.mft_cluster = load_u64(bytes, 0x30U);
    boot.mft_mirror_cluster = load_u64(bytes, 0x38U);
    boot.clusters_per_file_record =
        static_cast<std::int8_t>(bytes[0x40U]);

    if (boot.bytes_per_sector < 512U ||
        boot.bytes_per_sector > 4096U ||
        !is_power_of_two(boot.bytes_per_sector)) {
        return Result<BootSector>::failure(
            StatusCode::InvalidBytesPerSector,
            "BytesPerSector must be a power of two in [512, 4096]", 0x0B);
    }
    if (boot.sectors_per_cluster == 0U ||
        !is_power_of_two(boot.sectors_per_cluster)) {
        return Result<BootSector>::failure(
            StatusCode::InvalidSectorsPerCluster,
            "SectorsPerCluster must be a nonzero power of two", 0x0D);
    }

    std::uint64_t cluster_size = 0;
    if (!checked_mul_u64(boot.bytes_per_sector,
                         boot.sectors_per_cluster, cluster_size) ||
        cluster_size > std::numeric_limits<std::uint32_t>::max()) {
        return Result<BootSector>::failure(
            StatusCode::ArithmeticOverflow,
            "cluster size overflows the supported range", 0x0B);
    }
    boot.cluster_size = static_cast<std::uint32_t>(cluster_size);

    if (boot.total_sectors == 0U) {
        return Result<BootSector>::failure(
            StatusCode::InvalidTotalSectors,
            "TotalSectors must not be zero", 0x28);
    }
    if (!checked_mul_u64(boot.total_sectors, boot.bytes_per_sector,
                         boot.volume_size)) {
        return Result<BootSector>::failure(
            StatusCode::ArithmeticOverflow,
            "volume byte size overflows 64 bits", 0x28);
    }
    if (boot.volume_size >
        static_cast<std::uint64_t>(image.size)) {
        return Result<BootSector>::failure(
            StatusCode::VolumeExceedsImage,
            "volume extends beyond the supplied image",
            static_cast<std::uint64_t>(image.size));
    }

    if (boot.clusters_per_file_record == 0) {
        return Result<BootSector>::failure(
            StatusCode::InvalidClustersPerFileRecord,
            "ClustersPerFileRecordSegment must not be zero", 0x40);
    }
    std::uint64_t record_size = 0;
    if (boot.clusters_per_file_record < 0) {
        const std::int32_t signed_value =
            static_cast<std::int32_t>(boot.clusters_per_file_record);
        const std::uint32_t magnitude =
            static_cast<std::uint32_t>(-signed_value);
        if (magnitude > 30U) {
            return Result<BootSector>::failure(
                StatusCode::InvalidClustersPerFileRecord,
                "negative ClustersPerFileRecordSegment is too large", 0x40);
        }
        record_size = std::uint64_t{1} << magnitude;
    } else {
        const std::uint64_t cluster_count =
            static_cast<std::uint64_t>(boot.clusters_per_file_record);
        if (!checked_mul_u64(cluster_count, cluster_size, record_size)) {
            return Result<BootSector>::failure(
                StatusCode::ArithmeticOverflow,
                "MFT record size overflows", 0x40);
        }
    }
    if (record_size < kBootSectorSize ||
        record_size > std::numeric_limits<std::uint32_t>::max() ||
        record_size % boot.bytes_per_sector != 0U) {
        return Result<BootSector>::failure(
            StatusCode::InvalidClustersPerFileRecord,
            "MFT record size is invalid or not sector-aligned", 0x40);
    }
    boot.mft_record_size = static_cast<std::uint32_t>(record_size);

    if (boot.mft_cluster >= boot.total_sectors) {
        return Result<BootSector>::failure(
            StatusCode::InvalidMftCluster,
            "MftCluster is outside the volume", 0x30);
    }
    if (!checked_mul_u64(boot.mft_cluster, cluster_size,
                         boot.mft_offset)) {
        return Result<BootSector>::failure(
            StatusCode::ArithmeticOverflow,
            "MFT byte offset overflows", 0x30);
    }
    if (!range_ok(boot.mft_offset, record_size, boot.volume_size) ||
        !range_ok(boot.mft_offset, record_size,
                  static_cast<std::uint64_t>(image.size))) {
        return Result<BootSector>::failure(
            StatusCode::MftOutOfBounds,
            "MFT start or first record is outside the image",
            boot.mft_offset);
    }

    if (boot.mft_mirror_cluster >= boot.total_sectors) {
        return Result<BootSector>::failure(
            StatusCode::InvalidMftMirrorCluster,
            "MftMirrCluster is outside the volume", 0x38);
    }
    if (!checked_mul_u64(boot.mft_mirror_cluster, cluster_size,
                         boot.mft_mirror_offset)) {
        return Result<BootSector>::failure(
            StatusCode::ArithmeticOverflow,
            "MFT mirror byte offset overflows", 0x38);
    }
    return Result<BootSector>::success(boot);
}

Result<BootSector> parse_boot_sector(const std::vector<std::uint8_t>& image) {
    return parse_boot_sector(ByteView(image));
}

Result<Runlist> decode_runlist(ByteView runlist, std::uint64_t total_sectors) {
    if (runlist.data == nullptr && runlist.size != 0U) {
        return Result<Runlist>::failure(
            StatusCode::RunlistOutOfBounds,
            "runlist pointer is null but length is nonzero", 0);
    }

    Runlist decoded;
    std::size_t position = 0;
    std::uint64_t current_vcn = 0;
    std::int64_t current_lcn = 0;
    bool terminated = false;

    while (position < runlist.size) {
        const std::uint8_t header = runlist.data[position];
        ++position;
        if (header == 0U) {
            terminated = true;
            break;
        }

        const std::uint8_t length_size =
            static_cast<std::uint8_t>(header & 0x0FU);
        const std::uint8_t offset_size =
            static_cast<std::uint8_t>((header >> 4U) & 0x0FU);
        if (length_size > 8U || offset_size > 8U) {
            return Result<Runlist>::failure(
                StatusCode::RunlistFieldTooWide,
                "runlist field is wider than 8 bytes", position - 1U);
        }
        if (length_size == 0U) {
            return Result<Runlist>::failure(
                StatusCode::RunlistInvalidField,
                "runlist cluster-length field is zero bytes",
                position - 1U);
        }
        const std::size_t field_size =
            static_cast<std::size_t>(length_size) +
            static_cast<std::size_t>(offset_size);
        if (field_size > runlist.size - position) {
            return Result<Runlist>::failure(
                StatusCode::RunlistOutOfBounds,
                "runlist field extends beyond the attribute", position);
        }

        const std::uint64_t cluster_count =
            load_unsigned(runlist.data + position, length_size);
        if (cluster_count == 0U) {
            return Result<Runlist>::failure(
                StatusCode::RunlistInvalidField,
                "runlist contains a zero-length run", position);
        }
        position += static_cast<std::size_t>(length_size);

        DataRun run;
        run.vcn = current_vcn;
        run.cluster_count = cluster_count;
        if (offset_size == 0U) {
            run.lcn = -1;
        } else {
            const std::uint64_t raw_offset =
                load_unsigned(runlist.data + position, offset_size);
            const std::int64_t relative_offset =
                sign_extend(raw_offset, offset_size);
            std::int64_t next_lcn = 0;
            if (!checked_add_i64(current_lcn, relative_offset,
                                 next_lcn)) {
                return Result<Runlist>::failure(
                    StatusCode::RunlistMathOverflow,
                    "relative LCN addition overflows signed 64 bits",
                    position);
            }
            if (next_lcn < 0) {
                return Result<Runlist>::failure(
                    StatusCode::RunlistNegativeLcn,
                    "relative LCN addition produced a negative LCN",
                    position);
            }
            const std::uint64_t unsigned_lcn =
                static_cast<std::uint64_t>(next_lcn);
            if (unsigned_lcn >= total_sectors ||
                cluster_count > total_sectors - unsigned_lcn) {
                return Result<Runlist>::failure(
                    StatusCode::RunlistClusterOutOfBounds,
                    "run references clusters outside TotalSectors", position);
            }
            run.lcn = next_lcn;
            current_lcn = next_lcn;
        }
        position += static_cast<std::size_t>(offset_size);

        std::uint64_t next_vcn = 0;
        if (!checked_add_u64(current_vcn, cluster_count, next_vcn)) {
            return Result<Runlist>::failure(
                StatusCode::RunlistMathOverflow,
                "VCN accumulation overflows unsigned 64 bits", position);
        }
        std::uint64_t total_clusters = 0;
        if (!checked_add_u64(decoded.cluster_count, cluster_count,
                             total_clusters)) {
            return Result<Runlist>::failure(
                StatusCode::RunlistMathOverflow,
                "runlist cluster count overflows unsigned 64 bits",
                position);
        }
        decoded.cluster_count = total_clusters;
        decoded.last_vcn = next_vcn - 1U;
        decoded.runs.push_back(run);
        current_vcn = next_vcn;
    }

    if (!terminated) {
        return Result<Runlist>::failure(
            StatusCode::RunlistOutOfBounds,
            "runlist has no 0x00 terminator", runlist.size);
    }
    return Result<Runlist>::success(std::move(decoded));
}

Result<Runlist> decode_runlist(
    const std::vector<std::uint8_t>& runlist,
    std::uint64_t total_sectors) {
    return decode_runlist(ByteView(runlist), total_sectors);
}

Result<Runlist> decode_runlist(ByteView runlist, std::uint64_t start_vcn,
                               std::uint64_t last_vcn,
                               std::uint64_t total_sectors) {
    if (last_vcn < start_vcn) {
        return Result<Runlist>::failure(
            StatusCode::RunlistVcnMismatch,
            "LastVCN is smaller than StartVCN", 0);
    }
    Result<Runlist> decoded_result =
        decode_runlist(runlist, total_sectors);
    if (!decoded_result.ok()) {
        return decoded_result;
    }
    Runlist decoded = std::move(decoded_result).value();
    decoded.start_vcn = start_vcn;

    std::uint64_t expected_clusters = 0;
    if (!checked_add_u64(last_vcn - start_vcn, 1U, expected_clusters)) {
        return Result<Runlist>::failure(
            StatusCode::RunlistMathOverflow,
            "declared VCN range overflows", start_vcn);
    }
    if (decoded.cluster_count != expected_clusters) {
        return Result<Runlist>::failure(
            StatusCode::RunlistVcnMismatch,
            "decoded runlist does not cover the declared VCN range",
            start_vcn);
    }

    if (!decoded.runs.empty()) {
        for (DataRun& run : decoded.runs) {
            std::uint64_t adjusted_vcn = 0;
            if (!checked_add_u64(run.vcn, start_vcn, adjusted_vcn)) {
                return Result<Runlist>::failure(
                    StatusCode::RunlistMathOverflow,
                    "absolute run VCN overflows", run.vcn);
            }
            run.vcn = adjusted_vcn;
        }
        decoded.last_vcn = last_vcn;
    }
    return Result<Runlist>::success(std::move(decoded));
}

Result<MftRecord> parse_mft_record(ByteView record_bytes,
                                   const BootSector& boot,
                                   std::uint64_t record_number,
                                   std::uint64_t image_offset) {
    if (boot.mft_record_size == 0U || boot.bytes_per_sector == 0U) {
        return Result<MftRecord>::failure(
            StatusCode::InvalidRecordHeader,
            "boot sector does not define a usable MFT record size",
            image_offset);
    }
    const std::uint64_t record_size =
        static_cast<std::uint64_t>(boot.mft_record_size);
    if (record_bytes.data == nullptr ||
        static_cast<std::uint64_t>(record_bytes.size) < record_size) {
        return Result<MftRecord>::failure(
            StatusCode::TruncatedImage, "MFT record is truncated",
            image_offset);
    }

    std::vector<std::uint8_t> buffer(
        record_bytes.data,
        record_bytes.data + static_cast<std::size_t>(record_size));
    const std::uint8_t* bytes = buffer.data();

    if (load_u32(bytes, 0) != 0x454C4946U) {
        return Result<MftRecord>::failure(
            StatusCode::InvalidRecordSignature,
            "MFT record signature is not FILE", image_offset);
    }

    const std::uint16_t usa_offset = load_u16(bytes, 0x04U);
    const std::uint16_t usa_count = load_u16(bytes, 0x06U);
    const std::uint16_t first_attribute_offset = load_u16(bytes, 0x14U);
    const std::uint16_t record_flags = load_u16(bytes, 0x16U);
    const std::uint32_t bytes_in_use = load_u32(bytes, 0x18U);
    const std::uint32_t bytes_allocated = load_u32(bytes, 0x1CU);

    if (bytes_allocated < kMftRecordHeaderSize ||
        static_cast<std::uint64_t>(bytes_allocated) > record_size) {
        return Result<MftRecord>::failure(
            StatusCode::InvalidBytesAllocated,
            "BytesAllocated is outside the MFT record",
            image_offset + 0x1CU);
    }
    if (bytes_in_use < kMftRecordHeaderSize ||
        bytes_in_use > bytes_allocated) {
        return Result<MftRecord>::failure(
            StatusCode::InvalidBytesInUse,
            "BytesInUse is outside BytesAllocated",
            image_offset + 0x18U);
    }
    if (first_attribute_offset < kMftRecordHeaderSize ||
        first_attribute_offset % 8U != 0U ||
        !range_ok(first_attribute_offset, 4U, bytes_in_use)) {
        return Result<MftRecord>::failure(
            StatusCode::InvalidFirstAttributeOffset,
            "FirstAttributeOffset is invalid or misaligned",
            image_offset + 0x14U);
    }

    if (usa_offset < 0x30U || usa_offset % 2U != 0U) {
        return Result<MftRecord>::failure(
            StatusCode::FixupOutOfBounds,
            "UpdateSequenceOffset is invalid or misaligned",
            image_offset + 0x04U);
    }
    const std::uint64_t expected_sectors =
        record_size / boot.bytes_per_sector;
    if (record_size % boot.bytes_per_sector != 0U ||
        usa_count != expected_sectors + 1U) {
        return Result<MftRecord>::failure(
            StatusCode::FixupCountMismatch,
            "UpdateSequenceSize does not cover every sector",
            image_offset + 0x06U);
    }
    std::uint64_t usa_bytes = 0;
    if (!checked_mul_u64(usa_count, 2U, usa_bytes)) {
        return Result<MftRecord>::failure(
            StatusCode::ArithmeticOverflow,
            "UpdateSequence array size overflows",
            image_offset + 0x06U);
    }
    if (!range_ok(usa_offset, usa_bytes, bytes_in_use) ||
        !range_ok(usa_offset, usa_bytes, record_size) ||
        usa_offset + usa_bytes > first_attribute_offset) {
        return Result<MftRecord>::failure(
            StatusCode::FixupOutOfBounds,
            "UpdateSequence array overlaps record metadata or attributes",
            image_offset + usa_offset);
    }

    const std::uint16_t update_sequence_number = load_u16(bytes, usa_offset);
    for (std::uint64_t sector = 0; sector < expected_sectors; ++sector) {
        const std::uint64_t tail =
            sector * boot.bytes_per_sector +
            static_cast<std::uint64_t>(boot.bytes_per_sector) - 2U;
        if (!range_ok(tail, 2U, record_size)) {
            return Result<MftRecord>::failure(
                StatusCode::FixupOutOfBounds,
                "sector tail is outside the MFT record",
                image_offset + tail);
        }
        if (load_u16(bytes, tail) != update_sequence_number) {
            return Result<MftRecord>::failure(
                StatusCode::FixupSignatureMismatch,
                "Fixup USN does not match a sector tail",
                image_offset + tail);
        }
    }
    for (std::uint64_t sector = 0; sector < expected_sectors; ++sector) {
        const std::uint64_t tail =
            sector * boot.bytes_per_sector +
            static_cast<std::uint64_t>(boot.bytes_per_sector) - 2U;
        const std::uint64_t replacement_offset =
            static_cast<std::uint64_t>(usa_offset) + 2U + sector * 2U;
        buffer[static_cast<std::size_t>(tail)] =
            buffer[static_cast<std::size_t>(replacement_offset)];
        buffer[static_cast<std::size_t>(tail + 1U)] =
            buffer[static_cast<std::size_t>(replacement_offset + 1U)];
    }

    MftRecord record;
    record.number = record_number;
    record.image_offset = image_offset;
    record.sequence = load_u16(bytes, 0x10U);
    record.link_count = load_u16(bytes, 0x12U);
    record.flags = record_flags;
    record.bytes_in_use = bytes_in_use;
    record.bytes_allocated = bytes_allocated;
    record.base_record = load_u64(bytes, 0x20U) & kRecordReferenceMask;
    record.in_use = (record_flags & kRecordFlagInUse) != 0U;
    record.directory = (record_flags & kRecordFlagDirectory) != 0U;

    std::uint64_t attribute_offset = first_attribute_offset;
    bool found_terminator = false;
    std::uint64_t attribute_count = 0;
    while (range_ok(attribute_offset, 4U, bytes_in_use)) {
        ++attribute_count;
        if (attribute_count >
            static_cast<std::uint64_t>(bytes_in_use) / 4U + 1U) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeLengthInvalid,
                "attribute chain exceeded the record bounds",
                image_offset + attribute_offset);
        }
        const std::uint32_t type = load_u32(bytes, attribute_offset);
        if (type == kAttributeEnd) {
            found_terminator = true;
            break;
        }
        if (attribute_offset % 8U != 0U) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeMisaligned,
                "attribute header is not 8-byte aligned",
                image_offset + attribute_offset);
        }
        if (!range_ok(attribute_offset, 16U, bytes_in_use)) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeOutOfBounds,
                "attribute common header is truncated",
                image_offset + attribute_offset);
        }
        const std::uint32_t attribute_length =
            load_u32(bytes, attribute_offset + 4U);
        if (attribute_length < 16U ||
            attribute_length % 8U != 0U) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeLengthInvalid,
                "attribute length is below the common header or misaligned",
                image_offset + attribute_offset + 4U);
        }
        if (!range_ok(attribute_offset, attribute_length, bytes_in_use)) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeOutOfBounds,
                "attribute extends beyond BytesInUse",
                image_offset + attribute_offset);
        }

        Attribute attribute;
        attribute.type = type;
        attribute.length = attribute_length;
        attribute.record_offset = attribute_offset;
        const std::uint8_t non_resident = bytes[attribute_offset + 8U];
        if (non_resident > 1U) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeHeaderInvalid,
                "attribute residency flag is invalid",
                image_offset + attribute_offset + 8U);
        }
        attribute.non_resident = non_resident != 0U;
        attribute.name_length = bytes[attribute_offset + 9U];
        attribute.name_offset =
            load_u16(bytes, attribute_offset + 10U);
        attribute.flags = load_u16(bytes, attribute_offset + 12U);
        attribute.attribute_id =
            load_u16(bytes, attribute_offset + 14U);

        const std::uint64_t minimum_header =
            attribute.non_resident ? 64U : 24U;
        if (static_cast<std::uint64_t>(attribute_length) <
            minimum_header) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeHeaderInvalid,
                "attribute is shorter than its residency header",
                image_offset + attribute_offset);
        }

        if (attribute.name_length != 0U) {
            const std::uint64_t name_bytes =
                static_cast<std::uint64_t>(attribute.name_length) * 2U;
            if (attribute.name_offset < minimum_header ||
                !range_ok(attribute.name_offset, name_bytes,
                          attribute_length)) {
                return Result<MftRecord>::failure(
                    StatusCode::AttributeNameOutOfBounds,
                    "attribute name is outside the attribute",
                    image_offset + attribute_offset +
                        attribute.name_offset);
            }
            attribute.name_utf16 = read_utf16_value(
                bytes, attribute_offset + attribute.name_offset,
                attribute.name_length);
            attribute.name = utf16_string_to_utf8(attribute.name_utf16);
        }

        if (!attribute.non_resident) {
            const std::uint32_t value_length =
                load_u32(bytes, attribute_offset + 0x10U);
            const std::uint16_t value_offset =
                load_u16(bytes, attribute_offset + 0x14U);
            if (value_offset < 24U ||
                !range_ok(value_offset, value_length,
                          attribute_length)) {
                return Result<MftRecord>::failure(
                    StatusCode::ResidentValueOutOfBounds,
                    "resident value is outside the attribute",
                    image_offset + attribute_offset + value_offset);
            }
            if (attribute.name_length != 0U) {
                const std::uint64_t name_bytes =
                    static_cast<std::uint64_t>(attribute.name_length) * 2U;
                if (ranges_overlap(attribute.name_offset, name_bytes,
                                   value_offset, value_length)) {
                    return Result<MftRecord>::failure(
                        StatusCode::AttributeHeaderInvalid,
                        "resident value overlaps the attribute name",
                        image_offset + attribute_offset + value_offset);
                }
            }
            const std::uint64_t absolute_value =
                attribute_offset + value_offset;
            attribute.resident_value.assign(
                bytes + static_cast<std::size_t>(absolute_value),
                bytes + static_cast<std::size_t>(
                            absolute_value + value_length));
        } else {
            attribute.start_vcn = load_u64(bytes, attribute_offset + 0x10U);
            attribute.last_vcn = load_u64(bytes, attribute_offset + 0x18U);
            const std::uint16_t runlist_offset =
                load_u16(bytes, attribute_offset + 0x20U);
            attribute.allocated_size =
                load_u64(bytes, attribute_offset + 0x28U);
            attribute.real_size =
                load_u64(bytes, attribute_offset + 0x30U);
            attribute.initialized_size =
                load_u64(bytes, attribute_offset + 0x38U);
            if (runlist_offset < 64U ||
                runlist_offset >= attribute_length ||
                !range_ok(runlist_offset, 1U, attribute_length)) {
                return Result<MftRecord>::failure(
                    StatusCode::NonResidentHeaderInvalid,
                    "nonresident runlist offset is invalid",
                    image_offset + attribute_offset + 0x20U);
            }
            if (attribute.name_length != 0U) {
                const std::uint64_t name_bytes =
                    static_cast<std::uint64_t>(attribute.name_length) * 2U;
                if (ranges_overlap(attribute.name_offset, name_bytes,
                                   runlist_offset,
                                   static_cast<std::uint64_t>(
                                       attribute_length) -
                                       runlist_offset)) {
                    return Result<MftRecord>::failure(
                        StatusCode::AttributeHeaderInvalid,
                        "nonresident runlist overlaps the attribute name",
                        image_offset + attribute_offset + runlist_offset);
                }
            }
            const ByteView encoded_runs(
                bytes + static_cast<std::size_t>(
                            attribute_offset + runlist_offset),
                static_cast<std::size_t>(attribute_length -
                                         runlist_offset));
            Result<Runlist> runlist_result =
                decode_runlist(encoded_runs, attribute.start_vcn,
                               attribute.last_vcn, boot.total_sectors);
            if (!runlist_result.ok()) {
                Error error = runlist_result.error();
                error.offset += image_offset + attribute_offset;
                return Result<MftRecord>::failure(std::move(error));
            }
            attribute.runlist = std::move(runlist_result).value();
        }

        if (attribute.type == kAttributeFileName &&
            attribute.non_resident) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeHeaderInvalid,
                "$FILE_NAME must be a resident attribute",
                image_offset + attribute_offset);
        }
        if (attribute.type == kAttributeFileName) {
            const std::vector<std::uint8_t>& value =
                attribute.resident_value;
            if (value.size() < 0x42U) {
                return Result<MftRecord>::failure(
                    StatusCode::ResidentValueOutOfBounds,
                    "$FILE_NAME value is shorter than its fixed header",
                    image_offset + attribute_offset);
            }
            FileName name;
            const std::uint64_t parent_reference =
                load_u64(value.data(), 0);
            name.parent_record = parent_reference & kRecordReferenceMask;
            name.parent_sequence = static_cast<std::uint16_t>(
                parent_reference >> 48U);
            name.flags = load_u32(value.data(), 0x38U);
            const std::uint8_t character_count = value[0x40U];
            const std::uint64_t character_bytes =
                static_cast<std::uint64_t>(character_count) * 2U;
            if (!range_ok(0x42U, character_bytes, value.size())) {
                return Result<MftRecord>::failure(
                    StatusCode::ResidentValueOutOfBounds,
                    "$FILE_NAME text extends beyond the resident value",
                    image_offset + attribute_offset);
            }
            name.name_utf16 = read_utf16_value(
                value.data(), 0x42U, character_count);
            name.name = utf16_string_to_utf8(name.name_utf16);
            if (name.is_directory()) {
                record.directory = true;
            }
            record.file_names.push_back(std::move(name));
        }

        record.attributes.push_back(std::move(attribute));
        const std::uint64_t next_attribute =
            attribute_offset +
            static_cast<std::uint64_t>(
                record.attributes.back().length);
        if (next_attribute <= attribute_offset) {
            return Result<MftRecord>::failure(
                StatusCode::AttributeLengthInvalid,
                "attribute chain does not advance",
                image_offset + attribute_offset);
        }
        attribute_offset = next_attribute;
    }
    if (!found_terminator) {
        return Result<MftRecord>::failure(
            StatusCode::MissingAttributeTerminator,
            "attribute chain has no 0xFFFFFFFF terminator",
            image_offset + attribute_offset);
    }

    for (const Attribute& attribute : record.attributes) {
        if (attribute.type != kAttributeData) {
            continue;
        }
        DataStream stream;
        stream.name = attribute.name;
        stream.name_utf16 = attribute.name_utf16;
        stream.non_resident = attribute.non_resident;
        stream.allocated_size = attribute.allocated_size;
        stream.real_size = attribute.real_size;
        stream.cluster_count = attribute.runlist.cluster_count;
        stream.runs = attribute.runlist.runs;
        record.data_streams.push_back(std::move(stream));
    }

    return Result<MftRecord>::success(std::move(record));
}

Result<MftRecord> parse_mft_record(
    const std::vector<std::uint8_t>& record_bytes,
    const BootSector& boot, std::uint64_t record_number,
    std::uint64_t image_offset) {
    return parse_mft_record(ByteView(record_bytes), boot, record_number,
                            image_offset);
}

Result<AnalysisReport> analyze_image(ByteView image,
                                     const AnalysisOptions& options) {
    Result<BootSector> boot_result = parse_boot_sector(image);
    if (!boot_result.ok()) {
        return Result<AnalysisReport>::failure(boot_result.error());
    }
    const BootSector boot = boot_result.value();
    AnalysisReport report;
    report.boot = boot;

    const std::uint64_t record_size =
        static_cast<std::uint64_t>(boot.mft_record_size);
    const ByteView first_record_bytes(
        image.data + static_cast<std::size_t>(boot.mft_offset),
        static_cast<std::size_t>(record_size));
    Result<MftRecord> first_record =
        parse_mft_record(first_record_bytes, boot, 0, boot.mft_offset);
    if (!first_record.ok()) {
        Error error = first_record.error();
        error.message = "MFT record 0: " + error.message;
        return Result<AnalysisReport>::failure(std::move(error));
    }

    bool used_mft_runlist = false;
    Runlist mft_runlist;
    bool have_mft_runlist = false;
    std::uint64_t mft_record_count = 0;
    if (options.follow_mft_runlist) {
        for (const DataStream& stream : first_record.value().data_streams) {
            if (!stream.named() && stream.non_resident &&
                !stream.runs.empty()) {
                mft_runlist.runs = stream.runs;
                mft_runlist.start_vcn = 0;
                mft_runlist.cluster_count = stream.cluster_count;
                have_mft_runlist = true;
                const std::uint64_t mft_bytes =
                    stream.real_size != 0U ? stream.real_size
                                           : stream.allocated_size;
                if (mft_bytes != 0U) {
                    mft_record_count =
                        mft_bytes / record_size +
                        (mft_bytes % record_size == 0U ? 0U : 1U);
                    used_mft_runlist = mft_record_count != 0U;
                }
                break;
            }
        }
    }
    if (used_mft_runlist && options.max_mft_records != 0U &&
        mft_record_count > options.max_mft_records) {
        return Result<AnalysisReport>::failure(
            StatusCode::RecordLimitExceeded,
            "MFT record count exceeds the configured safety limit",
            boot.mft_offset);
    }
    if (!used_mft_runlist &&
        options.follow_mft_runlist &&
        !options.fallback_contiguous_scan) {
        return Result<AnalysisReport>::failure(
            StatusCode::MftDataStreamMissing,
            "record 0 has no usable nonresident unnamed $DATA stream",
            boot.mft_offset);
    }

    report.records.push_back(std::move(first_record).value());

    if (used_mft_runlist && have_mft_runlist) {
        const Runlist copied_runlist = mft_runlist;
        for (std::uint64_t record_number = 1;
             record_number < mft_record_count; ++record_number) {
            if (options.max_mft_records != 0U &&
                record_number >= options.max_mft_records) {
                return Result<AnalysisReport>::failure(
                    StatusCode::RecordLimitExceeded,
                    "MFT record count exceeds the configured safety limit",
                    boot.mft_offset);
            }
            std::uint64_t logical_offset = 0;
            if (!checked_mul_u64(record_number, record_size,
                                 logical_offset)) {
                return Result<AnalysisReport>::failure(
                    StatusCode::ArithmeticOverflow,
                    "MFT record logical offset overflows", boot.mft_offset);
            }
            std::uint64_t physical_offset = 0;
            Result<std::vector<std::uint8_t>> record_data =
                read_virtual_bytes(image, copied_runlist, logical_offset,
                                   record_size, boot, physical_offset);
            if (!record_data.ok()) {
                return Result<AnalysisReport>::failure(
                    record_data.error());
            }
            const std::vector<std::uint8_t>& raw_record =
                record_data.value();
            const bool empty_record =
                std::all_of(raw_record.begin(), raw_record.end(),
                            [](std::uint8_t byte) { return byte == 0U; });
            if (empty_record) {
                continue;
            }
            Result<MftRecord> record = parse_mft_record(
                ByteView(record_data.value()), boot, record_number,
                physical_offset);
            if (!record.ok()) {
                Error error = record.error();
                std::ostringstream message;
                message << "MFT record " << record_number << ": "
                        << error.message;
                error.message = message.str();
                return Result<AnalysisReport>::failure(std::move(error));
            }
            if (options.parse_deleted_records || record.value().in_use) {
                report.records.push_back(std::move(record).value());
            }
        }
    } else {
        std::uint64_t record_number = 1;
        while (true) {
            if (options.max_mft_records != 0U &&
                record_number >= options.max_mft_records) {
                return Result<AnalysisReport>::failure(
                    StatusCode::RecordLimitExceeded,
                    "MFT scan exceeds the configured safety limit",
                    boot.mft_offset);
            }
            std::uint64_t logical_offset = 0;
            if (!checked_mul_u64(record_number, record_size,
                                 logical_offset) ||
                !range_ok(boot.mft_offset, logical_offset,
                          boot.volume_size)) {
                break;
            }
            std::uint64_t offset = 0;
            if (!checked_add_u64(boot.mft_offset, logical_offset, offset) ||
                !range_ok(offset, record_size, boot.volume_size) ||
                !range_ok(offset, record_size,
                          static_cast<std::uint64_t>(image.size))) {
                break;
            }
            if (load_u32(image.data, offset) == 0U) {
                break;
            }
            Result<MftRecord> record = parse_mft_record(
                ByteView(image.data + static_cast<std::size_t>(offset),
                         static_cast<std::size_t>(record_size)),
                boot, record_number, offset);
            if (!record.ok()) {
                Error error = record.error();
                std::ostringstream message;
                message << "MFT record " << record_number << ": "
                        << error.message;
                error.message = message.str();
                return Result<AnalysisReport>::failure(std::move(error));
            }
            if (options.parse_deleted_records || record.value().in_use) {
                report.records.push_back(std::move(record).value());
            }
            ++record_number;
        }
    }

    if (options.detect_named_streams) {
        collect_named_streams(report);
    }
    if (options.audit_directory_cycles) {
        audit_directory_cycles(report);
    }
    if (options.audit_cluster_overlap) {
        audit_cross_linked_clusters(report);
    }

    return Result<AnalysisReport>::success(std::move(report));
}

Result<AnalysisReport> analyze_image(const std::vector<std::uint8_t>& image,
                                     const AnalysisOptions& options) {
    return analyze_image(ByteView(image), options);
}

Result<AnalysisReport> analyze_file(const std::string& path,
                                    const AnalysisOptions& options) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return Result<AnalysisReport>::failure(
            StatusCode::FileOpenFailed, "unable to open image: " + path, 0);
    }
    stream.seekg(0, std::ios::end);
    const std::streampos end_position = stream.tellg();
    if (end_position < 0) {
        return Result<AnalysisReport>::failure(
            StatusCode::FileReadFailed,
            "unable to determine image size: " + path, 0);
    }
    const std::uint64_t file_size =
        static_cast<std::uint64_t>(end_position);
    if (file_size > std::numeric_limits<std::size_t>::max()) {
        return Result<AnalysisReport>::failure(
            StatusCode::FileReadFailed, "image is too large to map", 0);
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file_size));
    stream.seekg(0, std::ios::beg);
    if (!bytes.empty()) {
        stream.read(reinterpret_cast<char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
    }
    if (!stream && !bytes.empty()) {
        return Result<AnalysisReport>::failure(
            StatusCode::FileReadFailed, "unable to read image: " + path, 0);
    }
    return analyze_image(ByteView(bytes), options);
}

}
