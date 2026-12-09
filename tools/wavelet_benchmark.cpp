#include <wavelet/wavelet.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <vector>

int main(int argc, char** argv) {
    const std::size_t channels =
        argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10)) : 20;
    const std::size_t length =
        argc > 2 ? static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10))
                 : 1'000'003;
    const int levels = argc > 3 ? std::atoi(argv[3]) : 12;
    const std::string filter_name = argc > 4 ? argv[4] : "db4";
    const std::string mode_name = argc > 5 ? argv[5] : "symmetric";
    const bool reconstruct = argc <= 6 || std::string(argv[6]) != "forward";

    gsb::wavelet::FilterBank filters;
    try {
        filters = gsb::wavelet::FilterBank::named(filter_name);
    } catch (...) {
        filters = gsb::wavelet::FilterBank::daubechies(std::atoi(filter_name.c_str()));
    }
    const gsb::wavelet::BoundaryMode mode =
        gsb::wavelet::parse_boundary_mode(mode_name);
    const gsb::wavelet::WaveletTransform transform(filters, mode);

    std::vector<double> input(length);
    std::uint32_t state = 0x12345678U;
    for (std::size_t i = 0; i < length; ++i) {
        state = state * 1664525U + 1013904223U;
        const double noise =
            (static_cast<double>(state) / 2147483648.0) - 1.0;
        input[i] = 1.0e6 * noise +
                   1.0e4 * std::sin(static_cast<double>(i) * 0.0031) +
                   1.0e-3 * std::cos(static_cast<double>(i) * 0.37);
    }

    double accumulator = 0.0;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t channel = 0; channel < channels; ++channel) {
        const auto decomposition = transform.decompose(input, levels);
        if (reconstruct) {
            const auto reconstruction = transform.reconstruct(decomposition);
            for (std::size_t i = 0; i < reconstruction.size(); i += 257) {
                accumulator += reconstruction[i];
            }
        } else {
            accumulator += decomposition.approximation.front();
        }
    }
    const auto finish = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(finish - start).count();

    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
    double peak_megabytes = 0.0;
#if defined(__APPLE__)
    peak_megabytes = static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    peak_megabytes = static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif

    std::cout << std::fixed << std::setprecision(6)
              << "channels=" << channels
              << " length=" << length
              << " levels=" << levels
              << " filter=" << filter_name
              << " mode=" << mode_name
              << " reconstruct=" << (reconstruct ? "yes" : "no")
              << " seconds=" << seconds
              << " peak_rss_mb=" << peak_megabytes
              << " checksum=" << accumulator << '\n';
    return 0;
}
