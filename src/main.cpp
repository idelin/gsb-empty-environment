#include "wsb/weighted_segmentation.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Arguments {
    std::string input_path;
    std::string output_path;
    std::string format = "json";
    std::string engine = "dcroll";
    std::size_t k = 0;
};

void print_usage(const char* program) {
    std::cerr
        << "Usage: " << program
        << " --input <pairs.txt> --k <K> [options]\n"
        << "  --input <path>   Text file with one 'coordinate weight' pair per line;\n"
        << "                   commas and whitespace are accepted. Use - for stdin.\n"
        << "  --k <K>          Number of non-empty contiguous segments (1 <= K <= N).\n"
        << "  --output <path>  Write result here instead of stdout.\n"
        << "  --format <json|text>  Output format (default: json).\n"
        << "  --engine <dcroll|smawk>  DP engine (default: dcroll).\n";
}

bool parse_args(int argc, char** argv, Arguments& arguments) {
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        auto require_value = [&](std::string& target) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << option << '\n';
                return false;
            }
            target = argv[++i];
            return true;
        };
        if (option == "--input") {
            if (!require_value(arguments.input_path)) return false;
        } else if (option == "--output") {
            if (!require_value(arguments.output_path)) return false;
        } else if (option == "--format") {
            if (!require_value(arguments.format)) return false;
        } else if (option == "--engine") {
            if (!require_value(arguments.engine)) return false;
        } else if (option == "--k") {
            std::string value;
            if (!require_value(value)) return false;
            try {
                arguments.k = static_cast<std::size_t>(std::stoull(value));
            } catch (...) {
                std::cerr << "Invalid --k value: " << value << '\n';
                return false;
            }
        } else if (option == "-h" || option == "--help") {
            print_usage(argv[0]);
            std::exit(0);
        } else {
            std::cerr << "Unknown option: " << option << '\n';
            print_usage(argv[0]);
            return false;
        }
    }
    if (arguments.input_path.empty() || arguments.k == 0) {
        print_usage(argv[0]);
        return false;
    }
    if (arguments.format != "json" && arguments.format != "text") {
        std::cerr << "Unsupported format: " << arguments.format << '\n';
        return false;
    }
    if (arguments.engine != "dcroll" && arguments.engine != "smawk") {
        std::cerr << "Unsupported engine: " << arguments.engine << '\n';
        return false;
    }
    return true;
}

bool read_pairs(const Arguments& arguments,
                std::vector<double>& coordinates,
                std::vector<double>& weights) {
    std::istream* input = &std::cin;
    std::ifstream file;
    if (arguments.input_path != "-") {
        file.open(arguments.input_path);
        if (!file.good()) {
            std::cerr << "Cannot open input file: " << arguments.input_path << '\n';
            return false;
        }
        input = &file;
    }

    std::string line;
    std::size_t line_number = 0;
    while (std::getline(*input, line)) {
        ++line_number;
        for (char& character : line) {
            if (character == ',') character = ' ';
        }
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) {
            line.resize(comment);
        }
        std::istringstream line_stream(line);
        double coordinate = 0.0;
        double weight = 0.0;
        if (!(line_stream >> coordinate >> weight)) {
            if (line.find_first_not_of(" \t\r\n") == std::string::npos) {
                continue;
            }
            std::cerr << "Invalid pair on line " << line_number << ": " << line
                      << '\n';
            return false;
        }
        coordinates.push_back(coordinate);
        weights.push_back(weight);
    }
    return true;
}

void write_text(const wsb::Result& result, std::ostream& output) {
    output.setf(std::ios::scientific, std::ios::floatfield);
    output.precision(17);
    for (const auto& segment : result.segments) {
        output << segment.begin << ' ' << segment.end << ' '
               << segment.median << ' ' << segment.cost << '\n';
    }
    output << "# total_cost " << result.total_cost << '\n';
}

void write_json(const Arguments& arguments,
                std::size_t n,
                const wsb::Result& result,
                std::ostream& output) {
    output.setf(std::ios::scientific, std::ios::floatfield);
    output.precision(17);
    output << "{\n  \"n\": " << n << ",\n  \"k\": " << arguments.k
           << ",\n  \"engine\": \"" << arguments.engine
           << "\",\n  \"elapsed_ms\": " << result.elapsed_ms
           << ",\n  \"total_cost\": " << result.total_cost
           << ",\n  \"segments\": [";
    for (std::size_t i = 0; i < result.segments.size(); ++i) {
        const auto& segment = result.segments[i];
        output << (i == 0 ? "\n" : ",\n")
               << "    {\"begin\": " << segment.begin
               << ", \"end\": " << segment.end
               << ", \"median\": " << segment.median
               << ", \"cost\": " << segment.cost << '}';
    }
    output << "\n  ]\n}\n";
}

}  // namespace

int main(int argc, char** argv) {
    Arguments arguments;
    if (!parse_args(argc, argv, arguments)) {
        return 2;
    }

    std::vector<double> coordinates;
    std::vector<double> weights;
    if (!read_pairs(arguments, coordinates, weights)) {
        return 2;
    }

    wsb::Options options;
    options.engine = arguments.engine == "smawk"
                         ? wsb::Engine::smawk
                         : wsb::Engine::divide_conquer_rolling;

    try {
        const wsb::Result result =
            wsb::solve_weighted_segments(coordinates, weights, arguments.k,
                                         options);
        std::ofstream output_file;
        std::ostream* output = &std::cout;
        if (!arguments.output_path.empty()) {
            output_file.open(arguments.output_path);
            if (!output_file.good()) {
                std::cerr << "Cannot open output file: "
                          << arguments.output_path << '\n';
                return 2;
            }
            output = &output_file;
        }
        if (arguments.format == "json") {
            write_json(arguments, coordinates.size(), result, *output);
        } else {
            write_text(result, *output);
        }
    } catch (const std::exception& error) {
        std::cerr << "wsb-segment: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
