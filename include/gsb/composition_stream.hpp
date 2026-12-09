#ifndef GSB_COMPOSITION_STREAM_HPP
#define GSB_COMPOSITION_STREAM_HPP

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace gsb::composition {

inline constexpr std::size_t kMaxDimensions = 128;

enum class Status : int {
  Ok = 0,
  InvalidDimension,
  NullData,
  DimensionMismatch,
  NonFinite,
  NonPositive,
  EmptyState,
  InvalidArgument,
  CountOverflow,
  NumericalOverflow,
  CorruptState,
  UnsupportedVersion,
  ChecksumMismatch
};

inline const char* statusMessage(Status status) noexcept {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::InvalidDimension: return "composition dimension must be in [1, 128]";
    case Status::NullData: return "composition data pointer is null";
    case Status::DimensionMismatch: return "composition dimension mismatch";
    case Status::NonFinite: return "composition contains a non-finite value";
    case Status::NonPositive: return "composition contains a non-positive value";
    case Status::EmptyState: return "composition stream has no samples";
    case Status::InvalidArgument: return "invalid aggregation argument";
    case Status::CountOverflow: return "sample count overflow";
    case Status::NumericalOverflow: return "aggregation result is not finite";
    case Status::CorruptState: return "serialized composition state is corrupt";
    case Status::UnsupportedVersion: return "unsupported composition state version";
    case Status::ChecksumMismatch: return "composition state checksum mismatch";
  }
  return "unknown composition status";
}

class CompositionError : public std::runtime_error {
 public:
  explicit CompositionError(Status status)
      : std::runtime_error(statusMessage(status)), status_(status) {}

  Status status() const noexcept { return status_; }

 private:
  Status status_;
};

namespace detail {

inline constexpr double kLn2 = 0.693147180559945309417232121458176568;
inline constexpr double kSqrt2 = 1.414213562373095048801688724209698079;
inline constexpr double kInverseSqrt2 = 0.707106781186547524400844362104849039;

#if defined(GSB_USE_STD_LOG)
inline double stableLog(double value) noexcept { return std::log(value); }
#else
inline double stableLog(double value) noexcept {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  const std::uint64_t exponentField = (bits >> 52) & 0x7ffULL;
  if (exponentField == 0) {
    return std::log(value);
  }

  int exponent = static_cast<int>(exponentField) - 1023;
  const std::uint64_t mantissaBits =
      (bits & 0x000fffffffffffffULL) | (0x3ffULL << 52);
  double mantissa = 0.0;
  std::memcpy(&mantissa, &mantissaBits, sizeof(mantissa));
  if (mantissa > kSqrt2) {
    mantissa *= 0.5;
    ++exponent;
  }

  const double radius = mantissa - 1.0;
  const double atanhArgument = radius / (mantissa + 1.0);
  const double square = atanhArgument * atanhArgument;
  double atanhOverArgument = 0.0980454851492812557;
  atanhOverArgument =
      atanhOverArgument * square + 0.110870905128783462;
  atanhOverArgument =
      atanhOverArgument * square + 0.142860838877053309;
  atanhOverArgument =
      atanhOverArgument * square + 0.199999974379402284;
  atanhOverArgument =
      atanhOverArgument * square + 0.333333333398213916;
  atanhOverArgument = atanhOverArgument * square + 1.0;
  return static_cast<double>(exponent) * kLn2 +
         2.0 * atanhArgument * atanhOverArgument;
}
#endif

inline std::uint64_t fnv1a64(const unsigned char* data, std::size_t size) noexcept {
  std::uint64_t hash = 14695981039346656037ULL;
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= static_cast<std::uint64_t>(data[i]);
    hash *= 1099511628211ULL;
  }
  return hash;
}

inline void writeU32(std::string& output, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    output.push_back(static_cast<char>((value >> shift) & 0xffU));
  }
}

inline void writeU64(std::string& output, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    output.push_back(static_cast<char>((value >> shift) & 0xffULL));
  }
}

inline void writeF64(std::string& output, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  writeU64(output, bits);
}

inline std::uint32_t readU32At(const std::string& input, std::size_t offset) noexcept {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(
                 static_cast<unsigned char>(input[offset + static_cast<std::size_t>(i)]))
             << (8 * i);
  }
  return value;
}

inline std::uint64_t readU64At(const std::string& input, std::size_t offset) noexcept {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(
                 static_cast<unsigned char>(input[offset + static_cast<std::size_t>(i)]))
             << (8 * i);
  }
  return value;
}

inline double readF64At(const std::string& input, std::size_t offset) noexcept {
  const std::uint64_t bits = readU64At(input, offset);
  double value = 0.0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

inline std::vector<double> symmetricEigenvalues(const std::vector<double>& matrix,
                                                std::size_t dimension) {
  std::vector<double> work = matrix;
  const std::size_t n = dimension;

  for (int sweep = 0; sweep < 100; ++sweep) {
    double offDiagonalSquares = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      for (std::size_t j = i + 1; j < n; ++j) {
        const double value = work[i * n + j];
        offDiagonalSquares += value * value;
      }
    }
    if (offDiagonalSquares <= 0.0 || offDiagonalSquares <= 1e-300) {
      break;
    }

    for (std::size_t p = 0; p < n; ++p) {
      for (std::size_t q = p + 1; q < n; ++q) {
        const double apq = work[p * n + q];
        if (!std::isfinite(apq) || std::abs(apq) <= 1e-300) {
          continue;
        }

        const double app = work[p * n + p];
        const double aqq = work[q * n + q];
        const double tau = (aqq - app) / (2.0 * apq);
        double tangent;
        if (tau >= 0.0) {
          tangent = 1.0 / (tau + std::sqrt(1.0 + tau * tau));
        } else {
          tangent = -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
        }
        const double cosine = 1.0 / std::sqrt(1.0 + tangent * tangent);
        const double sine = tangent * cosine;

        for (std::size_t k = 0; k < n; ++k) {
          if (k == p || k == q) {
            continue;
          }
          const double akp = work[k * n + p];
          const double akq = work[k * n + q];
          const double newKp = cosine * akp - sine * akq;
          const double newKq = sine * akp + cosine * akq;
          work[k * n + p] = newKp;
          work[k * n + q] = newKq;
          work[p * n + k] = newKp;
          work[q * n + k] = newKq;
        }

        work[p * n + p] = app - tangent * apq;
        work[q * n + q] = aqq + tangent * apq;
        work[p * n + q] = 0.0;
        work[q * n + p] = 0.0;
      }
    }
  }

  std::vector<double> eigenvalues(n);
  for (std::size_t i = 0; i < n; ++i) {
    eigenvalues[i] = work[i * n + i];
  }
  return eigenvalues;
}

inline std::vector<double> constrainCovariance(const std::vector<double>& raw,
                                              std::size_t dimension) {
  const std::size_t n = dimension;
  std::vector<double> symmetric(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      symmetric[i * n + j] =
          0.5 * (raw[i * n + j] + raw[j * n + i]);
    }
  }
  if (n <= 1) {
    return std::vector<double>(n * n, 0.0);
  }

  double frobeniusNorm = 0.0;
  for (double value : symmetric) {
    frobeniusNorm += value * value;
  }
  frobeniusNorm = std::sqrt(frobeniusNorm);

  const std::vector<double> rawEigenvalues = symmetricEigenvalues(symmetric, n);
  double minimumEigenvalue = rawEigenvalues[0];
  for (double eigenvalue : rawEigenvalues) {
    minimumEigenvalue = std::min(minimumEigenvalue, eigenvalue);
  }

  const double epsilon = std::numeric_limits<double>::epsilon();
  const double numericalSafety =
      16.0 * static_cast<double>(n) * epsilon *
      std::max(1.0, frobeniusNorm);
  const double shift = std::max(0.0, -minimumEigenvalue) + numericalSafety;

  std::vector<double> stabilized = symmetric;
  for (std::size_t i = 0; i < n; ++i) {
    stabilized[i * n + i] += shift;
  }

  std::vector<double> rowSums(n, 0.0);
  double totalSum = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      rowSums[i] += stabilized[i * n + j];
    }
    totalSum += rowSums[i];
  }

  const double inverseN = 1.0 / static_cast<double>(n);
  std::vector<double> projected(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      projected[i * n + j] =
          stabilized[i * n + j] - rowSums[i] * inverseN -
          rowSums[j] * inverseN + totalSum * inverseN * inverseN;
    }
  }

  std::vector<double> result(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = i + 1; j < n; ++j) {
      const double value = projected[i * n + j];
      result[i * n + j] = value;
      result[j * n + i] = value;
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    double offDiagonalSum = 0.0;
    for (std::size_t j = 0; j < n; ++j) {
      if (j != i) {
        offDiagonalSum += result[i * n + j];
      }
    }
    result[i * n + i] = -offDiagonalSum;
  }
  return result;
}

}  // namespace detail

class CompositionStream {
 public:
  CompositionStream() noexcept = default;

  explicit CompositionStream(std::size_t dimension) { init(dimension); }

  void init(std::size_t dimension) {
    if (dimension == 0 || dimension > kMaxDimensions) {
      throw CompositionError(Status::InvalidDimension);
    }
    dimension_ = dimension;
    count_ = 0;
    clr_mean_.assign(dimension_, 0.0);
    scatter_.assign(dimension_ * dimension_, 0.0);
  }

  Status add(const double* values) noexcept { return addBatch(values, 1); }

  Status addBatch(const double* values, std::size_t rowCount) noexcept {
    if (dimension_ == 0) {
      return Status::InvalidDimension;
    }
    if (rowCount == 0) {
      return Status::Ok;
    }
    if (values == nullptr) {
      return Status::NullData;
    }

    auto process = [&](auto fixedDimensionTag) noexcept -> Status {
      constexpr std::size_t FixedDimension =
          decltype(fixedDimensionTag)::value;
      constexpr std::size_t arraySize =
          (FixedDimension == 0) ? kMaxDimensions : FixedDimension;
      const std::size_t d =
          (FixedDimension == 0) ? dimension_ : FixedDimension;
      double clrLogs[arraySize];

      for (std::size_t row = 0; row < rowCount; ++row) {
        const double* sample = values + row * d;
        if (count_ == std::numeric_limits<std::uint64_t>::max()) {
          return Status::CountOverflow;
        }
        for (std::size_t j = 0; j < d; ++j) {
          const double value = sample[j];
          if (!std::isfinite(value)) {
            return Status::NonFinite;
          }
          if (value <= 0.0) {
            return Status::NonPositive;
          }
        }

        const double referenceLog = detail::stableLog(sample[0]);
        clrLogs[0] = 0.0;
        double relativeSum = 0.0;
        for (std::size_t j = 1; j < d; ++j) {
          const double logValue = detail::stableLog(sample[j]);
          const double relativeLog = logValue - referenceLog;
          clrLogs[j] = relativeLog;
          relativeSum += relativeLog;
        }

        const double meanRelativeLog =
            relativeSum / static_cast<double>(d);
        for (std::size_t j = 0; j < d; ++j) {
          clrLogs[j] -= meanRelativeLog;
          clr_mean_[j] += clrLogs[j];
        }

        for (std::size_t i = 0; i < d; ++i) {
          const double centeredI = clrLogs[i];
          double* rowScatter = scatter_.data() + i * dimension_;
          for (std::size_t j = i; j < d; ++j) {
            rowScatter[j] += centeredI * clrLogs[j];
          }
        }

        ++count_;
      }
      return Status::Ok;
    };

    if (dimension_ == 32) {
      return process(std::integral_constant<std::size_t, 32>{});
    }
    if (dimension_ == 64) {
      return process(std::integral_constant<std::size_t, 64>{});
    }
    if (dimension_ == 128) {
      return process(std::integral_constant<std::size_t, 128>{});
    }
    return process(std::integral_constant<std::size_t, 0>{});
  }

  template <class T>
  Status add(const std::vector<T>& values) noexcept {
    if (dimension_ == 0) {
      return Status::InvalidDimension;
    }
    if (values.size() != dimension_) {
      return Status::DimensionMismatch;
    }
    if constexpr (std::is_same_v<T, double>) {
      return addBatch(values.data(), 1);
    } else {
      double converted[kMaxDimensions];
      for (std::size_t i = 0; i < dimension_; ++i) {
        converted[i] = static_cast<double>(values[i]);
      }
      return addBatch(converted, 1);
    }
  }

  void addOrThrow(const double* values) {
    const Status status = add(values);
    if (status != Status::Ok) {
      throw CompositionError(status);
    }
  }

  Status merge(const CompositionStream& other) noexcept {
    if (dimension_ == 0) {
      return Status::InvalidDimension;
    }
    if (other.dimension_ != dimension_) {
      return Status::DimensionMismatch;
    }
    if (other.count_ == 0) {
      return Status::Ok;
    }
    if (count_ == 0) {
      count_ = other.count_;
      clr_mean_ = other.clr_mean_;
      scatter_ = other.scatter_;
      return Status::Ok;
    }
    if (count_ > std::numeric_limits<std::uint64_t>::max() - other.count_) {
      return Status::CountOverflow;
    }

    for (std::size_t i = 0; i < dimension_; ++i) {
      clr_mean_[i] += other.clr_mean_[i];
    }
    for (std::size_t i = 0; i < dimension_; ++i) {
      for (std::size_t j = i; j < dimension_; ++j) {
        const std::size_t index = i * dimension_ + j;
        scatter_[index] += other.scatter_[index];
      }
    }

    count_ += other.count_;
    return Status::Ok;
  }

  std::vector<double> center() const {
    if (dimension_ == 0 || count_ == 0) {
      throw CompositionError(Status::EmptyState);
    }

    const double sampleCount = static_cast<double>(count_);
    std::vector<double> meanClr(dimension_);
    for (std::size_t i = 0; i < dimension_; ++i) {
      meanClr[i] = clr_mean_[i] / sampleCount;
    }
    double maximumMean = meanClr[0];
    for (std::size_t i = 1; i < dimension_; ++i) {
      maximumMean = std::max(maximumMean, meanClr[i]);
    }

    std::vector<double> center(dimension_);
    double weightSum = 0.0;
    for (std::size_t i = 0; i < dimension_; ++i) {
      double weight = std::exp(meanClr[i] - maximumMean);
      if (!std::isfinite(weight) || weight <= 0.0) {
        weight = std::numeric_limits<double>::min();
      }
      center[i] = weight;
      weightSum += weight;
    }
    for (double& value : center) {
      value /= weightSum;
    }

    std::size_t largest = 0;
    for (std::size_t i = 1; i < dimension_; ++i) {
      if (center[i] > center[largest]) {
        largest = i;
      }
    }
    const double residual = 1.0 - centerSum(center);
    center[largest] += residual;
    if (center[largest] <= 0.0 || !std::isfinite(center[largest])) {
      throw CompositionError(Status::NumericalOverflow);
    }
    return center;
  }

  std::vector<double> clrMean() const {
    if (dimension_ == 0 || count_ == 0) {
      throw CompositionError(Status::EmptyState);
    }
    std::vector<double> mean(dimension_);
    const double inverseCount = 1.0 / static_cast<double>(count_);
    for (std::size_t i = 0; i < dimension_; ++i) {
      mean[i] = clr_mean_[i] * inverseCount;
    }
    return mean;
  }

  std::vector<double> covariance(int ddof = 1) const {
    if (dimension_ == 0 || count_ == 0) {
      throw CompositionError(Status::EmptyState);
    }
    if (ddof < 0) {
      throw CompositionError(Status::InvalidArgument);
    }
    if (dimension_ == 1 ||
        count_ <= static_cast<std::uint64_t>(ddof)) {
      return std::vector<double>(dimension_ * dimension_, 0.0);
    }

    const double denominator =
        static_cast<double>(count_ - static_cast<std::uint64_t>(ddof));
    const double sampleCount = static_cast<double>(count_);
    const double inverseCount = 1.0 / sampleCount;
    std::vector<double> meanClr(dimension_);
    for (std::size_t i = 0; i < dimension_; ++i) {
      meanClr[i] = clr_mean_[i] * inverseCount;
    }

    std::vector<double> rawCovariance(dimension_ * dimension_, 0.0);
    for (std::size_t i = 0; i < dimension_; ++i) {
      for (std::size_t j = i; j < dimension_; ++j) {
        const double sumOuter = scatter_[i * dimension_ + j];
        const double centeredOuter =
            sumOuter - sampleCount * meanClr[i] * meanClr[j];
        const double value = centeredOuter / denominator;
        rawCovariance[i * dimension_ + j] = value;
        rawCovariance[j * dimension_ + i] = value;
      }
    }

    std::vector<double> result =
        detail::constrainCovariance(rawCovariance, dimension_);

    for (double value : result) {
      if (!std::isfinite(value)) {
        throw CompositionError(Status::NumericalOverflow);
      }
    }
    return result;
  }

  std::vector<double> componentDistanceMatrix(int ddof = 1) const {
    const std::vector<double> covarianceMatrix = covariance(ddof);
    std::vector<double> distance(dimension_ * dimension_, 0.0);
    for (std::size_t i = 0; i < dimension_; ++i) {
      for (std::size_t j = i + 1; j < dimension_; ++j) {
        double squaredDistance =
            covarianceMatrix[i * dimension_ + i] +
            covarianceMatrix[j * dimension_ + j] -
            2.0 * covarianceMatrix[i * dimension_ + j];
        if (!std::isfinite(squaredDistance) || squaredDistance < 0.0) {
          squaredDistance = 0.0;
        }
        const double value = std::sqrt(squaredDistance);
        distance[i * dimension_ + j] = value;
        distance[j * dimension_ + i] = value;
      }
    }
    return distance;
  }

  std::string serialize() const {
    if (dimension_ == 0) {
      throw CompositionError(Status::EmptyState);
    }

    std::string output;
    output.reserve(36 + 8 * (dimension_ + dimension_ * dimension_));
    static constexpr unsigned char magic[8] = {
        0x47, 0x53, 0x42, 0x43, 0x4c, 0x52, 0x31, 0x00};
    output.append(reinterpret_cast<const char*>(magic), sizeof(magic));
    detail::writeU32(output, kVersion);
    detail::writeU32(output, static_cast<std::uint32_t>(dimension_));
    detail::writeU64(output, count_);
    detail::writeU32(output, 0);

    for (double value : clr_mean_) {
      detail::writeF64(output, value);
    }
    for (std::size_t i = 0; i < dimension_; ++i) {
      for (std::size_t j = 0; j < dimension_; ++j) {
        const double value =
            (i <= j) ? scatter_[i * dimension_ + j] : 0.0;
        detail::writeF64(output, value);
      }
    }

    const std::uint64_t checksum = detail::fnv1a64(
        reinterpret_cast<const unsigned char*>(output.data()), output.size());
    detail::writeU64(output, checksum);
    return output;
  }

  static Status deserialize(const std::string& bytes, CompositionStream& result) noexcept {
    try {
      if (bytes.size() < 28 + 8) {
        return Status::CorruptState;
      }
      static constexpr unsigned char magic[8] = {
          0x47, 0x53, 0x42, 0x43, 0x4c, 0x52, 0x31, 0x00};
      if (std::memcmp(bytes.data(), magic, sizeof(magic)) != 0) {
        return Status::CorruptState;
      }

      const std::uint32_t version = detail::readU32At(bytes, 8);
      if (version != kVersion) {
        return Status::UnsupportedVersion;
      }
      const std::uint32_t dimension = detail::readU32At(bytes, 12);
      if (dimension == 0 || dimension > kMaxDimensions) {
        return Status::CorruptState;
      }
      const std::uint64_t count = detail::readU64At(bytes, 16);
      const std::uint32_t flags = detail::readU32At(bytes, 24);
      (void)flags;

      const std::size_t expectedSize =
          36 + 8 * (static_cast<std::size_t>(dimension) +
                    static_cast<std::size_t>(dimension) * dimension);
      if (bytes.size() != expectedSize) {
        return Status::CorruptState;
      }

      const std::uint64_t storedChecksum =
          detail::readU64At(bytes, expectedSize - 8);
      const std::uint64_t actualChecksum = detail::fnv1a64(
          reinterpret_cast<const unsigned char*>(bytes.data()),
          expectedSize - 8);
      if (storedChecksum != actualChecksum) {
        return Status::ChecksumMismatch;
      }

      CompositionStream restored(static_cast<std::size_t>(dimension));
      restored.count_ = count;
      std::size_t offset = 28;
      for (std::size_t i = 0; i < dimension; ++i) {
        const double value = detail::readF64At(bytes, offset);
        offset += 8;
        if (!std::isfinite(value)) {
          return Status::CorruptState;
        }
        restored.clr_mean_[i] = value;
      }
      for (std::size_t i = 0; i < dimension; ++i) {
        for (std::size_t j = 0; j < dimension; ++j) {
          const double value = detail::readF64At(bytes, offset);
          offset += 8;
          if (!std::isfinite(value)) {
            return Status::CorruptState;
          }
          if (i <= j) {
            restored.scatter_[i * dimension + j] = value;
          }
        }
      }

      result = std::move(restored);
      return Status::Ok;
    } catch (...) {
      return Status::CorruptState;
    }
  }

  static CompositionStream deserialize(const std::string& bytes) {
    CompositionStream result;
    const Status status = deserialize(bytes, result);
    if (status != Status::Ok) {
      throw CompositionError(status);
    }
    return result;
  }

  bool save(std::ostream& output) const {
    try {
      const std::string bytes = serialize();
      output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      return static_cast<bool>(output);
    } catch (...) {
      return false;
    }
  }

  static bool load(std::istream& input, CompositionStream& result) {
    try {
      const std::string bytes((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
      return deserialize(bytes, result) == Status::Ok;
    } catch (...) {
      return false;
    }
  }

  std::size_t dimension() const noexcept { return dimension_; }
  std::uint64_t count() const noexcept { return count_; }
  bool empty() const noexcept { return count_ == 0; }

  std::size_t memoryBytes() const noexcept {
    return sizeof(CompositionStream) +
           clr_mean_.capacity() * sizeof(double) +
           scatter_.capacity() * sizeof(double);
  }

 private:
  static constexpr std::uint32_t kVersion = 1;

  static double centerSum(const std::vector<double>& values) noexcept {
    double sum = 0.0;
    for (double value : values) {
      sum += value;
    }
    return sum;
  }

  std::size_t dimension_ = 0;
  std::uint64_t count_ = 0;
  std::vector<double> clr_mean_;
  std::vector<double> scatter_;
};

inline std::vector<double> clrCoordinates(const double* composition,
                                          std::size_t dimension) {
  if (composition == nullptr) {
    throw CompositionError(Status::NullData);
  }
  if (dimension == 0 || dimension > kMaxDimensions) {
    throw CompositionError(Status::InvalidDimension);
  }

  double maximumValue = composition[0];
  std::size_t reference = 0;
  for (std::size_t i = 0; i < dimension; ++i) {
    const double value = composition[i];
    if (!std::isfinite(value)) {
      throw CompositionError(Status::NonFinite);
    }
    if (value <= 0.0) {
      throw CompositionError(Status::NonPositive);
    }
    if (value > maximumValue) {
      maximumValue = value;
      reference = i;
    }
  }

  const double referenceLog = detail::stableLog(composition[reference]);
  double relativeSum = 0.0;
  std::vector<double> relativeLogs(dimension);
  for (std::size_t i = 0; i < dimension; ++i) {
    const double logValue =
        (i == reference) ? referenceLog : detail::stableLog(composition[i]);
    relativeLogs[i] = logValue - referenceLog;
    relativeSum += relativeLogs[i];
  }

  const double meanRelativeLog = relativeSum / static_cast<double>(dimension);
  std::vector<double> result(dimension);
  for (std::size_t i = 0; i < dimension; ++i) {
    result[i] = relativeLogs[i] - meanRelativeLog;
  }
  return result;
}

inline double aitchisonDistance(const double* first, const double* second,
                                std::size_t dimension) {
  const std::vector<double> firstClr = clrCoordinates(first, dimension);
  const std::vector<double> secondClr = clrCoordinates(second, dimension);
  double squaredDistance = 0.0;
  for (std::size_t i = 0; i < dimension; ++i) {
    const double difference = firstClr[i] - secondClr[i];
    squaredDistance += difference * difference;
  }
  return std::sqrt(squaredDistance);
}

inline std::vector<double> aitchisonDistanceMatrix(
    const std::vector<const double*>& compositions, std::size_t dimension) {
  const std::size_t groupCount = compositions.size();
  std::vector<double> matrix(groupCount * groupCount, 0.0);
  std::vector<std::vector<double>> coordinates(groupCount);
  for (std::size_t g = 0; g < groupCount; ++g) {
    if (compositions[g] == nullptr) {
      throw CompositionError(Status::NullData);
    }
    coordinates[g] = clrCoordinates(compositions[g], dimension);
  }

  for (std::size_t i = 0; i < groupCount; ++i) {
    for (std::size_t j = i + 1; j < groupCount; ++j) {
      double squaredDistance = 0.0;
      for (std::size_t k = 0; k < dimension; ++k) {
        const double difference = coordinates[i][k] - coordinates[j][k];
        squaredDistance += difference * difference;
      }
      const double distance = std::sqrt(squaredDistance);
      matrix[i * groupCount + j] = distance;
      matrix[j * groupCount + i] = distance;
    }
  }
  return matrix;
}

inline std::vector<double> aitchisonDistanceMatrix(
    const std::vector<std::vector<double>>& compositions) {
  if (compositions.empty()) {
    return {};
  }
  const std::size_t dimension = compositions[0].size();
  std::vector<const double*> pointers;
  pointers.reserve(compositions.size());
  for (const auto& composition : compositions) {
    if (composition.size() != dimension) {
      throw CompositionError(Status::DimensionMismatch);
    }
    pointers.push_back(composition.data());
  }
  return aitchisonDistanceMatrix(pointers, dimension);
}

inline std::vector<double> groupCenterDistanceMatrix(
    const std::vector<const CompositionStream*>& groups) {
  if (groups.empty()) {
    return {};
  }
  const std::size_t dimension = groups[0]->dimension();
  if (dimension == 0 || groups[0]->empty()) {
    throw CompositionError(Status::EmptyState);
  }
  std::vector<std::vector<double>> centers;
  centers.reserve(groups.size());
  for (const CompositionStream* group : groups) {
    if (group == nullptr) {
      throw CompositionError(Status::NullData);
    }
    if (group->dimension() != dimension || group->empty()) {
      throw CompositionError(Status::DimensionMismatch);
    }
    centers.push_back(group->center());
  }
  return aitchisonDistanceMatrix(centers);
}

}  // namespace gsb::composition

#endif
