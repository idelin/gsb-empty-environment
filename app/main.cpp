#include "gsb/path_planner.hpp"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

using gsb::Domain;
using gsb::PathPlanner;
using gsb::PathResult;
using gsb::Query;

struct InputData {
    Domain domain;
    std::vector<Query> queries;
};

bool read_point(std::istream& in, gsb::Point& p) {
    return static_cast<bool>(in >> p.x >> p.y);
}

bool parse_input(const std::string& path, InputData& data, std::string& error) {
    std::ifstream input;
    std::istream* stream = &input;
    if (path != "-") {
        input.open(path);
        if (!input) {
            error = "cannot open input file: " + path;
            return false;
        }
    } else {
        stream = &std::cin;
    }

    std::string magic;
    if (!(*stream >> magic)) {
        error = "empty input";
        return false;
    }
    if (magic != "GSB-PATH-1") {
        error = "unsupported input magic; expected GSB-PATH-1";
        return false;
    }

    std::string keyword;
    while (*stream >> keyword) {
        if (keyword == "OUTER") {
            int count = 0;
            *stream >> count;
            if (count < 3) {
                error = "OUTER requires at least three vertices";
                return false;
            }
            data.domain.outer.vertices.resize(static_cast<std::size_t>(count));
            for (gsb::Point& p : data.domain.outer.vertices) {
                if (!read_point(*stream, p)) {
                    error = "malformed OUTER coordinate";
                    return false;
                }
            }
        } else if (keyword == "HOLES") {
            int count = 0;
            *stream >> count;
            if (count < 0) {
                error = "invalid HOLES count";
                return false;
            }
            data.domain.holes.reserve(static_cast<std::size_t>(count));
        } else if (keyword == "HOLE") {
            int count = 0;
            *stream >> count;
            if (count < 3) {
                error = "HOLE requires at least three vertices";
                return false;
            }
            gsb::Polygon hole;
            hole.vertices.resize(static_cast<std::size_t>(count));
            for (gsb::Point& p : hole.vertices) {
                if (!read_point(*stream, p)) {
                    error = "malformed HOLE coordinate";
                    return false;
                }
            }
            data.domain.holes.push_back(std::move(hole));
        } else if (keyword == "QUERIES") {
            int count = 0;
            *stream >> count;
            if (count < 0) {
                error = "invalid QUERIES count";
                return false;
            }
            data.queries.resize(static_cast<std::size_t>(count));
            for (Query& query : data.queries) {
                if (!read_point(*stream, query.start) ||
                    !read_point(*stream, query.goal)) {
                    error = "malformed QUERY coordinate";
                    return false;
                }
            }
        } else {
            error = "unknown input keyword: " + keyword;
            return false;
        }
    }
    return true;
}

void write_json(std::ostream& out, const std::vector<PathResult>& results) {
    out << std::setprecision(17);
    out << "{\"format\":\"gsb-path-results-1\",\"results\":[";
    for (std::size_t i = 0; i < results.size(); ++i) {
        const PathResult& result = results[i];
        if (i != 0) out << ',';
        out << "{\"index\":" << i
            << ",\"status\":" << static_cast<int>(result.status)
            << ",\"status_name\":\"" << gsb::status_name(result.status) << "\""
            << ",\"length\":" << result.length
            << ",\"message\":\"" << result.message << "\""
            << ",\"path\":[";
        for (std::size_t j = 0; j < result.points.size(); ++j) {
            const gsb::Point& p = result.points[j];
            if (j != 0) out << ',';
            out << '[' << p.x << ',' << p.y << ']';
        }
        out << "]}";
    }
    out << "]}\n";
}

void write_lines(std::ostream& out, const std::vector<PathResult>& results) {
    out << std::setprecision(17);
    out << "GSB-RESULTS-1\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        const PathResult& result = results[i];
        out << "RESULT " << i << ' ' << static_cast<int>(result.status) << ' '
            << result.length << ' ' << result.points.size() << '\n';
        for (const gsb::Point& p : result.points) {
            out << "POINT " << p.x << ' ' << p.y << '\n';
        }
    }
}

void print_usage(std::ostream& out) {
    out <<
        "gsb_path_cli solve <input.gsb> [options]\n"
        "  --output <path>       Write results to a file (default: stdout)\n"
        "  --format json|lines  Output format (default: json)\n"
        "  --exact-limit <n>     Use exact visibility graph for domains with <= n vertices (default: 1200; 0 disables)\n"
        "  --no-verify           Disable final path boundary validation\n"
        "  -h, --help            Show this help\n"
        "\n"
        "Input text format:\n"
        "  GSB-PATH-1\n"
        "  OUTER <n>\n"
        "  x y ... (n lines)\n"
        "  HOLES <m>\n"
        "  HOLE <n>\n"
        "  x y ... (repeat per hole)\n"
        "  QUERIES <q>\n"
        "  ax ay bx by (q lines)\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(std::max(0, argc - 1)));
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

    if (args.empty() || args.front() == "-h" || args.front() == "--help" ||
        args.front() == "help") {
        print_usage(std::cout);
        return args.empty() ? 1 : 0;
    }
    if (args.front() == "solve") args.erase(args.begin());
    if (args.empty()) {
        print_usage(std::cerr);
        return 1;
    }

    std::string input_path;
    std::string output_path;
    std::string format = "json";
    int exact_limit = 1200;
    bool verify = true;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        auto next_value = [&](const char* option) -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << "missing value for " << option << '\n';
                std::exit(2);
            }
            return args[++i];
        };
        if (arg == "--output") output_path = next_value("--output");
        else if (arg == "--format") format = next_value("--format");
        else if (arg == "--exact-limit") exact_limit = std::stoi(next_value("--exact-limit"));
        else if (arg == "--no-verify") verify = false;
        else if (arg.rfind("--", 0) == 0) {
            std::cerr << "unknown option: " << arg << '\n';
            return 2;
        } else if (input_path.empty()) {
            input_path = arg;
        } else {
            std::cerr << "unexpected positional argument: " << arg << '\n';
            return 2;
        }
    }

    if (input_path.empty()) {
        print_usage(std::cerr);
        return 1;
    }
    if (format != "json" && format != "lines") {
        std::cerr << "format must be json or lines\n";
        return 2;
    }

    InputData input;
    std::string error;
    if (!parse_input(input_path, input, error)) {
        std::cerr << "input error: " << error << '\n';
        return 2;
    }

    gsb::PlannerOptions options;
    options.exact_vertex_limit = exact_limit;
    options.verify_path = verify;
    PathPlanner planner(std::move(input.domain), options);
    if (!planner.ready()) {
        std::cerr << "planner construction failed: " << planner.error() << '\n';
        return 3;
    }

    std::vector<PathResult> results = planner.solve_batch(input.queries);
    std::ostream* output = &std::cout;
    std::ofstream output_file;
    if (!output_path.empty()) {
        output_file.open(output_path);
        if (!output_file) {
            std::cerr << "cannot open output file: " << output_path << '\n';
            return 4;
        }
        output = &output_file;
    }

    if (format == "json") write_json(*output, results);
    else write_lines(*output, results);

    int non_ok = 0;
    for (const PathResult& result : results) {
        if (!result.ok()) ++non_ok;
    }
    std::cerr << "processed " << results.size() << " queries, " << non_ok
              << " non-OK statuses\n";
    return 0;
}
