// bfs_scan.cpp - Command-line front-end for the embeddable BFS detector.
//
// Usage:
//   bfs_scan [--json] <image-file>
//   bfs_scan --list-codes
//
// Exit codes: 0 = image clean (safe to admit); 1 = blocking findings;
//             2 = usage / file I/O error.
#include "bfsdetect/bfs_detect.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string readFile(const std::string& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ok = false;
        return {};
    }
    in.seekg(0, std::ios::end);
    const std::streamoff length = in.tellg();
    if (length < 0) {
        ok = false;
        return {};
    }
    in.seekg(0, std::ios::beg);
    std::string buffer(static_cast<std::size_t>(length), '\0');
    if (!in.read(buffer.data(), static_cast<std::streamsize>(length))) {
        ok = false;
        return {};
    }
    ok = true;
    return buffer;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                                  static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

void printJson(const bfsdetect::Report& report) {
    std::cout << "{\"clean\":" << (report.clean() ? "true" : "false")
              << ",\"finding_count\":" << report.findings.size() << ",\"findings\":[";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const bfsdetect::Finding& f = report.findings[i];
        if (i) std::cout << ',';
        std::cout << '{'
                  << "\"code\":\"" << jsonEscape(f.codeName) << "\","
                  << "\"message\":\"" << jsonEscape(f.message) << "\","
                  << "\"offset\":" << f.offset << ','
                  << "\"block\":" << f.block << ','
                  << "\"inode\":" << f.inode << ','
                  << "\"path\":\"" << bfsdetect::runPathName(f.path) << "\","
                  << "\"inode_other\":" << f.inodeOther << ','
                  << "\"path_other\":\"" << bfsdetect::runPathName(f.pathOther) << "\","
                  << "\"depth\":" << f.depth << '}';
    }
    std::cout << "]}\n";
}

void listCodes() {
    const bfsdetect::Code codes[] = {
        bfsdetect::Code::InputTooShort, bfsdetect::Code::SuperblockMagic,
        bfsdetect::Code::InvalidBlockSize, bfsdetect::Code::InvalidInodeSize,
        bfsdetect::Code::GeometryOverflow, bfsdetect::Code::GeometryInconsistent,
        bfsdetect::Code::InodeMagic, bfsdetect::Code::InodeTruncated,
        bfsdetect::Code::RunLengthZero, bfsdetect::Code::RunAgOutOfRange,
        bfsdetect::Code::RunAgExtentOverflow, bfsdetect::Code::RunGlobalOutOfRange,
        bfsdetect::Code::RunInvadesMetadata, bfsdetect::Code::RunOverlap,
        bfsdetect::Code::StreamSizeTooLarge, bfsdetect::Code::BTreeMagic,
        bfsdetect::Code::BTreeHeaderInvalid, bfsdetect::Code::BTreeNodeUnaligned,
        bfsdetect::Code::BTreeNodeOutOfImage, bfsdetect::Code::BTreeKeyArrayOverflow,
        bfsdetect::Code::BTreeCycle, bfsdetect::Code::BTreeDepthExceeded,
        bfsdetect::Code::AttrCycle, bfsdetect::Code::SmallDataOverflow,
        bfsdetect::Code::TruncatedStructure};
    for (bfsdetect::Code c : codes) {
        std::cout << bfsdetect::codeName(c) << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    bool json = false;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--json") {
            json = true;
        } else if (arg == "--list-codes") {
            listCodes();
            return 0;
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "Usage: bfs_scan [--json] <image-file>\n"
                         "       bfs_scan --list-codes\n"
                         "Exit 0 = clean, 1 = findings, 2 = usage/IO error\n";
            return 0;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::cerr << "bfs_scan: unexpected argument '" << arg << "'\n";
            return 2;
        }
    }
    if (path.empty()) {
        std::cerr << "bfs_scan: missing image path (try --help)\n";
        return 2;
    }

    bool ok = false;
    std::string bytes = readFile(path, ok);
    if (!ok) {
        std::cerr << "bfs_scan: cannot read image '" << path << "'\n";
        return 2;
    }

    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
    bfsdetect::Report report = bfsdetect::scanImage(data, bytes.size());

    if (json) {
        printJson(report);
    } else {
        std::cout << "image: " << path << " (" << bytes.size() << " bytes)\n";
        std::cout << report.text();
    }
    return report.clean() ? 0 : 1;
}
