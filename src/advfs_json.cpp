// advfs_json.cpp - structured JSON and human-readable report output.

#include "advfs/advfs.hpp"

#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace advfs {

namespace {

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char ch : value) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned>(ch));
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string quote(const std::string& value) {
    return "\"" + jsonEscape(value) + "\"";
}

std::string hexU64Json(std::uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%016llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

// Minimal streaming JSON writer with comma tracking per container.
class JsonWriter {
public:
    explicit JsonWriter(int indent) : pretty_(indent > 0), indent_width_(indent > 0 ? indent : 0) {}

    std::string take() { return std::move(out_); }

    void beginObject() {
        out_.push_back('{');
        stacks_.push_back(true);
        ++depth_;
    }

    void endObject() {
        const bool had_members = !stacks_.back();
        --depth_;
        stacks_.pop_back();
        if (pretty_ && had_members) {
            out_.push_back('\n');
            out_ += padding();
        }
        out_.push_back('}');
    }

    void beginArray() {
        out_.push_back('[');
        stacks_.push_back(true);
        ++depth_;
    }

    void endArray() {
        const bool had_members = !stacks_.back();
        --depth_;
        stacks_.pop_back();
        if (pretty_ && had_members) {
            out_.push_back('\n');
            out_ += padding();
        }
        out_.push_back(']');
    }

    // Start an object that is itself an element of the current array.
    void beginElementObject() {
        memberStart();
        beginObject();
    }

    void key(const std::string& name) {
        memberStart();
        out_ += quote(name);
        out_ += pretty_ ? ": " : ":";
    }

    void stringValue(const std::string& value) { out_ += quote(value); }
    void numberValue(std::uint64_t value) { out_ += std::to_string(value); }
    void signedValue(std::int64_t value) { out_ += std::to_string(value); }
    void boolValue(bool value) { out_ += value ? "true" : "false"; }
    void nullValue() { out_ += "null"; }

    void keyString(const std::string& field, const std::string& value) {
        key(field);
        stringValue(value);
    }
    void keyNumber(const std::string& field, std::uint64_t value) {
        key(field);
        numberValue(value);
    }
    void keySigned(const std::string& field, std::int64_t value) {
        key(field);
        signedValue(value);
    }
    void keyBool(const std::string& field, bool value) {
        key(field);
        boolValue(value);
    }
    void keyNull(const std::string& field) {
        key(field);
        nullValue();
    }

    // Array element that is a scalar.
    void elementString(const std::string& value) { memberStart(); stringValue(value); }
    void elementNumber(std::uint64_t value) { memberStart(); numberValue(value); }
    void elementBool(bool value) { memberStart(); boolValue(value); }

private:
    std::string padding() const {
        return std::string(static_cast<std::size_t>(depth_) * indent_width_, ' ');
    }

    void memberStart() {
        if (!stacks_.back()) out_.push_back(',');
        if (pretty_) out_.push_back('\n');
        if (pretty_) out_ += padding();
        stacks_.back() = false;
    }

    std::string out_;
    bool pretty_;
    int indent_width_;
    int depth_ = 0;
    std::vector<bool> stacks_;
};

void writeLocation(JsonWriter& json, const SourceLocation& loc) {
    json.key("location");
    json.beginObject();
    json.keyString("table", tableKindName(loc.table));
    json.keyNumber("page", loc.page);
    json.keySigned("slot", loc.slot);
    json.keyNumber("mcid", loc.mcid);
    json.keyString("mcid_hex", hexU64Json(loc.mcid));
    json.keySigned("record_index", loc.record_index);
    json.keyNumber("record_type", loc.record_type);
    json.keyBool("has_block", loc.has_block);
    json.keyNumber("block", loc.block);
    json.endObject();
}

void writeFinding(JsonWriter& json, const Finding& finding) {
    json.beginElementObject();
    json.keyString("code", finding.code_name);
    json.keyString("severity", severityName(finding.severity));
    json.keyString("message", finding.message);
    writeLocation(json, finding.location);

    json.key("details");
    json.beginObject();
    for (const FindingDetail& detail : finding.details) {
        if (detail.is_number) {
            json.keyNumber(detail.key, detail.number);
        } else {
            json.keyString(detail.key, detail.text);
        }
    }
    json.endObject();
    json.endObject();
}

void writeExtent(JsonWriter& json, const ExtentInfo& extent) {
    json.beginElementObject();
    json.keyNumber("table", extent.table);
    json.keyString("table_name", tableKindName(static_cast<TableKind>(extent.table)));
    json.keyNumber("page", extent.page);
    json.keyNumber("slot", extent.slot);
    json.keyNumber("mcid", extent.mcid);
    json.keyString("mcid_hex", hexU64Json(extent.mcid));
    json.keyNumber("record_index", extent.record_index);
    json.keyNumber("record_type", extent.record_type);
    json.keyString("record_type_name",
                   extent.record_type == layout::kBsTypeAttr       ? "BSR_ATTR" :
                   extent.record_type == layout::kBsTypeXtnts     ? "BSR_XTNTS" :
                   extent.record_type == layout::kBsTypeXtraXtnts ? "BSR_XTRA_XTNTS" :
                   extent.record_type == layout::kBsTypeShadowXtnts ? "BSR_SHADOW_XTNTS"
                                                                    : "UNKNOWN");
    json.keyNumber("logical_page", extent.logical_page);
    json.keyNumber("vd_blk", extent.vd_blk);
    json.keyString("vd_blk_hex", hexU64Json(extent.vd_blk));
    json.keyNumber("block_len", extent.block_len);
    json.keyNumber("physical_end", extent.vd_blk + extent.block_len);
    json.endObject();
}

} // namespace

std::string ScanResult::toJson(int indent) const {
    JsonWriter json(indent <= 0 ? 0 : indent);

    std::map<std::string, std::size_t> code_counts;
    std::size_t severity_counts[4] = {0, 0, 0, 0};
    for (const Finding& finding : findings) {
        ++code_counts[finding.code_name];
        severity_counts[static_cast<int>(finding.severity)]++;
    }

    json.beginObject();
    json.keyString("tool", "advfs-static-scanner");
    json.keyString("schema_version", "1.0");
    json.keyBool("ok", ok);
    json.keyString("error", error);

    json.key("summary");
    json.beginObject();
    json.keyNumber("finding_count", findings.size());
    json.keyNumber("critical", severity_counts[static_cast<int>(Severity::Critical)]);
    json.keyNumber("error", severity_counts[static_cast<int>(Severity::Error)]);
    json.keyNumber("warning", severity_counts[static_cast<int>(Severity::Warning)]);
    json.keyNumber("info", severity_counts[static_cast<int>(Severity::Info)]);
    json.key("codes");
    json.beginObject();
    for (const auto& entry : code_counts) {
        json.keyNumber(entry.first, static_cast<std::uint64_t>(entry.second));
    }
    json.endObject();
    json.endObject();

    json.key("stats");
    json.beginObject();
    json.keyNumber("image_bytes", stats.image_bytes);
    json.keyNumber("page_size", stats.page_size);
    json.keyNumber("block_size", stats.block_size);
    json.keyNumber("volume_blocks", stats.volume_blocks);
    json.keyNumber("rbmt_pages", stats.rbmt_pages);
    json.keyNumber("bmt_pages", stats.bmt_pages);
    json.keyNumber("sbm_pages", stats.sbm_pages);
    json.keyNumber("mcells_decoded", stats.mcells_decoded);
    json.keyNumber("records_decoded", stats.records_decoded);
    json.keyNumber("bit_files", stats.bit_files);
    json.endObject();

    json.key("findings");
    json.beginArray();
    for (const Finding& finding : findings) writeFinding(json, finding);
    json.endArray();

    json.key("bit_files");
    json.beginArray();
    for (const BitFileInfo& file : bit_files) {
        json.beginElementObject();
        json.keyNumber("bf_id", file.bf_id);
        json.keyString("label", file.label);
        json.keyBool("active", file.active);
        json.keyBool("synthetic", file.synthetic);
        json.keyNumber("primary_mcid", file.primary_mcid);
        json.keyString("primary_mcid_hex", hexU64Json(file.primary_mcid));
        json.key("extents");
        json.beginArray();
        for (const ExtentInfo& extent : file.extents) writeExtent(json, extent);
        json.endArray();
        json.endObject();
    }
    json.endArray();

    json.key("sbm_pages");
    json.beginArray();
    for (const SbmPageInfo& page : sbm_pages) {
        json.beginElementObject();
        json.keyNumber("page_index", page.page_index);
        json.keyNumber("stored_xor", page.stored_xor);
        json.keyString("stored_xor_hex", hexU64Json(page.stored_xor));
        json.keyNumber("computed_xor", page.computed_xor);
        json.keyString("computed_xor_hex", hexU64Json(page.computed_xor));
        json.keyBool("xor_ok", page.xor_ok);
        json.keyNumber("bit_count", page.bit_count);
        json.keyNumber("bitmap_bytes", page.bitmap_bytes);
        json.endObject();
    }
    json.endArray();

    json.endObject();
    return json.take();
}

std::string ScanResult::toText() const {
    std::ostringstream out;
    out << "AdvFS raw-byte static scan\n";
    out << "==========================\n";
    if (!ok) {
        out << "FATAL: " << error << "\n";
    }
    out << "image_bytes=" << stats.image_bytes
        << " page_size=" << stats.page_size
        << " block_size=" << stats.block_size
        << " volume_blocks=" << stats.volume_blocks << "\n";
    out << "pages: RBMT=" << stats.rbmt_pages
        << " BMT=" << stats.bmt_pages
        << " SBM=" << stats.sbm_pages
        << " mcells=" << stats.mcells_decoded
        << " records=" << stats.records_decoded
        << " bit_files=" << stats.bit_files << "\n";
    out << "findings: " << findings.size() << "\n\n";

    for (const Finding& finding : findings) {
        const SourceLocation& loc = finding.location;
        out << "[" << severityName(finding.severity) << "] " << finding.code_name << "\n";
        out << "  " << finding.message << "\n";
        out << "  location: " << tableKindName(loc.table) << " page=" << loc.page;
        if (loc.slot >= 0) out << " slot=" << loc.slot << " mcid="
                               << hexU64Json(loc.mcid);
        if (loc.record_index >= 0) out << " record=" << loc.record_index
                                        << " type=" << loc.record_type;
        out << "\n";
        for (const FindingDetail& detail : finding.details) {
            out << "    - " << detail.key << "=";
            if (detail.is_number) {
                out << detail.number;
            } else {
                out << detail.text;
            }
            out << "\n";
        }
        out << "\n";
    }

    if (!bit_files.empty()) {
        out << "Decoded bit files\n";
        out << "-----------------\n";
        for (const BitFileInfo& file : bit_files) {
            out << "bf=" << file.bf_id << " (" << file.label << ") active="
                << (file.active ? "yes" : "no") << " extents=" << file.extents.size()
                << "\n";
            for (const ExtentInfo& extent : file.extents) {
                const char* type_name =
                    extent.record_type == layout::kBsTypeAttr        ? "BSR_ATTR" :
                    extent.record_type == layout::kBsTypeXtnts      ? "BSR_XTNTS" :
                    extent.record_type == layout::kBsTypeXtraXtnts   ? "BSR_XTRA_XTNTS" :
                    extent.record_type == layout::kBsTypeShadowXtnts ? "BSR_SHADOW_XTNTS"
                                                                     : "UNKNOWN";
                out << "  [" << type_name << "] "
                    << tableKindName(static_cast<TableKind>(extent.table))
                    << " p" << extent.page << " s" << extent.slot
                    << " rec" << extent.record_index
                    << " logicalPg=" << extent.logical_page
                    << " vdBlk=" << extent.vd_blk
                    << " len=" << extent.block_len << "\n";
            }
        }
    }
    return out.str();
}

} // namespace advfs
