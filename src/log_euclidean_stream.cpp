#include "gsb/tensor_stats/tensor_stats.hpp"
#include "matrix_math.hpp"
#include "fixed_qr.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace gsb::tensor_stats {

const char* status_message(Status status) noexcept {
  switch (status) {
    case Status::Ok:
      return "ok";
    case Status::InvalidDimension:
      return "invalid matrix dimension";
    case Status::InvalidArgument:
      return "invalid argument";
    case Status::NonFiniteInput:
      return "input contains a non-finite value";
    case Status::InvalidWeight:
      return "weight must be finite and strictly positive";
    case Status::NotPositiveDefinite:
      return "matrix is not positive definite";
    case Status::EmptyStream:
      return "stream contains no samples";
    case Status::NumericalFailure:
      return "numerical decomposition failed";
    case Status::IncompatibleState:
      return "shard state dimension or layout is incompatible";
  }
  return "unknown status";
}

namespace {

void append_u32(std::vector<std::byte>& output, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    output.push_back(static_cast<std::byte>((value >> shift) & 0xFFU));
  }
}

void append_u64(std::vector<std::byte>& output, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    output.push_back(static_cast<std::byte>((value >> shift) & 0xFFULL));
  }
}

void append_f64(std::vector<std::byte>& output, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(value));
  append_u64(output, bits);
}

std::uint32_t read_u32(const unsigned char* data) {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(data[i]) << (8 * i);
  }
  return value;
}

std::uint64_t read_u64(const unsigned char* data) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(data[i]) << (8 * i);
  }
  return value;
}

double read_f64(const unsigned char* data) {
  const std::uint64_t bits = read_u64(data);
  double value = 0.0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

}  // namespace

std::vector<std::byte> encode_log_euclidean_state(
    const LogEuclideanState& state) {
  constexpr std::uint32_t kMagic = 0x54534753U;  // "SGST" in little endian
  constexpr std::uint32_t kVersion = 1U;
  std::vector<std::byte> bytes;
  bytes.reserve(24 + state.mean_log.size() * sizeof(double));
  append_u32(bytes, kMagic);
  append_u32(bytes, kVersion);
  append_u64(bytes, static_cast<std::uint64_t>(state.dimension));
  append_u64(bytes, state.count);
  append_f64(bytes, static_cast<double>(state.weight_sum));
  append_f64(bytes, static_cast<double>(state.dispersion_sum));
  for (long double value : state.mean_log) {
    append_f64(bytes, static_cast<double>(value));
  }
  return bytes;
}

Status decode_log_euclidean_state(
    std::span<const std::byte> bytes,
    LogEuclideanState& state) {
  constexpr std::size_t kHeaderSize = 24 + 2 * sizeof(double);
  if (bytes.size() < kHeaderSize) {
    return Status::IncompatibleState;
  }
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  if (read_u32(data) != 0x54534753U || read_u32(data + 4) != 1U) {
    return Status::IncompatibleState;
  }
  const std::size_t dimension =
      static_cast<std::size_t>(read_u64(data + 8));
  const std::uint64_t count = read_u64(data + 16);
  const std::size_t weight_offset = 24;
  const std::size_t dispersion_offset = weight_offset + sizeof(double);
  const std::size_t mean_offset = dispersion_offset + sizeof(double);
  if (dimension == 0 || bytes.size() !=
                           mean_offset + dimension * dimension * sizeof(double)) {
    return Status::IncompatibleState;
  }

  LogEuclideanState decoded;
  decoded.dimension = dimension;
  decoded.count = count;
  decoded.weight_sum =
      static_cast<long double>(read_f64(data + weight_offset));
  decoded.dispersion_sum =
      static_cast<long double>(read_f64(data + dispersion_offset));
  decoded.mean_log.resize(dimension * dimension);
  for (std::size_t i = 0; i < dimension * dimension; ++i) {
    decoded.mean_log[i] =
        static_cast<long double>(read_f64(data + mean_offset + i * 8));
  }
  state = std::move(decoded);
  return Status::Ok;
}

LogEuclideanStream::LogEuclideanStream(std::size_t dimension) {
  reset(dimension);
}

void LogEuclideanStream::reset(std::size_t dimension) {
  dimension_ = dimension;
  count_ = 0;
  weight_sum_ = 0.0L;
  dispersion_sum_ = 0.0L;
  mean_log_.assign(dimension * dimension, 0.0L);
  input_work_.assign(dimension * dimension, 0.0);
  log_work_.assign(dimension * dimension, 0.0);
  eigen_values_.clear();
  eigen_vectors_.clear();
  jacobi_matrix_.clear();
  jacobi_vectors_.clear();
}

long double LogEuclideanStream::dispersion() const noexcept {
  if (weight_sum_ <= 0.0L) {
    return 0.0L;
  }
  return std::max(0.0L, dispersion_sum_ / weight_sum_);
}

Status LogEuclideanStream::add(std::span<const double> matrix, double weight) {
  return add_raw(matrix.data(), matrix.size(), weight);
}

Status LogEuclideanStream::add_raw(
    const double* matrix,
    std::size_t element_count,
    double weight) {
  if (dimension_ == 0) {
    return Status::InvalidDimension;
  }
  if (matrix == nullptr || element_count != dimension_ * dimension_) {
    return Status::InvalidDimension;
  }
  if (!std::isfinite(weight) || weight <= 0.0) {
    return Status::InvalidWeight;
  }
  if (!detail::all_finite(matrix, element_count)) {
    return Status::NonFiniteInput;
  }

  detail::symmetrize_copy(matrix, input_work_.data(), dimension_);
  bool log_ok = false;
  if (dimension_ == 16) {
    log_ok = detail::fixed_symmetric_log_qr<16>(input_work_.data(),
                                                 log_work_.data());
    if (!log_ok) {
      log_ok = detail::symmetric_matrix_log(
          input_work_.data(), dimension_, log_work_.data(), jacobi_matrix_,
          jacobi_vectors_, eigen_values_, eigen_vectors_);
    }
  } else {
    log_ok = detail::symmetric_matrix_log(
        input_work_.data(), dimension_, log_work_.data(), jacobi_matrix_,
        jacobi_vectors_, eigen_values_, eigen_vectors_);
  }
  if (!log_ok) {
    for (double eigenvalue : eigen_values_) {
      if (!(eigenvalue > 0.0) || !std::isfinite(eigenvalue)) {
        return Status::NotPositiveDefinite;
      }
    }
    return Status::NumericalFailure;
  }

  const long double sample_weight = static_cast<long double>(weight);
  const long double new_weight_sum = weight_sum_ + sample_weight;
  const long double mean_update_ratio = sample_weight / new_weight_sum;

  for (std::size_t index = 0; index < dimension_ * dimension_; ++index) {
    const long double sample_log =
        static_cast<long double>(log_work_[index]);
    const long double old_mean = mean_log_[index];
    const long double delta = sample_log - old_mean;
    const long double new_mean = old_mean + mean_update_ratio * delta;
    mean_log_[index] = new_mean;

    const long double centered_after_update = sample_log - new_mean;
    dispersion_sum_ +=
        sample_weight * delta * centered_after_update;
  }

  weight_sum_ = new_weight_sum;
  ++count_;
  return Status::Ok;
}

Status LogEuclideanStream::merge(const LogEuclideanStream& other) {
  if (dimension_ == 0) {
    if (other.dimension_ == 0) {
      return Status::Ok;
    }
    reset(other.dimension_);
    return merge(other);
  }
  if (other.dimension_ != dimension_) {
    return Status::IncompatibleState;
  }
  if (other.count_ == 0) {
    return Status::Ok;
  }
  if (count_ == 0) {
    count_ = other.count_;
    weight_sum_ = other.weight_sum_;
    dispersion_sum_ = other.dispersion_sum_;
    mean_log_ = other.mean_log_;
    return Status::Ok;
  }

  const long double merged_weight = weight_sum_ + other.weight_sum_;
  std::vector<long double> merged_mean_log(dimension_ * dimension_);
  long double between_variance = 0.0L;
  for (std::size_t index = 0; index < dimension_ * dimension_; ++index) {
    merged_mean_log[index] =
        (weight_sum_ * mean_log_[index] +
         other.weight_sum_ * other.mean_log_[index]) /
        merged_weight;
    const long double difference = mean_log_[index] - other.mean_log_[index];
    between_variance += difference * difference;
  }

  dispersion_sum_ += other.dispersion_sum_ +
                     (weight_sum_ * other.weight_sum_ / merged_weight) *
                         between_variance;
  mean_log_.swap(merged_mean_log);
  weight_sum_ = merged_weight;
  count_ += other.count_;
  return Status::Ok;
}

LogEuclideanState LogEuclideanStream::export_state() const {
  LogEuclideanState state;
  state.dimension = dimension_;
  state.count = count_;
  state.weight_sum = weight_sum_;
  state.dispersion_sum = dispersion_sum_;
  state.mean_log = mean_log_;
  return state;
}

Status LogEuclideanStream::import_state(const LogEuclideanState& state) {
  if (state.dimension == 0 || state.mean_log.size() != state.dimension * state.dimension) {
    return Status::IncompatibleState;
  }
  if (state.count == 0) {
    reset(state.dimension);
    return Status::Ok;
  }
  if (state.weight_sum <= 0.0L ||
      !std::isfinite(static_cast<double>(state.weight_sum))) {
    return Status::InvalidWeight;
  }
  for (long double value : state.mean_log) {
    if (!std::isfinite(static_cast<double>(value))) {
      return Status::NonFiniteInput;
    }
  }

  dimension_ = state.dimension;
  count_ = state.count;
  weight_sum_ = state.weight_sum;
  dispersion_sum_ = state.dispersion_sum;
  mean_log_ = state.mean_log;
  input_work_.assign(dimension_ * dimension_, 0.0);
  log_work_.assign(dimension_ * dimension_, 0.0);
  eigen_values_.clear();
  eigen_vectors_.clear();
  jacobi_matrix_.clear();
  jacobi_vectors_.clear();
  return Status::Ok;
}

Status LogEuclideanStream::merge_state(const LogEuclideanState& state) {
  if (dimension_ == 0) {
    return import_state(state);
  }
  LogEuclideanStream shard(dimension_);
  Status status = shard.import_state(state);
  if (status != Status::Ok) {
    return status;
  }
  return merge(shard);
}

Status LogEuclideanStream::compute(StatisticsResult& result) const {
  if (dimension_ == 0 || count_ == 0 || weight_sum_ <= 0.0L) {
    return Status::EmptyStream;
  }

  std::vector<double> mean_log_double(dimension_ * dimension_);
  for (std::size_t index = 0; index < dimension_ * dimension_; ++index) {
    const long double value = mean_log_[index];
    if (!std::isfinite(static_cast<double>(value))) {
      return Status::NumericalFailure;
    }
    mean_log_double[index] = static_cast<double>(value);
  }

  std::vector<double> scratch_matrix;
  std::vector<double> scratch_vectors;
  std::vector<double> eigen_values;
  std::vector<double> eigen_vectors;
  result.dimension = dimension_;
  result.count = count_;
  result.weight_sum = weight_sum_;
  result.mean.assign(dimension_ * dimension_, 0.0);

  if (!detail::symmetric_matrix_exp(
          mean_log_double.data(), dimension_, result.mean.data(),
          scratch_matrix, scratch_vectors, eigen_values, eigen_vectors)) {
    return Status::NumericalFailure;
  }

  result.dispersion_sum = std::max(0.0L, dispersion_sum_);
  result.dispersion =
      std::max(0.0L, result.dispersion_sum / weight_sum_);
  return Status::Ok;
}

StatisticsResult LogEuclideanStream::result() const {
  StatisticsResult result;
  Status status = compute(result);
  if (status != Status::Ok) {
    throw std::runtime_error(status_message(status));
  }
  return result;
}

std::size_t LogEuclideanStream::resident_bytes() const noexcept {
  std::size_t bytes = sizeof(LogEuclideanStream);
  bytes += mean_log_.capacity() * sizeof(long double);
  bytes += input_work_.capacity() * sizeof(double);
  bytes += log_work_.capacity() * sizeof(double);
  bytes += eigen_values_.capacity() * sizeof(double);
  bytes += eigen_vectors_.capacity() * sizeof(double);
  bytes += jacobi_matrix_.capacity() * sizeof(double);
  bytes += jacobi_vectors_.capacity() * sizeof(double);
  return bytes;
}

Status compute_log_euclidean(
    const double* const* matrices,
    std::size_t matrix_count,
    const double* weights,
    std::size_t dimension,
    StatisticsResult& result) {
  if (matrices == nullptr || matrix_count == 0 || dimension == 0) {
    return Status::InvalidArgument;
  }
  LogEuclideanStream stream(dimension);
  for (std::size_t i = 0; i < matrix_count; ++i) {
    if (matrices[i] == nullptr) {
      return Status::InvalidArgument;
    }
    const double weight = weights == nullptr ? 1.0 : weights[i];
    Status status =
        stream.add_raw(matrices[i], dimension * dimension, weight);
    if (status != Status::Ok) {
      return status;
    }
  }
  return stream.compute(result);
}

}  // namespace gsb::tensor_stats
