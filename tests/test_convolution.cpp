#include "gsb/convolution.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>

using gsb::ConvMode;
using gsb::Options;
using gsb::OutputSpec;

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
        ++g_failures;
    }
}

#define CHECK(condition) check((condition), #condition, __FILE__, __LINE__)

struct Stats {
    double max_abs = 0.0;
    double max_relative = 0.0;
    size_t index = 0;
};

Stats compare_vectors(const std::vector<double>& expected,
                      const std::vector<double>& actual) {
    Stats stats;
    if (expected.size() != actual.size()) {
        std::printf("SIZE MISMATCH expected=%zu actual=%zu\n", expected.size(), actual.size());
        g_failures++;
        return stats;
    }
    for (size_t i = 0; i < expected.size(); ++i) {
        double error = std::fabs(actual[i] - expected[i]);
        double relative = error / std::max(1.0, std::fabs(expected[i]));
        if (error > stats.max_abs) {
            stats.max_abs = error;
            stats.index = i;
        }
        stats.max_relative = std::max(stats.max_relative, relative);
    }
    return stats;
}

uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
double random_value(double scale = 1.0) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    double unit = static_cast<double>(rng_state >> 11) / 9007199254740992.0;
    return (unit - 0.5) * 2.0 * scale;
}

std::vector<double> direct_full_1d(const std::vector<double>& x,
                                   const std::vector<double>& k) {
    std::vector<double> y(x.size() + k.size() - 1, 0.0);
    for (size_t q = 0; q < y.size(); ++q) {
        for (size_t j = 0; j < k.size(); ++j) {
            if (q >= j && q - j < x.size()) {
                y[q] += x[q - j] * k[j];
            }
        }
    }
    return y;
}

std::vector<double> direct_full_2d(const std::vector<double>& x, size_t h, size_t w,
                                   const std::vector<double>& k, size_t kh, size_t kw) {
    size_t oh = h + kh - 1, ow = w + kw - 1;
    std::vector<double> y(oh * ow, 0.0);
    for (size_t y_row = 0; y_row < h; ++y_row) {
        for (size_t x_col = 0; x_col < w; ++x_col) {
            double value = x[y_row * w + x_col];
            for (size_t ky = 0; ky < kh; ++ky) {
                for (size_t kx = 0; kx < kw; ++kx) {
                    y[(y_row + ky) * ow + (x_col + kx)] +=
                        value * k[ky * kw + kx];
                }
            }
        }
    }
    return y;
}

std::vector<double> window_1d(const std::vector<double>& full, size_t start, size_t count) {
    return std::vector<double>(full.begin() + static_cast<ptrdiff_t>(start),
                               full.begin() + static_cast<ptrdiff_t>(start + count));
}

void test_1d_small_shapes() {
    const size_t signals[] = {1, 2, 3, 4, 7, 8, 15, 16, 17, 31, 32, 33};
    const size_t kernels[] = {1, 2, 3, 4, 5, 8, 13, 16, 17};
    for (size_t n : signals) {
        for (size_t m : kernels) {
            std::vector<double> x(n), k(m);
            for (double& v : x) v = random_value(2.0);
            for (double& v : k) v = random_value(2.0);
            std::vector<double> ref = direct_full_1d(x, k);

            Options full_options;
            full_options.mode = ConvMode::Full;
            auto full = gsb::convolve1d(x.data(), n, k.data(), m, full_options);
            Stats full_stats = compare_vectors(ref, full);
            if (full_stats.max_abs > 1e-11) {
                std::printf("1D full n=%zu m=%zu max_abs=%.3e rel=%.3e\n",
                            n, m, full_stats.max_abs, full_stats.max_relative);
                ++g_failures;
            }

            size_t center = (m - 1) / 2;
            Options same_options;
            same_options.mode = ConvMode::Same;
            auto same = gsb::convolve1d(x.data(), n, k.data(), m, same_options);
            std::vector<double> same_ref = window_1d(ref, center, n);
            Stats same_stats = compare_vectors(same_ref, same);
            if (same_stats.max_abs > 1e-11) {
                std::printf("1D same n=%zu m=%zu max_abs=%.3e rel=%.3e\n",
                            n, m, same_stats.max_abs, same_stats.max_relative);
                ++g_failures;
            }

            for (size_t anchor = 0; anchor < m; ++anchor) {
                Options anchored;
                anchored.mode = ConvMode::Same;
                anchored.center_anchor = false;
                anchored.anchor_row = anchor;
                auto got = gsb::convolve1d(x.data(), n, k.data(), m, anchored);
                auto expected = window_1d(ref, anchor, n);
                Stats stats = compare_vectors(expected, got);
                if (stats.max_abs > 1e-11) {
                    std::printf("1D anchor n=%zu m=%zu a=%zu err=%.3e\n",
                                n, m, anchor, stats.max_abs);
                    ++g_failures;
                }
            }

            Options valid_options;
            valid_options.mode = ConvMode::Valid;
            auto valid = gsb::convolve1d(x.data(), n, k.data(), m, valid_options);
            if (n >= m) {
                size_t count = n - m + 1;
                auto expected = window_1d(ref, m - 1, count);
                Stats stats = compare_vectors(expected, valid);
                if (stats.max_abs > 1e-11) {
                    std::printf("1D valid n=%zu m=%zu err=%.3e\n", n, m, stats.max_abs);
                    ++g_failures;
                }
            } else {
                CHECK(valid.empty());
            }

            auto swapped = gsb::convolve1d(k.data(), m, x.data(), n, full_options);
            Stats swap_stats = compare_vectors(ref, swapped);
            if (swap_stats.max_abs > 1e-11) {
                std::printf("1D commute n=%zu m=%zu err=%.3e\n", n, m, swap_stats.max_abs);
                ++g_failures;
            }
        }
    }
}

void test_2d_small_shapes() {
    const size_t heights[] = {1, 2, 3, 5, 8};
    const size_t widths[] = {1, 2, 3, 5, 8};
    const size_t kernel_h[] = {1, 2, 3, 4};
    const size_t kernel_w[] = {1, 2, 3, 4};
    for (size_t h : heights) {
        for (size_t w : widths) {
            for (size_t kh : kernel_h) {
                for (size_t kw : kernel_w) {
                    std::vector<double> x(h * w), k(kh * kw);
                    for (double& v : x) v = random_value(2.0);
                    for (double& v : k) v = random_value(2.0);
                    auto ref = direct_full_2d(x, h, w, k, kh, kw);
                    Options full;
                    full.mode = ConvMode::Full;
                    auto got = gsb::convolve2d(x.data(), h, w, k.data(), kh, kw, full);
                    Stats stats = compare_vectors(ref, got);
                    if (stats.max_abs > 1e-11) {
                        std::printf("2D full %zux%zu K %zux%zu err=%.3e rel=%.3e\n",
                                    h, w, kh, kw, stats.max_abs, stats.max_relative);
                        ++g_failures;
                    }

                    Options same;
                    same.mode = ConvMode::Same;
                    auto same_got = gsb::convolve2d(x.data(), h, w, k.data(), kh, kw, same);
                    size_t ar = (kh - 1) / 2, ac = (kw - 1) / 2;
                    std::vector<double> same_ref(h * w);
                    for (size_t y = 0; y < h; ++y)
                        for (size_t xcol = 0; xcol < w; ++xcol)
                            same_ref[y * w + xcol] =
                                ref[(y + ar) * (w + kw - 1) + (xcol + ac)];
                    Stats same_stats = compare_vectors(same_ref, same_got);
                    if (same_stats.max_abs > 1e-11) {
                        std::printf("2D same %zux%zu K %zux%zu err=%.3e\n",
                                    h, w, kh, kw, same_stats.max_abs);
                        ++g_failures;
                    }

                    const size_t anchors_r[] = {0, kh - 1};
                    const size_t anchors_c[] = {0, kw - 1};
                    for (size_t ar_custom : anchors_r) {
                        for (size_t ac_custom : anchors_c) {
                            Options anchored;
                            anchored.mode = ConvMode::Same;
                            anchored.center_anchor = false;
                            anchored.anchor_row = ar_custom;
                            anchored.anchor_col = ac_custom;
                            auto anchored_got =
                                gsb::convolve2d(x.data(), h, w, k.data(), kh, kw, anchored);
                            std::vector<double> expected(h * w);
                            size_t full_w = w + kw - 1;
                            for (size_t y = 0; y < h; ++y)
                                for (size_t xcol = 0; xcol < w; ++xcol)
                                    expected[y * w + xcol] =
                                        ref[(y + ar_custom) * full_w + (xcol + ac_custom)];
                            Stats anchor_stats = compare_vectors(expected, anchored_got);
                            if (anchor_stats.max_abs > 1e-11) {
                                std::printf("2D anchor %zux%zu K%zux%zu a%zu,%zu err=%.3e\n",
                                            h, w, kh, kw, ar_custom, ac_custom,
                                            anchor_stats.max_abs);
                                ++g_failures;
                            }
                        }
                    }

                    Options valid;
                    valid.mode = ConvMode::Valid;
                    auto valid_got =
                        gsb::convolve2d(x.data(), h, w, k.data(), kh, kw, valid);
                    if (h >= kh && w >= kw) {
                        size_t oh = h - kh + 1, ow = w - kw + 1;
                        std::vector<double> expected(oh * ow);
                        size_t full_w = w + kw - 1;
                        for (size_t y = 0; y < oh; ++y)
                            for (size_t xcol = 0; xcol < ow; ++xcol)
                                expected[y * ow + xcol] =
                                    ref[(y + kh - 1) * full_w + (xcol + kw - 1)];
                        Stats valid_stats = compare_vectors(expected, valid_got);
                        if (valid_stats.max_abs > 1e-11) {
                            std::printf("2D valid %zux%zu K%zux%zu err=%.3e\n",
                                        h, w, kh, kw, valid_stats.max_abs);
                            ++g_failures;
                        }
                    } else {
                        CHECK(valid_got.empty());
                    }

                    auto swapped = gsb::convolve2d(k.data(), kh, kw, x.data(), h, w, full);
                    Stats swap_stats = compare_vectors(ref, swapped);
                    if (swap_stats.max_abs > 1e-11) {
                        std::printf("2D commute %zux%zu K%zux%zu err=%.3e\n",
                                    h, w, kh, kw, swap_stats.max_abs);
                        ++g_failures;
                    }
                }
            }
        }
    }
}

void test_fft_paths_and_numerics() {
    {
        const size_t n = 100000, m = 1000;
        std::vector<double> x(n), k(m);
        for (double& v : x) v = random_value(3.0);
        for (double& v : k) v = random_value(3.0);
        auto ref = direct_full_1d(x, k);
        Options full;
        full.mode = ConvMode::Full;
        auto got = gsb::convolve1d(x.data(), n, k.data(), m, full);
        Stats stats = compare_vectors(ref, got);
        std::printf("FFT1D n=%zu m=%zu max_abs=%.3e max_rel=%.3e at=%zu\n",
                    n, m, stats.max_abs, stats.max_relative, stats.index);
        CHECK(stats.max_abs <= 1e-11);
    }
    {
        const size_t n = 524287, m = 131;
        std::vector<double> x(n), k(m);
        for (double& v : x) v = random_value(1.0);
        for (double& v : k) v = random_value(1.0);
        auto ref = direct_full_1d(x, k);
        Options same;
        same.mode = ConvMode::Same;
        auto got = gsb::convolve1d(x.data(), n, k.data(), m, same);
        size_t center = (m - 1) / 2;
        auto expected = window_1d(ref, center, n);
        Stats stats = compare_vectors(expected, got);
        std::printf("Prime1D n=%zu m=%zu max_abs=%.3e max_rel=%.3e\n",
                    n, m, stats.max_abs, stats.max_relative);
        CHECK(stats.max_abs <= 1e-11);
    }
    {
        const size_t n = 1000, m = 131;
        std::vector<double> x(n), k(m);
        for (double& v : x) v = random_value(1.0);
        for (double& v : k) v = 0.0;
        double dc = 1.0e8;
        for (double& v : x) v += dc;
        for (size_t j = 0; j < m; ++j) {
            k[j] = (j == m / 2 ? 1.0 : 0.0) - 1.0 / static_cast<double>(m);
        }
        x[n / 2] += 1.0e-7;
        auto ref = direct_full_1d(x, k);
        Options full;
        full.mode = ConvMode::Full;
        auto got = gsb::convolve1d(x.data(), n, k.data(), m, full);
        Stats stats = compare_vectors(ref, got);
        std::printf("DC1D max_abs=%.3e max_rel(normalized)=%.3e ref_at=%g got=%g\n",
                    stats.max_abs, stats.max_relative,
                    ref[stats.index], got[stats.index]);
        CHECK(stats.max_abs <= 1e-11);
    }
    {
        const size_t n = 20000, m = 1000;
        std::vector<double> x(n), k(m);
        for (size_t i = 0; i < n; ++i) {
            double scale = std::pow(10.0, static_cast<double>(i % 8) - 4.0);
            x[i] = random_value(scale);
        }
        for (size_t j = 0; j < m; ++j) {
            double scale = std::pow(10.0, static_cast<double>(j % 6) - 3.0);
            k[j] = random_value(scale);
        }
        auto ref = direct_full_1d(x, k);
        Options full;
        full.mode = ConvMode::Full;
        auto got = gsb::convolve1d(x.data(), n, k.data(), m, full);
        double worst_allclose = 0.0;
        double worst_tail_abs = 0.0;
        size_t tail_index = 0;
        for (size_t i = 0; i < ref.size(); ++i) {
            double error = std::fabs(got[i] - ref[i]);
            worst_allclose = std::max(worst_allclose, error / (1.0 + std::fabs(ref[i])));
            if (std::fabs(ref[i]) < 1.0) {
                if (error > worst_tail_abs) {
                    worst_tail_abs = error;
                    tail_index = i;
                }
            }
        }
        std::printf("Dynamic1D worst_allclose=%.3e tail_max_abs=%.3e at=%zu ref=%.3e got=%.3e\n",
                    worst_allclose, worst_tail_abs, tail_index,
                    ref[tail_index], got[tail_index]);
        CHECK(worst_allclose <= 1e-11);
    }
    {
        const size_t h = 128, w = 128, kh = 33, kw = 17;
        std::vector<double> x(h * w), k(kh * kw);
        for (double& v : x) v = random_value(2.0);
        for (double& v : k) v = random_value(2.0);
        auto ref = direct_full_2d(x, h, w, k, kh, kw);
        Options full;
        full.mode = ConvMode::Full;
        auto got = gsb::convolve2d(x.data(), h, w, k.data(), kh, kw, full);
        Stats stats = compare_vectors(ref, got);
        std::printf("FFT2D %zux%zu K%zux%zu max_abs=%.3e rel=%.3e\n",
                    h, w, kh, kw, stats.max_abs, stats.max_relative);
        CHECK(stats.max_abs <= 1e-11);
    }
    {
        const size_t h = 37, w = 257, kh = 5, kw = 97;
        std::vector<double> x(h * w), k(kh * kw);
        for (double& v : x) v = random_value(1.0);
        for (double& v : k) v = random_value(1.0);
        auto ref = direct_full_2d(x, h, w, k, kh, kw);
        Options anchored;
        anchored.mode = ConvMode::Same;
        anchored.center_anchor = false;
        anchored.anchor_row = 0;
        anchored.anchor_col = kw - 1;
        auto got = gsb::convolve2d(x.data(), h, w, k.data(), kh, kw, anchored);
        size_t full_w = w + kw - 1;
        std::vector<double> expected(h * w);
        for (size_t y = 0; y < h; ++y)
            for (size_t xcol = 0; xcol < w; ++xcol)
                expected[y * w + xcol] = ref[y * full_w + (xcol + kw - 1)];
        Stats stats = compare_vectors(expected, got);
        std::printf("Asymmetric2D max_abs=%.3e rel=%.3e\n", stats.max_abs, stats.max_relative);
        CHECK(stats.max_abs <= 1e-11);
    }
}

void test_correlation_autocorrelation_and_edges() {
    std::vector<double> x = {1.0, 2.0, 3.0, 4.0, 5.0};
    std::vector<double> k = {0.5, -1.0, 2.0};
    Options full;
    full.mode = ConvMode::Full;
    auto conv = gsb::convolve1d(x.data(), x.size(), k.data(), k.size(), full);
    std::vector<double> flipped(k.rbegin(), k.rend());
    auto corr = gsb::correlate1d(x.data(), x.size(), k.data(), k.size(), full);
    auto corr_via_conv = gsb::convolve1d(x.data(), x.size(), flipped.data(), flipped.size(), full);
    Stats stats = compare_vectors(corr_via_conv, corr);
    CHECK(stats.max_abs <= 1e-12);

    Options same_center;
    same_center.mode = ConvMode::Same;
    auto ac = gsb::autocorrelate1d(x.data(), x.size(), same_center);
    CHECK(ac.size() == x.size());
    double energy = 0.0;
    for (double v : x) energy += v * v;
    size_t center = (x.size() - 1) / 2;
    CHECK(std::fabs(ac[center] - energy) <= 1e-10 * std::max(1.0, energy));

    Options ac_full;
    ac_full.mode = ConvMode::Full;
    auto acf = gsb::autocorrelate1d(x.data(), x.size(), ac_full);
    CHECK(acf.size() == 2 * x.size() - 1);
    for (size_t i = 0; i < acf.size(); ++i) {
        CHECK(std::fabs(acf[i] - acf[acf.size() - 1 - i]) <= 1e-10);
    }

    std::vector<double> image2d = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0};
    Options ac2d_options;
    ac2d_options.mode = ConvMode::Full;
    auto ac2d = gsb::autocorrelate2d(image2d.data(), 2, 3, ac2d_options);
    const size_t ac2_rows = 3, ac2_cols = 5;
    CHECK(ac2d.size() == ac2_rows * ac2_cols);
    double energy2d = 0.0;
    for (double value : image2d) energy2d += value * value;
    size_t center2d = (2 - 1) * ac2_cols + (3 - 1);
    CHECK(std::fabs(ac2d[center2d] - energy2d) <= 1e-10 * std::max(1.0, energy2d));
    for (size_t y = 0; y < ac2_rows; ++y) {
        for (size_t x = 0; x < ac2_cols; ++x) {
            size_t mirrored = (ac2_rows - 1 - y) * ac2_cols + (ac2_cols - 1 - x);
            CHECK(std::fabs(ac2d[y * ac2_cols + x] - ac2d[mirrored]) <= 1e-9);
        }
    }

    std::vector<double> singleton = {2.5};
    auto scaled = gsb::convolve1d(x.data(), x.size(), singleton.data(), 1, same_center);
    CHECK(scaled.size() == x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        CHECK(std::fabs(scaled[i] - 2.5 * x[i]) <= 1e-12);
    }

    std::vector<double> small_signal = {1.0, -2.0};
    std::vector<double> large_kernel(7, 1.0);
    Options same;
    same.mode = ConvMode::Same;
    auto large_kernel_same =
        gsb::convolve1d(small_signal.data(), small_signal.size(),
                        large_kernel.data(), large_kernel.size(), same);
    CHECK(large_kernel_same.size() == small_signal.size());
    Options valid;
    valid.mode = ConvMode::Valid;
    auto large_kernel_valid =
        gsb::convolve1d(small_signal.data(), small_signal.size(),
                        large_kernel.data(), large_kernel.size(), valid);
    CHECK(large_kernel_valid.empty());
    Options full_mode;
    full_mode.mode = ConvMode::Full;
    auto large_kernel_full =
        gsb::convolve1d(small_signal.data(), small_signal.size(),
                        large_kernel.data(), large_kernel.size(), full_mode);
    CHECK(large_kernel_full.size() == small_signal.size() + large_kernel.size() - 1);

    bool threw = false;
    try {
        gsb::convolve1d(x.data(), 0, k.data(), k.size(), full);
    } catch (const gsb::ConvolutionError&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        gsb::convolve1d(x.data(), x.size(), k.data(), 0, full);
    } catch (const gsb::ConvolutionError&) {
        threw = true;
    }
    CHECK(threw);
    std::vector<double> bad = x;
    bad[2] = std::numeric_limits<double>::infinity();
    threw = false;
    try {
        gsb::convolve1d(bad.data(), bad.size(), k.data(), k.size(), full);
    } catch (const gsb::ConvolutionError&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    std::vector<double> nan_kernel = k;
    nan_kernel[1] = std::nan("");
    try {
        gsb::convolve1d(x.data(), x.size(), nan_kernel.data(), nan_kernel.size(), full);
    } catch (const gsb::ConvolutionError&) {
        threw = true;
    }
    CHECK(threw);
    Options bad_anchor;
    bad_anchor.mode = ConvMode::Same;
    bad_anchor.center_anchor = false;
    bad_anchor.anchor_row = 99;
    threw = false;
    try {
        gsb::convolve1d(x.data(), x.size(), k.data(), k.size(), bad_anchor);
    } catch (const gsb::ConvolutionError&) {
        threw = true;
    }
    CHECK(threw);

    std::vector<double> field = {1, 2, 3, 4};
    std::vector<double> kernel2 = {1, 0, 0, 1};
    Options bad_2d_anchor;
    bad_2d_anchor.mode = ConvMode::Same;
    bad_2d_anchor.center_anchor = false;
    bad_2d_anchor.anchor_row = 0;
    bad_2d_anchor.anchor_col = 4;
    threw = false;
    try {
        gsb::convolve2d(field.data(), 2, 2, kernel2.data(), 2, 2, bad_2d_anchor);
    } catch (const gsb::ConvolutionError&) {
        threw = true;
    }
    CHECK(threw);
}

}  // namespace

int main() {
    test_1d_small_shapes();
    test_2d_small_shapes();
    test_fft_paths_and_numerics();
    test_correlation_autocorrelation_and_edges();
    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("TESTS FAILED: %d\n", g_failures);
    return 1;
}
