// vdi_audit_cli.cpp - Command line front-end for the VDI intake checker.
//
// Exit codes:
//   0 - all images accepted (or warnings only in default policy)
//   1 - usage / invocation error
//   2 - at least one image or chain check was rejected

#include "vdi_audit/vdi_audit.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace vdi_audit;

namespace {

void printHelp(std::ostream& out) {
    out <<
        "vdi-audit - Oracle VDI v1.1 intake static checker\n\n"
        "Usage: vdi-audit [options] <image.vdi> [<image2.vdi> ...]\n\n"
        "All supplied files form one differencing snapshot chain and are\n"
        "validated jointly (uuidParent/uuidLink graph).\n\n"
        "Options:\n"
        "  --max-depth <N>  Maximum allowed dependency chain depth (nodes),\n"
        "                   default 16.\n"
        "  --strict         Treat warnings (e.g. BAT aliasing) as rejection.\n"
        "  --json           Emit a single JSON report on stdout.\n"
        "  -h, --help       Show this help.\n";
}

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
            case '"':  out += "\\\""; break;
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
                                  static_cast<unsigned>(
                                      static_cast<unsigned char>(ch)));
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

void printFindingJson(std::ostream& out, const Finding& finding, bool first) {
    if (!first) {
        out << ",";
    }
    out << "{\"severity\":\"" << toString(finding.severity)
        << "\",\"code\":\"" << jsonEscape(finding.codeId)
        << "\",\"message\":\"" << jsonEscape(finding.message) << "\"";
    if (finding.offset != 0 || finding.code != Code::kOk) {
        out << ",\"offset\":" << finding.offset;
    }
    if (finding.logicalBlock != UINT32_MAX) {
        out << ",\"logicalBlock\":" << finding.logicalBlock;
    }
    if (finding.physicalBlock != UINT32_MAX) {
        out << ",\"physicalBlock\":" << finding.physicalBlock;
    }
    if (!finding.uuid.empty()) {
        out << ",\"uuid\":\"" << jsonEscape(finding.uuid) << "\"";
    }
    out << "}";
}

void printJsonReport(const AuditResult& result, const Options& options) {
    std::cout << "{\n";
    std::cout << "  \"tool\":\"vdi-audit\",\n";
    std::cout << "  \"verdict\":\"" << toString(result.verdict) << "\",\n";
    std::cout << "  \"options\":{\"maxChainDepth\":" << options.maxChainDepth
              << ",\"strictWarningsAsErrors\":"
              << (options.strictWarningsAsErrors ? "true" : "false") << "},\n";

    std::cout << "  \"images\":[\n";
    for (std::size_t i = 0; i < result.images.size(); ++i) {
        const VdiImageReport& image = result.images[i];
        std::cout << "    {\"path\":\"" << jsonEscape(image.path)
                  << "\",\"fileSize\":" << image.fileSize
                  << ",\"headerPresent\":"
                  << (image.headerPresent ? "true" : "false")
                  << ",\"verdict\":\"" << toString(image.verdict) << "\",";
        if (image.headerPresent) {
            const VdiHeader& h = image.header;
            std::cout << "\"header\":{\"imageType\":" << h.imageType
                      << ",\"version\":\"" << jsonEscape(
                             [&] { char b[16]; std::snprintf(b, sizeof b,
                                                             "0x%08X", h.version);
                             return std::string(b); }())
                      << "\",\"offBlocks\":" << h.offBlocks
                      << ",\"offData\":" << h.offData
                      << ",\"blockSize\":" << h.blockSize
                      << ",\"blocksInHdd\":" << h.blocksInHdd
                      << ",\"blocksAllocated\":" << h.blocksAllocated
                      << ",\"diskSize\":" << h.diskSize
                      << ",\"createUuid\":\"" << jsonEscape(h.createUuid.toString())
                      << "\",\"parentUuid\":\""
                      << jsonEscape(h.parentUuid.toString())
                      << "\",\"linkUuid\":\"" << jsonEscape(h.linkUuid.toString())
                      << "\"},";
        }
        std::cout << "\"findings\":[";
        for (std::size_t j = 0; j < image.findings.size(); ++j) {
            printFindingJson(std::cout, image.findings[j], j == 0);
        }
        std::cout << "]}" << (i + 1 == result.images.size() ? "" : ",") << "\n";
    }
    std::cout << "  ],\n";

    std::cout << "  \"chain\":{\"nodeCount\":" << result.chain.nodeCount
              << ",\"maxDepth\":" << result.chain.maxDepth
              << ",\"verdict\":\"" << toString(result.chain.verdict)
              << "\",\"cycles\":[";
    for (std::size_t i = 0; i < result.chain.cycles.size(); ++i) {
        if (i != 0) {
            std::cout << ",";
        }
        std::cout << "\"" << jsonEscape(result.chain.cycles[i]) << "\"";
    }
    std::cout << "],\"findings\":[";
    for (std::size_t i = 0; i < result.chain.findings.size(); ++i) {
        printFindingJson(std::cout, result.chain.findings[i], i == 0);
    }
    std::cout << "]}\n";
    std::cout << "}\n";
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    bool asJson = false;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            printHelp(std::cout);
            return 0;
        } else if (argument == "--json") {
            asJson = true;
        } else if (argument == "--strict") {
            options.strictWarningsAsErrors = true;
        } else if (argument == "--max-depth") {
            if (i + 1 >= argc) {
                std::cerr << "error: --max-depth requires a numeric argument\n";
                printHelp(std::cerr);
                return 1;
            }
            char* end = nullptr;
            long value = std::strtol(argv[++i], &end, 10);
            if (end == argv[i] || value <= 0 || value > 1000000) {
                std::cerr << "error: invalid --max-depth value '" << argv[i]
                          << "'\n";
                return 1;
            }
            options.maxChainDepth = static_cast<std::uint32_t>(value);
        } else if (argument.rfind("--max-depth=", 0) == 0) {
            std::string valueText = argument.substr(std::string("--max-depth=").size());
            char* end = nullptr;
            long value = std::strtol(valueText.c_str(), &end, 10);
            if (end == valueText.c_str() || value <= 0 || value > 1000000) {
                std::cerr << "error: invalid --max-depth value '" << valueText
                          << "'\n";
                return 1;
            }
            options.maxChainDepth = static_cast<std::uint32_t>(value);
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "error: unknown option '" << argument << "'\n";
            printHelp(std::cerr);
            return 1;
        } else {
            paths.push_back(argument);
        }
    }

    if (paths.empty()) {
        std::cerr << "error: at least one VDI image path is required\n\n";
        printHelp(std::cerr);
        return 1;
    }

    AuditResult result = auditPaths(paths, options);

    if (asJson) {
        printJsonReport(result, options);
    } else {
        for (const VdiImageReport& image : result.images) {
            std::cout << formatReportText(image);
        }
        std::cout << formatChainText(result.chain);
        std::cout << "Overall verdict: " << toString(result.verdict)
                  << " (errors=" << result.chain.countSeverity(Severity::kError)
                     + [&] { std::size_t n = 0; for (const auto& img : result.images) n += img.countSeverity(Severity::kError); return n; }()
                  << ", warnings=" << result.chain.countSeverity(Severity::kWarning)
                     + [&] { std::size_t n = 0; for (const auto& img : result.images) n += img.countSeverity(Severity::kWarning); return n; }()
                  << ")\n";
    }

    return result.verdict == Verdict::kReject ? 2 : 0;
}
