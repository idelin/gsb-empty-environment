// rme_gpt_check - command line front-end for the RME GPT verification library.
//
// Usage: rme_gpt_check [options] <config-file>
//        rme_gpt_check [options] -            (read config from stdin)
//
// Config format (line oriented, '#' starts a comment):
//   granule 4K                 # 4K | 16K | 64K
//   l0-region 1G                # 1G | 16G | 64G | 512G
//   protected 256T             # PPS span (default 256T)
//   strict-uniqueness true     # same-PAS duplicates are errors
//   enforce-table-root true
//   check-full-coverage false
//   table-memory 0x100000 0x100000 [label]
//   map <base> <size> <pas> [level=l0-block|l1-page|auto]
//                          [mem=normal|device] [access=ro|rw]
//                          [exec=true|false] [shareable=true|false]
//                          [label=<text>]
//
// Exit status: 0 = configuration safe (no errors), 1 = blocked by issues,
// 2 = usage or parse error.

#include "rme_gpt/rme_gpt.hpp"

#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace rme_gpt;

std::string trim(const std::string& text) {
    const char* ws = " \t\r\n";
    const std::size_t begin = text.find_first_not_of(ws);
    if (begin == std::string::npos) return {};
    const std::size_t end = text.find_last_not_of(ws);
    return text.substr(begin, end - begin + 1);
}

std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> tokens;
    std::istringstream stream(line);
    std::string token;
    while (stream >> token) tokens.push_back(token);
    return tokens;
}

bool parse_u64(const std::string& text, std::uint64_t& out) {
    std::string value = trim(text);
    if (value.empty()) return false;
    std::uint64_t multiplier = 1;
    std::string suffix;
    if (value.size() > 1 &&
        (value.back() == 'K' || value.back() == 'k' ||
         value.back() == 'M' || value.back() == 'm' ||
         value.back() == 'G' || value.back() == 'g' ||
         value.back() == 'T' || value.back() == 't')) {
        suffix = value.substr(value.size() - 1);
        value.erase(value.size() - 1);
        switch (suffix[0]) {
            case 'K': case 'k': multiplier = 1024ULL; break;
            case 'M': case 'm': multiplier = 1024ULL * 1024; break;
            case 'G': case 'g': multiplier = 1024ULL * 1024 * 1024; break;
            case 'T': case 't': multiplier = 1024ULL * 1024 * 1024 * 1024; break;
        }
    }
    char* end = nullptr;
    int base = 10;
    if (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0) base = 16;
    const unsigned long long parsed = std::strtoull(value.c_str(), &end, base);
    if (end == value.c_str() || *end != '\0') return false;
    out = static_cast<std::uint64_t>(parsed) * multiplier;
    return true;
}

bool parse_bool(const std::string& text, bool& out) {
    const std::string value = trim(text);
    if (value == "true" || value == "1" || value == "yes" || value == "on") {
        out = true;
        return true;
    }
    if (value == "false" || value == "0" || value == "no" || value == "off") {
        out = false;
        return true;
    }
    return false;
}

std::string format_bytes(std::uint64_t bytes) {
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[32];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu %s",
                      static_cast<unsigned long long>(bytes), units[unit]);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, units[unit]);
    }
    return std::string(buffer);
}

struct Options {
    std::string path;
    bool brief = false;
    bool help = false;
    bool version = false;
};

void print_usage(std::ostream& out) {
    out <<
        "Usage: rme_gpt_check [options] <config-file|->\n"
        "Verify an ARM RME Granule Protection Table configuration.\n\n"
        "Options:\n"
        "  -h, --help        Show this help\n"
        "  -V, --version     Print library version\n"
        "  -b, --brief       Print one '<severity> <code>' line per issue\n"
        "  -                 Read configuration from stdin\n\n"
        "Exit codes: 0 = pass, 1 = blocked by errors, 2 = usage/parse error\n";
}

// Parse the configuration stream into a Plan + Policy. Returns false and fills
// parse_error on malformed input.
bool parse_config(std::istream& input, Plan& plan, Policy& policy,
                  std::string& parse_error) {
    Geometry geometry;
    std::string line;
    int line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        const std::string stripped = trim(line);
        if (stripped.empty() || stripped[0] == '#') continue;
        // Strip trailing comments that start with ' #'.
        const std::size_t comment = stripped.find(" #");
        std::string content = comment == std::string::npos
                                  ? stripped
                                  : stripped.substr(0, comment);
        const std::vector<std::string> tokens = tokenize(content);
        if (tokens.empty()) continue;
        const std::string& key = tokens[0];

        auto fail = [&](const std::string& reason) {
            parse_error = "line " + std::to_string(line_number) + ": " + reason;
            return false;
        };

        if (key == "granule" || key == "pgs") {
            if (tokens.size() < 2 ||
                !parse_granule_size(tokens[1], geometry.granule)) {
                return fail("invalid granule size (expected 4K/16K/64K)");
            }
        } else if (key == "l0-region" || key == "l0gptsz") {
            if (tokens.size() < 2 ||
                !parse_l0_region_size(tokens[1], geometry.l0_region)) {
                return fail("invalid L0 region size (expected 1G/16G/64G/512G)");
            }
        } else if (key == "protected" || key == "pps") {
            if (tokens.size() < 2 ||
                !parse_u64(tokens[1], geometry.protected_bytes)) {
                return fail("invalid protected size");
            }
        } else if (key == "strict-uniqueness") {
            if (tokens.size() < 2 || !parse_bool(tokens[1],
                                                 policy.strict_uniqueness))
                return fail("invalid boolean");
        } else if (key == "enforce-alignment") {
            if (tokens.size() < 2 ||
                !parse_bool(tokens[1], policy.enforce_alignment))
                return fail("invalid boolean");
        } else if (key == "enforce-bounds") {
            if (tokens.size() < 2 ||
                !parse_bool(tokens[1], policy.enforce_bounds))
                return fail("invalid boolean");
        } else if (key == "enforce-table-root") {
            if (tokens.size() < 2 ||
                !parse_bool(tokens[1], policy.enforce_table_root))
                return fail("invalid boolean");
        } else if (key == "device-xn") {
            if (tokens.size() < 2 ||
                !parse_bool(tokens[1], policy.enforce_device_xn))
                return fail("invalid boolean");
        } else if (key == "check-full-coverage") {
            if (tokens.size() < 2 ||
                !parse_bool(tokens[1], policy.check_full_coverage))
                return fail("invalid boolean");
        } else if (key == "table-memory") {
            if (tokens.size() < 3)
                return fail("expected: table-memory <base> <size> [label]");
            std::uint64_t base = 0;
            std::uint64_t size = 0;
            if (!parse_u64(tokens[1], base) || !parse_u64(tokens[2], size))
                return fail("invalid table-memory address/size");
            TableRange range;
            range.base = base;
            range.size = size;
            if (tokens.size() >= 4) range.origin = tokens[3];
            plan.add_table_range(range);
        } else if (key == "map") {
            if (tokens.size() < 4)
                return fail(
                    "expected: map <base> <size> <pas> [key=value ...]");
            Region region;
            if (!parse_u64(tokens[1], region.base) ||
                !parse_u64(tokens[2], region.size)) {
                return fail("invalid map base/size");
            }
            if (!parse_pas(tokens[3], region.pas))
                return fail("invalid PAS '" + tokens[3] +
                            "' (expected root/secure/non-secure/realm)");
            for (std::size_t i = 4; i < tokens.size(); ++i) {
                const std::string& option = tokens[i];
                const std::size_t eq = option.find('=');
                if (eq == std::string::npos)
                    return fail("invalid option '" + option +
                                "' (expected key=value)");
                const std::string option_key = option.substr(0, eq);
                const std::string option_value = option.substr(eq + 1);
                if (option_key == "level") {
                    if (!parse_mapping_level(option_value, region.level))
                        return fail("invalid level '" + option_value + "'");
                } else if (option_key == "mem") {
                    if (!parse_memory_type(option_value,
                                            region.attrs.memory))
                        return fail("invalid mem type '" + option_value + "'");
                } else if (option_key == "access") {
                    if (!parse_access_mode(option_value,
                                           region.attrs.access))
                        return fail("invalid access '" + option_value + "'");
                } else if (option_key == "exec") {
                    if (!parse_bool(option_value, region.attrs.executable))
                        return fail("invalid exec boolean");
                } else if (option_key == "shareable") {
                    if (!parse_bool(option_value, region.attrs.shareable))
                        return fail("invalid shareable boolean");
                } else if (option_key == "label" ||
                           option_key == "origin") {
                    region.origin = option_value;
                } else {
                    return fail("unknown option '" + option_key + "'");
                }
            }
            plan.add_region(std::move(region));
        } else {
            return fail("unknown directive '" + key + "'");
        }
    }
    plan.set_geometry(geometry);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            options.help = true;
        } else if (arg == "-V" || arg == "--version") {
            options.version = true;
        } else if (arg == "-b" || arg == "--brief") {
            options.brief = true;
        } else if (arg == "-") {
            if (!options.path.empty()) {
                std::cerr << "rme_gpt_check: multiple input sources\n";
                return 2;
            }
            options.path = "-";
        } else if (arg.rfind("-", 0) == 0) {
            std::cerr << "rme_gpt_check: unknown option '" << arg << "'\n";
            print_usage(std::cerr);
            return 2;
        } else if (!options.path.empty()) {
            std::cerr << "rme_gpt_check: unexpected extra argument '" << arg
                      << "'\n";
            return 2;
        } else {
            options.path = arg;
        }
    }

    if (options.help) {
        print_usage(std::cout);
        return 0;
    }
    if (options.version) {
        std::cout << "rme_gpt_check " << kLibraryVersion << '\n';
        return 0;
    }
    if (options.path.empty()) {
        print_usage(std::cerr);
        return 2;
    }

    std::istream* input = &std::cin;
    std::ifstream file;
    if (options.path != "-") {
        file.open(options.path, std::ios::in);
        if (!file.is_open()) {
            std::cerr << "rme_gpt_check: cannot open '" << options.path
                      << "'\n";
            return 2;
        }
        input = &file;
    }

    Plan plan;
    Policy policy = Policy::rme_default();
    std::string parse_error;
    if (!parse_config(*input, plan, policy, parse_error)) {
        std::cerr << "rme_gpt_check: " << parse_error << '\n';
        return 2;
    }

    const Verifier verifier(policy);
    const Report report = verifier.verify(plan);

    if (options.brief) {
        for (const Issue& issue : report.issues) {
            std::cout << severity_name(issue.severity) << ' '
                      << issue_code_name(issue.code) << '\n';
        }
        std::cout << (report.ok() ? "PASS" : "BLOCKED") << '\n';
    } else {
        std::cout << "rme_gpt_check: " << options.path << '\n';
        std::cout << "geometry: granule="
                  << granule_size_name(plan.geometry().granule)
                  << " l0-region="
                  << l0_region_size_name(plan.geometry().l0_region)
                  << " protected=" << format_bytes(plan.geometry().protected_bytes)
                  << '\n';
        std::cout << report.format_text();
    }

    return report.ok() ? 0 : 1;
}
