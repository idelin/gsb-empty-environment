#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace gsb::tensor_stats {

/// Return code for all streaming and batch operations.
enum class Status : std::uint8_t {
  Ok = 0,
  InvalidDimension,
  InvalidArgument,
  NonFiniteInput,
  InvalidWeight,
  NotPositiveDefinite,
  EmptyStream,
  NumericalFailure,
  IncompatibleState
};

const char* status_message(Status status) noexcept;

/// Row-major symmetric matrix result. `mean.size() == dimension * dimension`.
struct StatisticsResult {
  std::size_t dimension = 0;
  std::uint64_t count = 0;
  long double weight_sum = 0.0L;

  /// Weighted log-Euclidean mean Exp(weighted mean of Log(X_i)).
  std::vector<double> mean;

  /// Normalized weighted total geodesic dispersion:
  /// sum_i w_i ||Log(X_i) - Log(mean)||_F^2 / sum_i w_i.
  long double dispersion = 0.0L;

  /// Unnormalized centered weighted sum of squared log-Euclidean distances.
  long double dispersion_sum = 0.0L;
};

/// Serializable/mergeable shard summary for the log-Euclidean stream.
///
/// The state uses weighted Welford moments in the symmetric logarithmic
/// vector space. Merging two states is the associative weighted moment merge.
struct LogEuclideanState {
  std::size_t dimension = 0;
  std::uint64_t count = 0;
  long double weight_sum = 0.0L;
  long double dispersion_sum = 0.0L;
  std::vector<long double> mean_log;
};

/// Serialize a shard state to a stable little-endian binary representation.
std::vector<std::byte> encode_log_euclidean_state(
    const LogEuclideanState& state);

/// Decode a state produced by encode_log_euclidean_state.
Status decode_log_euclidean_state(
    std::span<const std::byte> bytes,
    LogEuclideanState& state);

/// Constant-memory, single-pass weighted log-Euclidean accumulator.
///
/// Matrices are stored row-major with `dimension * dimension` doubles. The
/// library symmetrizes inputs defensively and uses a symmetric Jacobi
/// eigensolver for Log/Exp. No input matrices are retained.
class LogEuclideanStream {
public:
  explicit LogEuclideanStream(std::size_t dimension = 0);

  std::size_t dimension() const noexcept { return dimension_; }
  std::uint64_t count() const noexcept { return count_; }
  long double weight_sum() const noexcept { return weight_sum_; }
  long double dispersion() const noexcept;
  long double dispersion_sum() const noexcept { return dispersion_sum_; }
  const std::vector<long double>& mean_log() const noexcept { return mean_log_; }

  void reset(std::size_t dimension = 0);

  /// Add one row-major symmetric SPD matrix. Weight must be finite and > 0.
  Status add(std::span<const double> matrix, double weight = 1.0);

  /// Add a raw row-major matrix with exactly `dimension * dimension` elements.
  Status add_raw(const double* matrix, std::size_t element_count,
                 double weight = 1.0);

  /// Merge another complete stream or exported shard state.
  Status merge(const LogEuclideanStream& other);
  Status merge_state(const LogEuclideanState& state);

  LogEuclideanState export_state() const;
  Status import_state(const LogEuclideanState& state);

  /// Compute Exp(mean_log) and the final dispersion.
  Status compute(StatisticsResult& result) const;
  StatisticsResult result() const;

  /// Approximate number of bytes owned by the accumulator and reusable work.
  std::size_t resident_bytes() const noexcept;

private:
  std::size_t dimension_ = 0;
  std::uint64_t count_ = 0;
  long double weight_sum_ = 0.0L;
  long double dispersion_sum_ = 0.0L;
  std::vector<long double> mean_log_;

  // Reusable double-precision work buffers; no per-sample allocation.
  std::vector<double> input_work_;
  std::vector<double> log_work_;
  std::vector<double> eigen_values_;
  std::vector<double> eigen_vectors_;
  std::vector<double> jacobi_matrix_;
  std::vector<double> jacobi_vectors_;
};

/// Convenience one-shot weighted log-Euclidean computation.
/// `matrices[i]` must point to `dimension * dimension` doubles.
Status compute_log_euclidean(
    const double* const* matrices,
    std::size_t matrix_count,
    const double* weights,
    std::size_t dimension,
    StatisticsResult& result);

/// Result of the affine-invariant Riemannian (AIRM/Karcher) weighted mean.
///
/// This metric is equivariant under every invertible congruence
/// X -> A^T X A, inversion, and positive common scaling. Its dispersion is
/// invariant under those actions and under common positive weight scaling.
struct AffineInvariantResult {
  std::size_t dimension = 0;
  std::uint64_t count = 0;
  long double weight_sum = 0.0L;
  std::vector<double> mean;
  long double dispersion = 0.0L;
  long double dispersion_sum = 0.0L;
  int iterations = 0;
  long double stationarity = 0.0L;
};

/// Compute the weighted affine-invariant Riemannian mean and dispersion.
///
/// This is the mathematically correct transformation-covariant counterpart
/// when "congruence covariance for every invertible A" is required. Ordinary
/// Log-Euclidean mean is only orthogonally equivariant, not generally
/// congruence equivariant.
Status compute_affine_invariant(
    const double* const* matrices,
    std::size_t matrix_count,
    const double* weights,
    std::size_t dimension,
    AffineInvariantResult& result,
    int max_iterations = 500,
    double tolerance = 1.0e-12);

/// Apply `y = transform^T * x * transform` to a row-major matrix.
Status congruence_transform(
    std::span<const double> x,
    std::span<const double> transform,
    std::size_t dimension,
    std::span<double> y);

/// Compute `y = inverse(x)` for a symmetric SPD matrix via spectral inverse.
Status symmetric_inverse(
    std::span<const double> x,
    std::size_t dimension,
    std::span<double> y);

}  // namespace gsb::tensor_stats
