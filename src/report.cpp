#include "btrfs_guard/btrfs_guard.hpp"

#include <iomanip>
#include <sstream>
#include <string>

namespace btrfs_guard {

std::string Finding::toText() const {
    std::ostringstream output;
    output << '[' << code << "] (" << stage << ") " << message;
    if (offset != 0) {
        output << " @0x" << std::hex << offset;
    }
    return output.str();
}

namespace {

std::string jsonEscape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (const char ch : value) {
        switch (ch) {
        case '"':
            escaped += "\\\"";
            break;
        case '\\':
            escaped += "\\\\";
            break;
        case '\b':
            escaped += "\\b";
            break;
        case '\f':
            escaped += "\\f";
            break;
        case '\n':
            escaped += "\\n";
            break;
        case '\r':
            escaped += "\\r";
            break;
        case '\t':
            escaped += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20U) {
                std::ostringstream hex;
                hex << "\\u" << std::hex << std::setw(4)
                    << std::setfill('0')
                    << static_cast<unsigned>(
                           static_cast<unsigned char>(ch));
                escaped += hex.str();
            } else {
                escaped.push_back(ch);
            }
            break;
        }
    }
    return escaped;
}

} // namespace

std::string Report::renderText(const std::string& image_path) const {
    std::ostringstream output;
    if (!image_path.empty()) {
        output << "Image: " << image_path << '\n';
    }
    output << "Verdict: " << (accepted ? "ACCEPTED" : "REJECTED") << '\n';
    output << "image_bytes=" << stats.image_bytes
           << " csum_type=" << stats.csum_type
           << " nodesize=" << stats.nodesize
           << " sectorsize=" << stats.sectorsize << '\n';
    output << "chunks(sys_entries=" << stats.sys_chunk_entries
           << ",tree_items=" << stats.chunk_items_loaded
           << ",map_entries=" << stats.chunk_mappings << ") ";
    output << "nodes=" << stats.nodes_visited
           << " (leaf=" << stats.leaf_nodes
           << ",internal=" << stats.internal_nodes << ") ";
    output << "leaf_items=" << stats.leaf_items_checked
           << " key_pointers=" << stats.key_pointers_checked
           << " max_level=" << stats.highest_level << '\n';

    if (findings.empty()) {
        output << "All Btrfs safety checks passed.\n";
    } else {
        output << "Findings (" << findings.size() << "):\n";
        for (const Finding& finding : findings) {
            output << "  - " << finding.toText() << '\n';
        }
    }
    return output.str();
}

std::string Report::renderJson(const std::string& image_path) const {
    std::ostringstream output;
    output << '{';
    if (!image_path.empty()) {
        output << "\"image\":\"" << jsonEscape(image_path) << "\",";
    }
    output << "\"accepted\":" << (accepted ? "true" : "false") << ',';
    output << "\"stats\":{"
           << "\"image_bytes\":" << stats.image_bytes << ','
           << "\"sectorsize\":" << stats.sectorsize << ','
           << "\"nodesize\":" << stats.nodesize << ','
           << "\"csum_type\":" << stats.csum_type << ','
           << "\"sys_chunk_array_size\":" << stats.sys_chunk_array_size
           << ','
           << "\"sys_chunk_entries\":" << stats.sys_chunk_entries << ','
           << "\"chunk_items_loaded\":" << stats.chunk_items_loaded << ','
           << "\"chunk_mappings\":" << stats.chunk_mappings << ','
           << "\"nodes_visited\":" << stats.nodes_visited << ','
           << "\"leaf_nodes\":" << stats.leaf_nodes << ','
           << "\"internal_nodes\":" << stats.internal_nodes << ','
           << "\"leaf_items_checked\":" << stats.leaf_items_checked << ','
           << "\"key_pointers_checked\":" << stats.key_pointers_checked << ','
           << "\"highest_level\":" << stats.highest_level << "},";
    output << "\"findings\":[";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        const Finding& finding = findings[i];
        output << '{'
               << "\"code\":\"" << jsonEscape(finding.code) << "\","
               << "\"stage\":\"" << jsonEscape(finding.stage) << "\","
               << "\"message\":\"" << jsonEscape(finding.message) << "\","
               << "\"offset\":" << finding.offset << '}';
    }
    output << "]}";
    return output.str();
}

} // namespace btrfs_guard
