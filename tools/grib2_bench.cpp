#include "grib2/stream_parser.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace grib2;

class CountObserver : public EventObserver {
public:
    std::uint64_t batches = 0;
    std::uint64_t values = 0;
    std::uint64_t checksum = 0;
    bool check_values = false;

    void on_grid_values(const GridValueBatch& batch) override {
        ++batches;
        values += batch.values.size();
        if (check_values) {
            for (std::size_t i = 0; i < batch.values.size(); ++i) {
                std::uint32_t bits = 0;
                std::memcpy(&bits, &batch.values[i], sizeof(bits));
                checksum += bits;
            }
        }
    }
};

double run_once(const std::string& path, std::size_t chunk_size,
                std::uint64_t& bytes, CountObserver& observer) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "cannot open " << path << '\n';
        std::exit(1);
    }
    std::vector<std::uint8_t> buffer(chunk_size);
    Grib2StreamParser parser(&observer);
    bytes = 0;

    const auto start = std::chrono::steady_clock::now();
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
                    static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count <= 0) {
            break;
        }
        bytes += static_cast<std::uint64_t>(count);
        GribError error = parser.feed(buffer.data(), static_cast<std::size_t>(count));
        if (error) {
            std::cerr << error_code_name(error.code) << " at " << error.offset << ": "
                      << error.message << '\n';
            std::exit(2);
        }
    }
    GribError error = parser.finish();
    if (error) {
        std::cerr << error_code_name(error.code) << " at " << error.offset << ": "
                  << error.message << '\n';
        std::exit(2);
    }
    const auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(end - start).count();
}

std::size_t option_size(const std::string& argument, std::size_t fallback) {
    try {
        return static_cast<std::size_t>(std::stoull(argument));
    } catch (...) {
        return fallback;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: grib2_bench <file> [--chunk=1048576] [--repeats=3] [--check]\n";
        return 1;
    }
    const std::string path = argv[1];
    std::size_t chunk_size = 1U * 1024U * 1024U;
    int repeats = 3;
    bool check_values = false;
    for (int i = 2; i < argc; ++i) {
        const std::string option = argv[i];
        if (option.rfind("--chunk=", 0) == 0) {
            chunk_size = std::max<std::size_t>(4096, option_size(option.substr(8), chunk_size));
        } else if (option.rfind("--repeats=", 0) == 0) {
            repeats = static_cast<int>(option_size(option.substr(10), repeats));
        } else if (option == "--check") {
            check_values = true;
        }
    }

    double best_seconds = 0.0;
    double best_mib_s = 0.0;
    std::uint64_t bytes = 0;
    CountObserver observer;
    observer.check_values = check_values;
    for (int repeat = 0; repeat < std::max(1, repeats); ++repeat) {
        CountObserver run_observer;
        run_observer.check_values = check_values;
        std::uint64_t run_bytes = 0;
        const double seconds = run_once(path, chunk_size, run_bytes, run_observer);
        const double mib = static_cast<double>(run_bytes) / (1024.0 * 1024.0);
        const double throughput = mib / seconds;
        if (repeat == 0 || throughput > best_mib_s) {
            best_mib_s = throughput;
            best_seconds = seconds;
            bytes = run_bytes;
            observer = run_observer;
        }
        std::cout << "run=" << repeat << " seconds=" << seconds << " throughput_mib_s="
                  << throughput << " values=" << run_observer.values << '\n';
    }

    std::cout << "best_bytes=" << bytes << " best_seconds=" << best_seconds
              << " best_mib_s=" << best_mib_s << " best_mb_s="
              << static_cast<double>(bytes) / best_seconds / 1'000'000.0
              << " batches=" << observer.batches << " checksum=" << observer.checksum << '\n';
    return 0;
}
