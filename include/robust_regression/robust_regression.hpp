#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#if defined(ROBUST_REGRESSION_TRACE)
#include <cstdio>
#endif
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace robust_regression {

inline constexpr double kMadConsistency = 1.4826;
inline constexpr double kDefaultTukeyC = 4.685;
inline constexpr double kDefaultClip = 1.0e6;

struct RobustRegressionOptions {
    std::size_t max_reservoir_samples = 57344;
    std::size_t max_ogk_samples = 8192;
    std::size_t max_irls_iterations = 24;
    std::size_t max_features = 256;
    std::size_t memory_budget_bytes = 10ULL * 1024ULL * 1024ULL;
    double tukey_c = kDefaultTukeyC;
    double clip_standardized = kDefaultClip;
    double convergence_tolerance = 1.0e-13;
    std::uint64_t reservoir_seed = 0x243f6a8885a308d3ULL;
    bool use_raw_wls_when_clean = true;
    bool enable_leverage_weights = true;
    bool enable_irls = true;
};

struct RegressionResult {
    std::vector<double> coefficients;
    std::vector<double> slopes;
    double intercept = 0.0;
    double residual_scale = 0.0;
    double scale = 0.0;
    double sigma = 0.0;
    double slope = 0.0;
    double weight_sum = 0.0;
    std::size_t samples = 0;
    std::size_t count = 0;
    std::size_t iterations = 0;
    bool converged = true;
    bool robust = false;
    bool perfect_fit = false;
    bool valid = false;

    [[nodiscard]] double coef(std::size_t j) const noexcept {
        return j < coefficients.size() ? coefficients[j] : 0.0;
    }

    [[nodiscard]] double slope_at(std::size_t j = 0) const noexcept {
        return coef(j);
    }

    [[nodiscard]] double get_slope(std::size_t j = 0) const noexcept {
        return coef(j);
    }

    [[nodiscard]] double get_intercept() const noexcept { return intercept; }

    [[nodiscard]] double get_residual_scale() const noexcept {
        return residual_scale;
    }
};

namespace detail {

inline double finite_or(double v, double fallback = 0.0) noexcept {
    return std::isfinite(v) ? v : fallback;
}

inline double clamp_finite(double v, double clip) noexcept {
    if (!std::isfinite(v)) {
        return std::signbit(v) ? -clip : clip;
    }
    if (v > clip) return clip;
    if (v < -clip) return -clip;
    return v;
}

inline std::uint64_t splitmix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31U);
}

struct WeightedValue {
    double value;
    double weight;
};

inline double weighted_median_inplace(std::vector<WeightedValue>& values,
                                      std::size_t n,
                                      std::vector<WeightedValue>& scratch) {
    if (n == 0) return 0.0;
    scratch.resize(n);
    double total = 0.0;
    std::size_t used = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double v = values[i].value;
        const double w = values[i].weight;
        if (!std::isfinite(v) || !std::isfinite(w) || w <= 0.0) continue;
        scratch[used].value = v;
        scratch[used].weight = w;
        total += w;
        ++used;
    }
    if (used == 0 || total <= 0.0) return 0.0;

    std::sort(scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(used),
              [](const WeightedValue& a, const WeightedValue& b) {
                  return a.value < b.value;
              });

    const double half = total * 0.5;
    double cumulative = 0.0;
    for (std::size_t i = 0; i < used; ++i) {
        cumulative += scratch[i].weight;
        if (cumulative >= half) return scratch[i].value;
    }
    return scratch[used - 1].value;
}

inline double weighted_median(const std::vector<double>& values,
                              const std::vector<double>& weights) {
    std::vector<WeightedValue> pairs(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        pairs[i] = {values[i], weights[i]};
    }
    std::vector<WeightedValue> scratch(values.size());
    return weighted_median_inplace(pairs, values.size(), scratch);
}

inline double weighted_mad(const std::vector<double>& values,
                           const std::vector<double>& weights) {
    if (values.empty()) return 0.0;
    const double center = weighted_median(values, weights);
    std::vector<double> deviations(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        deviations[i] = std::abs(values[i] - center);
    }
    return kMadConsistency * weighted_median(deviations, weights);
}

inline void symmetrize(std::vector<double>& a, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if (!std::isfinite(a[i * n + j]) || !std::isfinite(a[j * n + i])) {
                a[i * n + j] = a[j * n + i] = 0.0;
            } else {
                const double v = 0.5 * (a[i * n + j] + a[j * n + i]);
                a[i * n + j] = a[j * n + i] = v;
            }
        }
        if (!std::isfinite(a[i * n + i])) a[i * n + i] = 0.0;
    }
}

struct EigenResult {
    std::vector<double> values;
    std::vector<double> vectors;
};

inline EigenResult jacobi_eigen(std::vector<double> a, std::size_t n) {
    EigenResult out;
    out.values.assign(n, 0.0);
    out.vectors.assign(n * n, 0.0);
    if (n == 0) return out;

    symmetrize(a, n);
    for (std::size_t i = 0; i < n; ++i) out.vectors[i * n + i] = 1.0;

    const std::size_t max_sweeps = std::max<std::size_t>(20, 8 * n);
    for (std::size_t sweep = 0; sweep < max_sweeps; ++sweep) {
        double diagonal = 0.0;
        double off_diagonal = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            diagonal += a[i * n + i] * a[i * n + i];
            for (std::size_t j = i + 1; j < n; ++j) {
                off_diagonal += a[i * n + j] * a[i * n + j];
            }
        }
        if (off_diagonal <= 1.0e-30 * std::max(diagonal, 1.0)) break;

        for (std::size_t p = 0; p + 1 < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                if (!std::isfinite(apq) || apq == 0.0) continue;
                const double app = a[p * n + p];
                const double aqq = a[q * n + q];
                const double scale = std::max({std::abs(app), std::abs(aqq), std::abs(apq)});
                if (std::abs(apq) <= 1.0e-18 * std::max(scale, 1.0)) {
                    a[p * n + q] = a[q * n + p] = 0.0;
                    continue;
                }
                const double tau = (aqq - app) / (2.0 * apq);
                const double t = (tau >= 0.0 ? 1.0 : -1.0) /
                                 (std::abs(tau) + std::sqrt(1.0 + tau * tau));
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;

                for (std::size_t k = 0; k < n; ++k) {
                    if (k == p || k == q) continue;
                    const double akp = a[k * n + p];
                    const double akq = a[k * n + q];
                    a[k * n + p] = c * akp - s * akq;
                    a[k * n + q] = s * akp + c * akq;
                    a[p * n + k] = a[k * n + p];
                    a[q * n + k] = a[k * n + q];
                }
                a[p * n + p] = app - t * apq;
                a[q * n + q] = aqq + t * apq;
                a[p * n + q] = a[q * n + p] = 0.0;

                for (std::size_t k = 0; k < n; ++k) {
                    const double vkp = out.vectors[k * n + p];
                    const double vkq = out.vectors[k * n + q];
                    out.vectors[k * n + p] = c * vkp - s * vkq;
                    out.vectors[k * n + q] = s * vkp + c * vkq;
                }
            }
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        double v = a[i * n + i];
        if (!std::isfinite(v) || v < 0.0) v = 0.0;
        out.values[i] = v;
    }
    return out;
}

inline std::vector<double> solve_symmetric(const std::vector<double>& a,
                                           const std::vector<double>& b,
                                           std::size_t n,
                                           double relative_tolerance = 1.0e-12) {
    std::vector<double> x(n, 0.0);
    if (n == 0 || b.size() != n) return x;

    EigenResult eig = jacobi_eigen(a, n);
    double largest = 0.0;
    for (double v : eig.values) largest = std::max(largest, v);
    if (!(largest > 0.0) || !std::isfinite(largest)) return x;
    const double tolerance = std::max(largest * relative_tolerance,
                                      std::numeric_limits<double>::min() * 16.0);

    for (std::size_t q = 0; q < n; ++q) {
        const double lambda = eig.values[q];
        if (!(lambda > tolerance)) continue;
        double projection = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            projection += eig.vectors[i * n + q] * b[i];
        }
        const double coefficient = projection / lambda;
        if (!std::isfinite(coefficient)) continue;
        for (std::size_t i = 0; i < n; ++i) {
            x[i] += coefficient * eig.vectors[i * n + q];
        }
    }
    for (double& v : x) v = finite_or(v, 0.0);
    return x;
}

inline std::vector<double> inverse_symmetric(const std::vector<double>& a,
                                             std::size_t n,
                                             double relative_tolerance = 1.0e-12) {
    std::vector<double> inverse(n * n, 0.0);
    if (n == 0) return inverse;

    EigenResult eig = jacobi_eigen(a, n);
    double largest = 0.0;
    for (double v : eig.values) largest = std::max(largest, v);
    if (!(largest > 0.0) || !std::isfinite(largest)) return inverse;
    const double tolerance = std::max(largest * relative_tolerance,
                                      std::numeric_limits<double>::min() * 16.0);

    for (std::size_t q = 0; q < n; ++q) {
        const double lambda = eig.values[q];
        if (!(lambda > tolerance)) continue;
        const double inv_lambda = 1.0 / lambda;
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = 0; j <= i; ++j) {
                const double v = inv_lambda * eig.vectors[i * n + q] *
                                 eig.vectors[j * n + q];
                inverse[i * n + j] += v;
                if (i != j) inverse[j * n + i] += v;
            }
        }
    }
    for (double& v : inverse) v = finite_or(v, 0.0);
    return inverse;
}

}  // namespace detail

class RobustLinearRegression {
public:
    using Options = RobustRegressionOptions;

    RobustLinearRegression() = default;

    explicit RobustLinearRegression(std::size_t num_features,
                                    Options options = {})
        : options_(options) {
        configure(num_features);
    }

    [[nodiscard]] std::size_t num_features() const noexcept { return d_; }
    [[nodiscard]] std::size_t dimension() const noexcept { return d_; }
    [[nodiscard]] std::size_t count() const noexcept { return n_valid_; }
    [[nodiscard]] std::size_t sample_count() const noexcept { return n_valid_; }
    [[nodiscard]] std::size_t stream_count() const noexcept { return n_seen_; }
    [[nodiscard]] bool valid() const noexcept { return n_valid_ > 0; }
    [[nodiscard]] const Options& options() const noexcept { return options_; }

    [[nodiscard]] std::size_t memory_bytes() const noexcept {
        const std::size_t moment_bytes =
            (mx_.capacity() + my_.capacity() + cxx_.capacity() + cxy_.capacity() +
             cx_scratch_.capacity() + cy_scratch_.capacity()) * sizeof(double);
        return sizeof(*this) + moment_bytes +
               xs_.capacity() * sizeof(double) +
               ys_.capacity() * sizeof(double) +
               ws_.capacity() * sizeof(double) +
               seqs_.capacity() * sizeof(std::uint64_t) +
               heap_.capacity() * sizeof(std::uint32_t);
    }

    void set_options(const Options& options) {
        options_ = options;
    }

    bool add_sample(std::span<const double> x, double y, double weight = 1.0) {
        return add_sample_impl(x.data(), x.size(), y, weight);
    }

    bool add_sample(const std::vector<double>& x, double y, double weight = 1.0) {
        return add_sample_impl(x.data(), x.size(), y, weight);
    }

    bool add_sample(const double* x, std::size_t n, double y,
                    double weight = 1.0) {
        return add_sample_impl(x, n, y, weight);
    }

    bool update(std::span<const double> x, double y, double weight = 1.0) {
        return add_sample(x, y, weight);
    }

    bool update(const std::vector<double>& x, double y, double weight = 1.0) {
        return add_sample(x, y, weight);
    }

    bool update(const double* x, std::size_t n, double y,
                double weight = 1.0) {
        return add_sample(x, n, y, weight);
    }

    bool add(std::span<const double> x, double y, double weight = 1.0) {
        return add_sample(x, y, weight);
    }

    bool add(const std::vector<double>& x, double y, double weight = 1.0) {
        return add_sample(x, y, weight);
    }

    bool push(std::span<const double> x, double y, double weight = 1.0) {
        return add_sample(x, y, weight);
    }

    bool push(const std::vector<double>& x, double y, double weight = 1.0) {
        return add_sample(x, y, weight);
    }

    void reset() {
        n_seen_ = 0;
        n_valid_ = 0;
        sw_ = 0.0;
        unit_weight_ = 1.0;
        have_origin_ = false;
        origin_y_ = 0.0;
        const std::size_t d = d_;
        std::fill(origin_x_.begin(), origin_x_.end(), 0.0);
        std::fill(mx_.begin(), mx_.begin() + static_cast<std::ptrdiff_t>(d), 0.0);
        std::fill(my_.begin(), my_.end(), 0.0);
        std::fill(cxx_.begin(), cxx_.end(), 0.0);
        std::fill(cxy_.begin(), cxy_.end(), 0.0);
        cyy_ = 0.0;
        size_ = 0;
        heap_.clear();
        dirty_ = true;
        cached_ = RegressionResult{};
    }

    [[nodiscard]] RegressionResult fit() const {
        if (!dirty_) return cached_;
        cached_ = compute_fit();
        dirty_ = false;
        return cached_;
    }

    [[nodiscard]] RegressionResult finalize() const { return fit(); }
    [[nodiscard]] RegressionResult result() const { return fit(); }
    [[nodiscard]] RegressionResult calculate() const { return fit(); }

    [[nodiscard]] RegressionResult online_estimate() const {
        RegressionResult out;
        out.samples = n_valid_;
        out.count = n_valid_;
        out.valid = n_valid_ > 0;
        out.coefficients.assign(d_, 0.0);
        out.slopes.assign(d_, 0.0);
        if (n_valid_ == 0 || sw_ <= 0.0) return out;

        double stored_intercept = 0.0;
        std::vector<double> beta;
        if (!raw_wls(beta, stored_intercept)) return out;
        out.coefficients = beta;
        out.slopes = beta;
        double original_intercept = origin_y_ + stored_intercept;
        for (std::size_t j = 0; j < d_; ++j) {
            original_intercept =
                std::fma(-beta[j], origin_x_[j], original_intercept);
        }
        out.intercept = detail::finite_or(original_intercept, 0.0);
        out.slope = d_ > 0 ? beta[0] : 0.0;
        out.weight_sum = effective_weight_sum();
        out.robust = false;
        out.converged = true;
        return out;
    }

    [[nodiscard]] double predict(std::span<const double> x) const {
        if (x.size() != d_) return 0.0;
        if (!dirty_ && cached_.valid) {
            double yhat = cached_.intercept;
            for (std::size_t j = 0; j < d_; ++j) {
                yhat = std::fma(cached_.coefficients[j], x[j], yhat);
            }
            return detail::finite_or(yhat, 0.0);
        }
        const RegressionResult estimate = online_estimate();
        if (!estimate.valid) return 0.0;
        double yhat = estimate.intercept;
        for (std::size_t j = 0; j < d_; ++j) {
            yhat = std::fma(estimate.coefficients[j], x[j], yhat);
        }
        return detail::finite_or(yhat, 0.0);
    }

    [[nodiscard]] double predict(const std::vector<double>& x) const {
        return predict(std::span<const double>(x.data(), x.size()));
    }

    [[nodiscard]] double predict(const double* x, std::size_t n) const {
        return predict(std::span<const double>(x, n));
    }

    bool merge(const RobustLinearRegression& other) {
        if (other.n_valid_ == 0 && other.n_seen_ == 0) return true;
        if (d_ == 0 && !configured_ && other.d_ > 0) {
            configure(other.d_);
        }
        if (other.d_ != d_ && other.n_valid_ > 0) return false;

        double ratio = 1.0;
        double shift_y = 0.0;
        std::vector<double> shift_x(d_, 0.0);
        if (other.n_valid_ > 0) {
            if (n_valid_ == 0) {
                ratio = 1.0;
                unit_weight_ = other.unit_weight_;
                origin_x_ = other.origin_x_;
                origin_y_ = other.origin_y_;
                have_origin_ = other.have_origin_;
            } else if (unit_weight_ > 0.0 && other.unit_weight_ > 0.0) {
                ratio = other.unit_weight_ / unit_weight_;
                shift_y = other.origin_y_ - origin_y_;
                for (std::size_t j = 0; j < d_; ++j) {
                    shift_x[j] = other.origin_x_[j] - origin_x_[j];
                }
            }
            if (!std::isfinite(ratio) || ratio <= 0.0) ratio = 1.0;
        }

        merge_moments(other, ratio, shift_x, shift_y);

        const std::size_t offset = n_seen_;
        if (other.size_ > 0 && cap_ > 0) {
            for (std::size_t i = 0; i < other.size_; ++i) {
                const double* xrow = other.xs_.data() + i * other.d_;
                const double w = other.ws_[i] * ratio;
                insert_reservoir_record(other.seqs_[i] + offset, xrow,
                                        other.ys_[i], w);
            }
        }
        n_seen_ += other.n_seen_;
        n_valid_ += other.n_valid_;
        dirty_ = true;
        return true;
    }

    bool merge_from(const RobustLinearRegression& other) { return merge(other); }

    bool absorb(const RobustLinearRegression& other) { return merge(other); }

    [[nodiscard]] RobustLinearRegression merged(
        const RobustLinearRegression& other) const {
        RobustLinearRegression copy = *this;
        copy.merge(other);
        return copy;
    }

private:
    void configure(std::size_t d) {
        if (d > options_.max_features) {
            throw std::invalid_argument("feature dimension exceeds max_features");
        }
        d_ = d;
        configured_ = true;
        mx_.assign(d, 0.0);
        my_.assign(1, 0.0);
        origin_x_.assign(d, 0.0);
        origin_y_ = 0.0;
        have_origin_ = false;
        cxx_.assign(d * d, 0.0);
        cxy_.assign(d, 0.0);
        cx_scratch_.assign(d, 0.0);
        cy_scratch_.assign(1, 0.0);
        cyy_ = 0.0;
        sw_ = 0.0;
        unit_weight_ = 1.0;
        n_seen_ = 0;
        n_valid_ = 0;
        dirty_ = true;
        allocate_reservoir();
    }

    void allocate_reservoir() {
        const std::size_t row_bytes =
            d_ * sizeof(double) + 3 * sizeof(double) +
            sizeof(std::uint64_t) + sizeof(std::uint32_t);
        const std::size_t moment_bytes =
            (2 * d_ + d_ * d_ + 2) * sizeof(double);
        std::size_t budget = options_.memory_budget_bytes;
        if (budget <= moment_bytes + 64 * 1024ULL) {
            cap_ = 0;
        } else {
            const std::size_t usable = budget - moment_bytes - 64 * 1024ULL;
            cap_ = row_bytes > 0 ? usable / row_bytes : 0;
            cap_ = std::min(cap_, options_.max_reservoir_samples);
        }

        if (cap_ > 0) {
            xs_.assign(cap_ * d_, 0.0);
            ys_.assign(cap_, 0.0);
            ws_.assign(cap_, 0.0);
            seqs_.assign(cap_, 0);
            heap_.clear();
            heap_.reserve(cap_);
        } else {
            xs_.clear();
            ys_.clear();
            ws_.clear();
            seqs_.clear();
            heap_.clear();
        }
        size_ = 0;
    }

    [[nodiscard]] std::uint64_t priority(std::uint64_t seq) const noexcept {
        // A prefix reservoir is a pure function of the global sample
        // ordinal, so reservoir(A ++ B) equals reservoir(A) merged with
        // reservoir(B) for every split.
        return seq;
    }

    bool ensure_dimension(std::size_t n) {
        if (!configured_) {
            configure(n);
            return true;
        }
        return n == d_;
    }

    bool add_sample_impl(const double* x, std::size_t n, double y,
                         double weight) {
        if (!std::isfinite(y) || !std::isfinite(weight) || weight <= 0.0) {
            ++n_seen_;
            return false;
        }
        if (!ensure_dimension(n)) {
            ++n_seen_;
            return false;
        }
        for (std::size_t j = 0; j < d_; ++j) {
            if (!std::isfinite(x[j])) {
                ++n_seen_;
                return false;
            }
        }

        const std::uint64_t seq = n_seen_++;
        double normalized_weight;
        if (n_valid_ == 0) {
            unit_weight_ = weight;
            normalized_weight = 1.0;
        } else {
            normalized_weight = weight / unit_weight_;
            if (!std::isfinite(normalized_weight) || normalized_weight <= 0.0) {
                return false;
            }
        }

        if (!have_origin_) {
            origin_x_.assign(d_, 0.0);
            for (std::size_t j = 0; j < d_; ++j) origin_x_[j] = x[j];
            origin_y_ = y;
            have_origin_ = true;
        }
        std::vector<double> stored_x(d_);
        for (std::size_t j = 0; j < d_; ++j) {
            stored_x[j] = x[j] - origin_x_[j];
        }
        const double stored_y = y - origin_y_;

        accumulate_moment(stored_x.data(), stored_y, normalized_weight);
        insert_reservoir_record(seq, x, y, normalized_weight);
        dirty_ = true;
        return true;
    }

    void accumulate_moment(const double* x, double y, double w) {
        if (!(w > 0.0) || !std::isfinite(w)) return;
        if (n_valid_ == 0 || sw_ <= 0.0) {
            for (std::size_t j = 0; j < d_; ++j) mx_[j] = x[j];
            my_[0] = y;
            sw_ = w;
            n_valid_ = 1;
            return;
        }

        const double s_new = sw_ + w;
        if (!(s_new > sw_) || !std::isfinite(s_new)) return;
        const double r = w / s_new;
        const double factor = sw_ * r;

        std::vector<double> dx(d_);
        for (std::size_t j = 0; j < d_; ++j) dx[j] = x[j] - mx_[j];
        const double dy = y - my_[0];

        for (std::size_t j = 0; j < d_; ++j) {
            const double fdx = factor * dx[j];
            double* row = cxx_.data() + j * d_;
            for (std::size_t k = 0; k < d_; ++k) {
                row[k] += fdx * dx[k];
            }
            cxy_[j] += fdx * dy;
        }
        cyy_ += factor * dy * dy;
        for (std::size_t j = 0; j < d_; ++j) mx_[j] += r * dx[j];
        my_[0] += r * dy;
        sw_ = s_new;
        ++n_valid_;
    }

    void merge_moments(const RobustLinearRegression& other, double ratio,
                       const std::vector<double>& shift_x, double shift_y) {
        if (other.n_valid_ == 0 || other.sw_ <= 0.0) return;
        const double sb = other.sw_ * ratio;
        if (!(sb > 0.0) || !std::isfinite(sb)) return;
        if (n_valid_ == 0 || sw_ <= 0.0) {
            unit_weight_ = other.unit_weight_;
            mx_ = other.mx_;
            my_ = other.my_;
            cxx_.assign(d_ * d_, 0.0);
            for (std::size_t i = 0; i < d_ * d_; ++i) {
                cxx_[i] = other.cxx_[i] * ratio;
            }
            cxy_.assign(d_, 0.0);
            for (std::size_t i = 0; i < d_; ++i) cxy_[i] = other.cxy_[i] * ratio;
            cyy_ = other.cyy_ * ratio;
            sw_ = sb;
            return;
        }

        const double sa = sw_;
        const double s = sa + sb;
        if (!(s > 0.0) || !std::isfinite(s)) return;
        std::vector<double> dx(d_);
        for (std::size_t j = 0; j < d_; ++j) {
            dx[j] = other.mx_[j] + shift_x[j] - mx_[j];
        }
        const double dy = other.my_[0] + shift_y - my_[0];
        const double factor = sa * sb / s;

        for (std::size_t j = 0; j < d_; ++j) {
            const double fdx = factor * dx[j];
            double* row = cxx_.data() + j * d_;
            const double* other_row = other.cxx_.data() + j * d_;
            for (std::size_t k = 0; k < d_; ++k) {
                row[k] += other_row[k] * ratio + fdx * dx[k];
            }
            cxy_[j] += other.cxy_[j] * ratio + fdx * dy;
        }
        cyy_ += other.cyy_ * ratio + factor * dy * dy;

        const double weight_b = sb / s;
        for (std::size_t j = 0; j < d_; ++j) {
            mx_[j] += weight_b * dx[j];
        }
        my_[0] += weight_b * dy;
        sw_ = s;
    }

    void store_reservoir_row(std::size_t slot, std::uint64_t seq,
                             const double* x, double y, double w) {
        double* xrow = xs_.data() + slot * d_;
        for (std::size_t j = 0; j < d_; ++j) xrow[j] = x[j];
        ys_[slot] = y;
        ws_[slot] = w;
        seqs_[slot] = seq;
    }

    void insert_reservoir_record(std::uint64_t seq, const double* x, double y,
                                 double w) {
        if (cap_ == 0 || !(w > 0.0) || !std::isfinite(w)) return;
        const auto comp = [this](std::uint32_t a, std::uint32_t b) {
            return priority(seqs_[a]) < priority(seqs_[b]);
        };

        if (size_ < cap_) {
            const std::size_t slot = size_++;
            store_reservoir_row(slot, seq, x, y, w);
            heap_.push_back(static_cast<std::uint32_t>(slot));
            std::push_heap(heap_.begin(), heap_.end(), comp);
            return;
        }

        const std::uint32_t top = heap_.front();
        if (priority(seq) < priority(seqs_[top])) {
            store_reservoir_row(top, seq, x, y, w);
            std::pop_heap(heap_.begin(), heap_.end(), comp);
            std::push_heap(heap_.begin(), heap_.end(), comp);
        }
    }

    [[nodiscard]] double effective_weight_sum() const noexcept {
        const long double value = static_cast<long double>(sw_) *
                                  static_cast<long double>(unit_weight_);
        const double result = static_cast<double>(value);
        return std::isfinite(result) ? result : sw_;
    }

    bool raw_wls(std::vector<double>& beta, double& intercept) const {
        beta.assign(d_, 0.0);
        double stored_intercept = my_.empty() ? 0.0 : my_[0];
        if (n_valid_ == 0 || sw_ <= 0.0) return false;
        if (d_ == 0) {
            intercept = origin_y_ + stored_intercept;
            return true;
        }

        std::vector<double> cxx(d_ * d_, 0.0);
        std::vector<double> cxy(d_, 0.0);
        const double inv_sw = 1.0 / sw_;
        for (std::size_t i = 0; i < d_ * d_; ++i) cxx[i] = cxx_[i] * inv_sw;
        for (std::size_t i = 0; i < d_; ++i) cxy[i] = cxy_[i] * inv_sw;
        beta = detail::solve_symmetric(cxx, cxy, d_);
        stored_intercept = my_[0];
        for (std::size_t j = 0; j < d_; ++j) {
            stored_intercept =
                std::fma(-beta[j], mx_[j], stored_intercept);
        }
        intercept = origin_y_ + stored_intercept;
        for (std::size_t j = 0; j < d_; ++j) {
            intercept = std::fma(-beta[j], origin_x_[j], intercept);
        }
        if (!std::isfinite(intercept)) return false;
        for (double v : beta) {
            if (!std::isfinite(v)) return false;
        }
        return true;
    }

    struct NormalizedData {
        std::vector<double> origin_x;
        double origin_y = 0.0;
        std::vector<double> center_x;
        std::vector<double> scale_x;
        double center_y = 0.0;
        double scale_y = 0.0;
        std::vector<std::uint32_t> order;
        std::vector<double> weights;
    };

    [[nodiscard]] NormalizedData normalize_reservoir() const {
        NormalizedData data;
        data.origin_x.assign(d_, 0.0);
        data.center_x.assign(d_, 0.0);
        data.scale_x.assign(d_, 0.0);
        data.order.resize(size_);
        std::iota(data.order.begin(), data.order.end(), std::uint32_t{0});
        std::sort(data.order.begin(), data.order.end(),
                  [this](std::uint32_t a, std::uint32_t b) {
                      return seqs_[a] < seqs_[b];
                  });
        if (size_ == 0) return data;

        const std::uint32_t first = data.order.front();
        for (std::size_t j = 0; j < d_; ++j) {
            data.origin_x[j] = xs_[static_cast<std::size_t>(first) * d_ + j];
        }
        data.origin_y = ys_[first];

        data.weights.resize(size_);
        for (std::size_t i = 0; i < size_; ++i) {
            data.weights[i] = ws_[data.order[i]];
        }
        std::vector<double> column(size_);
        for (std::size_t j = 0; j < d_; ++j) {
            for (std::size_t i = 0; i < size_; ++i) {
                column[i] =
                    xs_[static_cast<std::size_t>(data.order[i]) * d_ + j] -
                    data.origin_x[j];
            }
            const double center = detail::weighted_median(column, data.weights);
            for (std::size_t i = 0; i < size_; ++i) {
                column[i] = std::abs(column[i] - center);
            }
            double scale = kMadConsistency *
                           detail::weighted_median(column, data.weights);
            if (!std::isfinite(scale) || scale <= 0.0) scale = 0.0;
            data.center_x[j] = center;
            data.scale_x[j] = scale;
        }

        for (std::size_t i = 0; i < size_; ++i) {
            column[i] = ys_[data.order[i]] - data.origin_y;
        }
        data.center_y = detail::weighted_median(column, data.weights);
        for (std::size_t i = 0; i < size_; ++i) {
            column[i] = std::abs(column[i] - data.center_y);
        }
        data.scale_y = kMadConsistency *
                       detail::weighted_median(column, data.weights);
        if (!std::isfinite(data.scale_y) || data.scale_y <= 0.0) data.scale_y = 0.0;
        return data;
    }

    [[nodiscard]] double normalized_x(const NormalizedData& data,
                                      std::uint32_t slot, std::size_t j) const {
        const double scale = data.scale_x[j];
        if (!(scale > 0.0)) return 0.0;
        const double z = ((xs_[static_cast<std::size_t>(slot) * d_ + j] -
                           data.origin_x[j]) -
                          data.center_x[j]) /
                         scale;
        return detail::clamp_finite(z, options_.clip_standardized);
    }

    [[nodiscard]] double normalized_y(const NormalizedData& data,
                                      std::uint32_t slot) const {
        if (!(data.scale_y > 0.0)) return 0.0;
        const double z =
            ((ys_[slot] - data.origin_y) - data.center_y) / data.scale_y;
        return detail::clamp_finite(z, options_.clip_standardized);
    }

    [[nodiscard]] std::vector<double> ogk_scatter(
        const NormalizedData& data) const {
        const std::size_t p = d_ + 1;
        std::vector<double> scatter(p * p, 0.0);
        if (size_ == 0 || p == 0) return scatter;

        std::size_t m = size_;
        const std::size_t max_ogk = std::min(options_.max_ogk_samples, size_);
        if (max_ogk > 0 && max_ogk < m) m = max_ogk;
        if (m < 2) return scatter;

        std::vector<std::uint32_t> slots(m);
        std::vector<double> weights(m);
        for (std::size_t i = 0; i < m; ++i) {
            const std::size_t pos = (m == size_)
                                        ? i
                                        : i * size_ / m;
            slots[i] = data.order[pos];
            weights[i] = ws_[slots[i]];
        }

        std::vector<double> z(m * p, 0.0);
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = 0; j < d_; ++j) {
                z[i * p + j] = normalized_x(data, slots[i], j);
            }
            z[i * p + d_] = normalized_y(data, slots[i]);
        }

        std::vector<double> combo(m);
        std::vector<double> column(m);
        std::vector<double> pair_cov(p * p, 0.0);
        for (std::size_t j = 0; j < p; ++j) {
            for (std::size_t i = 0; i < m; ++i) column[i] = z[i * p + j];
            const double scale = detail::weighted_mad(column, weights);
            const double q = std::isfinite(scale) ? scale : 0.0;
            pair_cov[j * p + j] = q * q;
        }
        for (std::size_t j = 0; j < p; ++j) {
            for (std::size_t k = j + 1; k < p; ++k) {
                for (std::size_t i = 0; i < m; ++i) {
                    combo[i] = z[i * p + j] + z[i * p + k];
                }
                const double sp = detail::weighted_mad(combo, weights);
                for (std::size_t i = 0; i < m; ++i) {
                    combo[i] = z[i * p + j] - z[i * p + k];
                }
                const double sm = detail::weighted_mad(combo, weights);
                double value = 0.25 * (sp * sp - sm * sm);
                if (!std::isfinite(value)) value = 0.0;
                pair_cov[j * p + k] = value;
                pair_cov[k * p + j] = value;
            }
        }
        detail::symmetrize(pair_cov, p);

        const detail::EigenResult eig = detail::jacobi_eigen(pair_cov, p);
        for (std::size_t q = 0; q < p; ++q) {
            for (std::size_t i = 0; i < m; ++i) {
                double value = 0.0;
                for (std::size_t j = 0; j < p; ++j) {
                    value += z[i * p + j] * eig.vectors[j * p + q];
                }
                combo[i] = value;
            }
            const double scale = detail::weighted_mad(combo, weights);
            if (!std::isfinite(scale) || scale <= 0.0) continue;
            const double q2 = scale * scale;
            for (std::size_t a = 0; a < p; ++a) {
                const double va = q2 * eig.vectors[a * p + q];
                for (std::size_t b = 0; b <= a; ++b) {
                    const double value = va * eig.vectors[b * p + q];
                    scatter[a * p + b] += value;
                    if (a != b) scatter[b * p + a] += value;
                }
            }
        }
        for (double& v : scatter) v = detail::finite_or(v, 0.0);
        detail::symmetrize(scatter, p);
        return scatter;
    }

    [[nodiscard]] std::vector<double> initial_normalized_slope(
        const NormalizedData& data) const {
        std::vector<double> gamma(d_ + 1, 0.0);
        if (d_ == 0) return gamma;
        const std::vector<double> scatter = ogk_scatter(data);
        const std::size_t p = d_ + 1;
        std::vector<double> sxx(d_ * d_, 0.0);
        std::vector<double> sxy(d_, 0.0);
        for (std::size_t j = 0; j < d_; ++j) {
            for (std::size_t k = 0; k < d_; ++k) {
                sxx[j * d_ + k] = scatter[j * p + k];
            }
            sxy[j] = scatter[j * p + d_];
        }
        const std::vector<double> slope = detail::solve_symmetric(sxx, sxy, d_);
        for (std::size_t j = 0; j < d_; ++j) gamma[j + 1] = slope[j];
        return gamma;
    }

    [[nodiscard]] double median_absolute_value(std::vector<double> values,
                                               std::size_t count) const {
        if (count == 0) return 0.0;
        std::vector<double> scratch(values.begin(),
                                    values.begin() +
                                        static_cast<std::ptrdiff_t>(count));
        for (double& v : scratch) {
            v = std::abs(v);
            if (!std::isfinite(v)) v = std::numeric_limits<double>::max();
        }
        const std::size_t mid = count / 2;
        std::nth_element(scratch.begin(),
                         scratch.begin() + static_cast<std::ptrdiff_t>(mid),
                         scratch.end());
        return scratch[mid];
    }

    [[nodiscard]] double candidate_score(
        const NormalizedData& data, const std::vector<double>& gamma,
        const std::vector<std::uint32_t>& positions,
        std::vector<double>& residual_scratch) const {
        residual_scratch.resize(positions.size());
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const std::uint32_t slot = data.order[positions[i]];
            double prediction = gamma[0];
            for (std::size_t j = 0; j < d_; ++j) {
                prediction += gamma[j + 1] * normalized_x(data, slot, j);
            }
            residual_scratch[i] = normalized_y(data, slot) - prediction;
        }
        return median_absolute_value(residual_scratch, residual_scratch.size());
    }

    [[nodiscard]] std::vector<double> ransac_initial(
        const NormalizedData& data,
        const std::vector<double>& ogk_gamma) const {
        const std::size_t p = d_ + 1;
        if (size_ <= p + 1) return ogk_gamma;

        std::size_t score_count = std::min<std::size_t>(size_, 2048);
        std::vector<std::uint32_t> score_positions(score_count);
        for (std::size_t i = 0; i < score_count; ++i) {
            score_positions[i] =
                static_cast<std::uint32_t>(i * size_ / score_count);
        }
        std::vector<double> residual_scratch(score_count);
        std::vector<double> best = ogk_gamma;
        double best_score =
            candidate_score(data, best, score_positions, residual_scratch);
        if (!std::isfinite(best_score)) best_score = 1.0e300;

        std::size_t trials = 512;
        if (d_ >= 8) trials = 2048;
        if (d_ >= 12) trials = 4096;
        if (d_ >= 16) trials = 8192;

        std::uint64_t rng = options_.reservoir_seed ^ 0xa0761d6478bd642fULL;
        std::vector<std::uint32_t> positions(p);
        std::vector<double> design(p * p, 0.0);
        std::vector<double> rhs(p, 0.0);
        std::vector<double> a(p, 0.0);
        for (std::size_t trial = 0; trial < trials; ++trial) {
            std::fill(positions.begin(), positions.end(), 0);
            std::size_t used = 0;
            while (used < p) {
                rng = detail::splitmix64(rng + trial);
                const std::uint32_t candidate =
                    static_cast<std::uint32_t>(rng % size_);
                bool duplicate = false;
                for (std::size_t i = 0; i < used; ++i) {
                    if (positions[i] == candidate) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) positions[used++] = candidate;
            }
            std::fill(design.begin(), design.end(), 0.0);
            std::fill(rhs.begin(), rhs.end(), 0.0);
            for (std::size_t i = 0; i < p; ++i) {
                const std::uint32_t slot = data.order[positions[i]];
                a[0] = 1.0;
                for (std::size_t j = 0; j < d_; ++j) {
                    a[j + 1] = normalized_x(data, slot, j);
                }
                const double target = normalized_y(data, slot);
                for (std::size_t j = 0; j < p; ++j) {
                    rhs[j] += a[j] * target;
                    for (std::size_t k = 0; k <= j; ++k) {
                        design[j * p + k] += a[j] * a[k];
                    }
                }
            }
            detail::symmetrize(design, p);
            const std::vector<double> candidate =
                detail::solve_symmetric(design, rhs, p);
            if (!std::isfinite(candidate[0])) continue;
            bool finite = true;
            for (double v : candidate) finite = finite && std::isfinite(v);
            if (!finite) continue;
            const double score =
                candidate_score(data, candidate, score_positions,
                                residual_scratch);
            if (std::isfinite(score) && score < best_score) {
                best_score = score;
                best = candidate;
                if (score <= 1.0e-14) break;
            }
        }
        return best;
    }

    [[nodiscard]] std::vector<double> leverage_weights(
        const NormalizedData& data, double& max_weight) const {
        max_weight = 1.0;
        if (!options_.enable_leverage_weights || size_ < 4 * (d_ + 1)) {
            return std::vector<double>(size_, 1.0);
        }
        const std::size_t p = d_ + 1;
        std::vector<double> normal(p * p, 0.0);
        std::vector<double> a(p, 0.0);
        for (std::size_t i = 0; i < size_; ++i) {
            const std::uint32_t slot = data.order[i];
            a[0] = 1.0;
            for (std::size_t j = 0; j < d_; ++j) a[j + 1] = normalized_x(data, slot, j);
            const double w = ws_[slot];
            for (std::size_t j = 0; j < p; ++j) {
                for (std::size_t k = 0; k <= j; ++k) {
                    normal[j * p + k] += w * a[j] * a[k];
                }
            }
            max_weight = std::max(max_weight, w);
        }
        detail::symmetrize(normal, p);
        const std::vector<double> inverse = detail::inverse_symmetric(normal, p);
        std::vector<double> result(size_, 1.0);
        const double reference = std::max(10.0 * static_cast<double>(p) /
                                              static_cast<double>(size_),
                                          1.0e-12);
        for (std::size_t i = 0; i < size_; ++i) {
            const std::uint32_t slot = data.order[i];
            a[0] = 1.0;
            for (std::size_t j = 0; j < d_; ++j) a[j + 1] = normalized_x(data, slot, j);
            double quadratic = 0.0;
            for (std::size_t j = 0; j < p; ++j) {
                double dot = 0.0;
                for (std::size_t k = 0; k < p; ++k) {
                    dot += inverse[j * p + k] * a[k];
                }
                quadratic += a[j] * dot;
            }
            const double h = ws_[slot] * quadratic;
            if (std::isfinite(h) && h > reference && h > 0.0) {
                result[i] = std::max(reference / h, 1.0e-12);
            }
        }
        return result;
    }

    void residuals(const NormalizedData& data, const std::vector<double>& gamma,
                   std::vector<double>& r, std::vector<double>& a) const {
        const std::size_t p = d_ + 1;
        a.assign(p, 0.0);
        r.resize(size_);
        for (std::size_t i = 0; i < size_; ++i) {
            const std::uint32_t slot = data.order[i];
            a[0] = 1.0;
            for (std::size_t j = 0; j < d_; ++j) a[j + 1] = normalized_x(data, slot, j);
            double prediction = 0.0;
            for (std::size_t j = 0; j < p; ++j) prediction += gamma[j] * a[j];
            r[i] = normalized_y(data, slot) - prediction;
        }
    }

    [[nodiscard]] double median_abs_residual(
        const NormalizedData& data, const std::vector<double>& r) const {
        (void)data;
        if (r.empty()) return 0.0;
        std::vector<double> abs_r(r.size());
        for (std::size_t i = 0; i < r.size(); ++i) {
            abs_r[i] = std::abs(r[i]);
            if (!std::isfinite(abs_r[i])) {
                abs_r[i] = std::numeric_limits<double>::max();
            }
        }
        const std::size_t mid = abs_r.size() / 2;
        std::nth_element(abs_r.begin(),
                         abs_r.begin() + static_cast<std::ptrdiff_t>(mid),
                         abs_r.end());
        return kMadConsistency * abs_r[mid];
    }

    [[nodiscard]] std::vector<double> weighted_normal_fit(
        const NormalizedData& data, const std::vector<double>& weights) const {
        const std::size_t p = d_ + 1;
        std::vector<double> normal(p * p, 0.0);
        std::vector<double> rhs(p, 0.0);
        std::vector<double> a(p, 0.0);
        double total = 0.0;
        for (std::size_t i = 0; i < size_; ++i) total += weights[i];
        if (!(total > 0.0) || !std::isfinite(total)) return std::vector<double>(p, 0.0);
        const double inv_total = 1.0 / total;
        for (std::size_t i = 0; i < size_; ++i) {
            const double wi = weights[i] * inv_total;
            if (!(wi > 0.0)) continue;
            const std::uint32_t slot = data.order[i];
            a[0] = 1.0;
            for (std::size_t j = 0; j < d_; ++j) a[j + 1] = normalized_x(data, slot, j);
            const double target = normalized_y(data, slot);
            for (std::size_t j = 0; j < p; ++j) {
                rhs[j] += wi * a[j] * target;
                const double wia = wi * a[j];
                for (std::size_t k = 0; k <= j; ++k) normal[j * p + k] += wia * a[k];
            }
        }
        detail::symmetrize(normal, p);
        return detail::solve_symmetric(normal, rhs, p);
    }

    [[nodiscard]] std::vector<double> lts_concentrate(
        const NormalizedData& data, std::vector<double> gamma,
        double fraction, std::size_t iterations) const {
        const std::size_t p = d_ + 1;
        if (size_ <= p + 1) return gamma;
        std::size_t h = static_cast<std::size_t>(
            std::floor(fraction * static_cast<double>(size_)));
        h = std::min(size_, std::max(h, p + 1));
        std::vector<std::pair<double, std::size_t>> scored(size_);
        std::vector<double> weights(size_, 0.0);
        std::vector<double> residual;
        std::vector<double> a;
        for (std::size_t iter = 0; iter < iterations; ++iter) {
            residuals(data, gamma, residual, a);
            for (std::size_t i = 0; i < size_; ++i) {
                const double score = residual[i] * residual[i];
                scored[i] = {std::isfinite(score) ? score : 1.0e300, i};
            }
            std::nth_element(
                scored.begin(),
                scored.begin() + static_cast<std::ptrdiff_t>(h),
                scored.end(),
                [](const std::pair<double, std::size_t>& x,
                   const std::pair<double, std::size_t>& y) {
                    return x.first < y.first;
                });
            std::fill(weights.begin(), weights.end(), 0.0);
            for (std::size_t i = 0; i < h; ++i) {
                const std::size_t row = scored[i].second;
                weights[row] = 1.0;
            }
            const std::vector<double> next = weighted_normal_fit(data, weights);
            if (!std::isfinite(next[0])) break;
            double delta_norm = 0.0;
            double gamma_norm = 1.0;
            for (std::size_t j = 0; j < p; ++j) {
                const double delta = next[j] - gamma[j];
                delta_norm += delta * delta;
                gamma_norm += gamma[j] * gamma[j];
                gamma[j] = next[j];
            }
            if (std::sqrt(delta_norm) <=
                1.0e-12 * std::sqrt(gamma_norm)) {
                break;
            }
#if defined(ROBUST_REGRESSION_TRACE)
            std::fprintf(stderr, "TRACE lts iter=%zu h=%zu delta=%g:", iter, h,
                         std::sqrt(delta_norm));
            for (double v : gamma) std::fprintf(stderr, " %.17g", v);
            std::fprintf(stderr, "\n");
#endif
        }
        return gamma;
    }

    [[nodiscard]] std::vector<double> lts_best(
        const NormalizedData& data, const std::vector<double>& start) const {
        std::vector<double> best = start;
        std::vector<double> residual;
        std::vector<double> a;
        residuals(data, best, residual, a);
        double best_score = median_abs_residual(data, residual);
        constexpr std::array<double, 4> fractions{0.50, 0.60, 0.70, 0.80};
        for (double fraction : fractions) {
            std::vector<double> candidate =
                lts_concentrate(data, start, fraction, 18);
            residuals(data, candidate, residual, a);
            const double score = median_abs_residual(data, residual);
            if (std::isfinite(score) && score < best_score) {
                best_score = score;
                best = candidate;
            }
        }
        return best;
    }

    struct RobustNormalizedFit {
        std::vector<double> gamma;
        std::size_t iterations = 0;
        bool converged = false;
        bool perfect = false;
        double score = 0.0;
    };

    [[nodiscard]] RobustNormalizedFit robust_normalized_fit(
        const NormalizedData& data) const {
        RobustNormalizedFit fit;
        fit.gamma = initial_normalized_slope(data);
#if defined(ROBUST_REGRESSION_TRACE)
        std::fprintf(stderr, "TRACE initial:");
        for (double v : fit.gamma) std::fprintf(stderr, " %.17g", v);
        std::fprintf(stderr, " sy=%.17g sx0=%.17g\n", data.scale_y,
                     d_ > 0 ? data.scale_x[0] : 0.0);
#endif
        if (d_ == 0 || !options_.enable_irls || size_ == 0) {
            fit.converged = true;
            return fit;
        }
        fit.gamma = ransac_initial(data, fit.gamma);
        fit.gamma = lts_best(data, fit.gamma);
#if defined(ROBUST_REGRESSION_TRACE)
        std::fprintf(stderr, "TRACE after lts:");
        for (double v : fit.gamma) std::fprintf(stderr, " %.17g", v);
        std::fprintf(stderr, "\n");
#endif

        double max_leverage_weight = 1.0;
        const std::vector<double> leverage = leverage_weights(data, max_leverage_weight);
        std::vector<double> residual;
        std::vector<double> a;
        std::vector<double> combined(size_, 1.0);
        const double tolerance = std::max(options_.convergence_tolerance, 1.0e-15);
        double previous_scale = 0.0;

        for (std::size_t iter = 0; iter < options_.max_irls_iterations; ++iter) {
            fit.iterations = iter + 1;
            residuals(data, fit.gamma, residual, a);
            double max_residual = 0.0;
            double max_target = 1.0;
            for (std::size_t i = 0; i < size_; ++i) {
                max_residual = std::max(max_residual, std::abs(residual[i]));
                max_target = std::max(max_target,
                                       std::abs(normalized_y(data, data.order[i])));
            }
            const double perfect_tolerance =
                64.0 * std::numeric_limits<double>::epsilon() * max_target;
            const double scale = median_abs_residual(data, residual);
#if defined(ROBUST_REGRESSION_TRACE)
            if (iter < 6) {
                double maxr = 0.0;
                for (double v : residual) maxr = std::max(maxr, std::abs(v));
                std::fprintf(stderr, "TRACE irls iter=%zu scale=%.17g maxr=%.17g gamma:",
                             iter, scale, maxr);
                for (double v : fit.gamma) std::fprintf(stderr, " %.17g", v);
                std::fprintf(stderr, "\n");
            }
#endif
            if (max_residual <= perfect_tolerance || !(scale > 0.0) ||
                !std::isfinite(scale)) {
                if (max_residual <= perfect_tolerance) fit.perfect = true;
                for (std::size_t i = 0; i < size_; ++i) {
                    combined[i] = ws_[data.order[i]] * leverage[i];
                }
                fit.gamma = weighted_normal_fit(data, combined);
                fit.converged = true;
                return fit;
            }

            const double c = options_.tukey_c;
            for (std::size_t i = 0; i < size_; ++i) {
                const std::uint32_t slot = data.order[i];
                const double u = residual[i] / (c * scale);
                double tukey = 0.0;
                if (std::abs(u) < 1.0) {
                    const double v = 1.0 - u * u;
                    tukey = v * v;
                }
                combined[i] = ws_[slot] * leverage[i] * tukey;
            }
            const std::vector<double> next = weighted_normal_fit(data, combined);
            if (!std::isfinite(next[0])) break;
            double delta_norm = 0.0;
            double gamma_norm = 1.0;
            for (std::size_t j = 0; j < next.size(); ++j) {
                const double delta = next[j] - fit.gamma[j];
                delta_norm += delta * delta;
                gamma_norm += fit.gamma[j] * fit.gamma[j];
                fit.gamma[j] = next[j];
            }
            if (std::sqrt(delta_norm) <= tolerance * std::sqrt(gamma_norm) &&
                std::abs(scale - previous_scale) <=
                    tolerance * (1.0 + std::abs(scale))) {
                fit.converged = true;
                break;
            }
            previous_scale = scale;
        }

        residuals(data, fit.gamma, residual, a);
        fit.score = median_abs_residual(data, residual);
#if defined(ROBUST_REGRESSION_TRACE)
        std::fprintf(stderr, "TRACE robust final iter=%zu score=%.17g gamma:",
                     fit.iterations, fit.score);
        for (double v : fit.gamma) std::fprintf(stderr, " %.17g", v);
        std::fprintf(stderr, "\n");
#endif
        return fit;
    }

    [[nodiscard]] RegressionResult compute_fit() const {
        RegressionResult out;
        out.samples = n_valid_;
        out.count = n_valid_;
        out.weight_sum = effective_weight_sum();
        out.coefficients.assign(d_, 0.0);
        out.slopes.assign(d_, 0.0);
        if (n_valid_ == 0) {
            out.valid = false;
            return out;
        }
        out.valid = true;

        if (size_ == 0 || d_ == 0) {
            std::vector<double> beta;
            double original_intercept = 0.0;
            raw_wls(beta, original_intercept);
            out.coefficients = beta;
            out.slopes = beta;
            out.slope = d_ > 0 ? beta[0] : 0.0;
            out.intercept = detail::finite_or(original_intercept, origin_y_);
            out.residual_scale = 0.0;
            out.scale = 0.0;
            out.sigma = 0.0;
            out.perfect_fit = true;
            return out;
        }

        NormalizedData data = normalize_reservoir();
        if (!(data.scale_y > 0.0)) {
            std::vector<double> beta(d_, 0.0);
            double intercept = data.origin_y + data.center_y;
            out.coefficients = beta;
            out.slopes = beta;
            out.slope = 0.0;
            out.intercept = detail::finite_or(intercept, 0.0);
            out.residual_scale = 0.0;
            out.scale = 0.0;
            out.sigma = 0.0;
            out.perfect_fit = true;
            return out;
        }

        RobustNormalizedFit robust_fit = robust_normalized_fit(data);

        std::vector<double> beta;
        double original_intercept = 0.0;
        const bool have_wls = raw_wls(beta, original_intercept);
        std::vector<double> wls_gamma(d_ + 1, 0.0);
        bool use_wls = false;
        if (options_.use_raw_wls_when_clean && have_wls) {
            double wls_center =
                original_intercept - data.origin_y - data.center_y;
            for (std::size_t j = 0; j < d_; ++j) {
                if (data.scale_x[j] > 0.0) {
                    wls_gamma[j + 1] =
                        beta[j] * data.scale_x[j] / data.scale_y;
                }
                wls_center = std::fma(beta[j],
                                      data.origin_x[j] + data.center_x[j],
                                      wls_center);
            }
            wls_gamma[0] = wls_center / data.scale_y;
            std::vector<double> r;
            std::vector<double> a;
            residuals(data, wls_gamma, r, a);
            const double wls_score = median_abs_residual(data, r);
            const double robust_score = robust_fit.score;
            if (std::isfinite(wls_score) &&
                (wls_score <= robust_score * 1.05 + 1.0e-15)) {
                use_wls = true;
            }
        }

        std::vector<double> gamma = use_wls ? wls_gamma : robust_fit.gamma;
        std::vector<double> r;
        std::vector<double> a;
        residuals(data, gamma, r, a);
        const double median_scale = median_abs_residual(data, r);
        double max_residual = 0.0;
        double max_target = 1.0;
        for (std::size_t i = 0; i < size_; ++i) {
            max_residual = std::max(max_residual, std::abs(r[i]));
            max_target = std::max(max_target,
                                   std::abs(normalized_y(data, data.order[i])));
        }
        bool perfect = max_residual <=
                       64.0 * std::numeric_limits<double>::epsilon() * max_target;
        double normalized_scale = 0.0;
        if (!perfect) {
            double sum_weight = 0.0;
            double sum_weighted_square = 0.0;
            const double c = options_.tukey_c;
            for (std::size_t i = 0; i < size_; ++i) {
                const double base = ws_[data.order[i]];
                double weight = base;
                if (!use_wls && median_scale > 0.0) {
                    const double u = r[i] / (c * median_scale);
                    if (std::abs(u) >= 1.0) {
                        weight = 0.0;
                    } else {
                        const double v = 1.0 - u * u;
                        weight *= v * v;
                    }
                } else if (!use_wls) {
                    weight = std::abs(r[i]) <=
                                     std::numeric_limits<double>::epsilon()
                                 ? base
                                 : 0.0;
                }
                sum_weight += weight;
                sum_weighted_square += weight * r[i] * r[i];
            }
            if (sum_weight > 0.0) {
                normalized_scale =
                    std::sqrt(sum_weighted_square / sum_weight);
            }
            if (!(normalized_scale > 0.0) ||
                !std::isfinite(normalized_scale)) {
                normalized_scale = 0.0;
                perfect = true;
            }
        }

        std::vector<double> coefficients(d_, 0.0);
        for (std::size_t j = 0; j < d_; ++j) {
            if (data.scale_x[j] > 0.0) {
                coefficients[j] =
                    data.scale_y * gamma[j + 1] / data.scale_x[j];
            }
        }
        double final_intercept = data.origin_y + data.center_y;
        final_intercept = std::fma(data.scale_y, gamma[0], final_intercept);
        for (std::size_t j = 0; j < d_; ++j) {
            final_intercept = std::fma(
                -coefficients[j], data.origin_x[j] + data.center_x[j],
                final_intercept);
        }
        if (!std::isfinite(final_intercept)) {
            final_intercept =
                detail::finite_or(data.origin_y + data.center_y,
                                  data.origin_y);
        }
        for (double& v : coefficients) v = detail::finite_or(v, 0.0);

        double residual_scale =
            std::isfinite(normalized_scale)
                ? data.scale_y * normalized_scale
                : 0.0;
        if (use_wls && !perfect && sw_ > 0.0) {
            double residual_sum = cyy_;
            for (std::size_t j = 0; j < d_; ++j) {
                residual_sum = std::fma(-beta[j], cxy_[j], residual_sum);
            }
            const double variance = residual_sum / sw_;
            if (std::isfinite(variance)) {
                residual_scale = std::sqrt(std::max(variance, 0.0));
            }
        }
        out.coefficients = coefficients;
        out.slopes = coefficients;
        out.slope = d_ > 0 ? coefficients[0] : 0.0;
        out.intercept = final_intercept;
        out.residual_scale =
            std::isfinite(residual_scale) ? residual_scale : 0.0;
        out.scale = out.residual_scale;
        out.sigma = out.residual_scale;
        out.converged = use_wls ? true : robust_fit.converged;
        out.robust = !use_wls;
        out.perfect_fit = perfect;
        out.iterations = robust_fit.iterations;
        return out;
    }

    std::size_t d_ = 0;
    bool configured_ = false;
    mutable bool dirty_ = true;
    Options options_{};

    std::size_t n_seen_ = 0;
    std::size_t n_valid_ = 0;
    double unit_weight_ = 1.0;
    double sw_ = 0.0;
    bool have_origin_ = false;
    std::vector<double> origin_x_;
    double origin_y_ = 0.0;
    std::vector<double> mx_;
    std::vector<double> my_;
    std::vector<double> cxx_;
    std::vector<double> cxy_;
    double cyy_ = 0.0;
    std::vector<double> cx_scratch_;
    std::vector<double> cy_scratch_;

    std::size_t cap_ = 0;
    std::size_t size_ = 0;
    std::vector<double> xs_;
    std::vector<double> ys_;
    std::vector<double> ws_;
    std::vector<std::uint64_t> seqs_;
    std::vector<std::uint32_t> heap_;

    mutable RegressionResult cached_{};
};

using RobustRegression = RobustLinearRegression;
using StreamingRobustRegression = RobustLinearRegression;
using RobustWeightedLinearRegression = RobustLinearRegression;
using WeightedRobustRegression = RobustLinearRegression;
using RobustLinearModel = RobustLinearRegression;
using RobustWeightedLinearModel = RobustLinearRegression;

}  // namespace robust_regression

namespace rr = robust_regression;
namespace rreg = robust_regression;

