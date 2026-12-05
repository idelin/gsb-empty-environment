#include "udif_guard/udif_guard.hpp"

#include <cmath>
#include <iomanip>
#include <sstream>

#include "codec.hpp"

namespace udif_guard {

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "info";
        case Severity::Warning: return "warning";
        case Severity::Error: return "error";
    }
    return "unknown";
}

const char* finding_code_name(FindingCode code) {
    switch (code) {
        case FindingCode::None: return "none";
        case FindingCode::ImageTooSmall: return "image_too_small";
        case FindingCode::NullImageBuffer: return "null_image_buffer";
        case FindingCode::KolyBadMagic: return "koly_bad_magic";
        case FindingCode::KolyBadVersion: return "koly_bad_version";
        case FindingCode::KolyBadHeaderSize: return "koly_bad_header_size";
        case FindingCode::RangeAddOverflow: return "range_add_overflow";
        case FindingCode::RangeBeyondTrailer: return "range_beyond_trailer";
        case FindingCode::ForksOverlap: return "forks_overlap";
        case FindingCode::XmlRangeEmpty: return "xml_range_empty";
        case FindingCode::XmlDataNotFound: return "xml_data_not_found";
        case FindingCode::BlkxMishNotFound: return "blkx_mish_not_found";
        case FindingCode::Base64DecodeError: return "base64_decode_error";
        case FindingCode::MishBadMagic: return "mish_bad_magic";
        case FindingCode::MishBadVersion: return "mish_bad_version";
        case FindingCode::MishHeaderTruncated: return "mish_header_truncated";
        case FindingCode::MishEntryCountOverflow:
            return "mish_entry_count_overflow";
        case FindingCode::MishTableTruncated: return "mish_table_truncated";
        case FindingCode::MishMissingEndMarker: return "mish_missing_end_marker";
        case FindingCode::MishEarlyEndMarker: return "mish_early_end_marker";
        case FindingCode::MishTrailingBytes: return "mish_trailing_bytes";
        case FindingCode::UnknownChunkType: return "unknown_chunk_type";
        case FindingCode::SectorRangeOverflow: return "sector_range_overflow";
        case FindingCode::SectorExceedsTable: return "sector_exceeds_table";
        case FindingCode::SectorExceedsKolyLimit:
            return "sector_exceeds_koly_limit";
        case FindingCode::SectorIntervalOverlap: return "sector_interval_overlap";
        case FindingCode::PhysicalRangeOverflow:
            return "physical_range_overflow";
        case FindingCode::PhysicalOutsideDataFork:
            return "physical_outside_data_fork";
        case FindingCode::PhysicalAliasReuse: return "physical_alias_reuse";
        case FindingCode::ZeroChunkWithPhysicalLength:
            return "zero_chunk_with_physical_length";
        case FindingCode::DataChunkEmpty: return "data_chunk_empty";
        case FindingCode::BlockExpansionRatioExceeded:
            return "block_expansion_ratio_exceeded";
        case FindingCode::TotalExpansionRatioExceeded:
            return "total_expansion_ratio_exceeded";
        case FindingCode::TotalExpandedBytesCapExceeded:
            return "total_expanded_bytes_cap_exceeded";
        case FindingCode::ExpandedBytesOverflow:
            return "expanded_bytes_overflow";
        case FindingCode::FileReadError: return "file_read_error";
    }
    return "unknown";
}

std::size_t AuditReport::error_count() const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) ++count;
    }
    return count;
}

std::size_t AuditReport::warning_count() const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Warning) ++count;
    }
    return count;
}

const Finding* AuditReport::find(FindingCode code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) return &finding;
    }
    return nullptr;
}

bool AuditReport::has(FindingCode code) const { return find(code) != nullptr; }

std::vector<const Finding*> AuditReport::find_all(FindingCode code) const {
    std::vector<const Finding*> matches;
    for (const Finding& finding : findings) {
        if (finding.code == code) matches.push_back(&finding);
    }
    return matches;
}

std::string AuditReport::summary() const {
    std::ostringstream out;
    out << (safe ? "SAFE" : "MALICIOUS") << ": " << error_count()
        << " error(s), " << warning_count() << " warning(s), "
        << findings.size() << " finding(s), " << tables.size()
        << " mish table(s)";
    return out.str();
}

namespace {

std::string format_double(double value) {
    if (!std::isfinite(value)) return "null";
    std::ostringstream out;
    out << std::setprecision(12) << value;
    return out.str();
}

std::string hex32(std::uint32_t value) {
    static const char* kDigits = "0123456789abcdef";
    std::string hex = "0x";
    for (int i = 7; i >= 0; --i) {
        hex.push_back(kDigits[(value >> (4 * i)) & 0xFu]);
    }
    return hex;
}

void append_finding_json(std::string& json, const Finding& finding) {
    json += "{\"code\":\"";
    json += finding_code_name(finding.code);
    json += "\",\"severity\":\"";
    json += severity_name(finding.severity);
    json += "\",\"message\":\"";
    json += codec::json_escape(finding.message);
    json += "\",\"offset\":" + std::to_string(finding.offset);
    json += ",\"table_index\":" + std::to_string(finding.table_index);
    json += ",\"chunk_index\":" + std::to_string(finding.chunk_index);
    json += "}";
}

}  // namespace

std::string report_to_text(const AuditReport& report) {
    std::ostringstream out;
    out << "UDIF-GUARD AUDIT REPORT\n";
    out << "verdict: " << (report.safe ? "SAFE" : "MALICIOUS") << " ("
        << report.error_count() << " error(s), " << report.warning_count()
        << " warning(s))\n";
    out << "image_size: " << report.image_size << '\n';
    if (report.trailer_parsed) {
        out << "koly: magic=0x" << std::hex << report.koly.magic
            << std::dec << " version=" << report.koly.version
            << " trailer_offset=" << report.koly.trailer_offset
            << " data_fork=[" << report.koly.data_fork_offset << ","
            << report.koly.data_fork_offset + report.koly.data_fork_length
            << ") xml=[" << report.koly.xml_offset << ","
            << report.koly.xml_offset + report.koly.xml_length << ")\n";
        out << "sector_bound: " << report.sector_bound << " (source="
            << report.sector_bound_source << ")\n";
    }
    out << "totals: expanded_bytes=" << report.total_expanded_bytes
        << " compressed_bytes=" << report.total_compressed_bytes
        << " ratio=" << format_double(report.total_expansion_ratio) << '\n';
    out << "mish_tables: " << report.tables.size() << '\n';
    for (const Finding& finding : report.findings) {
        out << '[' << severity_name(finding.severity) << "] "
            << finding_code_name(finding.code);
        if (finding.table_index != kInvalidIndex) {
            out << " (table=" << finding.table_index;
            if (finding.chunk_index != kInvalidIndex) {
                out << ",chunk=" << finding.chunk_index;
            }
            out << ')';
        }
        out << '\n';
        out << "    " << finding.message << '\n';
    }
    if (report.findings.empty()) {
        out << "No structural findings; image passes all audits.\n";
    }
    return out.str();
}

std::string report_to_json(const AuditReport& report) {
    std::string json;
    json += "{\n";
    json += "  \"tool\": \"udif_guard\",\n";
    json += "  \"safe\": ";
    json += report.safe ? "true" : "false";
    json += ",\n  \"image_size\": " + std::to_string(report.image_size) + ",\n";
    json += "  \"error_count\": " + std::to_string(report.error_count()) +
            ",\n";
    json += "  \"warning_count\": " +
            std::to_string(report.warning_count()) + ",\n";
    json += "  \"sector_bound\": " + std::to_string(report.sector_bound) +
            ",\n";
    json += "  \"sector_bound_source\": \"";
    json += codec::json_escape(report.sector_bound_source) + "\",\n";
    json += "  \"total_expanded_bytes\": " +
            std::to_string(report.total_expanded_bytes) + ",\n";
    json += "  \"total_compressed_bytes\": " +
            std::to_string(report.total_compressed_bytes) + ",\n";
    json += "  \"total_expansion_ratio\": " +
            format_double(report.total_expansion_ratio) + ",\n";

    json += "  \"koly\": {";
    json += "\"present\": " + std::string(report.trailer_parsed ? "true"
                                                               : "false");
    if (report.trailer_parsed) {
    json += ",\"magic\": \"" + hex32(report.koly.magic) + "\"";
        json += ",\"version\": " + std::to_string(report.koly.version);
        json += ",\"trailer_offset\": " +
                std::to_string(report.koly.trailer_offset);
        json += ",\"data_fork_offset\": " +
                std::to_string(report.koly.data_fork_offset);
        json += ",\"data_fork_length\": " +
                std::to_string(report.koly.data_fork_length);
        json += ",\"xml_offset\": " +
                std::to_string(report.koly.xml_offset);
        json += ",\"xml_length\": " +
                std::to_string(report.koly.xml_length);
        json += ",\"sector_count\": " +
                std::to_string(report.koly.sector_count);
    }
    json += "},\n";

    json += "  \"tables\": [";
    for (std::size_t ti = 0; ti < report.tables.size(); ++ti) {
        const MishTable& table = report.tables[ti];
        if (ti != 0) json += ',';
        json += "\n    {\"index\": " + std::to_string(ti);
        json += ",\"magic\": \"" + hex32(table.magic) + "\"";
        json += ",\"version\": " + std::to_string(table.version);
        json += ",\"first_sector\": " + std::to_string(table.first_sector);
        json += ",\"sector_count\": " + std::to_string(table.sector_count);
        json += ",\"data_start\": " + std::to_string(table.data_start);
        json += ",\"number_of_chunks\": " +
                std::to_string(table.number_of_chunks);
        json += ",\"table_complete\": " +
                std::string(table.table_complete ? "true" : "false");
        json += ",\"end_marker_found\": " +
                std::string(table.end_marker_found ? "true" : "false");
        json += ",\"end_marker_index\": " +
                std::to_string(table.end_marker_index ==
                                       static_cast<std::size_t>(-1)
                                   ? static_cast<std::uint64_t>(-1)
                                   : static_cast<std::uint64_t>(
                                         table.end_marker_index));
        json += ",\"entries\": [";
        for (std::size_t ci = 0; ci < table.entries.size(); ++ci) {
            const ChunkEntry& chunk = table.entries[ci];
            if (ci != 0) json += ',';
            json += "\n      {\"index\": " + std::to_string(ci);
            json += ",\"type\": \"" + chunk_type_name(chunk.type_raw) + "\"";
            json += ",\"type_raw\": " + std::to_string(chunk.type_raw);
            json += ",\"sector_offset\": " +
                    std::to_string(chunk.sector_offset);
            json += ",\"sector_count\": " +
                    std::to_string(chunk.sector_count);
            json += ",\"compressed_offset\": " +
                    std::to_string(chunk.compressed_offset);
            json += ",\"compressed_length\": " +
                    std::to_string(chunk.compressed_length);
            json += ",\"logical_start\": " +
                    std::to_string(chunk.logical_start);
            json += ",\"logical_end\": " + std::to_string(chunk.logical_end);
            json += ",\"expanded_bytes\": " +
                    std::to_string(chunk.expanded_bytes);
            json += ",\"expansion_ratio\": " +
                    format_double(chunk.expansion_ratio);
            json += '}';
        }
        json += "]}";
    }
    if (!report.tables.empty()) json += '\n';
    json += "  ],\n";

    json += "  \"findings\": [";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        if (i != 0) json += ',';
        json += '\n';
        append_finding_json(json, report.findings[i]);
    }
    if (!report.findings.empty()) json += '\n';
    json += "]\n}\n";
    return json;
}

}  // namespace udif_guard
