// a653-validate: command-line front door for the ARINC 653 configuration
// verification library. Used by avionics integration builds (CTest/CMake
// custom commands) and by deployment scripts before the partition loader runs.

#include "arinc653/arinc653.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct CliOptions {
    std::vector<std::string> inputs;
    bool jsonOutput = false;
    bool strictFlow = false;
    bool warningsAsErrors = false;
    bool noCascade = false;
    bool noAlignment = false;
    bool simulateLoad = false;
    bool showHelp = false;
    bool showVersion = false;
};

void printHelp(std::ostream& out) {
    out <<
        "a653-validate " << arinc653::versionString() <<
        " — ARINC 653 configuration verification gate\n\n"
        "Usage: a653-validate [options] <config.json> [config2.json ...]\n\n"
        "Options:\n"
        "  --format text|json   Report format (default: text)\n"
        "  --json               Short for --format json\n"
        "  --strict-flow        Treat lower->higher criticality port flows as errors\n"
        "  --warnings-as-errors  Fail when warnings are present\n"
        "  --no-cascade         Disable cascading-failure propagation analysis\n"
        "  --no-alignment       Disable memory alignment checks\n"
        "  --simulate-load      Run the partition loading service gate and print trace\n"
        "  -h, --help           Show this help\n"
        "  -V, --version        Show version\n\n"
        "Exit codes: 0 configuration accepted; 1 verification findings block deployment;\n"
        "            2 usage or file/JSON syntax error.\n";
}

void printVersion(std::ostream& out) {
    out << "a653-validate " << arinc653::versionString() << '\n';
}

bool parseArgs(int argc, char** argv, CliOptions& options) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            options.showHelp = true;
        } else if (arg == "-V" || arg == "--version") {
            options.showVersion = true;
        } else if (arg == "--json") {
            options.jsonOutput = true;
        } else if (arg == "--format") {
            if (i + 1 >= argc) {
                std::cerr << "error: --format requires text|json\n";
                return false;
            }
            std::string format = argv[++i];
            if (format == "json") options.jsonOutput = true;
            else if (format == "text") options.jsonOutput = false;
            else {
                std::cerr << "error: unknown format '" << format << "'\n";
                return false;
            }
        } else if (arg == "--strict-flow") {
            options.strictFlow = true;
        } else if (arg == "--warnings-as-errors") {
            options.warningsAsErrors = true;
        } else if (arg == "--no-cascade") {
            options.noCascade = true;
        } else if (arg == "--no-alignment") {
            options.noAlignment = true;
        } else if (arg == "--simulate-load") {
            options.simulateLoad = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "error: unknown option '" << arg << "'\n";
            return false;
        } else {
            options.inputs.push_back(arg);
        }
    }
    return true;
}

std::string readFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("cannot open file: " + path);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

int validateOne(const std::string& path, const CliOptions& cli) {
    std::string text;
    try {
        text = readFile(path);
    } catch (const std::exception& error) {
        std::cerr << "a653-validate: " << error.what() << '\n';
        return 2;
    }

    arinc653::ValidationOptions options;
    options.criticality_flow = cli.strictFlow
                                   ? arinc653::CriticalityFlowPolicy::EnforceHighToLow
                                   : arinc653::CriticalityFlowPolicy::Report;
    options.warnings_as_errors = cli.warningsAsErrors;
    options.check_cascade = !cli.noCascade;
    options.check_alignment = !cli.noAlignment;

    if (cli.simulateLoad) {
        arinc653::PartitionLoadingService service(options);
        arinc653::LoadOutcome outcome = service.loadJsonText(text);
        if (cli.jsonOutput) {
            std::cout << outcome.report.toJson() << '\n';
        } else {
            std::cout << "== ARINC 653 configuration: " << path << " ==\n";
            std::cout << outcome.report.toText();
            for (const std::string& line : outcome.trace) {
                std::cout << "  [loader] " << line << '\n';
            }
        }
        if (!outcome.accepted) return 1;
        if (cli.warningsAsErrors && outcome.report.hasWarnings()) return 1;
        return 0;
    }

    arinc653::ValidationReport report = arinc653::validateJsonText(text, options);
    if (cli.jsonOutput) {
        std::cout << report.toJson() << '\n';
    } else {
        std::cout << "== ARINC 653 configuration: " << path << " ==\n";
        std::cout << report.toText();
    }

    if (report.hasErrors()) return 1;
    if (cli.warningsAsErrors && report.hasWarnings()) return 1;
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    CliOptions options;
    if (!parseArgs(argc, argv, options)) {
        printHelp(std::cerr);
        return 2;
    }
    if (options.showHelp) {
        printHelp(std::cout);
        return 0;
    }
    if (options.showVersion) {
        printVersion(std::cout);
        return 0;
    }
    if (options.inputs.empty()) {
        printHelp(std::cerr);
        return 2;
    }

    int exitCode = 0;
    for (const std::string& input : options.inputs) {
        int result = validateOne(input, options);
        if (result == 2) return 2;
        if (result != 0) exitCode = 1;
    }
    return exitCode;
}
