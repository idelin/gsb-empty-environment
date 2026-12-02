// ufs2_audit command-line admission gate.
//
// Usage: ufs2_audit <raw-ufs2-slice.img> [--json]
// Exit codes:
//   0  audit completed and the image is admitted (no Error/Critical)
//   2  usage or image read failure
//   3  audit completed but the image failed integrity/boundary checks

#include "ufs2_audit/ufs2_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

using namespace ufs2audit;

namespace {

void printUsage(std::ostream& out) {
    out << "Usage: ufs2_audit <raw-ufs2-slice.img> [--json]\n"
           "Audit a raw UFS2 disk slice for structural integrity and pointer "
           "boundary violations.\n"
           "Exit: 0=admitted, 3=rejected by audit, 2=usage/IO error.\n";
}

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned char>(ch));
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
        }
    }
    return out;
}

std::string toJson(const AuditReport& report) {
    std::ostringstream out;
    out << "{\n";
    out << "  \"admitted\": " << (report.admitted ? "true" : "false") << ",\n";
    out << "  \"structurally_valid\": "
        << (report.structurally_valid ? "true" : "false") << ",\n";
    out << "  \"active_inodes_scanned\": " << report.active_inodes_scanned << ",\n";
    out << "  \"inodes_total\": " << report.inodes_total << ",\n";
    out << "  \"pointer_slots_walked\": " << report.pointer_slots_walked << ",\n";
    out << "  \"distinct_referenced_blocks\": " << report.referenced_blocks << ",\n";
    out << "  \"superblock\": {\n";
    out << "    \"found\": " << (report.sb.found ? "true" : "false") << ",\n";
    out << "    \"byte_offset\": " << report.sb.sb_byte_offset << ",\n";
    out << "    \"byte_order\": \""
        << (report.sb.byte_order > 0 ? "little" :
            report.sb.byte_order < 0 ? "big" : "unknown") << "\",\n";
    out << "    \"magic\": \"0x" << std::hex << report.sb.magic << std::dec
        << "\",\n";
    out << "    \"fs_fsize\": " << report.sb.fs_fsize << ",\n";
    out << "    \"fs_bsize\": " << report.sb.fs_bsize << ",\n";
    out << "    \"frags_per_block\": " << report.sb.frags_per_block << ",\n";
    out << "    \"fs_ncg\": " << report.sb.fs_ncg << ",\n";
    out << "    \"fs_ipg\": " << report.sb.fs_ipg << ",\n";
    out << "    \"fs_fpg\": " << report.sb.fs_fpg << ",\n";
    out << "    \"fs_size_fragments\": " << report.sb.fs_size << ",\n";
    out << "    \"ckhash_stored\": " << report.sb.fs_ckhash_stored << ",\n";
    out << "    \"ckhash_computed\": " << report.sb.fs_ckhash_computed << ",\n";
    out << "    \"crc_ok\": " << (report.sb.crc_ok ? "true" : "false") << "\n";
    out << "  },\n";
    out << "  \"findings\": [\n";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const Finding& finding = report.findings[i];
        out << "    {\"code\": \"" << findingCodeName(finding.code)
            << "\", \"severity\": \"" << severityName(finding.severity)
            << "\", \"message\": \"" << jsonEscape(finding.message)
            << "\", \"block\": " << finding.block
            << ", \"inode\": " << finding.inode
            << ", \"cg\": " << finding.cg
            << ", \"byte_offset\": " << finding.byte_offset << "}";
        if (i + 1 < report.findings.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
    return out.str();
}

} // namespace

int main(int argc, char** argv) {
    std::string imagePath;
    bool jsonOutput = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(std::cout);
            return 0;
        }
        if (arg == "--json") {
            jsonOutput = true;
            continue;
        }
        if (arg.rfind("--", 0) == 0) {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage(std::cerr);
            return 2;
        }
        if (!imagePath.empty()) {
            std::cerr << "Unexpected extra argument: " << arg << "\n";
            printUsage(std::cerr);
            return 2;
        }
        imagePath = arg;
    }

    if (imagePath.empty()) {
        printUsage(std::cerr);
        return 2;
    }

    AuditReport report = auditFile(imagePath);
    if (jsonOutput) {
        std::cout << toJson(report);
    } else {
        std::cout << report.text();
    }

    for (const Finding& finding : report.findings) {
        if (finding.code == FindingCode::ImageReadFailed) {
            return 2;
        }
    }
    return report.admitted ? 0 : 3;
}
