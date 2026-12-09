#ifndef ONLINE_REGRESSION_HPP
#define ONLINE_REGRESSION_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace online_regression {

enum class FitStatus {
    Ok = 0,
    NoData,
    InsufficientSamples,
    RankDeficient,
    IllConditioned,
    SolverFailure,
    InvalidState
};

enum class UpdateError {
    None = 0,
    DimensionMismatch,
    NonFiniteInput,
    NonPositiveWeight,
    WeightOverflow,
    NumericalOverflow
};

enum class DegreesOfFreedomMode {
    Observations = 0,
    EffectiveWeight
};

struct SolverOptions {
    // Relative eigenvalue cutoff used by the minimum-norm pseudo-inverse.
    // The effective cutoff also includes roundoff growth with the number of
    // accumulated observations.
    double rank_tolerance = 1.0e-12;

    // A full-rank system above this equilibrated condition number is reported
    // as IllConditioned. It is still solved; this is a warning, not a failure.
    double ill_conditioned_threshold = 1.0e7;

    DegreesOfFreedomMode degrees_of_freedom =
        DegreesOfFreedomMode::Observations;

    std::size_t max_jacobi_sweeps = 96;
};

struct FitResult {
    FitStatus status = FitStatus::NoData;
    bool solved = false;
    bool minimum_norm = false;
    bool rank_deficient = false;
    bool underdetermined = false;
    bool ill_conditioned = false;
    bool standard_errors_available = false;

    std::size_t features = 0;
    std::size_t observations = 0;
    std::size_t effective_rank = 0;
    double total_weight = 0.0;
    double condition_number =
        std::numeric_limits<double>::quiet_NaN();

    std::vector<double> coefficients;
    double intercept = std::numeric_limits<double>::quiet_NaN();
    double rss = 0.0;
    double residual_variance =
        std::numeric_limits<double>::quiet_NaN();
    double degrees_of_freedom = 0.0;
    std::vector<double> coefficient_standard_errors;
    double intercept_standard_error =
        std::numeric_limits<double>::quiet_NaN();
};

inline const char* fit_status_name(FitStatus status) noexcept {
    switch (status) {
    case FitStatus::Ok:
        return "Ok";
    case FitStatus::NoData:
        return "NoData";
    case FitStatus::InsufficientSamples:
        return "InsufficientSamples";
    case FitStatus::RankDeficient:
        return "RankDeficient";
    case FitStatus::IllConditioned:
        return "IllConditioned";
    case FitStatus::SolverFailure:
        return "SolverFailure";
    case FitStatus::InvalidState:
        return "InvalidState";
    }
    return "Unknown";
}

inline const char* update_error_name(UpdateError error) noexcept {
    switch (error) {
    case UpdateError::None:
        return "None";
    case UpdateError::DimensionMismatch:
        return "DimensionMismatch";
    case UpdateError::NonFiniteInput:
        return "NonFiniteInput";
    case UpdateError::NonPositiveWeight:
        return "NonPositiveWeight";
    case UpdateError::WeightOverflow:
        return "WeightOverflow";
    case UpdateError::NumericalOverflow:
        return "NumericalOverflow";
    }
    return "Unknown";
}

namespace detail {

inline bool finite(double value) noexcept {
    return std::isfinite(value);
}

struct DoubleDouble {
    double hi = 0.0;
    double lo = 0.0;
};

inline DoubleDouble two_sum(double lhs, double rhs) noexcept {
    const double sum = lhs + rhs;
    const double rhs_virtual = sum - lhs;
    const double error =
        (lhs - (sum - rhs_virtual)) + (rhs - rhs_virtual);
    return {sum, error};
}

inline DoubleDouble quick_two_sum(double lhs, double rhs) noexcept {
    const double sum = lhs + rhs;
    return {sum, rhs - (sum - lhs)};
}

inline DoubleDouble two_product(double lhs, double rhs) noexcept {
    const double product = lhs * rhs;
    return {product, std::fma(lhs, rhs, -product)};
}

inline DoubleDouble add_dd(DoubleDouble lhs, DoubleDouble rhs) noexcept {
    DoubleDouble sum = two_sum(lhs.hi, rhs.hi);
    sum.lo += lhs.lo + rhs.lo;
    return quick_two_sum(sum.hi, sum.lo);
}

inline DoubleDouble subtract_dd(DoubleDouble lhs,
                                DoubleDouble rhs) noexcept {
    return add_dd(lhs, {-rhs.hi, -rhs.lo});
}

inline DoubleDouble dot_dd(const double* lhs, const double* rhs,
                           std::size_t count) noexcept {
    DoubleDouble sum;
    for (std::size_t i = 0; i < count; ++i) {
        sum = add_dd(sum, two_product(lhs[i], rhs[i]));
    }
    return sum;
}

inline double dd_to_double(DoubleDouble value) noexcept {
    return value.hi + value.lo;
}

inline double compensated_dot(const double* lhs, const double* rhs,
                              std::size_t count) noexcept {
    return dd_to_double(dot_dd(lhs, rhs, count));
}

struct EigenSystem {
    bool converged = true;
    std::vector<double> values;
    // Row-major p by p matrix. Column k is the eigenvector for values[k].
    std::vector<double> vectors;
};

// Cyclic Jacobi for a real symmetric matrix.  The input must be symmetric.
// Eigenvalues are sorted in descending order.
inline EigenSystem symmetric_eigen(const std::vector<double>& matrix,
                                   std::size_t n,
                                   std::size_t max_sweeps) {
    EigenSystem result;
    result.values.assign(n, 0.0);
    result.vectors.assign(n * n, 0.0);

    if (n == 0) {
        return result;
    }

    std::vector<double> a = matrix;
    for (std::size_t i = 0; i < n; ++i) {
        result.vectors[i * n + i] = 1.0;
    }

    const double epsilon = std::numeric_limits<double>::epsilon();
    const double convergence_factor = 8.0 * epsilon;
    std::size_t sweep = 0;
    bool converged = false;
    double last_diagonal_norm = 0.0;

    while (sweep < max_sweeps) {
        double off_diagonal = 0.0;
        double diagonal = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            diagonal += a[i * n + i] * a[i * n + i];
            for (std::size_t j = i + 1; j < n; ++j) {
                const double value = a[i * n + j];
                off_diagonal += 2.0 * value * value;
            }
        }
        off_diagonal = std::sqrt(off_diagonal);
        diagonal = std::sqrt(diagonal);
        last_diagonal_norm = diagonal;
        if (off_diagonal <=
            convergence_factor * std::max(1.0, diagonal)) {
            converged = true;
            break;
        }

        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                if (apq == 0.0) {
                    continue;
                }

                const double app = a[p * n + p];
                const double aqq = a[q * n + q];
                const double tau = (aqq - app) / (2.0 * apq);
                double t;
                if (tau >= 0.0) {
                    t = 1.0 / (tau + std::sqrt(1.0 + tau * tau));
                } else {
                    t = -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
                }
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;

                for (std::size_t k = 0; k < n; ++k) {
                    if (k == p || k == q) {
                        continue;
                    }
                    const double akp = a[k * n + p];
                    const double akq = a[k * n + q];
                    const double new_kp = c * akp - s * akq;
                    const double new_kq = s * akp + c * akq;
                    a[k * n + p] = new_kp;
                    a[p * n + k] = new_kp;
                    a[k * n + q] = new_kq;
                    a[q * n + k] = new_kq;
                }

                a[p * n + p] =
                    c * c * app - 2.0 * s * c * apq + s * s * aqq;
                a[q * n + q] =
                    s * s * app + 2.0 * s * c * apq + c * c * aqq;
                a[p * n + q] = 0.0;
                a[q * n + p] = 0.0;

                for (std::size_t k = 0; k < n; ++k) {
                    const double vkp = result.vectors[k * n + p];
                    const double vkq = result.vectors[k * n + q];
                    result.vectors[k * n + p] = c * vkp - s * vkq;
                    result.vectors[k * n + q] = s * vkp + c * vkq;
                }
            }
        }
        ++sweep;
    }

    result.converged = converged;
    for (std::size_t i = 0; i < n; ++i) {
        double value = a[i * n + i];
        if (value < 0.0 &&
            value > -convergence_factor *
                        std::max(1.0, last_diagonal_norm)) {
            value = 0.0;
        }
        result.values[i] = value;
    }

    // Stable descending sort; eigenvectors are moved with their values.
    for (std::size_t i = 0; i < n; ++i) {
        std::size_t best = i;
        for (std::size_t j = i + 1; j < n; ++j) {
            if (result.values[j] > result.values[best]) {
                best = j;
            }
        }
        if (best != i) {
            std::swap(result.values[i], result.values[best]);
            for (std::size_t row = 0; row < n; ++row) {
                std::swap(result.vectors[row * n + i],
                          result.vectors[row * n + best]);
            }
        }
    }
    return result;
}

inline bool cholesky_factor(std::vector<double>& matrix,
                            std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j <= i; ++j) {
            double value = matrix[i * n + j];
            for (std::size_t k = 0; k < j; ++k) {
                value -= matrix[i * n + k] * matrix[j * n + k];
            }
            if (i == j) {
                if (!(value > 0.0) || !finite(value)) {
                    return false;
                }
                matrix[i * n + j] = std::sqrt(value);
            } else {
                matrix[i * n + j] =
                    value / matrix[j * n + j];
            }
        }
        for (std::size_t j = i + 1; j < n; ++j) {
            matrix[i * n + j] = 0.0;
        }
    }
    return true;
}

inline void cholesky_solve(const std::vector<double>& factor,
                           std::size_t n, const std::vector<double>& rhs,
                           std::vector<double>& solution) {
    solution = rhs;
    for (std::size_t i = 0; i < n; ++i) {
        double value = solution[i];
        for (std::size_t k = 0; k < i; ++k) {
            value -= factor[i * n + k] * solution[k];
        }
        solution[i] = value / factor[i * n + i];
    }
    for (std::size_t ii = n; ii > 0; --ii) {
        const std::size_t i = ii - 1;
        double value = solution[i];
        for (std::size_t k = i + 1; k < n; ++k) {
            value -= factor[k * n + i] * solution[k];
        }
        solution[i] = value / factor[i * n + i];
    }
}

inline bool solve_small_spd(const std::vector<double>& matrix,
                            std::size_t n, const std::vector<double>& rhs,
                            std::vector<double>& solution,
                            std::size_t max_sweeps) {
    if (n == 0) {
        solution.clear();
        return true;
    }
    std::vector<double> factor = matrix;
    if (cholesky_factor(factor, n)) {
        cholesky_solve(factor, n, rhs, solution);
        return true;
    }

    EigenSystem eigen = symmetric_eigen(matrix, n, max_sweeps);
    if (!eigen.converged || eigen.values.empty() ||
        !(eigen.values[0] > 0.0)) {
        return false;
    }
    const double cutoff =
        eigen.values[0] * 256.0 *
        std::numeric_limits<double>::epsilon() *
        static_cast<double>(std::max<std::size_t>(1, n));
    solution.assign(n, 0.0);
    for (std::size_t k = 0; k < n; ++k) {
        if (!(eigen.values[k] > cutoff)) {
            continue;
        }
        double projection = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            projection += eigen.vectors[i * n + k] * rhs[i];
        }
        projection /= eigen.values[k];
        for (std::size_t i = 0; i < n; ++i) {
            solution[i] += projection * eigen.vectors[i * n + k];
        }
    }
    return true;
}

} // namespace detail

class RegressionStats {
public:
    explicit RegressionStats(
        std::size_t feature_count,
        SolverOptions options = SolverOptions())
        : feature_count_(feature_count),
          options_(options),
          origin_features_(feature_count, 0.0),
          mean_offset_features_(feature_count, 0.0),
          delta_scratch_(feature_count, 0.0),
          centered_xx_(feature_count * feature_count, 0.0),
          centered_xy_(feature_count, 0.0) {}

    std::size_t feature_count() const noexcept {
        return feature_count_;
    }

    std::size_t observation_count() const noexcept {
        return observation_count_;
    }

    double total_weight() const noexcept {
        return total_weight_;
    }

    const SolverOptions& options() const noexcept {
        return options_;
    }

    UpdateError last_update_error() const noexcept {
        return last_update_error_;
    }

    bool update(const std::vector<double>& features, double target,
                double weight = 1.0) {
        if (features.size() != feature_count_) {
            last_update_error_ = UpdateError::DimensionMismatch;
            return false;
        }
        return update(features.data(), target, weight);
    }

    bool update(const double* features, double target,
                double weight = 1.0) {
        last_update_error_ = UpdateError::None;
        if (feature_count_ > 0 && features == nullptr) {
            last_update_error_ = UpdateError::DimensionMismatch;
            return false;
        }
        if (!detail::finite(target) ||
            !detail::finite(weight) ||
            !detail::finite(total_weight_)) {
            last_update_error_ = UpdateError::NonFiniteInput;
            return false;
        }
        if (weight < 0.0) {
            last_update_error_ = UpdateError::NonPositiveWeight;
            return false;
        }
        if (weight == 0.0) {
            return true;
        }
        for (std::size_t j = 0; j < feature_count_; ++j) {
            if (!detail::finite(features[j])) {
                last_update_error_ = UpdateError::NonFiniteInput;
                return false;
            }
        }

        const double new_weight = total_weight_ + weight;
        if (!detail::finite(new_weight)) {
            last_update_error_ = UpdateError::WeightOverflow;
            return false;
        }

        if (observation_count_ == 0) {
            total_weight_ = weight;
            for (std::size_t j = 0; j < feature_count_; ++j) {
                origin_features_[j] = features[j];
                mean_offset_features_[j] = 0.0;
            }
            origin_target_ = target;
            mean_offset_target_ = 0.0;
            observation_count_ = 1;
            return true;
        }

        const double fraction = weight / new_weight;
        const double spread_scale =
            weight * (total_weight_ / new_weight);
        double delta_target =
            (target - origin_target_) - mean_offset_target_;
        for (std::size_t j = 0; j < feature_count_; ++j) {
            delta_scratch_[j] =
                (features[j] - origin_features_[j]) -
                mean_offset_features_[j];
        }
        for (std::size_t i = 0; i < feature_count_; ++i) {
            const double delta_i = delta_scratch_[i];
            const double scaled_delta_i = spread_scale * delta_i;
            for (std::size_t j = 0; j <= i; ++j) {
                const double delta_j = delta_scratch_[j];
                centered_xx_[i * feature_count_ + j] +=
                    scaled_delta_i * delta_j;
            }
            centered_xy_[i] += scaled_delta_i * delta_target;
        }
        for (std::size_t i = 0; i < feature_count_; ++i) {
            for (std::size_t j = i + 1; j < feature_count_; ++j) {
                centered_xx_[i * feature_count_ + j] =
                    centered_xx_[j * feature_count_ + i];
            }
        }
        centered_yy_ += spread_scale * delta_target * delta_target;

        for (std::size_t j = 0; j < feature_count_; ++j) {
            mean_offset_features_[j] +=
                fraction * delta_scratch_[j];
        }
        mean_offset_target_ += fraction * delta_target;
        total_weight_ = new_weight;
        ++observation_count_;
        return true;
    }

    bool update_batch(const double* features, const double* targets,
                      std::size_t count,
                      const double* weights = nullptr) {
        if (count == 0) {
            last_update_error_ = UpdateError::None;
            return true;
        }
        if ((feature_count_ > 0 && features == nullptr) ||
            targets == nullptr) {
            last_update_error_ = UpdateError::DimensionMismatch;
            return false;
        }
        for (std::size_t row = 0; row < count; ++row) {
            const double* row_features =
                features + row * feature_count_;
            const double row_weight =
                weights == nullptr ? 1.0 : weights[row];
            if (!update(row_features, targets[row], row_weight)) {
                return false;
            }
        }
        return true;
    }

    bool update_batch(const std::vector<std::vector<double>>& features,
                      const std::vector<double>& targets,
                      const std::vector<double>& weights = {}) {
        if (features.size() != targets.size() ||
            (!weights.empty() && weights.size() != targets.size())) {
            last_update_error_ = UpdateError::DimensionMismatch;
            return false;
        }
        for (std::size_t row = 0; row < targets.size(); ++row) {
            const double row_weight =
                weights.empty() ? 1.0 : weights[row];
            if (!update(features[row], targets[row], row_weight)) {
                return false;
            }
        }
        return true;
    }

    bool merge(const RegressionStats& other) {
        last_update_error_ = UpdateError::None;
        if (this == &other) {
            RegressionStats copy(other);
            return merge(copy);
        }
        if (feature_count_ != other.feature_count_) {
            last_update_error_ = UpdateError::DimensionMismatch;
            return false;
        }
        if (other.total_weight_ <= 0.0) {
            return true;
        }
        if (total_weight_ <= 0.0) {
            observation_count_ = other.observation_count_;
            total_weight_ = other.total_weight_;
            origin_features_ = other.origin_features_;
            mean_offset_features_ = other.mean_offset_features_;
            origin_target_ = other.origin_target_;
            mean_offset_target_ = other.mean_offset_target_;
            centered_xx_ = other.centered_xx_;
            centered_xy_ = other.centered_xy_;
            centered_yy_ = other.centered_yy_;
            return true;
        }

        const double new_weight = total_weight_ + other.total_weight_;
        if (!detail::finite(new_weight)) {
            last_update_error_ = UpdateError::WeightOverflow;
            return false;
        }
        const double fraction = other.total_weight_ / new_weight;
        const double spread_scale =
            total_weight_ * (other.total_weight_ / new_weight);
        const std::size_t p = feature_count_;

        double delta_target =
            (other.origin_target_ - origin_target_) +
            other.mean_offset_target_ - mean_offset_target_;
        for (std::size_t j = 0; j < p; ++j) {
            delta_scratch_[j] =
                (other.origin_features_[j] - origin_features_[j]) +
                other.mean_offset_features_[j] -
                mean_offset_features_[j];
        }
        for (std::size_t i = 0; i < p; ++i) {
            const double delta_i = delta_scratch_[i];
            for (std::size_t j = 0; j <= i; ++j) {
                const double delta_j = delta_scratch_[j];
                centered_xx_[i * p + j] +=
                    other.centered_xx_[i * p + j] +
                    spread_scale * delta_i * delta_j;
            }
            centered_xy_[i] +=
                other.centered_xy_[i] +
                spread_scale * delta_i * delta_target;
        }
        for (std::size_t i = 0; i < p; ++i) {
            for (std::size_t j = i + 1; j < p; ++j) {
                centered_xx_[i * p + j] =
                    centered_xx_[j * p + i];
            }
        }
        centered_yy_ += other.centered_yy_ +
                        spread_scale * delta_target * delta_target;

        for (std::size_t j = 0; j < p; ++j) {
            mean_offset_features_[j] +=
                fraction * delta_scratch_[j];
        }
        mean_offset_target_ += fraction * delta_target;
        total_weight_ = new_weight;
        observation_count_ += other.observation_count_;

        if (!detail::finite(mean_offset_target_) ||
            !detail::finite(centered_yy_)) {
            last_update_error_ = UpdateError::NumericalOverflow;
            return false;
        }
        for (std::size_t j = 0; j < p; ++j) {
            if (!detail::finite(mean_offset_features_[j]) ||
                !detail::finite(centered_xy_[j])) {
                last_update_error_ = UpdateError::NumericalOverflow;
                return false;
            }
        }
        for (std::size_t i = 0; i < p; ++i) {
            if (!detail::finite(centered_xx_[i * p + i])) {
                last_update_error_ = UpdateError::NumericalOverflow;
                return false;
            }
        }
        return true;
    }

    RegressionStats merged_with(const RegressionStats& other) const {
        RegressionStats result(*this);
        result.merge(other);
        return result;
    }

    FitResult fit() const {
        FitResult result;
        result.features = feature_count_;
        result.observations = observation_count_;
        result.total_weight = total_weight_;
        result.coefficients.assign(feature_count_, 0.0);
        result.coefficient_standard_errors.assign(
            feature_count_, std::numeric_limits<double>::quiet_NaN());

        if (total_weight_ <= 0.0 || observation_count_ == 0) {
            result.status = FitStatus::NoData;
            return result;
        }
        if (!detail::finite(total_weight_) || !detail::finite(centered_yy_)) {
            result.status = FitStatus::InvalidState;
            return result;
        }
        for (std::size_t j = 0; j < feature_count_; ++j) {
            if (!detail::finite(origin_features_[j]) ||
                !detail::finite(mean_offset_features_[j]) ||
                !detail::finite(centered_xy_[j])) {
                result.status = FitStatus::InvalidState;
                return result;
            }
            if (!detail::finite(centered_xx_[j * feature_count_ + j])) {
                result.status = FitStatus::InvalidState;
                return result;
            }
        }

        const double rss_floor = 0.0;
        const std::size_t p = feature_count_;
        result.underdetermined = observation_count_ <= p;

        if (p == 0) {
            result.solved = true;
            result.intercept =
                origin_target_ + mean_offset_target_;
            result.rss = std::max(rss_floor, centered_yy_);
            result.effective_rank = 0;
            result.condition_number = 1.0;
            result.status = result.underdetermined
                                ? FitStatus::InsufficientSamples
                                : FitStatus::Ok;
            result.minimum_norm = result.underdetermined;
            result.rank_deficient = result.underdetermined;
            finalize_statistics(result);
            if (result.degrees_of_freedom > 0.0 &&
                detail::finite(result.residual_variance)) {
                result.intercept_standard_error = std::sqrt(
                    std::max(0.0, result.residual_variance /
                                      total_weight_));
                result.standard_errors_available = true;
            }
            return result;
        }

        // The scaling matrix equilibrates feature magnitudes and makes the
        // solve invariant to positive feature rescaling.  It is not an
        // orthogonal similarity transform, so the null-space correction below
        // restores the original-coordinate minimum-norm solution when needed.
        std::vector<double> scale(p, 1.0);
        for (std::size_t j = 0; j < p; ++j) {
            const double diagonal = std::max(
                0.0, centered_xx_[j * p + j]);
            if (diagonal > 0.0) {
                scale[j] = std::sqrt(diagonal);
            } else {
                scale[j] = 1.0;
            }
        }

        std::vector<double> normalized_xx(p * p, 0.0);
        std::vector<double> normalized_xy(p, 0.0);
        for (std::size_t i = 0; i < p; ++i) {
            for (std::size_t j = 0; j < p; ++j) {
                normalized_xx[i * p + j] =
                    centered_xx_[i * p + j] / scale[i] / scale[j];
            }
            normalized_xy[i] = centered_xy_[i] / scale[i];
        }

        detail::EigenSystem eigen = detail::symmetric_eigen(
            normalized_xx, p, options_.max_jacobi_sweeps);
        if (!eigen.converged) {
            result.status = FitStatus::SolverFailure;
            return result;
        }

        double largest_eigenvalue = 0.0;
        for (std::size_t k = 0; k < p; ++k) {
            largest_eigenvalue =
                std::max(largest_eigenvalue, eigen.values[k]);
        }
        if (!(largest_eigenvalue > 0.0) ||
            !detail::finite(largest_eigenvalue)) {
            result.solved = true;
            result.effective_rank = 0;
            result.rank_deficient = true;
            result.minimum_norm = true;
            result.condition_number =
                std::numeric_limits<double>::infinity();
            result.status = result.underdetermined
                                ? FitStatus::InsufficientSamples
                                : FitStatus::RankDeficient;
            result.intercept =
                origin_target_ + mean_offset_target_;
            result.rss = std::max(rss_floor, centered_yy_);
            finalize_statistics(result);
            return result;
        }

        const double roundoff_tolerance =
            256.0 * std::numeric_limits<double>::epsilon() *
            static_cast<double>(
                std::max<std::size_t>(1, observation_count_));
        const double cutoff =
            largest_eigenvalue *
            std::max(options_.rank_tolerance, roundoff_tolerance);

        std::size_t rank = 0;
        for (std::size_t k = 0; k < p; ++k) {
            if (eigen.values[k] > cutoff) {
                ++rank;
            }
        }
        result.effective_rank = rank;
        result.rank_deficient = rank < p;
        result.minimum_norm = result.rank_deficient;

        std::vector<double> normalized_solution(p, 0.0);
        for (std::size_t k = 0; k < rank; ++k) {
            double projection = 0.0;
            for (std::size_t j = 0; j < p; ++j) {
                projection +=
                    eigen.vectors[j * p + k] * normalized_xy[j];
            }
            projection /= eigen.values[k];
            for (std::size_t j = 0; j < p; ++j) {
                normalized_solution[j] +=
                    projection * eigen.vectors[j * p + k];
            }
        }

        for (std::size_t j = 0; j < p; ++j) {
            result.coefficients[j] =
                normalized_solution[j] / scale[j];
        }

        if (result.rank_deficient) {
            // A = D B D.  If B v = 0 then A (D^-1 v) = 0.  Project the
            // particular solution onto the original-coordinate null space
            // to obtain min ||beta||_2.
            const std::size_t nullity = p - rank;
            std::vector<double> nullbasis(nullity * p, 0.0);
            for (std::size_t k = 0; k < nullity; ++k) {
                for (std::size_t j = 0; j < p; ++j) {
                    nullbasis[k * p + j] =
                        eigen.vectors[j * p + rank + k] / scale[j];
                }
            }
            std::vector<double> gram(nullity * nullity, 0.0);
            std::vector<double> rhs(nullity, 0.0);
            for (std::size_t a = 0; a < nullity; ++a) {
                for (std::size_t b = 0; b < nullity; ++b) {
                    double value = 0.0;
                    for (std::size_t j = 0; j < p; ++j) {
                        value += nullbasis[a * p + j] *
                                 nullbasis[b * p + j];
                    }
                    gram[a * nullity + b] = value;
                }
                double value = 0.0;
                for (std::size_t j = 0; j < p; ++j) {
                    value += nullbasis[a * p + j] *
                             result.coefficients[j];
                }
                rhs[a] = -value;
            }
            std::vector<double> correction;
            if (!detail::solve_small_spd(
                    gram, nullity, rhs, correction,
                    options_.max_jacobi_sweeps)) {
                result.status = FitStatus::SolverFailure;
                return result;
            }
            for (std::size_t j = 0; j < p; ++j) {
                for (std::size_t a = 0; a < nullity; ++a) {
                    result.coefficients[j] +=
                        correction[a] * nullbasis[a * p + j];
                }
            }
        }

        if (rank < p) {
            result.condition_number =
                std::numeric_limits<double>::infinity();
        } else {
            const double smallest = eigen.values[p - 1];
            result.condition_number =
                smallest > 0.0
                    ? largest_eigenvalue / smallest
                    : std::numeric_limits<double>::infinity();
            result.ill_conditioned =
                result.condition_number >
                options_.ill_conditioned_threshold;
        }

        const detail::DoubleDouble origin_dot = detail::dot_dd(
            result.coefficients.data(), origin_features_.data(), p);
        const detail::DoubleDouble offset_dot = detail::dot_dd(
            result.coefficients.data(),
            mean_offset_features_.data(), p);
        const detail::DoubleDouble origin_residual = detail::subtract_dd(
            {origin_target_, 0.0}, origin_dot);
        const detail::DoubleDouble offset_residual = detail::subtract_dd(
            {mean_offset_target_, 0.0}, offset_dot);
        result.intercept = detail::dd_to_double(
            detail::add_dd(origin_residual, offset_residual));

        const double cross_term = detail::compensated_dot(
            centered_xy_.data(), result.coefficients.data(), p);
        result.rss = centered_yy_ - cross_term;
        const double rss_tolerance =
            512.0 * std::numeric_limits<double>::epsilon() *
            std::max(1.0, std::abs(centered_yy_) + std::abs(cross_term));
        if (result.rss < 0.0 &&
            result.rss >= -rss_tolerance) {
            result.rss = 0.0;
        }
        // The public RSS is always non-negative.  Small negative values are
        // roundoff; a larger negative value still gets clamped so callers
        // never receive an invalid variance.
        result.rss = std::max(rss_floor, result.rss);
        result.solved = true;

        if (result.underdetermined) {
            result.status = FitStatus::InsufficientSamples;
        } else if (result.rank_deficient) {
            result.status = FitStatus::RankDeficient;
        } else if (result.ill_conditioned) {
            result.status = FitStatus::IllConditioned;
        } else {
            result.status = FitStatus::Ok;
        }

        finalize_statistics(result);
        if (rank == p && result.degrees_of_freedom > 0.0 &&
            detail::finite(result.residual_variance)) {
            const double variance = result.residual_variance;
            for (std::size_t j = 0; j < p; ++j) {
                double inverse_variance = 0.0;
                for (std::size_t k = 0; k < rank; ++k) {
                    const double v =
                        eigen.vectors[j * p + k];
                    inverse_variance +=
                        v * v / eigen.values[k];
                }
                inverse_variance /= scale[j] * scale[j];
                result.coefficient_standard_errors[j] =
                    std::sqrt(std::max(0.0,
                                       variance * inverse_variance));
            }

            std::vector<double> scaled_mean(p, 0.0);
            for (std::size_t j = 0; j < p; ++j) {
                scaled_mean[j] =
                    origin_features_[j] / scale[j] +
                    mean_offset_features_[j] / scale[j];
            }
            double mean_penalty = 0.0;
            for (std::size_t k = 0; k < rank; ++k) {
                double projection = 0.0;
                for (std::size_t j = 0; j < p; ++j) {
                    projection +=
                        eigen.vectors[j * p + k] * scaled_mean[j];
                }
                mean_penalty +=
                    projection * projection / eigen.values[k];
            }
            result.intercept_standard_error = std::sqrt(
                std::max(0.0,
                         variance *
                             (1.0 / total_weight_ + mean_penalty)));
            result.standard_errors_available = true;
        }
        return result;
    }

    void reset() {
        total_weight_ = 0.0;
        observation_count_ = 0;
        origin_target_ = 0.0;
        mean_offset_target_ = 0.0;
        centered_yy_ = 0.0;
        std::fill(origin_features_.begin(), origin_features_.end(), 0.0);
        std::fill(mean_offset_features_.begin(),
                  mean_offset_features_.end(), 0.0);
        std::fill(delta_scratch_.begin(), delta_scratch_.end(), 0.0);
        std::fill(centered_xy_.begin(), centered_xy_.end(), 0.0);
        std::fill(centered_xx_.begin(), centered_xx_.end(), 0.0);
        last_update_error_ = UpdateError::None;
    }

    // Convenient aliases for embedded callers.
    bool add(const double* features, double target, double weight = 1.0) {
        return update(features, target, weight);
    }
    bool add(const std::vector<double>& features, double target,
             double weight = 1.0) {
        return update(features, target, weight);
    }

private:
    void finalize_statistics(FitResult& result) const {
        const std::size_t fitted_parameters =
            result.effective_rank + 1;
        const double count =
            options_.degrees_of_freedom ==
                    DegreesOfFreedomMode::EffectiveWeight
                ? result.total_weight
                : static_cast<double>(result.observations);
        const double dof =
            count - static_cast<double>(fitted_parameters);
        result.degrees_of_freedom = dof;
        if (dof > 0.0) {
            result.residual_variance = result.rss / dof;
        }
    }

    std::size_t feature_count_;
    SolverOptions options_;
    std::size_t observation_count_ = 0;
    double total_weight_ = 0.0;
    std::vector<double> origin_features_;
    std::vector<double> mean_offset_features_;
    std::vector<double> delta_scratch_;
    double origin_target_ = 0.0;
    double mean_offset_target_ = 0.0;
    std::vector<double> centered_xx_;
    std::vector<double> centered_xy_;
    double centered_yy_ = 0.0;
    UpdateError last_update_error_ = UpdateError::None;
};

using OnlineLinearRegression = RegressionStats;
using WeightedRegressionStats = RegressionStats;

} // namespace online_regression

#endif // ONLINE_REGRESSION_HPP
