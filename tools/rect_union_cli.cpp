#include "gsb/rect_union.hpp"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void print_usage(std::ostream& output) {
    output <<
        "Usage:\n"
        "  rect_union_cli [--input FILE] [--format text|pair|json]\n"
        "  rect_union_cli sliding --input FILE --window N --step S [--format jsonl|pair]\n"
        "\n"
        "Input format:\n"
        "  N\n"
        "  x0 y0 x1 y1\n";
}

bool parse_decimal(std::string_view text, std::int64_t& value) {
    if (text.empty()) {
        return false;
    }
    std::string copy(text);
    try {
        std::size_t consumed = 0;
        const long long parsed = std::stoll(copy, &consumed, 10);
        if (consumed != copy.size()) {
            return false;
        }
        value = static_cast<std::int64_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

const std::string* option_value(const std::vector<std::string>& args,
                                std::string_view name) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == name) {
            return &args[i + 1];
        }
    }
    return nullptr;
}

bool has_option(const std::vector<std::string>& args, std::string_view name) {
    for (const std::string& arg : args) {
        if (arg == name) {
            return true;
        }
    }
    return false;
}

std::istream& input_stream(const std::string& path,
                           std::ifstream& file,
                           std::istream*& stream) {
    if (path.empty() || path == "-") {
        stream = &std::cin;
        return *stream;
    }
    file.open(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open input file: " + path);
    }
    stream = &file;
    return *stream;
}

gsb::Rect parse_rect_value(std::int64_t x0,
                           std::int64_t y0,
                           std::int64_t x1,
                           std::int64_t y1) {
    constexpr std::int64_t minimum = std::numeric_limits<gsb::Coord>::min();
    constexpr std::int64_t maximum = std::numeric_limits<gsb::Coord>::max();
    if (x0 < minimum || x0 > maximum || y0 < minimum || y0 > maximum ||
        x1 < minimum || x1 > maximum || y1 < minimum || y1 > maximum) {
        throw std::runtime_error("coordinate is outside supported int32 range");
    }
    return gsb::Rect{
        static_cast<gsb::Coord>(x0),
        static_cast<gsb::Coord>(y0),
        static_cast<gsb::Coord>(x1),
        static_cast<gsb::Coord>(y1),
    };
}

std::vector<gsb::Rect> read_rectangles(const std::string& path) {
    std::ifstream file;
    std::istream* stream = nullptr;
    std::istream& input = input_stream(path, file, stream);

    std::int64_t count_value = 0;
    if (!(input >> count_value) || count_value < 0 ||
        count_value > 100'000'000) {
        throw std::runtime_error("expected a nonnegative rectangle count");
    }

    const std::size_t count = static_cast<std::size_t>(count_value);
    std::vector<gsb::Rect> rectangles;
    rectangles.reserve(count);

    for (std::size_t index = 0; index < count; ++index) {
        std::int64_t x0 = 0;
        std::int64_t y0 = 0;
        std::int64_t x1 = 0;
        std::int64_t y1 = 0;
        if (!(input >> x0 >> y0 >> x1 >> y1)) {
            throw std::runtime_error("truncated rectangle at index " +
                                     std::to_string(index));
        }
        rectangles.push_back(parse_rect_value(x0, y0, x1, y1));
    }
    return rectangles;
}

void print_metrics_text(const gsb::UnionMetrics& metrics) {
    std::cout << "area=" << metrics.area.to_decimal() << '\n'
              << "perimeter=" << metrics.perimeter().to_decimal() << '\n'
              << "vertical_perimeter=" << metrics.vertical_perimeter.to_decimal()
              << '\n'
              << "horizontal_perimeter=" << metrics.horizontal_perimeter.to_decimal()
              << '\n'
              << "rectangles=" << metrics.rectangle_count << '\n';
}

void print_metrics_json(const gsb::UnionMetrics& metrics) {
    std::cout << "{\"area\":\"" << metrics.area.to_decimal()
              << "\",\"perimeter\":\"" << metrics.perimeter().to_decimal()
              << "\",\"vertical_perimeter\":\""
              << metrics.vertical_perimeter.to_decimal()
              << "\",\"horizontal_perimeter\":\""
              << metrics.horizontal_perimeter.to_decimal()
              << "\",\"rectangles\":" << metrics.rectangle_count << "}\n";
}

int run_union(const std::vector<std::string>& args) {
    if (has_option(args, "--help") || has_option(args, "-h")) {
        print_usage(std::cout);
        return EXIT_SUCCESS;
    }

    const std::string* input_path = option_value(args, "--input");
    const std::string* format = option_value(args, "--format");
    const std::string path = input_path ? *input_path : std::string{};
    const std::string output_format = format ? *format : std::string{"text"};

    std::vector<gsb::Rect> rectangles = read_rectangles(path);
    gsb::UnionResult result = gsb::calculate_union(std::move(rectangles));
    if (!result.ok) {
        std::cerr << "error: rectangle " << result.error.index << ": "
                  << result.error.message << '\n';
        return EXIT_FAILURE;
    }

    if (output_format == "text") {
        print_metrics_text(result.metrics);
    } else if (output_format == "pair") {
        std::cout << result.metrics.area.to_decimal() << ' '
                  << result.metrics.perimeter().to_decimal() << '\n';
    } else if (output_format == "json") {
        print_metrics_json(result.metrics);
    } else {
        std::cerr << "error: unknown format: " << output_format << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int run_sliding(const std::vector<std::string>& args) {
    const std::string* input_path = option_value(args, "--input");
    const std::string* window_text = option_value(args, "--window");
    const std::string* step_text = option_value(args, "--step");
    const std::string* format = option_value(args, "--format");

    std::int64_t window_size = 0;
    std::int64_t step = 0;
    if (!window_text || !step_text ||
        !parse_decimal(*window_text, window_size) || window_size <= 0 ||
        !parse_decimal(*step_text, step) || step <= 0) {
        std::cerr << "error: sliding requires positive --window and --step\n";
        return EXIT_FAILURE;
    }

    const std::string path = input_path ? *input_path : std::string{};
    const std::string output_format = format ? *format : std::string{"jsonl"};
    std::vector<gsb::Rect> rectangles = read_rectangles(path);

    std::vector<gsb::WindowMetrics> windows = gsb::sliding_windows(
        rectangles, static_cast<std::size_t>(window_size),
        static_cast<std::size_t>(step));

    for (const gsb::WindowMetrics& window : windows) {
        if (output_format == "pair") {
            std::cout << window.start << ' ' << window.finish << ' '
                      << window.metrics.area.to_decimal() << ' '
                      << window.metrics.perimeter().to_decimal() << '\n';
        } else if (output_format == "jsonl") {
            std::cout << "{\"start\":" << window.start
                      << ",\"finish\":" << window.finish
                      << ",\"area\":\"" << window.metrics.area.to_decimal()
                      << "\",\"perimeter\":\""
                      << window.metrics.perimeter().to_decimal() << "\"}\n";
        } else {
            std::cerr << "error: unknown sliding format: " << output_format << '\n';
            return EXIT_FAILURE;
        }
    }
    return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(argc));
        for (int i = 1; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }

        if (!args.empty() && args.front() == "sliding") {
            args.erase(args.begin());
            return run_sliding(args);
        }
        return run_union(args);
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
