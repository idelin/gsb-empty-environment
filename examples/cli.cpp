#include "gsb/weighted_stats.hpp"

#include <cmath>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<double> parse_row(const std::string& line) {
    std::vector<double> values;
    std::string token;
    auto flush = [&]() {
        if (!token.empty()) {
            try {
                values.push_back(std::stod(token));
            } catch (...) {
                values.clear();
            }
            token.clear();
        }
    };

    for (char character : line) {
        if (character == ',' || std::isspace(static_cast<unsigned char>(character))) {
            flush();
        } else {
            token.push_back(character);
        }
    }
    flush();
    return values;
}

void print_json(const gsb::Metrics& metrics) {
    std::cout << "{\n"
              << "  \"observations\": " << metrics.observations << ",\n"
              << "  \"rejected\": " << metrics.rejected << ",\n"
              << "  \"tail_mass\": " << metrics.tail_mass << ",\n"
              << "  \"lower_tail\": " << metrics.lower_tail << ",\n"
              << "  \"upper_tail\": " << metrics.upper_tail << ",\n"
              << "  \"spearman\": " << metrics.spearman << ",\n"
              << "  \"kendall_tau_b\": " << metrics.kendall_tau_b << ",\n"
              << "  \"lower_tail_given_x\": " << metrics.lower_tail_given_x << ",\n"
              << "  \"lower_tail_given_y\": " << metrics.lower_tail_given_y << ",\n"
              << "  \"upper_tail_given_x\": " << metrics.upper_tail_given_x << ",\n"
              << "  \"upper_tail_given_y\": " << metrics.upper_tail_given_y << ",\n"
              << "  \"weight_total\": " << metrics.weight_total << ",\n"
              << "  \"state_bytes\": " << metrics.state_bytes << ",\n"
              << "  \"has_data\": " << (metrics.has_data ? "true" : "false") << "\n"
              << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string input_path;
    gsb::Options options;
    bool bounded = false;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--bounded") {
            bounded = true;
        } else if (argument == "--bins" && i + 1 < argc) {
            options.grid_bins = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else if (argument == "--tail" && i + 1 < argc) {
            options.tail_mass = std::stod(argv[++i]);
        } else if (argument == "--help" || argument == "-h") {
            std::cout
                << "usage: gsb_cli [options] [file]\n"
                << "input rows: x,y[,weight] or whitespace separated\n"
                << "options:\n"
                << "  --tail A     tail mass in (0,1), default 0.05\n"
                << "  --bounded    use fixed O(bins^2) RankGridMonitor\n"
                << "  --bins B     grid bins per axis, default 1024\n";
            return 0;
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "unknown option: " << argument << '\n';
            return 2;
        } else {
            input_path = argument;
        }
    }

    std::ifstream file;
    std::istream* input = &std::cin;
    if (!input_path.empty()) {
        file.open(input_path);
        if (!file.is_open()) {
            std::cerr << "cannot open input: " << input_path << '\n';
            return 2;
        }
        input = &file;
    }

    if (bounded) {
        gsb::RankGridMonitor monitor(options);
        std::string line;
        while (std::getline(*input, line)) {
            if (line.empty() || line[0] == '#') {
                continue;
            }
            const std::vector<double> fields = parse_row(line);
            if (fields.size() < 2) {
                monitor.add(std::nan(""), std::nan(""));
                continue;
            }
            const double weight = fields.size() >= 3 ? fields[2] : 1.0;
            monitor.add(fields[0], fields[1], weight);
        }
        print_json(monitor.metrics());
    } else {
        gsb::ExactPairAccumulator accumulator(options);
        std::string line;
        while (std::getline(*input, line)) {
            if (line.empty() || line[0] == '#') {
                continue;
            }
            const std::vector<double> fields = parse_row(line);
            if (fields.size() < 2) {
                accumulator.add(std::nan(""), std::nan(""));
                continue;
            }
            const double weight = fields.size() >= 3 ? fields[2] : 1.0;
            accumulator.add(fields[0], fields[1], weight);
        }
        print_json(accumulator.metrics());
    }
    return 0;
}
