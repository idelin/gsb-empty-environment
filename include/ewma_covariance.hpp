#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace riskstats {

enum class CovarianceStatus : std::uint8_t {
    Empty,
    Healthy,
    RankDeficient,
    Invalid
};

enum class AddError : std::uint8_t {
    None,
    DimensionMismatch,
    InvalidTimestamp,
    InvalidFeature,
    InvalidWeight,
    TimeRegression
};

struct AddResult {
    AddError error = AddError::None;
    bool accepted = true;

    constexpr explicit operator bool() const noexcept {
        return accepted;
    }
};

inline const char* to_string(CovarianceStatus status) noexcept {
    switch (status) {
    case CovarianceStatus::Empty:
        return "empty";
    case CovarianceStatus::Healthy:
        return "healthy";
    case CovarianceStatus::RankDeficient:
        return "rank_deficient";
    case CovarianceStatus::Invalid:
        return "invalid";
    }
    return "unknown";
}

inline const char* to_string(AddError error) noexcept {
    switch (error) {
    case AddError::None:
        return "none";
    case AddError::DimensionMismatch:
        return "dimension_mismatch";
    case AddError::InvalidTimestamp:
        return "invalid_timestamp";
    case AddError::InvalidFeature:
        return "invalid_feature";
    case AddError::InvalidWeight:
        return "invalid_weight";
    case AddError::TimeRegression:
        return "time_regression";
    }
    return "unknown";
}

template <class Real>
struct EwmaConfig {
    // One exponential e-fold of elapsed time in the same units as timestamps.
    Real decay_tau = Real(1);

    // Relative numerical-rank cutoff. A negative value selects the deterministic
    // default 64 * dimension * epsilon * largest_normalized_eigenvalue.
    Real rank_relative_tolerance = Real(-1);
};

template <class Real>
struct Diagnostics {
    CovarianceStatus status = CovarianceStatus::Empty;
    std::size_t dimension = 0;
    std::size_t rank = 0;

    // Cutoff applied to Jacobi eigenvalues after normalization by matrix_scale.
    Real rank_cutoff = 0;
    Real matrix_scale = 1;

    // Scale-invariant condition number. It is +infinity for rank-deficient states.
    Real condition_number = std::numeric_limits<Real>::infinity();

    // Stable log determinant. It is -infinity for rank-deficient states.
    Real log_determinant = -std::numeric_limits<Real>::infinity();

    Real largest_eigenvalue = 0;
    Real smallest_eigenvalue = 0;

    // Eigenvalues of the analyzed normalized covariance matrix, descending.
    std::vector<Real> eigenvalues;
    std::vector<Real> normalized_eigenvalues;

    bool jacobi_converged = false;
};

template <class Real, class Time = Real>
struct Snapshot {
    bool available = false;
    Time time = {};
    Real effective_weight = 0;

    // Running coordinate scale q: normalized coordinates are
    // z = (x - origin) / coordinate_scale.
    Real coordinate_scale = 1;

    std::vector<Real> mean;
    std::vector<Real> covariance;
    std::vector<Real> normalized_covariance;
    std::vector<Real> inverse;
    Diagnostics<Real> diagnostics;
};

namespace detail {

template <class Real>
struct JacobiResult {
    std::vector<Real> eigenvalues;
    std::vector<Real> eigenvectors; // Row-major Q: Q[i * n + j] is component i of eigenvector j.
    bool converged = false;
    std::size_t sweeps = 0;
};

template <class Real>
void symmetrize(std::vector<Real>& matrix, std::size_t dimension) {
    for (std::size_t i = 0; i < dimension; ++i) {
        for (std::size_t j = i + 1; j < dimension; ++j) {
            const Real average =
                (matrix[i * dimension + j] + matrix[j * dimension + i]) * Real(0.5);
            matrix[i * dimension + j] = average;
            matrix[j * dimension + i] = average;
        }
    }
}

// Deterministic cyclic Jacobi eigensolver for a symmetric matrix. The input is
// expected to be finite and is normally normalized to O(1) by the caller.
template <class Real>
JacobiResult<Real> jacobi_symmetric(std::vector<Real> matrix, std::size_t dimension) {
    JacobiResult<Real> result;
    if (dimension == 0) {
        return result;
    }

    result.eigenvectors.assign(dimension * dimension, Real(0));
    for (std::size_t i = 0; i < dimension; ++i) {
        result.eigenvectors[i * dimension + i] = Real(1);
    }

    const Real epsilon = std::numeric_limits<Real>::epsilon();
    const Real rotation_tolerance = Real(64) * epsilon;
    const std::size_t maximum_sweeps = 500;

    std::size_t sweeps = 0;
    bool converged = false;

    for (; sweeps < maximum_sweeps; ++sweeps) {
        Real off_diagonal_max = 0;
        Real diagonal_max = 0;
        for (std::size_t i = 0; i < dimension; ++i) {
            diagonal_max = std::max(diagonal_max, std::fabs(matrix[i * dimension + i]));
            for (std::size_t j = i + 1; j < dimension; ++j) {
                off_diagonal_max =
                    std::max(off_diagonal_max, std::fabs(matrix[i * dimension + j]));
            }
        }

        const Real convergence_bound =
            rotation_tolerance * std::max(Real(1), diagonal_max);
        if (off_diagonal_max <= convergence_bound) {
            converged = true;
            break;
        }

        for (std::size_t p = 0; p < dimension; ++p) {
            for (std::size_t q = p + 1; q < dimension; ++q) {
                const Real apq = matrix[p * dimension + q];
                if (apq == Real(0)) {
                    continue;
                }

                const Real app = matrix[p * dimension + p];
                const Real aqq = matrix[q * dimension + q];
                const Real diagonal_reference = std::max(std::fabs(app), std::fabs(aqq));
                if (std::fabs(apq) <=
                    rotation_tolerance * std::max(Real(1), diagonal_reference)) {
                    continue;
                }

                const Real theta = (aqq - app) / (Real(2) * apq);
                const Real absolute_theta = std::fabs(theta);
                const Real theta_root = std::sqrt(Real(1) + theta * theta);
                const Real tangent =
                    (theta >= Real(0) ? Real(1) : Real(-1)) /
                    (absolute_theta + theta_root);
                const Real cosine = Real(1) / std::sqrt(Real(1) + tangent * tangent);
                const Real sine = tangent * cosine;

                matrix[p * dimension + p] = app - tangent * apq;
                matrix[q * dimension + q] = aqq + tangent * apq;
                matrix[p * dimension + q] = Real(0);
                matrix[q * dimension + p] = Real(0);

                for (std::size_t k = 0; k < dimension; ++k) {
                    if (k == p || k == q) {
                        continue;
                    }
                    const Real akp = matrix[k * dimension + p];
                    const Real akq = matrix[k * dimension + q];
                    const Real new_kp = cosine * akp - sine * akq;
                    const Real new_kq = cosine * akq + sine * akp;
                    matrix[k * dimension + p] = new_kp;
                    matrix[p * dimension + k] = new_kp;
                    matrix[k * dimension + q] = new_kq;
                    matrix[q * dimension + k] = new_kq;
                }

                for (std::size_t k = 0; k < dimension; ++k) {
                    const Real vector_p = result.eigenvectors[k * dimension + p];
                    const Real vector_q = result.eigenvectors[k * dimension + q];
                    result.eigenvectors[k * dimension + p] =
                        cosine * vector_p - sine * vector_q;
                    result.eigenvectors[k * dimension + q] =
                        sine * vector_p + cosine * vector_q;
                }
            }
        }
    }

    result.sweeps = sweeps;
    result.converged = converged;

    std::vector<std::pair<Real, std::size_t>> order;
    order.reserve(dimension);
    for (std::size_t i = 0; i < dimension; ++i) {
        order.emplace_back(matrix[i * dimension + i], i);
    }
    std::sort(order.begin(), order.end(), [](const auto& left, const auto& right) {
        if (left.first != right.first) {
            return left.first > right.first;
        }
        return left.second < right.second;
    });

    result.eigenvalues.resize(dimension);
    std::vector<Real> ordered_vectors(dimension * dimension, Real(0));
    for (std::size_t new_index = 0; new_index < dimension; ++new_index) {
        const std::size_t old_index = order[new_index].second;
        result.eigenvalues[new_index] = order[new_index].first;
        for (std::size_t row = 0; row < dimension; ++row) {
            ordered_vectors[row * dimension + new_index] =
                result.eigenvectors[row * dimension + old_index];
        }
    }
    result.eigenvectors = std::move(ordered_vectors);
    return result;
}

template <class Real>
struct MatrixAnalysis {
    Diagnostics<Real> diagnostics;
    JacobiResult<Real> jacobi;
    Real scale = 1;
};

template <class Real>
MatrixAnalysis<Real> analyze_covariance_matrix(
    const std::vector<Real>& matrix,
    std::size_t dimension,
    const EwmaConfig<Real>& config) {
    MatrixAnalysis<Real> analysis;
    Diagnostics<Real>& diagnostics = analysis.diagnostics;
    diagnostics.dimension = dimension;

    if (dimension == 0 || matrix.size() != dimension * dimension) {
        diagnostics.status = CovarianceStatus::Invalid;
        return analysis;
    }

    for (Real value : matrix) {
        if (!std::isfinite(value)) {
            diagnostics.status = CovarianceStatus::Invalid;
            return analysis;
        }
    }

    Real matrix_scale = 0;
    for (Real value : matrix) {
        matrix_scale = std::max(matrix_scale, std::fabs(value));
    }
    analysis.scale = matrix_scale;
    diagnostics.matrix_scale = matrix_scale;

    if (!(matrix_scale > Real(0))) {
        diagnostics.status = CovarianceStatus::RankDeficient;
        diagnostics.rank = 0;
        diagnostics.eigenvalues.assign(dimension, Real(0));
        diagnostics.normalized_eigenvalues.assign(dimension, Real(0));
        diagnostics.condition_number = std::numeric_limits<Real>::infinity();
        diagnostics.log_determinant = -std::numeric_limits<Real>::infinity();
        return analysis;
    }

    std::vector<Real> normalized(dimension * dimension);
    for (std::size_t i = 0; i < matrix.size(); ++i) {
        normalized[i] = matrix[i] / matrix_scale;
    }

    analysis.jacobi = jacobi_symmetric(normalized, dimension);
    diagnostics.jacobi_converged = analysis.jacobi.converged;
    diagnostics.normalized_eigenvalues = analysis.jacobi.eigenvalues;
    diagnostics.eigenvalues.resize(dimension);
    for (std::size_t i = 0; i < dimension; ++i) {
        diagnostics.eigenvalues[i] = matrix_scale * analysis.jacobi.eigenvalues[i];
    }

    const Real epsilon = std::numeric_limits<Real>::epsilon();
    const Real automatic_tolerance =
        Real(64) * std::max(Real(1), static_cast<Real>(dimension)) * epsilon;
    const Real relative_tolerance =
        config.rank_relative_tolerance >= Real(0)
            ? config.rank_relative_tolerance
            : automatic_tolerance;

    const Real largest_normalized = analysis.jacobi.eigenvalues.front();
    const Real cutoff =
        relative_tolerance * std::max(Real(0), largest_normalized);
    diagnostics.rank_cutoff = cutoff;

    std::size_t rank = 0;
    for (Real eigenvalue : analysis.jacobi.eigenvalues) {
        if (eigenvalue > cutoff && eigenvalue > Real(0)) {
            ++rank;
        } else {
            break;
        }
    }
    diagnostics.rank = rank;
    diagnostics.largest_eigenvalue = diagnostics.eigenvalues.front();
    diagnostics.smallest_eigenvalue =
        rank == 0 ? Real(0) : diagnostics.eigenvalues[rank - 1];

    const Real infinity = std::numeric_limits<Real>::infinity();
    if (rank < dimension) {
        diagnostics.status = CovarianceStatus::RankDeficient;
        diagnostics.condition_number = infinity;
        diagnostics.log_determinant = -infinity;
        return analysis;
    }

    const Real smallest_normalized = analysis.jacobi.eigenvalues.back();
    diagnostics.condition_number = largest_normalized / smallest_normalized;

    Real log_determinant = static_cast<Real>(dimension) * std::log(matrix_scale);
    for (Real eigenvalue : analysis.jacobi.eigenvalues) {
        log_determinant += std::log(eigenvalue);
    }
    diagnostics.log_determinant = log_determinant;

    if (!std::isfinite(diagnostics.condition_number) ||
        !std::isfinite(diagnostics.log_determinant)) {
        diagnostics.status = CovarianceStatus::RankDeficient;
        diagnostics.condition_number = infinity;
        diagnostics.log_determinant = -infinity;
    } else {
        diagnostics.status = CovarianceStatus::Healthy;
    }
    return analysis;
}

} // namespace detail

template <class Real>
Diagnostics<Real> analyze_covariance(
    const std::vector<Real>& covariance,
    std::size_t dimension,
    const EwmaConfig<Real>& config = EwmaConfig<Real>{}) {
    return detail::analyze_covariance_matrix(covariance, dimension, config).diagnostics;
}

// Online, mergeable exponentially weighted covariance accumulator.
//
// The mathematical weights of observation i at the current terminal time are
//   q_i = sample_weight_i * exp(-(terminal_time - timestamp_i) / decay_tau).
//
// Translation in time uses only timestamp differences. Feature translation is
// removed by anchoring coordinates at the first accepted feature vector and by
// accumulating centered cross-products in a running scale-normalized coordinate.
template <class Real = long double, class Time = long double>
class EwmaCovariance {
public:
    using real_type = Real;
    using time_type = Time;
    using config_type = EwmaConfig<Real>;
    using snapshot_type = Snapshot<Real, Time>;

    EwmaCovariance(std::size_t dimension, config_type config = {})
        : dimension_(dimension), config_(std::move(config)) {
        if (dimension_ == 0) {
            throw std::invalid_argument("EwmaCovariance: dimension must be positive");
        }
        if (!std::isfinite(config_.decay_tau) || !(config_.decay_tau > Real(0))) {
            throw std::invalid_argument("EwmaCovariance: decay_tau must be finite and positive");
        }
        origin_.assign(dimension_, Real(0));
        normalized_mean_.assign(dimension_, Real(0));
        centered_cross_.assign(dimension_ * dimension_, Real(0));
    }

    std::size_t dimension() const noexcept {
        return dimension_;
    }

    const config_type& config() const noexcept {
        return config_;
    }

    bool empty() const noexcept {
        return !initialized_;
    }

    std::uint64_t sample_count() const noexcept {
        return sample_count_;
    }

    Time last_time() const noexcept {
        return last_time_;
    }

    Real effective_weight() const noexcept {
        return weight_sum_;
    }

    Real coordinate_scale() const noexcept {
        return coordinate_scale_;
    }

    std::vector<Real> covariance_matrix() const {
        return snapshot().covariance;
    }

    std::vector<Real> inverse_matrix() const {
        return snapshot().inverse;
    }

    Diagnostics<Real> diagnostics_report() const {
        return snapshot().diagnostics;
    }

    template <class FeatureRange>
    AddResult add(Time timestamp,
                   const FeatureRange& features,
                   Real sample_weight = Real(1)) {
        if (std::size(features) != dimension_) {
            return AddResult{AddError::DimensionMismatch, false};
        }

        if (!std::isfinite(static_cast<long double>(timestamp))) {
            return AddResult{AddError::InvalidTimestamp, false};
        }

        Real weight = static_cast<Real>(sample_weight);
        if (!std::isfinite(weight) || weight < Real(0)) {
            return AddResult{AddError::InvalidWeight, false};
        }

        std::vector<Real> x(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            x[i] = static_cast<Real>(features[i]);
            if (!std::isfinite(x[i])) {
                return AddResult{AddError::InvalidFeature, false};
            }
        }

        if (initialized_ && timestamp < last_time_) {
            return AddResult{AddError::TimeRegression, false};
        }

        // A zero-weight record has no statistical contribution; elapsed time is
        // still spanned by the next positive record's timestamp difference.
        if (weight == Real(0)) {
            return AddResult{};
        }

        if (!initialized_) {
            initialized_ = true;
            last_time_ = timestamp;
            weight_sum_ = weight;
            sample_count_ = 1;
            origin_ = std::move(x);
            coordinate_scale_ = Real(1);
            scale_ready_ = false;
            normalized_mean_.assign(dimension_, Real(0));
            centered_cross_.assign(dimension_ * dimension_, Real(0));
            return AddResult{};
        }

        std::vector<Real> offset(dimension_);
        Real observed_scale = 0;
        for (std::size_t i = 0; i < dimension_; ++i) {
            offset[i] = x[i] - origin_[i];
            observed_scale = std::max(observed_scale, std::fabs(offset[i]));
        }
        if (!std::isfinite(observed_scale)) {
            return AddResult{AddError::InvalidFeature, false};
        }

        if (!scale_ready_) {
            coordinate_scale_ = observed_scale > Real(0) ? observed_scale : Real(1);
            scale_ready_ = true;
        } else if (observed_scale > coordinate_scale_) {
            const Real rescale = coordinate_scale_ / observed_scale;
            const Real rescale_squared = rescale * rescale;
            for (Real& mean_component : normalized_mean_) {
                mean_component *= rescale;
            }
            for (Real& cross_component : centered_cross_) {
                cross_component *= rescale_squared;
            }
            coordinate_scale_ = observed_scale;
        }

        std::vector<Real> normalized_x(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            normalized_x[i] = offset[i] / coordinate_scale_;
        }

        const Time elapsed = timestamp - last_time_;
        const Real decay = decay_factor(elapsed);
        const Real decayed_weight = weight_sum_ * decay;
        for (Real& cross_component : centered_cross_) {
            cross_component *= decay;
        }

        const Real new_weight = decayed_weight + weight;
        const Real mean_blend = weight / new_weight;
        std::vector<Real> old_mean_deviation(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            old_mean_deviation[i] = normalized_x[i] - normalized_mean_[i];
            normalized_mean_[i] += mean_blend * old_mean_deviation[i];
        }

        // Merge the decayed old weighted group with the single new observation.
        // The single point has zero internal central cross-product.
        const Real cross_coefficient = decayed_weight * weight / new_weight;
        for (std::size_t i = 0; i < dimension_; ++i) {
            for (std::size_t j = 0; j < dimension_; ++j) {
                centered_cross_[i * dimension_ + j] +=
                    cross_coefficient *
                    old_mean_deviation[i] * old_mean_deviation[j];
            }
        }
        detail::symmetrize(centered_cross_, dimension_);

        weight_sum_ = new_weight;
        last_time_ = timestamp;
        ++sample_count_;
        return AddResult{};
    }

    // Compatibility alias for callers that prefer update().
    template <class FeatureRange>
    AddResult update(Time timestamp,
                     const FeatureRange& features,
                     Real sample_weight = Real(1)) {
        return add(timestamp, features, sample_weight);
    }

    AddResult advance_to(Time now) {
        if (!initialized_) {
            return AddResult{AddError::InvalidTimestamp, false};
        }
        if (!std::isfinite(static_cast<long double>(now))) {
            return AddResult{AddError::InvalidTimestamp, false};
        }
        if (now < last_time_) {
            return AddResult{AddError::TimeRegression, false};
        }

        const Time elapsed = now - last_time_;
        const Real decay = decay_factor(elapsed);
        weight_sum_ *= decay;
        for (Real& cross_component : centered_cross_) {
            cross_component *= decay;
        }
        last_time_ = now;
        return AddResult{};
    }

    snapshot_type snapshot() const {
        snapshot_type result;
        result.diagnostics.dimension = dimension_;

        if (!initialized_) {
            result.diagnostics.status = CovarianceStatus::Empty;
            return result;
        }
        if (!(weight_sum_ > Real(0)) || !std::isfinite(weight_sum_)) {
            result.time = last_time_;
            result.diagnostics.status = CovarianceStatus::Empty;
            return result;
        }

        result.available = true;
        result.time = last_time_;
        result.effective_weight = weight_sum_;
        result.coordinate_scale = coordinate_scale_;

        result.normalized_covariance.resize(dimension_ * dimension_);
        for (std::size_t i = 0; i < centered_cross_.size(); ++i) {
            result.normalized_covariance[i] = centered_cross_[i] / weight_sum_;
        }
        detail::symmetrize(result.normalized_covariance, dimension_);

        result.mean.resize(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            result.mean[i] = origin_[i] + coordinate_scale_ * normalized_mean_[i];
        }

        const auto analysis = detail::analyze_covariance_matrix(
            result.normalized_covariance, dimension_, config_);
        result.diagnostics = analysis.diagnostics;

        const Real coordinate_scale_squared = coordinate_scale_ * coordinate_scale_;
        result.covariance.resize(dimension_ * dimension_);
        for (std::size_t i = 0; i < result.covariance.size(); ++i) {
            result.covariance[i] =
                result.normalized_covariance[i] * coordinate_scale_squared;
        }
        detail::symmetrize(result.covariance, dimension_);

        if (result.diagnostics.status == CovarianceStatus::Healthy) {
            // log(q^2 * C_z) = log(C_z) + d * log(q^2).
            result.diagnostics.log_determinant +=
                Real(2) * static_cast<Real>(dimension_) * std::log(coordinate_scale_);

            result.inverse.assign(dimension_ * dimension_, Real(0));
            const Real inverse_coordinate_scale = Real(1) / coordinate_scale_squared;
            for (std::size_t eigen_index = 0; eigen_index < dimension_; ++eigen_index) {
                const Real normalized_covariance_eigenvalue =
                    result.diagnostics.eigenvalues[eigen_index];
                const Real eigenvalue_factor =
                    (Real(1) / normalized_covariance_eigenvalue) *
                    inverse_coordinate_scale;
                for (std::size_t i = 0; i < dimension_; ++i) {
                    for (std::size_t j = 0; j < dimension_; ++j) {
                        result.inverse[i * dimension_ + j] +=
                            eigenvalue_factor *
                            analysis.jacobi.eigenvectors[i * dimension_ + eigen_index] *
                            analysis.jacobi.eigenvectors[j * dimension_ + eigen_index];
                    }
                }
            }
            detail::symmetrize(result.inverse, dimension_);
        }

        return result;
    }

    snapshot_type snapshot_at(Time now) const {
        EwmaCovariance delayed = *this;
        const AddResult advanced = delayed.advance_to(now);
        if (!advanced) {
            snapshot_type result;
            result.diagnostics.dimension = dimension_;
            result.diagnostics.status = CovarianceStatus::Invalid;
            return result;
        }
        return delayed.snapshot();
    }

    // Merge a chronologically ordered or unordered pair of slice accumulators.
    // Both accumulators must use the same dimension and decay_tau.
    void merge(const EwmaCovariance& other) {
        if (dimension_ != other.dimension_) {
            throw std::invalid_argument("EwmaCovariance::merge: dimension mismatch");
        }
        if (config_.decay_tau != other.config_.decay_tau) {
            throw std::invalid_argument("EwmaCovariance::merge: decay_tau mismatch");
        }

        if (!initialized_) {
            *this = other;
            return;
        }
        if (!other.initialized_) {
            return;
        }

        const EwmaCovariance* earlier = this;
        const EwmaCovariance* later = &other;
        if (earlier->last_time_ > later->last_time_) {
            std::swap(earlier, later);
        }

        const Time elapsed = later->last_time_ - earlier->last_time_;
        const Real decay = decay_factor(elapsed);

        const Real earlier_weight = earlier->weight_sum_ * decay;
        std::vector<Real> earlier_cross = earlier->centered_cross_;
        for (Real& value : earlier_cross) {
            value *= decay;
        }

        // Express the earlier slice in the later slice's anchored normalized coordinates.
        const Real scale_ratio = earlier->coordinate_scale_ / later->coordinate_scale_;
        const Real scale_ratio_squared = scale_ratio * scale_ratio;
        std::vector<Real> earlier_mean(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            const Real origin_translation =
                (earlier->origin_[i] - later->origin_[i]) / later->coordinate_scale_;
            earlier_mean[i] =
                scale_ratio * earlier->normalized_mean_[i] + origin_translation;
        }
        for (Real& value : earlier_cross) {
            value *= scale_ratio_squared;
        }

        const Real later_weight = later->weight_sum_;
        const std::vector<Real>& later_cross = later->centered_cross_;
        const std::vector<Real> later_mean = later->normalized_mean_;

        const Real combined_weight = earlier_weight + later_weight;
        const Real later_mean_weight = later_weight / combined_weight;
        std::vector<Real> combined_mean(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            combined_mean[i] =
                earlier_mean[i] +
                later_mean_weight * (later_mean[i] - earlier_mean[i]);
        }

        std::vector<Real> combined_cross(dimension_ * dimension_);
        const Real between_group_coefficient =
            earlier_weight * later_weight / combined_weight;
        std::vector<Real> mean_difference(dimension_);
        for (std::size_t i = 0; i < dimension_; ++i) {
            mean_difference[i] = earlier_mean[i] - later_mean[i];
        }
        for (std::size_t i = 0; i < dimension_; ++i) {
            for (std::size_t j = 0; j < dimension_; ++j) {
                combined_cross[i * dimension_ + j] =
                    earlier_cross[i * dimension_ + j] +
                    later_cross[i * dimension_ + j] +
                    between_group_coefficient *
                        mean_difference[i] * mean_difference[j];
            }
        }
        detail::symmetrize(combined_cross, dimension_);

        origin_ = later->origin_;
        coordinate_scale_ = later->coordinate_scale_;
        scale_ready_ = true;
        normalized_mean_ = std::move(combined_mean);
        centered_cross_ = std::move(combined_cross);
        weight_sum_ = combined_weight;
        last_time_ = later->last_time_;
        initialized_ = true;
        sample_count_ += other.sample_count_;
    }

    EwmaCovariance merged_with(const EwmaCovariance& other) const {
        EwmaCovariance result = *this;
        result.merge(other);
        return result;
    }

    static EwmaCovariance merge(std::span<const EwmaCovariance> slices) {
        if (slices.empty()) {
            throw std::invalid_argument("EwmaCovariance::merge: no slices");
        }
        EwmaCovariance result(slices.front().dimension_, slices.front().config_);
        for (const EwmaCovariance& slice : slices) {
            result.merge(slice);
        }
        return result;
    }

private:
    Real decay_factor(Time elapsed) const {
        const long double elapsed_ld = static_cast<long double>(elapsed);
        const long double tau_ld = static_cast<long double>(config_.decay_tau);
        return static_cast<Real>(std::exp(-elapsed_ld / tau_ld));
    }

    std::size_t dimension_;
    config_type config_;

    bool initialized_ = false;
    bool scale_ready_ = false;
    std::uint64_t sample_count_ = 0;
    Time last_time_ = {};
    Real weight_sum_ = 0;
    Real coordinate_scale_ = 1;

    std::vector<Real> origin_;
    std::vector<Real> normalized_mean_;
    std::vector<Real> centered_cross_;
};

template <class Real = long double, class Time = long double>
EwmaCovariance<Real, Time> merge_time_slices(
    std::span<const EwmaCovariance<Real, Time>> slices) {
    return EwmaCovariance<Real, Time>::merge(slices);
}

template <class Real = long double, class Time = long double>
using ExponentialDecayCovariance = EwmaCovariance<Real, Time>;

} // namespace riskstats
