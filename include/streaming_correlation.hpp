#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

namespace streamcorr {

enum class CorrelationStatus : std::uint8_t {
    ok = 0,
    insufficient_data,
    zero_variance_x,
    zero_variance_y,
    zero_variance_both,
    invalid_input,
};

constexpr std::string_view status_name(CorrelationStatus status) noexcept {
    switch (status) {
    case CorrelationStatus::ok:
        return "ok";
    case CorrelationStatus::insufficient_data:
        return "insufficient_data";
    case CorrelationStatus::zero_variance_x:
        return "zero_variance_x";
    case CorrelationStatus::zero_variance_y:
        return "zero_variance_y";
    case CorrelationStatus::zero_variance_both:
        return "zero_variance_both";
    case CorrelationStatus::invalid_input:
        return "invalid_input";
    }
    return "invalid_status";
}

struct CorrelationResult {
    CorrelationStatus status = CorrelationStatus::insufficient_data;
    double value = 0.0;
    std::uint64_t count = 0;

    [[nodiscard]] constexpr bool has_value() const noexcept {
        return status == CorrelationStatus::ok;
    }

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return has_value();
    }
};

// Streaming Pearson correlation with a constant-size, mergeable summary.
//
// The summary keeps the first observed pair as a local origin and applies
// Welford's centered co-moment recurrence to the translated values. This keeps
// large common offsets out of the moment accumulation. Centered moments are
// invariant under translation, so summaries with different local origins can be
// combined directly with Chan's parallel merge formula.
//
// Finite monotonic accumulation guarantees that the two diagonal moments stay
// non-negative. The final coefficient is additionally clamped to [-1, 1] to
// absorb the last floating-point rounding step. Non-finite samples are rejected
// and leave the summary in a deterministic invalid_input state.
class BivariateCorrelation {
public:
    BivariateCorrelation() noexcept = default;

    [[nodiscard]] std::uint64_t count() const noexcept { return count_; }
    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] bool invalid() const noexcept { return invalid_; }

    void clear() noexcept {
        *this = BivariateCorrelation{};
    }

    // Adds one finite (x, y) pair. Returns false when the pair is non-finite or
    // cannot be translated into the local coordinate system without overflow.
    bool add(double x, double y) noexcept {
        if (!std::isfinite(x) || !std::isfinite(y)) {
            invalid_ = true;
            return false;
        }

        if (count_ == 0) {
            origin_x_ = x;
            origin_y_ = y;
            count_ = 1;
            return true;
        }

        const double dx = x - origin_x_;
        const double dy = y - origin_y_;
        if (!std::isfinite(dx) || !std::isfinite(dy)) {
            invalid_ = true;
            return false;
        }

        ++count_;
        const double n = static_cast<double>(count_);
        const double inv_n = 1.0 / n;
        const double weight = 1.0 - inv_n;

        const double delta_x = dx - mean_x_;
        const double delta_y = dy - mean_y_;
        mean_x_ = std::fma(delta_x, inv_n, mean_x_);
        mean_y_ = std::fma(delta_y, inv_n, mean_y_);
        m2_x_ = std::fma(delta_x * delta_x, weight, m2_x_);
        m2_y_ = std::fma(delta_y * delta_y, weight, m2_y_);
        co_moment_ = std::fma(delta_x, weight * delta_y, co_moment_);
        return true;
    }

    bool add(std::pair<double, double> pair) noexcept {
        return add(pair.first, pair.second);
    }

    std::size_t add_batch(const double* x, const double* y,
                          std::size_t size) noexcept {
        if (size == 0) {
            return 0;
        }
        if (x == nullptr || y == nullptr) {
            invalid_ = true;
            return 0;
        }

        std::size_t accepted = 0;
        for (std::size_t i = 0; i < size; ++i) {
            accepted += add(x[i], y[i]) ? 1U : 0U;
        }
        return accepted;
    }

    std::size_t add_batch(std::span<const double> x,
                          std::span<const double> y) noexcept {
        if (x.size() != y.size()) {
            invalid_ = true;
        }
        return add_batch(x.data(), y.data(), std::min(x.size(), y.size()));
    }

    template <std::ranges::input_range XRange,
              std::ranges::input_range YRange>
    std::size_t add_ranges(XRange&& x, YRange&& y) {
        auto xi = std::ranges::begin(x);
        auto xe = std::ranges::end(x);
        auto yi = std::ranges::begin(y);
        auto ye = std::ranges::end(y);

        std::size_t accepted = 0;
        while (xi != xe && yi != ye) {
            accepted += add(static_cast<double>(*xi),
                            static_cast<double>(*yi))
                            ? 1U
                            : 0U;
            ++xi;
            ++yi;
        }
        if (xi != xe || yi != ye) {
            invalid_ = true;
        }
        return accepted;
    }

    template <std::ranges::input_range PairRange>
    std::size_t add_pairs(PairRange&& pairs) {
        std::size_t accepted = 0;
        for (auto&& pair : pairs) {
            accepted += add(static_cast<double>(pair.first),
                            static_cast<double>(pair.second))
                            ? 1U
                            : 0U;
        }
        return accepted;
    }

    BivariateCorrelation& merge(const BivariateCorrelation& other) noexcept {
        const bool was_invalid = invalid_;

        if (other.count_ == 0) {
            invalid_ = was_invalid || other.invalid_;
            return *this;
        }
        if (count_ == 0) {
            const bool own_invalid = was_invalid;
            *this = other;
            invalid_ = own_invalid || other.invalid_;
            return *this;
        }

        const std::uint64_t count_a = count_;
        const std::uint64_t count_b = other.count_;
        const double n_a = static_cast<double>(count_a);
        const double n_b = static_cast<double>(count_b);
        const double n = n_a + n_b;
        const double b_fraction = n_b / n;
        const double pair_weight = n_a * b_fraction;

        const double origin_a_x = origin_x_;
        const double origin_a_y = origin_y_;
        const double mean_a_x = mean_x_;
        const double mean_a_y = mean_y_;
        const double m2_a_x = m2_x_;
        const double m2_a_y = m2_y_;
        const double co_a = co_moment_;

        const double origin_b_x = other.origin_x_;
        const double origin_b_y = other.origin_y_;
        const double mean_b_x =
            other.mean_x_ + (origin_b_x - origin_a_x);
        const double mean_b_y =
            other.mean_y_ + (origin_b_y - origin_a_y);

        const double delta_x = mean_b_x - mean_a_x;
        const double delta_y = mean_b_y - mean_a_y;

        origin_x_ = origin_a_x;
        origin_y_ = origin_a_y;
        mean_x_ = std::fma(delta_x, b_fraction, mean_a_x);
        mean_y_ = std::fma(delta_y, b_fraction, mean_a_y);
        m2_x_ = std::fma(delta_x * delta_x, pair_weight,
                         m2_a_x + other.m2_x_);
        m2_y_ = std::fma(delta_y * delta_y, pair_weight,
                         m2_a_y + other.m2_y_);
        co_moment_ = std::fma(delta_x * delta_y, pair_weight,
                              co_a + other.co_moment_);
        count_ = count_a + count_b;
        invalid_ = was_invalid || other.invalid_;
        return *this;
    }

    BivariateCorrelation& operator+=(const BivariateCorrelation& other) noexcept {
        return merge(other);
    }

    [[nodiscard]] BivariateCorrelation
    merged_with(const BivariateCorrelation& other) const noexcept {
        BivariateCorrelation result(*this);
        result.merge(other);
        return result;
    }

    [[nodiscard]] static BivariateCorrelation
    combine(const BivariateCorrelation& a,
            const BivariateCorrelation& b) noexcept {
        return a.merged_with(b);
    }

    [[nodiscard]] CorrelationResult result() const noexcept {
        CorrelationResult out;
        out.count = count_;

        if (invalid_) {
            out.status = CorrelationStatus::invalid_input;
            return out;
        }
        if (count_ < 2) {
            out.status = CorrelationStatus::insufficient_data;
            return out;
        }
        if (!std::isfinite(m2_x_) || !std::isfinite(m2_y_) ||
            !std::isfinite(co_moment_)) {
            out.status = CorrelationStatus::invalid_input;
            return out;
        }

        const bool zero_x = !(m2_x_ > 0.0);
        const bool zero_y = !(m2_y_ > 0.0);
        if (zero_x && zero_y) {
            out.status = CorrelationStatus::zero_variance_both;
            return out;
        }
        if (zero_x) {
            out.status = CorrelationStatus::zero_variance_x;
            return out;
        }
        if (zero_y) {
            out.status = CorrelationStatus::zero_variance_y;
            return out;
        }

        double r = co_moment_ / std::sqrt(m2_x_);
        r /= std::sqrt(m2_y_);
        if (!std::isfinite(r)) {
            out.status = CorrelationStatus::invalid_input;
            return out;
        }

        r = std::clamp(r, -1.0, 1.0);
        out.status = CorrelationStatus::ok;
        out.value = r;
        return out;
    }

    [[nodiscard]] std::optional<double> correlation() const noexcept {
        const CorrelationResult out = result();
        if (!out) {
            return std::nullopt;
        }
        return out.value;
    }

    [[nodiscard]] double correlation_or(double fallback) const noexcept {
        const std::optional<double> r = correlation();
        return r.value_or(fallback);
    }

private:
    std::uint64_t count_ = 0;
    bool invalid_ = false;
    double origin_x_ = 0.0;
    double origin_y_ = 0.0;
    double mean_x_ = 0.0;
    double mean_y_ = 0.0;
    double m2_x_ = 0.0;
    double m2_y_ = 0.0;
    double co_moment_ = 0.0;
};

using StreamingBivariateCorrelation = BivariateCorrelation;
using CorrelationAccumulator = BivariateCorrelation;

} // namespace streamcorr
