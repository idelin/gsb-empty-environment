// rpmscan command line frontend: scan one or more RPM images and report the
// detector verdict.  Exit status:
//   0 - every input was accepted (no Error/Critical findings)
//   1 - at least one input was rejected
//   2 - usage / invocation error

#include "rpmscan/rpmscan.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

void printUsage(const char* program) {
    std::printf("Usage: %s [--json] [--help] <file.rpm> [<file.rpm> ...]\n",
                program);
    std::printf("  --json   emit one JSON object per file\n");
    std::printf("  --help   show this help\n");
    std::printf("\nExit codes: 0 accepted, 1 malicious/malformed, 2 usage error.\n");
}

void printHuman(const std::string& path, const rpmscan::ScanResult& result) {
    if (result.accepted) {
        std::printf("ACCEPT  %s  (sha256=%s, files=%zu, payload=%zu bytes)\n",
                    path.c_str(),
                    result.sha256Verified ? "ok" : "unverified",
                    result.files.size(), result.payloadSize);
        return;
    }
    std::printf("REJECT  %s  (%zu finding(s))\n", path.c_str(),
                result.findings.size());
    for (const rpmscan::Finding& finding : result.findings) {
        std::printf("  [%-8s] %-24s section=%-9s offset=%llu\n",
                    rpmscan::severityName(finding.severity),
                    rpmscan::codeName(finding.code), finding.section.c_str(),
                    static_cast<unsigned long long>(finding.fileOffset));
        if (!finding.tag.empty()) {
            std::printf("           tag: %s\n", finding.tag.c_str());
        }
        std::printf("           %s\n", finding.message.c_str());
    }
}

std::string jsonQuote(const std::string& value) {
    std::string out = "\"";
    for (char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

void printJson(const std::string& path, const rpmscan::ScanResult& result) {
    std::printf("{\"file\":%s,\"scan\":%s}\n", jsonQuote(path).c_str(),
                rpmscan::toJson(result).c_str());
}

}  // namespace

int main(int argc, char** argv) {
    bool jsonOutput = false;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(argv[0]);
            return 0;
        }
        if (argument == "--json") {
            jsonOutput = true;
            continue;
        }
        if (!argument.empty() && argument[0] == '-') {
            std::fprintf(stderr, "rpmscan: unknown option '%s'\n",
                         argument.c_str());
            printUsage(argv[0]);
            return 2;
        }
        paths.push_back(argument);
    }

    if (paths.empty()) {
        printUsage(argv[0]);
        return 2;
    }

    bool allAccepted = true;
    for (const std::string& path : paths) {
        const rpmscan::ScanResult result = rpmscan::scanRpmFile(path);
        if (jsonOutput) {
            printJson(path, result);
        } else {
            printHuman(path, result);
        }
        if (!result.accepted) {
            allAccepted = false;
        }
    }

    return allAccepted ? 0 : 1;
}
