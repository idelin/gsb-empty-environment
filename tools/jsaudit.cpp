#include "gsb/java_serialization.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void print_usage(std::ostream& output) {
    output << "Usage: jsaudit [options] <stream-file|->\n"
              "  -h, --help                 Show this help\n"
              "  --strict-reset             Treat every TC_RESET as blocking\n"
              "  --no-parallel              Run detectors sequentially\n"
              "  --max-array=<n>            Set TC_ARRAY length red line\n"
              "  --max-dag=<n>              Set bounded DAG expansion cap\n"
              "  --gadget-class=<pattern>   Add gadget class name/glob pattern\n"
              "  --proxy-interface=<name>   Add gadget proxy interface\n"
              "  --whitelist-prefix=<prefix> Enforce class/proxy prefix whitelist\n"
              "Input '-' reads the stream from standard input.\n";
}

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open input file: " + path);
    }
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file),
                                     std::istreambuf_iterator<char>());
}

std::vector<std::uint8_t> read_stdin() {
    std::vector<std::uint8_t> data;
    char buffer[4096];
    while (std::cin) {
        std::cin.read(buffer, sizeof(buffer));
        const std::streamsize count = std::cin.gcount();
        for (std::streamsize i = 0; i < count; ++i) {
            data.push_back(static_cast<std::uint8_t>(buffer[i]));
        }
    }
    return data;
}

unsigned long long parse_number(const std::string& value) {
    return std::stoull(value);
}

} // namespace

int main(int argc, char** argv) {
    using namespace gsb::jser;

    AuditConfig config;
    std::string input_path;

    try {
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "-h" || argument == "--help") {
                print_usage(std::cout);
                return 0;
            }
            if (argument == "--strict-reset") {
                config.reset_policy = ResetPolicy::Strict;
            } else if (argument == "--no-parallel") {
                config.parallel_detectors = false;
            } else if (argument.rfind("--max-array=", 0) == 0) {
                config.max_array_length = parse_number(argument.substr(12));
            } else if (argument.rfind("--max-dag=", 0) == 0) {
                config.max_dag_unfolded_occurrences = parse_number(argument.substr(10));
            } else if (argument.rfind("--gadget-class=", 0) == 0) {
                config.gadget_class_names.push_back(argument.substr(15));
            } else if (argument.rfind("--proxy-interface=", 0) == 0) {
                config.gadget_proxy_interfaces.push_back(argument.substr(18));
            } else if (argument.rfind("--whitelist-prefix=", 0) == 0) {
                config.enforce_whitelist = true;
                config.allowed_class_prefixes.push_back(argument.substr(19));
            } else if (!argument.empty() && argument[0] == '-') {
                std::cerr << "jsaudit: unknown option: " << argument << '\n';
                print_usage(std::cerr);
                return 1;
            } else if (input_path.empty()) {
                input_path = argument;
            } else {
                std::cerr << "jsaudit: multiple input paths are not supported\n";
                return 1;
            }
        }

        const std::vector<std::uint8_t> stream =
            input_path.empty() || input_path == "-" ? read_stdin() : read_file(input_path);
        const AuditReport report = audit_stream(stream, config);

        std::cout << verdict_name(report.verdict) << " | " << report.summary() << '\n';
        for (const Finding& finding : report.findings) {
            std::cout << finding.offset << '\t' << finding.code_name << '\t'
                      << finding_severity_name(finding.severity) << '\t' << finding.message;
            if (!finding.detail.empty()) {
                std::cout << " | " << finding.detail;
            }
            std::cout << '\n';
        }

        if (report.blocked()) return 2;
        if (report.verdict == Verdict::Review) return 3;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "jsaudit: " << error.what() << '\n';
        return 1;
    }
}
