#include "iso9660scan/iso9660_scan.hpp"

#include "detail.hpp"

#include <fstream>
#include <sstream>

namespace iso9660scan {

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Low: return "LOW";
        case Severity::Medium: return "MEDIUM";
        case Severity::High: return "HIGH";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

std::size_t ScanResult::count_rule(const std::string& rule_id) const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.rule == rule_id) ++count;
    }
    return count;
}

std::size_t ScanResult::count_severity(Severity severity) const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) ++count;
    }
    return count;
}

bool ScanResult::has_rule(const std::string& rule_id) const {
    return first(rule_id) != nullptr;
}

bool ScanResult::has_severity_at_least(Severity minimum) const {
    for (const Finding& finding : findings) {
        if (static_cast<int>(finding.severity) >= static_cast<int>(minimum)) return true;
    }
    return false;
}

const Finding* ScanResult::first(const std::string& rule_id) const {
    for (const Finding& finding : findings) {
        if (finding.rule == rule_id) return &finding;
    }
    return nullptr;
}

bool ScanResult::clean() const {
    return !has_severity_at_least(Severity::Medium);
}

std::string ScanResult::report_text() const {
    std::ostringstream out;
    out << "ISO 9660 / Rock Ridge static scan report\n";
    out << "  library version : " << kLibraryVersion << "\n";
    out << "  image size      : " << image_size << " bytes\n";
    out << "  sector size     : " << sector_size << "\n";
    out << "  ISO 9660 image  : " << (iso9660_detected ? "yes" : "no") << "\n";
    out << "  volume descriptors: " << volume_descriptors
        << " (PVD/SVD parsed: " << volumes.size() << ")\n";
    out << "  coverage        : path-table records=" << path_table_records
        << ", directory records=" << directory_records_parsed
        << ", SUSP entries=" << susp_entries_parsed << "\n";
    out << "                    CE entries=" << ce_entries_found
        << ", CE windows=" << ce_windows_expanded
        << ", NM=" << nm_entries_found
        << ", SL=" << sl_entries_found
        << ", CL=" << cl_entries_found
        << ", PL=" << pl_entries_found
        << ", RE=" << re_entries_found
        << ", directories=" << directories_visited << "\n";

    std::size_t critical = count_severity(Severity::Critical);
    std::size_t high = count_severity(Severity::High);
    std::size_t medium = count_severity(Severity::Medium);
    std::size_t low = count_severity(Severity::Low);
    std::size_t info = count_severity(Severity::Info);
    out << "  findings        : " << findings.size()
        << " (critical=" << critical << ", high=" << high << ", medium=" << medium
        << ", low=" << low << ", info=" << info << ")\n";
    if (truncated_by_budget) {
        out << "  WARNING         : analysis was truncated by a safety budget\n";
    }
    out << "\n";

    for (const Finding& finding : findings) {
        out << "[" << severity_name(finding.severity) << "] " << finding.rule
            << " — " << finding.title << "\n";
        if (!finding.detail.empty()) {
            out << "    " << detail::printable_string(finding.detail, 400) << "\n";
        }
        for (const auto& [key, value] : finding.evidence) {
            out << "    evidence " << key << " = " << value << "\n";
        }
        for (const SourceLocation& location : finding.locations) {
            out << "    at " << location.label;
            if (!location.path.empty()) out << "  path=" << location.path;
            if (location.has_offset) {
                out << "  offset=0x" << detail::to_hex(location.image_offset);
                out << " (" << location.image_offset << ")";
            }
            if (location.has_lba) out << "  LBA=" << location.lba;
            if (location.record_index != 0) out << "  record#" << location.record_index;
            out << "\n";
        }
        out << "\n";
    }
    return out.str();
}

std::string ScanResult::to_json() const {
    std::ostringstream out;
    out << "{\n";
    out << "  \"library\": \"iso9660_scan\",\n";
    out << "  \"version\": \"" << detail::json_escape(kLibraryVersion) << "\",\n";
    out << "  \"image_size\": " << image_size << ",\n";
    out << "  \"sector_size\": " << sector_size << ",\n";
    out << "  \"iso9660_detected\": " << (iso9660_detected ? "true" : "false") << ",\n";
    out << "  \"truncated_by_budget\": " << (truncated_by_budget ? "true" : "false") << ",\n";
    out << "  \"coverage\": {\n";
    out << "    \"volume_descriptors\": " << volume_descriptors << ",\n";
    out << "    \"path_table_records\": " << path_table_records << ",\n";
    out << "    \"directory_records\": " << directory_records_parsed << ",\n";
    out << "    \"susp_entries\": " << susp_entries_parsed << ",\n";
    out << "    \"ce_entries\": " << ce_entries_found << ",\n";
    out << "    \"ce_windows_expanded\": " << ce_windows_expanded << ",\n";
    out << "    \"nm_entries\": " << nm_entries_found << ",\n";
    out << "    \"sl_entries\": " << sl_entries_found << ",\n";
    out << "    \"cl_entries\": " << cl_entries_found << ",\n";
    out << "    \"pl_entries\": " << pl_entries_found << ",\n";
    out << "    \"re_entries\": " << re_entries_found << ",\n";
    out << "    \"directories_visited\": " << directories_visited << "\n";
    out << "  },\n";
    out << "  \"volumes\": [";
    for (std::size_t i = 0; i < volumes.size(); ++i) {
        const VolumeInfo& volume = volumes[i];
        if (i) out << ",";
        out << "\n    {\"type\": " << static_cast<int>(volume.type_code)
            << ", \"lba\": " << volume.lba
            << ", \"volume_id\": \"" << detail::json_escape(volume.volume_id) << "\""
            << ", \"logical_block_size\": " << volume.logical_block_size_le
            << ", \"root_lba\": " << volume.root_lba
            << ", \"root_data_length\": " << volume.root_data_length
            << ", \"endian_consistent\": " << (volume.dual_endian_consistent ? "true" : "false")
            << "}";
    }
    out << (volumes.empty() ? "]" : "\n  ],") << "\n";
    out << "  \"findings\": [\n";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        const Finding& finding = findings[i];
        out << "    {\n";
        out << "      \"rule\": \"" << detail::json_escape(finding.rule) << "\",\n";
        out << "      \"severity\": \"" << severity_name(finding.severity) << "\",\n";
        out << "      \"title\": \"" << detail::json_escape(finding.title) << "\",\n";
        out << "      \"detail\": \"" << detail::json_escape(finding.detail) << "\",\n";
        out << "      \"evidence\": {";
        for (std::size_t e = 0; e < finding.evidence.size(); ++e) {
            if (e) out << ",";
            out << "\"" << detail::json_escape(finding.evidence[e].first) << "\": \""
                << detail::json_escape(finding.evidence[e].second) << "\"";
        }
        out << "},\n";
        out << "      \"locations\": [";
        for (std::size_t l = 0; l < finding.locations.size(); ++l) {
            const SourceLocation& location = finding.locations[l];
            if (l) out << ",";
            out << "\n        {\"label\": \"" << detail::json_escape(location.label) << "\"";
            if (!location.path.empty())
                out << ", \"path\": \"" << detail::json_escape(location.path) << "\"";
            if (location.has_offset) out << ", \"image_offset\": " << location.image_offset;
            if (location.has_lba) out << ", \"lba\": " << location.lba;
            if (location.record_index != 0)
                out << ", \"record_index\": " << location.record_index;
            out << "}";
        }
        out << (finding.locations.empty() ? "]" : "\n      ]") << "\n";
        out << "    }" << (i + 1 == findings.size() ? "\n" : ",\n");
    }
    out << "  ]\n";
    out << "}\n";
    return out.str();
}

ScanResult scan_file(const std::string& path, const ScanOptions& options) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        ScanResult result;
        result.scanned = false;
        Finding finding(rule::kFileReadError, Severity::High,
                         "Cannot open image file for scanning", path);
        result.findings.push_back(std::move(finding));
        return result;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    file.seekg(0, std::ios::beg);
    if (length < 0) {
        ScanResult result;
        result.scanned = false;
        result.findings.emplace_back(rule::kFileReadError, Severity::High,
                                     "Cannot determine image file size", path);
        return result;
    }
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0 && !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        ScanResult result;
        result.scanned = false;
        result.findings.emplace_back(rule::kFileReadError, Severity::High,
                                     "Failed reading image file", path);
        return result;
    }
    return scan_bytes(buffer, options);
}

}  // namespace iso9660scan
