#include "streaming_correlation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string_view expression, int line) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
}

void check_close(double actual, double expected, double tolerance,
                 std::string_view expression, int line) {
    const double error = std::abs(actual - expected);
    if (!(error <= tolerance)) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << expression
                  << " actual=" << actual << " expected=" << expected
                  << " error=" << error << " tolerance=" << tolerance << '\n';
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)
#define CHECK_CLOSE(actual, expected, tolerance)                              \
    check_close((actual), (expected), (tolerance),                            \
                #actual " ~= " #expected, __LINE__)

class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}

    double unit() {
        state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(state_ >> 11) * 0x1.0p-53;
    }

    double symmetric() {
        return unit() * 2.0 - 1.0;
    }

private:
    std::uint64_t state_;
};

struct CompensatedSum {
    double sum = 0.0;
    double correction = 0.0;

    void add(double value) {
        const double updated = sum + value;
        if (std::abs(sum) >= std::abs(value)) {
            correction += (sum - updated) + value;
        } else {
            correction += (value - updated) + sum;
        }
        sum = updated;
    }

    double value() const {
        return sum + correction;
    }
};

class ReferenceCorrelation {
public:
    void add(double x, double y) {
        if (count == 0) {
            origin_x = x;
            origin_y = y;
            ++count;
            return;
        }

        const double dx = x - origin_x;
        const double dy = y - origin_y;
        sum_x.add(dx);
        sum_y.add(dy);
        sum_xx.add(dx * dx);
        sum_yy.add(dy * dy);
        sum_xy.add(dx * dy);
        ++count;
    }

    double correlation() const {
        if (count < 2) {
            return 0.0;
        }
        const double n = static_cast<double>(count);
        const double cxx = sum_xx.value() - sum_x.value() * sum_x.value() / n;
        const double cyy = sum_yy.value() - sum_y.value() * sum_y.value() / n;
        const double cxy = sum_xy.value() - sum_x.value() * sum_y.value() / n;
        if (!(cxx > 0.0) || !(cyy > 0.0)) {
            return 0.0;
        }
        double r = cxy / std::sqrt(cxx) / std::sqrt(cyy);
        if (!std::isfinite(r)) {
            return 0.0;
        }
        return std::clamp(r, -1.0, 1.0);
    }

private:
    std::uint64_t count = 0;
    double origin_x = 0.0;
    double origin_y = 0.0;
    CompensatedSum sum_x;
    CompensatedSum sum_y;
    CompensatedSum sum_xx;
    CompensatedSum sum_yy;
    CompensatedSum sum_xy;
};

void test_degenerate_states() {
    using streamcorr::BivariateCorrelation;
    using streamcorr::CorrelationStatus;

    BivariateCorrelation empty;
    const auto empty_result = empty.result();
    CHECK(empty_result.status == CorrelationStatus::insufficient_data);
    CHECK(empty_result.count == 0);
    CHECK(empty_result.value == 0.0);
    CHECK(!empty_result.has_value());
    CHECK(!empty.correlation().has_value());
    CHECK(empty.correlation_or(42.0) == 42.0);

    BivariateCorrelation single;
    CHECK(single.add(1.0e9, -1.0e9));
    CHECK(single.result().status == CorrelationStatus::insufficient_data);
    CHECK(single.result().value == 0.0);

    BivariateCorrelation constant_x;
    for (int i = 0; i < 100; ++i) {
        CHECK(constant_x.add(1.0e9, 1.0e9 + static_cast<double>(i)));
    }
    CHECK(constant_x.result().status == CorrelationStatus::zero_variance_x);
    CHECK(constant_x.result().value == 0.0);

    BivariateCorrelation constant_y;
    for (int i = 0; i < 100; ++i) {
        CHECK(constant_y.add(-1.0e9 + static_cast<double>(i * i), 7.25));
    }
    CHECK(constant_y.result().status == CorrelationStatus::zero_variance_y);
    CHECK(constant_y.result().value == 0.0);

    BivariateCorrelation constant_both;
    for (int i = 0; i < 100; ++i) {
        CHECK(constant_both.add(1.0e9, -1.0e9));
    }
    CHECK(constant_both.result().status ==
          CorrelationStatus::zero_variance_both);
    CHECK(constant_both.result().value == 0.0);
}

void test_affine_and_offset() {
    using streamcorr::BivariateCorrelation;
    using streamcorr::CorrelationStatus;

    BivariateCorrelation positive;
    BivariateCorrelation negative;
    BivariateCorrelation offset_positive;
    for (int i = 0; i < 20000; ++i) {
        const double x = static_cast<double>(i - 10000) * 0.001;
        const double y = 2.0 * x;
        CHECK(positive.add(x, y));
        CHECK(negative.add(x, -y));

        const double bx = 1.0e9 + x;
        const double by = -1.0e9 + y;
        CHECK(offset_positive.add(bx, by));
    }

    const auto positive_result = positive.result();
    const auto negative_result = negative.result();
    const auto offset_result = offset_positive.result();
    CHECK(positive_result.status == CorrelationStatus::ok);
    CHECK(negative_result.status == CorrelationStatus::ok);
    CHECK(offset_result.status == CorrelationStatus::ok);
    CHECK_CLOSE(positive_result.value, 1.0, 1.0e-14);
    CHECK_CLOSE(negative_result.value, -1.0, 1.0e-14);
    CHECK_CLOSE(offset_result.value, 1.0, 2.0e-7);
}

void test_translation_and_scaling() {
    using streamcorr::BivariateCorrelation;

    Rng rng(0x123456789abcdefULL);
    std::vector<double> x;
    std::vector<double> y;
    x.reserve(50000);
    y.reserve(50000);
    for (int i = 0; i < 50000; ++i) {
        const double xv = 2.0 * rng.symmetric();
        const double yv = 0.75 * xv + 0.5 * rng.symmetric();
        x.push_back(xv);
        y.push_back(yv);
    }

    BivariateCorrelation base;
    BivariateCorrelation translated;
    BivariateCorrelation scaled;
    BivariateCorrelation x_negated;
    BivariateCorrelation y_negated;
    for (std::size_t i = 0; i < x.size(); ++i) {
        CHECK(base.add(x[i], y[i]));
        CHECK(translated.add(1.0e9 + x[i], -1.0e9 + y[i]));
        CHECK(scaled.add(x[i] * 1048576.0, y[i] * 0.125));
        CHECK(x_negated.add(-x[i], y[i]));
        CHECK(y_negated.add(x[i], -y[i]));
    }

    const double base_r = base.result().value;
    CHECK_CLOSE(translated.result().value, base_r, 1.0e-8);
    CHECK_CLOSE(scaled.result().value, base_r, 1.0e-13);
    CHECK(x_negated.result().value == -base_r);
    CHECK(y_negated.result().value == -base_r);

    BivariateCorrelation integer_base;
    BivariateCorrelation integer_shifted;
    for (int i = 0; i < 20000; ++i) {
        const double xv = 1.0e9 + static_cast<double>(i);
        const double yv = -1.0e9 + static_cast<double>((i * 37) % 101);
        CHECK(integer_base.add(xv, yv));
        CHECK(integer_shifted.add(xv + 123456789.0, yv - 987654321.0));
    }
    CHECK(integer_base.result().value == integer_shifted.result().value);
}

void test_batch_input() {
    using streamcorr::BivariateCorrelation;

    Rng rng(0xfeedfacecafebeefULL);
    std::vector<double> x(10000);
    std::vector<double> y(10000);
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = 1.0e9 + rng.symmetric();
        y[i] = -1.0e9 + 0.4 * (x[i] - 1.0e9) + rng.symmetric();
    }

    BivariateCorrelation incremental;
    for (std::size_t i = 0; i < x.size(); ++i) {
        CHECK(incremental.add(x[i], y[i]));
    }

    BivariateCorrelation batch;
    CHECK(batch.add_batch(x.data(), y.data(), x.size()) == x.size());
    BivariateCorrelation spans;
    CHECK(spans.add_batch(std::span<const double>(x),
                          std::span<const double>(y)) == x.size());
    BivariateCorrelation ranges;
    CHECK(ranges.add_ranges(x, y) == x.size());

    std::vector<std::pair<double, double>> pairs;
    pairs.reserve(x.size());
    for (std::size_t i = 0; i < x.size(); ++i) {
        pairs.emplace_back(x[i], y[i]);
    }
    BivariateCorrelation pair_range;
    CHECK(pair_range.add_pairs(pairs) == pairs.size());

    CHECK(incremental.result().value == batch.result().value);
    CHECK(batch.result().value == spans.result().value);
    CHECK(spans.result().value == ranges.result().value);
    CHECK(ranges.result().value == pair_range.result().value);

    BivariateCorrelation mismatched;
    CHECK(mismatched.add_batch(std::span<const double>(x.data(), 10),
                               std::span<const double>(y.data(), 9)) == 9);
    CHECK(mismatched.invalid());
    CHECK(mismatched.result().status ==
          streamcorr::CorrelationStatus::invalid_input);

    BivariateCorrelation null_batch;
    CHECK(null_batch.add_batch(nullptr, nullptr, 1) == 0);
    CHECK(null_batch.invalid());
}

void test_merge() {
    using streamcorr::BivariateCorrelation;

    Rng rng(0xabcdef0123456789ULL);
    constexpr std::size_t total = 300000;
    std::vector<double> x(total);
    std::vector<double> y(total);
    for (std::size_t i = 0; i < total; ++i) {
        const double xv = 1.0e9 + rng.symmetric();
        const double yv = -1.0e9 + 0.6 * (xv - 1.0e9) + rng.symmetric();
        x[i] = xv;
        y[i] = yv;
    }

    BivariateCorrelation full;
    ReferenceCorrelation reference;
    for (std::size_t i = 0; i < total; ++i) {
        CHECK(full.add(x[i], y[i]));
        reference.add(x[i], y[i]);
    }
    const double full_r = full.result().value;
    CHECK_CLOSE(full_r, reference.correlation(), 1.0e-10);

    std::vector<BivariateCorrelation> shards;
    std::size_t begin = 0;
    std::uint64_t split = 0x9e3779b97f4a7c15ULL;
    while (begin < total) {
        split = split * 6364136223846793005ULL + 1442695040888963407ULL;
        const std::size_t length =
            1 + static_cast<std::size_t>(split % 31000ULL);
        const std::size_t end = std::min(total, begin + length);
        BivariateCorrelation shard;
        for (std::size_t i = begin; i < end; ++i) {
            CHECK(shard.add(x[i], y[i]));
        }
        shards.push_back(shard);
        begin = end;
    }

    BivariateCorrelation linear_merge;
    for (const auto& shard : shards) {
        linear_merge.merge(shard);
    }

    std::vector<BivariateCorrelation> level = shards;
    while (level.size() > 1) {
        std::vector<BivariateCorrelation> next;
        next.reserve((level.size() + 1) / 2);
        for (std::size_t i = 0; i < level.size(); i += 2) {
            if (i + 1 == level.size()) {
                next.push_back(level[i]);
            } else {
                next.push_back(level[i].merged_with(level[i + 1]));
            }
        }
        level = std::move(next);
    }

    CHECK(linear_merge.result().count == total);
    CHECK(level.front().result().count == total);
    CHECK_CLOSE(linear_merge.result().value, full_r, 5.0e-13);
    CHECK_CLOSE(level.front().result().value, full_r, 5.0e-13);
    CHECK_CLOSE(linear_merge.result().value, reference.correlation(), 1.0e-12);
    CHECK_CLOSE(level.front().result().value, reference.correlation(), 1.0e-12);

    BivariateCorrelation self_merge = full;
    self_merge.merge(self_merge);
    CHECK(self_merge.result().count == 2 * total);
    CHECK_CLOSE(self_merge.result().value, full_r, 1.0e-15);

    BivariateCorrelation empty_merge = full.merged_with(BivariateCorrelation{});
    CHECK(empty_merge.result().value == full_r);
    BivariateCorrelation from_empty;
    from_empty.merge(full);
    CHECK(from_empty.result().value == full_r);
}

void test_bounds_and_invalid_inputs() {
    using streamcorr::BivariateCorrelation;
    using streamcorr::CorrelationStatus;

    Rng rng(0x0ddc0ffee1234567ULL);
    for (int trial = 0; trial < 12; ++trial) {
        BivariateCorrelation corr;
        const double magnitude = std::pow(10.0, trial - 3);
        for (int i = 0; i < 10000; ++i) {
            const double x = 1.0e9 + magnitude * rng.symmetric();
            const double y = -1.0e9 + magnitude * rng.symmetric();
            CHECK(corr.add(x, y));
        }
        const auto result = corr.result();
        if (result.status == CorrelationStatus::ok) {
            CHECK(std::isfinite(result.value));
            CHECK(result.value >= -1.0);
            CHECK(result.value <= 1.0);
        } else {
            CHECK(result.value == 0.0);
        }
    }

    BivariateCorrelation nan_input;
    CHECK(!nan_input.add(std::numeric_limits<double>::quiet_NaN(), 1.0));
    CHECK(!nan_input.add(1.0, std::numeric_limits<double>::infinity()));
    CHECK(nan_input.result().status == CorrelationStatus::invalid_input);
    CHECK(nan_input.result().value == 0.0);
    CHECK(!nan_input.correlation().has_value());

    BivariateCorrelation overflow_translation;
    CHECK(overflow_translation.add(-std::numeric_limits<double>::max(), 0.0));
    CHECK(!overflow_translation.add(std::numeric_limits<double>::max(), 0.0));
    CHECK(overflow_translation.result().status ==
          CorrelationStatus::invalid_input);
    CHECK(overflow_translation.result().value == 0.0);
}

} // namespace

int main() {
    test_degenerate_states();
    test_affine_and_offset();
    test_translation_and_scaling();
    test_batch_input();
    test_merge();
    test_bounds_and_invalid_inputs();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all correlation tests passed\n";
    return 0;
}
