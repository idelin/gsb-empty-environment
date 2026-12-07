// JSON serialization for omf386::ScanReport (hand-rolled, no dependencies).
#include "omf386/omf.hpp"

#include <cstdio>
#include <sstream>
#include <string>
#include <cstddef>

namespace omf386 {

namespace {

void append_json_escaped(std::string& out, const std::string& value) {
    out.push_back('"');
    for (char c : value) {
        auto uc = static_cast<unsigned char>(c);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uc < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", uc);
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    out.push_back('"');
}

std::string hex_byte(std::uint8_t value) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "\"0x%02X\"", static_cast<unsigned>(value));
    return buf;
}

void append_details(std::string& out, const std::map<std::string, std::string>& details) {
    out += "\"details\":{";
    bool first = true;
    for (const auto& [key, value] : details) {
        if (!first) out.push_back(',');
        first = false;
        append_json_escaped(out, key);
        out.push_back(':');
        append_json_escaped(out, value);
    }
    out.push_back('}');
}

}  // namespace

std::string report_to_json(const ScanReport& r) {
    std::string j;
    j.reserve(4096);
    j += "{\n";
    j += "  \"schema\": \"omf386-scan/1\",\n";
    j += "  \"source\": ";
    append_json_escaped(j, r.source_name.empty() ? "<bytes>" : r.source_name);
    j += ",\n  \"io_error\": ";
    append_json_escaped(j, r.io_error);
    j += ",\n  \"total_bytes\": " + std::to_string(r.total_bytes) + ",\n";
    j += "  \"record_count\": " + std::to_string(r.record_count) + ",\n";
    j += "  \"trailing_bytes\": " + std::to_string(r.trailing_bytes) + ",\n";

    std::size_t n_crit = 0, n_err = 0, n_warn = 0, n_info = 0;
    for (const Finding& f : r.findings) {
        switch (f.severity) {
            case Severity::Critical: ++n_crit; break;
            case Severity::Error: ++n_err; break;
            case Severity::Warning: ++n_warn; break;
            case Severity::Info: ++n_info; break;
        }
    }
    j += "  \"status\": \"";
    j += r.clean() ? "clean" : (n_crit > 0 ? "vulnerable_critical" : "vulnerable");
    j += "\",\n  \"summary\": {\"critical\": " + std::to_string(n_crit) +
         ", \"error\": " + std::to_string(n_err) +
         ", \"warning\": " + std::to_string(n_warn) +
         ", \"info\": " + std::to_string(n_info);
    j += ", \"findings\": " + std::to_string(r.findings.size()) + "},\n";

    // Structured vulnerability list.
    j += "  \"findings\": [";
    for (std::size_t i = 0; i < r.findings.size(); ++i) {
        const Finding& f = r.findings[i];
        if (i) j.push_back(',');
        j += "\n    {";
        j += "\"code\": ";
        append_json_escaped(j, f.code_name);
        j += ", \"severity\": \"" + std::string(severity_name(f.severity)) + "\"";
        j += ", \"message\": ";
        append_json_escaped(j, f.message);
        j += ", \"record_index\": " + std::to_string(f.record_index);
        j += ", \"file_offset\": " + std::to_string(f.file_offset);
        j += ", \"record_type\": ";
        if (f.record_type < 0) j += "null";
        else j += hex_byte(static_cast<std::uint8_t>(f.record_type));
        j += ", ";
        append_details(j, f.details);
        j += "}";
    }
    if (!r.findings.empty()) j += "\n  ";
    j += "],\n";

    // Maintained tables.
    j += "  \"tables\": {\n";

    j += "    \"lnames\": [";
    for (std::size_t i = 0; i < r.names.size(); ++i) {
        const NameEntry& n = r.names[i];
        if (i) j.push_back(',');
        j += "\n      {\"index\": " + std::to_string(n.index) +
             ", \"record\": " + std::to_string(n.record_index) +
             ", \"name\": ";
        append_json_escaped(j, n.name);
        j += "}";
    }
    if (!r.names.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"segments\": [";
    for (std::size_t i = 0; i < r.segments.size(); ++i) {
        const SegmentDef& s = r.segments[i];
        if (i) j.push_back(',');
        j += "\n      {\"index\": " + std::to_string(s.index) +
             ", \"record\": " + std::to_string(s.record_index) +
             ", \"type\": " + hex_byte(s.record_type) +
             ", \"acbp\": " + hex_byte(s.acbp) +
             ", \"alignment\": " + std::to_string(s.alignment) +
             ", \"combine\": " + std::to_string(s.combine) +
             ", \"big\": " + std::string(s.big ? "true" : "false") +
             ", \"use32\": " + std::string(s.use32 ? "true" : "false") +
             ", \"length\": " + std::to_string(s.length) +
             ", \"name_index\": " + std::to_string(s.name_index) +
             ", \"class_index\": " + std::to_string(s.class_index) +
             ", \"name\": ";
        append_json_escaped(j, s.name);
        j += ", \"class\": ";
        append_json_escaped(j, s.class_name);
        j += "}";
    }
    if (!r.segments.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"groups\": [";
    for (std::size_t i = 0; i < r.groups.size(); ++i) {
        const GroupDef& g = r.groups[i];
        if (i) j.push_back(',');
        j += "\n      {\"index\": " + std::to_string(g.index) +
             ", \"record\": " + std::to_string(g.record_index) +
             ", \"name_index\": " + std::to_string(g.name_index) +
             ", \"name\": ";
        append_json_escaped(j, g.name);
        j += ", \"members\": [";
        for (std::size_t k = 0; k < g.segment_indices.size(); ++k) {
            if (k) j += ", ";
            j += std::to_string(g.segment_indices[k]);
        }
        j += "]}";
    }
    if (!r.groups.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"externals\": [";
    for (std::size_t i = 0; i < r.externals.size(); ++i) {
        const ExternalSymbol& e = r.externals[i];
        if (i) j.push_back(',');
        j += "\n      {\"index\": " + std::to_string(e.index) +
             ", \"record\": " + std::to_string(e.record_index) +
             ", \"type\": " + hex_byte(e.record_type) +
             ", \"name\": ";
        append_json_escaped(j, e.name);
        j += "}";
    }
    if (!r.externals.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"publics\": [";
    for (std::size_t i = 0; i < r.publics.size(); ++i) {
        const PublicDef& p = r.publics[i];
        if (i) j.push_back(',');
        j += "\n      {\"record\": " + std::to_string(p.record_index) +
             ", \"type\": " + hex_byte(p.record_type) +
             ", \"base_group\": " + std::to_string(p.base_group_index) +
             ", \"base_segment\": " + std::to_string(p.base_segment_index) +
             ", \"base_offset\": " + std::to_string(p.base_offset) +
             ", \"symbols\": [";
        for (std::size_t k = 0; k < p.symbols.size(); ++k) {
            const PublicSymbol& s = p.symbols[k];
            if (k) j += ",";
            j += "\n        {\"name\": ";
            append_json_escaped(j, s.name);
            j += ", \"offset\": " + std::to_string(s.offset) +
                 ", \"segment\": " + std::to_string(s.segment_index) +
                 ", \"type_index\": " + std::to_string(s.type_index) + "}";
        }
        if (!p.symbols.empty()) j += "\n      ";
        j += "]}";
    }
    if (!r.publics.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"writes\": [";
    for (std::size_t i = 0; i < r.writes.size(); ++i) {
        const DataWrite& w = r.writes[i];
        if (i) j.push_back(',');
        j += "\n      {\"record\": " + std::to_string(w.record_index) +
             ", \"type\": " + hex_byte(w.record_type) +
             ", \"lidata\": " + std::string(w.is_lidata ? "true" : "false") +
             ", \"segment\": " + std::to_string(w.segment_index) +
             ", \"offset\": " + std::to_string(w.offset) +
             ", \"length\": " + std::to_string(w.length) +
             ", \"end\": " + std::to_string(w.end) + "}";
    }
    if (!r.writes.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"patches\": [";
    for (std::size_t i = 0; i < r.patches.size(); ++i) {
        const PatchInterval& p = r.patches[i];
        if (i) j.push_back(',');
        j += "\n      {\"fixupp_record\": " + std::to_string(p.fixupp_record_index) +
             ", \"subrecord\": " + std::to_string(p.subrecord_index) +
             ", \"data_record\": " + std::to_string(p.data_record_index) +
             ", \"loc_type\": " + std::to_string(p.loc_type) +
             ", \"mode\": " + std::to_string(p.mode) +
             ", \"offset\": " + std::to_string(p.location_offset) +
             ", \"width\": " + std::to_string(p.width) +
             ", \"end\": " + std::to_string(p.end) +
             ", \"target_thread\": " + std::string(p.via_target_thread ? "true" : "false") +
             ", \"frame_thread\": " + std::string(p.via_frame_thread ? "true" : "false") +
             ", \"target_method\": " + std::to_string(p.target_method) +
             ", \"frame_method\": " + std::to_string(p.frame_method) +
             ", \"target_index\": " + std::to_string(p.target_index) +
             ", \"frame_index\": " + std::to_string(p.frame_index) + "}";
    }
    if (!r.patches.empty()) j += "\n    ";
    j += "],\n";

    j += "    \"threads\": {\"target\": [";
    for (int slot = 0; slot < 4; ++slot) {
        const ThreadSlotDef& t = r.threads[0][slot];
        if (slot) j.push_back(',');
        j += "{\"slot\": " + std::to_string(slot) +
             ", \"defined\": " + std::string(t.defined ? "true" : "false") +
             ", \"method\": " + std::to_string(t.method) +
             ", \"index\": " + std::to_string(t.index) +
             ", \"record\": " + std::to_string(t.record_index) + "}";
    }
    j += "], \"frame\": [";
    for (int slot = 0; slot < 4; ++slot) {
        const ThreadSlotDef& t = r.threads[1][slot];
        if (slot) j.push_back(',');
        j += "{\"slot\": " + std::to_string(slot) +
             ", \"defined\": " + std::string(t.defined ? "true" : "false") +
             ", \"method\": " + std::to_string(t.method) +
             ", \"index\": " + std::to_string(t.index) +
             ", \"record\": " + std::to_string(t.record_index) + "}";
    }
    j += "]}\n  }\n}\n";
    return j;
}

std::string ScanReport::to_json() const { return report_to_json(*this); }

}  // namespace omf386
