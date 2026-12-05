#include "lmdb_audit/audit_result.h"

#include <cstdio>
#include <iomanip>
#include <sstream>

namespace lmdb_audit {

std::string Finding::severity_text() const {
    switch (severity) {
        case Severity::Warning: return "WARN";
        case Severity::Info: return "INFO";
        case Severity::Error:
        default: return "ERROR";
    }
}

std::string Finding::to_line() const {
    std::ostringstream out;
    out << '[' << severity_text() << "] " << code
        << " page=" << page
        << " offset=" << offset << " (0x" << std::hex << offset << std::dec << ")";
    if (!message.empty()) out << ": " << message;
    return out.str();
}

namespace {

std::string json_escape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        unsigned char uc = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uc < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", uc);
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
        }
    }
    return out;
}

void append_json_string(std::ostringstream& out, const char* key, const std::string& value,
                        bool comma = true) {
    out << "\"" << key << "\": \"" << json_escape(value) << "\"";
    if (comma) out << ',';
}

}  // namespace

std::string AuditReport::to_text() const {
    std::ostringstream out;
    if (!source_path.empty()) {
        out << "LMDB audit: " << source_path << '\n';
    }
    out << "  layout=" << (stats.meta_layout.empty() ? "unknown" : stats.meta_layout)
        << " psize=" << stats.page_size
        << " active_meta=" << stats.active_meta_page
        << " txnid=" << stats.active_txnid << '\n';
    out << "  roots: FREE_DBI=" << stats.free_root << " MAIN_DBI=" << stats.main_root << '\n';
    out << "  pages_visited=" << stats.pages_visited
        << " (live=" << stats.tree_pages << ", overflow=" << stats.overflow_pages << ")"
        << " slots=" << stats.slots_checked
        << " nodes=" << stats.nodes_checked
        << " subdbs=" << stats.subdb_count << '\n';

    if (findings.empty()) {
        out << "VERDICT: PASS — image is structurally safe to map (0 findings)\n";
        return out.str();
    }

    out << "VERDICT: FAIL — " << stats.error_count << " error(s), "
        << stats.warning_count << " warning(s)\n";
    for (const Finding& finding : findings) {
        out << "  " << finding.to_line() << '\n';
    }
    return out.str();
}

std::string AuditReport::to_json() const {
    std::ostringstream out;
    out << "{\n";
    out << "  \"passed\": " << (passed() ? "true" : "false") << ",\n";
    out << "  \"load_ok\": " << (load_ok ? "true" : "false") << ",\n";
    append_json_string(out, "source_path", source_path);
    out << '\n';
    out << "  \"stats\": {\n";
    out << "    \"file_size\": " << stats.file_size << ",\n";
    out << "    \"page_size\": " << stats.page_size << ",\n";
    append_json_string(out, "meta_layout", stats.meta_layout);
    out << '\n';
    out << "    \"active_meta_page\": " << stats.active_meta_page << ",\n";
    out << "    \"active_txnid\": " << stats.active_txnid << ",\n";
    out << "    \"free_root\": " << stats.free_root << ",\n";
    out << "    \"main_root\": " << stats.main_root << ",\n";
    out << "    \"pages_visited\": " << stats.pages_visited << ",\n";
    out << "    \"tree_pages\": " << stats.tree_pages << ",\n";
    out << "    \"overflow_pages\": " << stats.overflow_pages << ",\n";
    out << "    \"slots_checked\": " << stats.slots_checked << ",\n";
    out << "    \"nodes_checked\": " << stats.nodes_checked << ",\n";
    out << "    \"subdb_count\": " << stats.subdb_count << ",\n";
    out << "    \"error_count\": " << stats.error_count << ",\n";
    out << "    \"warning_count\": " << stats.warning_count << '\n';
    out << "  },\n";
    out << "  \"findings\": [\n";
    for (size_t i = 0; i < findings.size(); ++i) {
        const Finding& f = findings[i];
        out << "    {\"code\": \"" << json_escape(f.code) << "\", "
            << "\"severity\": \"" << f.severity_text() << "\", "
            << "\"page\": " << f.page << ", "
            << "\"offset\": " << f.offset << ", "
            << "\"message\": \"" << json_escape(f.message) << "\"}";
        if (i + 1 < findings.size()) out << ',';
        out << '\n';
    }
    out << "  ]\n}\n";
    return out.str();
}

}  // namespace lmdb_audit
