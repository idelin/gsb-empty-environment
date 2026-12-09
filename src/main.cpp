#include "wd/weighted_disk.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <string>
#include <vector>

namespace {

void print_usage() {
    std::cout <<
        "Usage:\n"
        "  wd bench [--n 600000] [--q 120] [--seed 1] [--no-check]\n"
        "  wd test\n"
        "  wd solve --input points.txt\n"
        "    Text format: first line `n q`, then n `x y weight` rows,\n"
        "    then q radii (whitespace separated).\n";
}

int run_solve(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        std::cerr << "cannot open input: " << path << '\n';
        return 1;
    }
    int n = 0;
    int q = 0;
    if (!(input >> n >> q) || n < 0 || q < 0) {
        std::cerr << "expected first line: point_count radius_count\n";
        return 1;
    }
    std::vector<wd::Point> points(static_cast<std::size_t>(n));
    for (wd::Point& point : points) {
        if (!(input >> point.x >> point.y >> point.weight)) {
            std::cerr << "truncated point data\n";
            return 1;
        }
    }
    std::vector<double> radii(static_cast<std::size_t>(q));
    for (double& radius : radii) {
        if (!(input >> radius)) {
            std::cerr << "truncated radius data\n";
            return 1;
        }
    }

    try {
        std::vector<wd::DiskResult> results = wd::solve_radii(points, radii);
        std::cout << std::setprecision(17);
        for (std::size_t i = 0; i < results.size(); ++i) {
            const wd::DiskResult& result = results[i];
            std::cout << radii[i] << ' ' << result.center_x << ' '
                      << result.center_y << ' '
                      << static_cast<double>(result.weight) << ' '
                      << result.point_count << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 2;
    }
    return 0;
}

int parse_int(int argc, char** argv, const std::string& name, int fallback) {
    for (int i = 1; i < argc; ++i) {
        if (name == argv[i] && i + 1 < argc) return std::atoi(argv[i + 1]);
    }
    return fallback;
}

bool has_flag(int argc, char** argv, const std::string& name) {
    for (int i = 1; i < argc; ++i) {
        if (name == argv[i]) return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string(argv[1]) == "help" ||
        std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h") {
        print_usage();
        return 0;
    }

    const std::string command = argv[1];
    if (command == "bench") {
        const int n = parse_int(argc, argv, "--n", 600000);
        const int q = parse_int(argc, argv, "--q", 120);
        const unsigned seed = static_cast<unsigned>(parse_int(argc, argv, "--seed", 20261210));
        const bool check = !has_flag(argc, argv, "--no-check");
        return wd::run_benchmark(n, q, seed, check);
    }
    if (command == "test") {
        return wd::run_self_tests();
    }
    if (command == "solve") {
        std::string path;
        for (int i = 2; i < argc; ++i) {
            if (std::string(argv[i]) == "--input" && i + 1 < argc) {
                path = argv[i + 1];
            }
        }
        if (path.empty()) {
            std::cerr << "solve requires --input PATH\n";
            print_usage();
            return 1;
        }
        return run_solve(path);
    }

    std::cerr << "unknown command: " << command << '\n';
    print_usage();
    return 1;
}
