#include <wavelet/wavelet.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int failures = 0;

std::string format_error(double value) {
    std::ostringstream stream;
    stream.precision(17);
    stream << std::scientific << value;
    return stream.str();
}

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

double max_absolute_error(const std::vector<double>& expected,
                          const std::vector<double>& actual) {
    if (expected.size() != actual.size()) {
        return std::numeric_limits<double>::infinity();
    }
    double error = 0.0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (!std::isfinite(expected[i]) || !std::isfinite(actual[i])) {
            return std::numeric_limits<double>::infinity();
        }
        error = std::max(error, std::abs(expected[i] - actual[i]));
    }
    return error;
}

double max_scaled_error(const std::vector<double>& expected,
                        const std::vector<double>& actual) {
    if (expected.size() != actual.size()) {
        return std::numeric_limits<double>::infinity();
    }
    double error = 0.0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const double scale = std::max(1.0, std::abs(expected[i]));
        error = std::max(error, std::abs(expected[i] - actual[i]) / scale);
    }
    return error;
}

double global_relative_error(const std::vector<double>& expected,
                             const std::vector<double>& actual) {
    double scale = 1.0;
    for (double value : expected) {
        scale = std::max(scale, std::abs(value));
    }
    return max_absolute_error(expected, actual) / scale;
}

std::vector<double> make_signal(std::size_t size, double scale = 1.0) {
    std::vector<double> result(size);
    double state = 0x12345678u;
    for (std::size_t i = 0; i < size; ++i) {
        state = std::remainder(state * 16807.0 + 17.0, 2147483647.0);
        const double random = (state / 2147483647.0) * 2.0 - 1.0;
        const double envelope = 1.0 + std::sin(static_cast<double>(i) * 0.017);
        result[i] = scale * envelope * random +
                    scale * 1.0e-6 * std::cos(static_cast<double>(i) * 0.21);
    }
    return result;
}

std::size_t raw_index(long long index, std::size_t size,
                      gsb::wavelet::BoundaryMode mode) {
    using gsb::wavelet::BoundaryMode;
    if (size == 0) {
        throw std::logic_error("empty raw_index input");
    }
    if (mode == BoundaryMode::Zero) {
        return static_cast<std::size_t>(-1);
    }
    if (mode == BoundaryMode::Periodic) {
        long long wrapped = index % static_cast<long long>(size);
        if (wrapped < 0) {
            wrapped += static_cast<long long>(size);
        }
        return static_cast<std::size_t>(wrapped);
    }
    if (mode == BoundaryMode::Symmetric) {
        if (size == 1) {
            return 0;
        }
        const long long period = static_cast<long long>(size) * 2;
        long long wrapped = index % period;
        if (wrapped < 0) {
            wrapped += period;
        }
        return wrapped < static_cast<long long>(size)
            ? static_cast<std::size_t>(wrapped)
            : static_cast<std::size_t>(period - 1 - wrapped);
    }
    if (size == 1) {
        return 0;
    }
    const long long period = static_cast<long long>(size - 1) * 2;
    long long wrapped = index % period;
    if (wrapped < 0) {
        wrapped += period;
    }
    return wrapped < static_cast<long long>(size)
        ? static_cast<std::size_t>(wrapped)
        : static_cast<std::size_t>(period - wrapped);
}

std::pair<std::vector<double>, std::vector<double>> reference_single_level(
    const std::vector<double>& input,
    const gsb::wavelet::FilterBank& filters,
    gsb::wavelet::BoundaryMode mode) {
    using gsb::wavelet::BoundaryMode;
    const std::size_t filter_length = filters.dec_lo.size();
    const std::size_t output_length = (input.size() + filter_length - 1) / 2;
    std::vector<double> low(output_length, 0.0);
    std::vector<double> high(output_length, 0.0);
    for (std::size_t k = 0; k < output_length; ++k) {
        for (std::size_t j = 0; j < filter_length; ++j) {
            const long long source =
                static_cast<long long>(2 * k + 1) - static_cast<long long>(j);
            double sample = 0.0;
            if (source >= 0 && static_cast<std::size_t>(source) < input.size()) {
                sample = input[static_cast<std::size_t>(source)];
            } else if (mode != BoundaryMode::Zero) {
                sample = input[raw_index(source, input.size(), mode)];
            }
            low[k] += filters.dec_lo[j] * sample;
            high[k] += filters.dec_hi[j] * sample;
        }
    }
    return {low, high};
}

void test_reference_coefficients() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletTransform;

    const std::vector<double> input = {3, 7, 1, 1, -2, 5, 4, 6, 9, -3, 2};
    for (const auto& filters : {FilterBank::haar(), FilterBank::daubechies(2),
                                FilterBank::daubechies(3), FilterBank::daubechies(4)}) {
        for (BoundaryMode mode : {BoundaryMode::Zero, BoundaryMode::Symmetric,
                                  BoundaryMode::Periodic, BoundaryMode::Reflect}) {
            WaveletTransform transform(filters, mode);
            const auto decomposition = transform.decompose(input, 1);
            const auto reference = reference_single_level(input, filters, mode);
            const double low_error =
                global_relative_error(reference.first, decomposition.approximation);
            const double high_error =
                global_relative_error(reference.second, decomposition.details.front());
            check(low_error < 2.0e-14,
                  "single-level approximation differs from reference, error=" +
                      format_error(low_error) + ", filter length " +
                      std::to_string(filters.dec_lo.size()) + ", mode " +
                      gsb::wavelet::boundary_mode_name(mode));
            check(high_error < 2.0e-14,
                  "single-level detail differs from reference, error=" +
                      format_error(high_error) + ", filter length " +
                      std::to_string(filters.dec_lo.size()) + ", mode " +
                      gsb::wavelet::boundary_mode_name(mode));
        }
    }
}

void test_roundtrip_sizes_and_modes() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletTransform;

    const std::vector<std::size_t> sizes = {
        1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33,
        127, 128, 129, 255, 256, 257, 1000, 1001, 1003, 4097,
        10007, 10009, 10019};
    const std::vector<BoundaryMode> modes = {
        BoundaryMode::Zero, BoundaryMode::Symmetric,
        BoundaryMode::Periodic, BoundaryMode::Reflect,
        BoundaryMode::Periodization};
    const std::vector<FilterBank> filter_sets = {
        FilterBank::haar(), FilterBank::daubechies(2),
        FilterBank::daubechies(3), FilterBank::daubechies(4),
        FilterBank::daubechies(8)};

    for (const auto& filters : filter_sets) {
        for (BoundaryMode mode : modes) {
            WaveletTransform transform(filters, mode);
            for (std::size_t size : sizes) {
                const std::vector<double> original = make_signal(size);
                const int levels = std::min<int>(12, size > 100 ? 12 : 5);
                const auto decomposition = transform.decompose(original, levels);
                const std::vector<double> recovered = transform.reconstruct(decomposition);
                const double error = global_relative_error(original, recovered);
                check(error < 8.0e-12,
                      "roundtrip error " + format_error(error) +
                          " for size " + std::to_string(size) +
                          ", filter length " + std::to_string(filters.dec_lo.size()) +
                          ", mode " + gsb::wavelet::boundary_mode_name(mode));
            }
        }
    }
}

void test_odd_even_alternating_chain() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletTransform;

    const FilterBank filters = FilterBank::daubechies(4);
    WaveletTransform transform(filters, BoundaryMode::Symmetric);
    for (std::size_t size : {1'000'003, 1'000'005, 1'000'007, 3'999'991}) {
        const std::vector<double> original = make_signal(size, 1.0e6);
        const auto decomposition = transform.decompose(original, 12);
        const std::vector<double> recovered = transform.reconstruct(decomposition);
        const double error = global_relative_error(original, recovered);
        check(error < 1.0e-11,
              "long odd/even roundtrip error " + format_error(error) +
                  " for size " + std::to_string(size));
        check(recovered.size() == original.size(),
              "long roundtrip did not restore the exact original length");
        const double boundary_scale =
            std::max(1.0, std::abs(original.front()));
        check(std::abs(recovered.front() - original.front()) / boundary_scale < 1.0e-11,
              "first boundary sample was not restored");
        const double last_scale = std::max(1.0, std::abs(original.back()));
        check(std::abs(recovered.back() - original.back()) / last_scale < 1.0e-11,
              "last boundary sample was not restored");
    }
}

void test_dynamic_range_and_energy() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletTransform;

    const std::size_t size = 65536;
    std::vector<double> original(size);
    for (std::size_t i = 0; i < size; ++i) {
        const double exponent = -6.0 + 12.0 * static_cast<double>(i % 31) / 30.0;
        original[i] = std::sin(static_cast<double>(i) * 0.07) * std::pow(10.0, exponent);
    }

    WaveletTransform transform(FilterBank::daubechies(2), BoundaryMode::Periodization);
    const auto decomposition = transform.decompose(original, 12);
    const std::vector<double> recovered = transform.reconstruct(decomposition);
    const double error = global_relative_error(original, recovered);
    check(error < 1.0e-11,
          "wide dynamic range roundtrip error " + format_error(error));

    double original_energy = 0.0;
    for (double value : original) {
        original_energy += value * value;
    }
    double transformed_energy = 0.0;
    for (double value : decomposition.approximation) {
        transformed_energy += value * value;
    }
    for (const auto& detail : decomposition.details) {
        for (double value : detail) {
            transformed_energy += value * value;
        }
    }
    const double relative_energy_error =
        std::abs(transformed_energy - original_energy) / original_energy;
    check(relative_energy_error < 5.0e-12,
          "orthogonal transform changed energy, relative error=" +
              format_error(relative_energy_error));
}

void test_2d_roundtrip() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletTransform;

    const std::vector<std::pair<std::size_t, std::size_t>> shapes = {
        {1, 1}, {3, 5}, {7, 8}, {9, 13}, {31, 32}, {33, 47}, {129, 131}, {513, 517}};
    for (const auto& filters : {FilterBank::haar(), FilterBank::daubechies(2)}) {
        for (BoundaryMode mode : {BoundaryMode::Zero, BoundaryMode::Symmetric,
                                  BoundaryMode::Periodic, BoundaryMode::Reflect,
                                  BoundaryMode::Periodization}) {
            WaveletTransform transform(filters, mode);
            for (const auto& shape : shapes) {
                const std::size_t rows = shape.first;
                const std::size_t cols = shape.second;
                std::vector<double> original(rows * cols);
                for (std::size_t r = 0; r < rows; ++r) {
                    for (std::size_t c = 0; c < cols; ++c) {
                        original[r * cols + c] =
                            std::sin(static_cast<double>(r) * 0.3) *
                                std::cos(static_cast<double>(c) * 0.17) +
                            0.01 * static_cast<double>((r * 17 + c * 31) % 19);
                    }
                }
                const int levels = std::min<int>(5, std::min<int>(
                    rows > 1 ? 3 : 1, cols > 1 ? 3 : 1));
                const auto decomposition =
                    transform.decompose2d(original, rows, cols, levels);
                const std::vector<double> recovered =
                    transform.reconstruct2d(decomposition);
                const double error = global_relative_error(original, recovered);
                check(error < 8.0e-12,
                      "2D roundtrip error " + format_error(error) +
                          " for " + std::to_string(rows) + "x" +
                          std::to_string(cols) + ", mode " +
                          gsb::wavelet::boundary_mode_name(mode));
            }
        }
    }
}

void test_biorthogonal_filters() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletTransform;

    const FilterBank biorthogonal(
        {1.0, 1.0},
        {-1.0, 1.0},
        {0.5, 0.5},
        {0.5, -0.5});
    for (BoundaryMode mode : {BoundaryMode::Zero, BoundaryMode::Symmetric,
                              BoundaryMode::Periodic, BoundaryMode::Reflect,
                              BoundaryMode::Periodization}) {
        WaveletTransform transform(biorthogonal, mode);
        for (std::size_t size : {1, 2, 3, 7, 16, 17, 1001, 10007}) {
            const std::vector<double> original = make_signal(size);
            const auto decomposition = transform.decompose(original, 12);
            const std::vector<double> recovered = transform.reconstruct(decomposition);
            const double error = global_relative_error(original, recovered);
            check(error < 1.0e-11,
                  "biorthogonal roundtrip error " + format_error(error) +
                      " for size " + std::to_string(size) + ", mode " +
                      gsb::wavelet::boundary_mode_name(mode));
        }
    }
}

void test_high_order_and_metadata_errors() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletError;
    using gsb::wavelet::WaveletTransform;

    WaveletTransform transform(FilterBank::daubechies(10), BoundaryMode::Symmetric);
    const std::vector<double> original = make_signal(10007, 1.0e5);
    const auto decomposition = transform.decompose(original, 12);
    const std::vector<double> recovered = transform.reconstruct(decomposition);
    check(global_relative_error(original, recovered) < 1.0e-11,
          "db10 12-level roundtrip exceeded the precision limit");

    try {
        transform.reconstruct(original.data(), decomposition.details, 10007, {});
        check(false, "empty reconstruction level metadata was accepted");
    } catch (const WaveletError&) {
    }
}

void test_error_handling() {
    using gsb::wavelet::BoundaryMode;
    using gsb::wavelet::FilterBank;
    using gsb::wavelet::WaveletError;
    using gsb::wavelet::WaveletTransform;

    auto expect_error = [](auto&& action, const std::string& description) {
        try {
            action();
            check(false, "expected an exception for " + description);
        } catch (const WaveletError&) {
        } catch (const std::exception& error) {
            check(false, "wrong exception type for " + description + ": " + error.what());
        }
    };

    const std::vector<double> signal = {1.0, 2.0, 3.0};
    WaveletTransform transform;

    expect_error([&] { transform.decompose(signal, 0); }, "zero levels");
    expect_error([&] { transform.decompose(signal, 13); }, "too many levels");
    expect_error([&] { transform.decompose(std::vector<double>{}, 1); }, "empty signal");
    expect_error([&] {
        std::vector<double> bad = signal;
        bad[1] = std::numeric_limits<double>::quiet_NaN();
        transform.decompose(bad, 1);
    }, "NaN signal");
    expect_error([&] {
        std::vector<double> bad = signal;
        bad[1] = std::numeric_limits<double>::infinity();
        transform.decompose(bad, 1);
    }, "infinite signal");
    expect_error([&] {
        WaveletTransform bad(FilterBank({1.0}, {1.0}, {1.0}, {1.0}),
                             BoundaryMode::Symmetric);
        (void)bad;
    }, "one-tap filters");
    expect_error([&] {
        WaveletTransform bad(FilterBank({1.0, 1.0}, {1.0}, {1.0, 1.0}, {1.0, 1.0}),
                             BoundaryMode::Symmetric);
        (void)bad;
    }, "mismatched filter lengths");
    expect_error([&] {
        WaveletTransform bad(FilterBank::haar(), static_cast<BoundaryMode>(99));
        (void)bad;
    }, "unsupported boundary mode");
    expect_error([&] {
        auto filters = FilterBank::haar();
        filters.dec_lo[0] = std::numeric_limits<double>::infinity();
        WaveletTransform bad(filters, BoundaryMode::Symmetric);
        (void)bad;
    }, "non-finite filter");
    expect_error([&] {
        std::vector<double> image(0);
        transform.decompose2d(image, 2, 3, 1);
    }, "empty 2D image");
    expect_error([&] {
        std::vector<double> image(6, 1.0);
        transform.decompose2d(image, 4, 3, 1);
    }, "2D dimension mismatch");
    expect_error([&] {
        auto decomposition = transform.decompose(signal, 1);
        decomposition.coefficients_validated = false;
        decomposition.details[0][0] =
            std::numeric_limits<double>::quiet_NaN();
        transform.reconstruct(decomposition);
    }, "non-finite decomposition coefficient");
}

} // namespace

int main() {
    test_reference_coefficients();
    test_roundtrip_sizes_and_modes();
    test_odd_even_alternating_chain();
    test_dynamic_range_and_energy();
    test_2d_roundtrip();
    test_biorthogonal_filters();
    test_high_order_and_metadata_errors();
    test_error_handling();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all wavelet tests passed\n";
    return EXIT_SUCCESS;
}
