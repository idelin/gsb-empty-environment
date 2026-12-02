// SPDX-License-Identifier: MIT
//
// xfsguard_check - command-line wrapper around the xfsguard library.
// Exit codes: 0 = image accepted (no errors), 1 = metadata violations found,
// 2 = usage / file access error.

#include "xfsguard/xfsguard.hpp"

#include <cstdio>
#include <cstdint>
#include <iostream>
#include <string>

namespace {

std::string escapeJson(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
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

void printText(const std::string& path, const xfsguard::Report& report) {
    const auto& stats = report.stats;
    std::cout << "xfsguard " << xfsguard::libraryVersion() << "\n";
    std::cout << "image: " << path << " (" << stats.imageBytes
              << " bytes)\n";
    if (stats.blockSize != 0) {
        std::cout << "geometry: block=" << stats.blockSize
                  << " inode=" << stats.inodeSize
                  << " agBlocks=" << stats.agBlocks
                  << " agCount=" << stats.agCount << "\n";
        std::cout << "AG headers scanned: " << stats.agsScanned
                  << " (AGF CRC ok=" << stats.agfCrcOk
                  << ", AGI CRC ok=" << stats.agiCrcOk << ")\n";
        std::cout << "inodes parsed: " << stats.inodesParsed
                  << ", extent records: " << stats.extentRecords
                  << ", INOBT records: " << stats.inobtRecords
                  << ", btree blocks: " << stats.btreeBlocksVisited << "\n";
    }
    std::cout << "physical conflicts: " << report.conflicts.size() << "\n";

    for (const xfsguard::Issue& issue : report.issues) {
        std::cout << "["
                  << (issue.severity == xfsguard::Severity::Error ? "ERROR"
                                                                   : "WARN ")
                  << "] " << issue.codeName;
        if (issue.agno != UINT32_MAX) {
            std::cout << " ag" << issue.agno;
            if (issue.agbno != UINT32_MAX) {
                std::cout << ":b" << issue.agbno;
            }
        }
        std::cout << " - " << issue.message << "\n";
    }

    std::cout << report.summary() << "\n";
    std::cout << (report.clean
                      ? "ADMISSION DECISION: ACCEPT\n"
                      : "ADMISSION DECISION: REJECT\n");
}

void printJson(const std::string& path, const xfsguard::Report& report) {
    std::cout << "{\n";
    std::cout << "  \"tool\": \"xfsguard\",\n";
    std::cout << "  \"image\": \"" << escapeJson(path) << "\",\n";
    std::cout << "  \"clean\": " << (report.clean ? "true" : "false")
              << ",\n";
    std::cout << "  \"fatal\": " << (report.fatal ? "true" : "false")
              << ",\n";
    std::cout << "  \"error_count\": " << report.errorCount() << ",\n";
    std::cout << "  \"warning_count\": " << report.warningCount() << ",\n";
    std::cout << "  \"issues\": [\n";
    for (size_t i = 0; i < report.issues.size(); ++i) {
        const xfsguard::Issue& issue = report.issues[i];
        std::cout << "    {\"code\": \"" << issue.codeName
                  << "\", \"severity\": \""
                  << (issue.severity == xfsguard::Severity::Error ? "error"
                                                                 : "warning")
                  << "\", \"message\": \"" << escapeJson(issue.message)
                  << "\"}";
        if (i + 1 < report.issues.size()) std::cout << ",";
        std::cout << "\n";
    }
    std::cout << "  ],\n";
    std::cout << "  \"conflicts\": " << report.conflicts.size() << "\n";
    std::cout << "}\n";
}

} // namespace

int main(int argc, char** argv) {
    bool json = false;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json") {
            json = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "usage: xfsguard_check [--json] <xfs-v5-image>\n";
            return 0;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::cerr << "xfsguard_check: unexpected argument: " << arg
                      << "\n";
            return 2;
        }
    }
    if (path.empty()) {
        std::cerr << "xfsguard_check: missing image path\n"
                  << "usage: xfsguard_check [--json] <xfs-v5-image>\n";
        return 2;
    }

    const xfsguard::Report report = xfsguard::scanFile(path);
    if (report.fatal && report.issues.size() == 1 &&
        report.issues[0].code == xfsguard::IssueCode::ImageTooSmall &&
        report.issues[0].message.rfind("cannot open", 0) == 0) {
        std::cerr << "xfsguard_check: " << report.issues[0].message << "\n";
        return 2;
    }

    if (json) {
        printJson(path, report);
    } else {
        printText(path, report);
    }
    return report.clean ? 0 : 1;
}
