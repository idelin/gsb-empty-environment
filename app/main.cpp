#include "gsb/edit_search.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::string> read_lines(std::istream& input) {
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        line.clear();
    }
    return lines;
}

std::vector<std::string> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open input file: " + path);
    }
    return read_lines(input);
}

std::uint32_t parse_unsigned(std::string_view text,
                             std::string_view option) {
    std::uint32_t value = 0;
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} ||
        result.ptr != text.data() + text.size()) {
        throw std::runtime_error("invalid value for " +
                                 std::string(option));
    }
    return value;
}

void print_usage(std::ostream& output) {
    output
        << "Usage: gsb_edit_search [--k K] [--time] [--count] [FILE]\n"
        << "Reads newline-delimited strings (stdin when FILE is omitted).\n"
        << "Prints one '<first> <second> <distance>' match per line.\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::uint32_t max_distance = 1;
        bool print_time = false;
        bool print_count = false;
        bool use_vector = false;
        std::string path;

        int argument_begin = 1;
        if (argc == 3 &&
            std::string_view(argv[1]).find_first_not_of(
                "0123456789") == std::string_view::npos) {
            max_distance = parse_unsigned(argv[1], "K");
            path = argv[2];
            argument_begin = 3;
        }

        for (int i = argument_begin; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--k" || arg == "-k") {
                if (++i >= argc) {
                    throw std::runtime_error("missing value after --k");
                }
                max_distance = parse_unsigned(argv[i], "--k");
            } else if (arg.starts_with("--k=")) {
                max_distance =
                    parse_unsigned(arg.substr(4), "--k");
            } else if (arg == "--time") {
                print_time = true;
            } else if (arg == "--count") {
                print_count = true;
            } else if (arg == "--vector") {
                use_vector = true;
            } else if (arg == "--help" || arg == "-h") {
                print_usage(std::cout);
                return 0;
            } else if (!arg.empty() && arg.front() == '-') {
                throw std::runtime_error("unknown option: " +
                                         std::string(arg));
            } else if (path.empty()) {
                path = arg;
            } else {
                throw std::runtime_error("multiple input files supplied");
            }
        }

        std::vector<std::string> strings;
        if (path.empty()) {
            strings = read_lines(std::cin);
        } else {
            strings = read_file(path);
        }

        const auto start = std::chrono::steady_clock::now();
        std::uint64_t count = 0;
        if (use_vector) {
            const std::vector<gsb::Match> matches =
                gsb::find_similar_pairs(strings, max_distance);
            count = matches.size();
            if (print_count) {
                std::cout << count << '\n';
            }
            for (const gsb::Match& match : matches) {
                std::cout << match.first << ' ' << match.second << ' '
                          << match.distance << '\n';
            }
        } else {
            const gsb::EditDistanceSearch engine(strings, max_distance);
            engine.for_each(
                [&](std::uint32_t first, std::uint32_t second,
                    std::uint32_t distance) {
                    ++count;
                    if (!print_count) {
                        std::cout << first << ' ' << second << ' '
                                  << distance << '\n';
                    }
                });
            if (print_count) {
                std::cout << count << '\n';
            }
        }
        const auto end = std::chrono::steady_clock::now();

        if (print_time) {
            const auto seconds =
                std::chrono::duration<double>(end - start).count();
            std::cerr << "matches=" << count
                      << " seconds=" << seconds << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "gsb_edit_search: " << error.what() << '\n';
        return 2;
    }
}
