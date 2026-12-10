#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

#if defined(__clang__) || defined(__GNUC__)
#define FM_FUSED_RESTRICT __restrict__
#else
#define FM_FUSED_RESTRICT
#endif

#if defined(__clang__)
#if defined(__has_feature) && \
    (__has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer))
#define FM_FUSED_VECTORIZE
#else
#define FM_FUSED_VECTORIZE _Pragma("clang loop vectorize(enable) interleave(enable)")
#endif
#elif defined(__GNUC__)
#define FM_FUSED_VECTORIZE _Pragma("GCC ivdep")
#else
#define FM_FUSED_VECTORIZE
#endif

namespace fm_fused {

enum class Status : int {
  Ok = 0,
  InvalidArgument = 1,
  DimensionOutOfRange = 2,
  IndexOutOfRange = 3,
  NonFiniteInput = 4,
  UnsupportedType = 5,
};

inline const char* StatusName(Status status) noexcept {
  switch (status) {
    case Status::Ok:
      return "Ok";
    case Status::InvalidArgument:
      return "InvalidArgument";
    case Status::DimensionOutOfRange:
      return "DimensionOutOfRange";
    case Status::IndexOutOfRange:
      return "IndexOutOfRange";
    case Status::NonFiniteInput:
      return "NonFiniteInput";
    case Status::UnsupportedType:
      return "UnsupportedType";
  }
  return "Unknown";
}

template <class T>
struct EmbeddingTable {
  std::int64_t vocab_size = 0;
  int dimension = 0;
  std::int64_t stride = 0;  // 0 means tightly packed with stride == dimension.
  const T* data = nullptr;
};

template <class T, class Index = std::int32_t, class Offset = std::int64_t>
struct CsrInput {
  std::int64_t num_rows = 0;
  const Offset* row_ptr = nullptr;
  const Index* indices = nullptr;
  const T* weights = nullptr;
};

struct RunOptions {
  // Multiplier applied to the explicit sum over unordered entry pairs.
  // The default 1.0 is sum_{a < b} w_a w_b <E_i_a, E_i_b>.
  // Use 2.0 for the common identity form sum_d [(S_d)^2 - Q_d].
  double pair_scale = 1.0;
  bool validate = true;
  bool check_finite = true;
};

template <class Offset>
inline std::int64_t OffsetToInt64(Offset value) noexcept {
  if constexpr (std::is_signed_v<Offset>) {
    if (value < Offset{0}) {
      return -1;
    }
    return static_cast<std::int64_t>(value);
  } else {
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(value));
  }
}

template <class Index>
inline std::int64_t IndexToInt64(Index value) noexcept {
  return OffsetToInt64<Index>(value);
}

template <class T>
inline bool IsFiniteScalar(T value) noexcept {
  if constexpr (std::is_floating_point_v<T>) {
    return std::isfinite(value);
  }
  return true;
}

template <class T, class Index, class Offset>
Status ValidateInputs(const CsrInput<T, Index, Offset>& csr,
                     const EmbeddingTable<T>& embeddings,
                     bool check_finite) {
  if (csr.num_rows < 0 || csr.row_ptr == nullptr) {
    return Status::InvalidArgument;
  }
  if (embeddings.vocab_size <= 0 || embeddings.dimension <= 0 ||
      embeddings.data == nullptr) {
    return Status::InvalidArgument;
  }

  const std::int64_t dimension = embeddings.dimension;
  const std::int64_t stride =
      embeddings.stride == 0 ? dimension : embeddings.stride;
  if (stride < dimension ||
      embeddings.vocab_size >
          std::numeric_limits<std::int64_t>::max() / stride) {
    return Status::InvalidArgument;
  }
  if (csr.row_ptr[0] != Offset{0}) {
    return Status::InvalidArgument;
  }

  std::int64_t previous = 0;
  for (std::int64_t row = 0; row < csr.num_rows; ++row) {
    const std::int64_t current = OffsetToInt64(csr.row_ptr[row + 1]);
    const std::int64_t begin = OffsetToInt64(csr.row_ptr[row]);
    if (current < 0 || begin < 0 || current < begin || begin != previous) {
      return Status::InvalidArgument;
    }
    previous = current;
  }
  const std::int64_t nnz = previous;

  if (nnz > 0 && (csr.indices == nullptr || csr.weights == nullptr)) {
    return Status::InvalidArgument;
  }

  for (std::int64_t entry = 0; entry < nnz; ++entry) {
    const std::int64_t feature = IndexToInt64(csr.indices[entry]);
    if (feature < 0 || feature >= embeddings.vocab_size) {
      return Status::IndexOutOfRange;
    }
    if (check_finite && !IsFiniteScalar(csr.weights[entry])) {
      return Status::NonFiniteInput;
    }
  }

  if (check_finite) {
    for (std::int64_t feature = 0; feature < embeddings.vocab_size;
         ++feature) {
      const T* row = embeddings.data + feature * stride;
      for (int d = 0; d < embeddings.dimension; ++d) {
        if (!IsFiniteScalar(row[d])) {
          return Status::NonFiniteInput;
        }
      }
    }
  }
  return Status::Ok;
}

inline std::int64_t RequiredScratchBytes(int dimension) noexcept {
  return static_cast<std::int64_t>(dimension) *
         static_cast<std::int64_t>(sizeof(double));
}

#if defined(__clang__) || defined(__GNUC__)
template <class T>
inline void PrefetchRead(const T* address) noexcept {
  __builtin_prefetch(address, 0, 3);
}

template <class T>
inline void PrefetchWrite(const T* address) noexcept {
  __builtin_prefetch(address, 1, 3);
}
#else
template <class T>
inline void PrefetchRead(const T*) noexcept {}
template <class T>
inline void PrefetchWrite(const T*) noexcept {}
#endif

namespace detail {

template <class T>
using Accumulator = double;

template <class T, class Index, class Offset>
inline void AccumulateRowSums(const CsrInput<T, Index, Offset>& csr,
                             const EmbeddingTable<T>& embeddings,
                             std::int64_t begin, std::int64_t end,
                             std::int64_t stride,
                             double* FM_FUSED_RESTRICT sum) {
  const int dimension = embeddings.dimension;
  std::fill(sum, sum + dimension, 0.0);

  constexpr std::int64_t kPrefetchDistance = 8;
  for (std::int64_t entry = begin; entry < end; ++entry) {
    if (entry + kPrefetchDistance < end) {
      const std::int64_t next_feature =
          IndexToInt64(csr.indices[entry + kPrefetchDistance]);
      PrefetchRead(embeddings.data + next_feature * stride);
    }

    const std::int64_t feature = IndexToInt64(csr.indices[entry]);
    const double weight = static_cast<double>(csr.weights[entry]);
    const T* FM_FUSED_RESTRICT embedding =
        embeddings.data + feature * stride;

    FM_FUSED_VECTORIZE
    for (int d = 0; d < dimension; ++d) {
      const double value = static_cast<double>(embedding[d]);
      sum[d] += weight * value;
    }
  }
}

template <class T, class Index, class Offset>
Status ForwardImpl(const CsrInput<T, Index, Offset>& csr,
                   const EmbeddingTable<T>& embeddings,
                   T* output, const RunOptions& options) {
  if (options.validate) {
    const Status status =
        ValidateInputs(csr, embeddings, options.check_finite);
    if (status != Status::Ok) {
      return status;
    }
  }
  if (options.pair_scale == 0.0) {
    if (output != nullptr) {
      std::fill(output, output + csr.num_rows, T{0});
    }
    return Status::Ok;
  }

  const int dimension = embeddings.dimension;
  const std::int64_t stride =
      embeddings.stride == 0 ? dimension : embeddings.stride;
  std::vector<double> sum(static_cast<std::size_t>(dimension));
  double* FM_FUSED_RESTRICT sum_ptr = sum.data();

  for (std::int64_t row = 0; row < csr.num_rows; ++row) {
    const std::int64_t begin = OffsetToInt64(csr.row_ptr[row]);
    const std::int64_t end = OffsetToInt64(csr.row_ptr[row + 1]);
    std::fill(sum_ptr, sum_ptr + dimension, 0.0);

    double squared_sum = 0.0;
    double weighted_square_sum = 0.0;
    constexpr std::int64_t kPrefetchDistance = 8;

    for (std::int64_t entry = begin; entry < end; ++entry) {
      if (entry + kPrefetchDistance < end) {
        const std::int64_t next_feature =
            IndexToInt64(csr.indices[entry + kPrefetchDistance]);
        PrefetchRead(embeddings.data + next_feature * stride);
      }

      const std::int64_t feature = IndexToInt64(csr.indices[entry]);
      const double weight = static_cast<double>(csr.weights[entry]);
      const double weight_squared = weight * weight;
      const T* FM_FUSED_RESTRICT embedding =
          embeddings.data + feature * stride;

      FM_FUSED_VECTORIZE
      for (int d = 0; d < dimension; ++d) {
        const double value = static_cast<double>(embedding[d]);
        const double weighted = weight * value;
        sum_ptr[d] += weighted;
        weighted_square_sum += weight_squared * value * value;
      }
    }

    FM_FUSED_VECTORIZE
    for (int d = 0; d < dimension; ++d) {
      squared_sum += sum_ptr[d] * sum_ptr[d];
    }

    if (output != nullptr) {
      const double pair_sum =
          0.5 * options.pair_scale *
          (squared_sum - weighted_square_sum);
      output[row] = static_cast<T>(pair_sum);
    }
  }
  return Status::Ok;
}

template <class T, class Index, class Offset, bool kHaveEmbeddingGrad>
inline void ComputeRowGradients(
    const CsrInput<T, Index, Offset>& csr,
    const EmbeddingTable<T>& embeddings,
    std::int64_t begin, std::int64_t end, std::int64_t stride,
    const double* FM_FUSED_RESTRICT sum, double upstream_scale,
    T* FM_FUSED_RESTRICT grad_weights,
    T* FM_FUSED_RESTRICT grad_embeddings) {
  const int dimension = embeddings.dimension;

  constexpr std::int64_t kPrefetchDistance = 8;
  for (std::int64_t entry = begin; entry < end; ++entry) {
    if (entry + kPrefetchDistance < end) {
      const std::int64_t next_feature =
          IndexToInt64(csr.indices[entry + kPrefetchDistance]);
      if constexpr (kHaveEmbeddingGrad) {
        PrefetchWrite(grad_embeddings + next_feature * stride);
      }
      PrefetchRead(embeddings.data + next_feature * stride);
    }

    const std::int64_t feature = IndexToInt64(csr.indices[entry]);
    const double weight = static_cast<double>(csr.weights[entry]);
    const T* FM_FUSED_RESTRICT embedding =
        embeddings.data + feature * stride;
    T* FM_FUSED_RESTRICT embedding_grad =
        kHaveEmbeddingGrad ? grad_embeddings + feature * stride : nullptr;

    double weight_gradient = 0.0;
    FM_FUSED_VECTORIZE
    for (int d = 0; d < dimension; ++d) {
      const double value = static_cast<double>(embedding[d]);
      const double delta = sum[d] - weight * value;
      weight_gradient += value * delta;
      if constexpr (kHaveEmbeddingGrad) {
        T* slot = embedding_grad + d;
        const double old_gradient = static_cast<double>(*slot);
        const double contribution =
            upstream_scale * weight * delta;
        *slot = static_cast<T>(old_gradient + contribution);
      }
    }

    if (grad_weights != nullptr) {
      T* slot = grad_weights + entry;
      const double old_gradient = static_cast<double>(*slot);
      *slot = static_cast<T>(old_gradient + upstream_scale * weight_gradient);
    }
  }
}

template <class T, class Index, class Offset>
Status ForwardBackwardImpl(
    const CsrInput<T, Index, Offset>& csr,
    const EmbeddingTable<T>& embeddings,
    const T* grad_output,
    T* output, T* grad_weights, T* grad_embeddings,
    const RunOptions& options) {
  if (options.validate) {
    const Status status =
        ValidateInputs(csr, embeddings, options.check_finite);
    if (status != Status::Ok) {
      return status;
    }
  }
  if (grad_output == nullptr && output == nullptr &&
      grad_weights == nullptr && grad_embeddings == nullptr) {
    return Status::InvalidArgument;
  }
  if (options.pair_scale == 0.0) {
    if (output != nullptr) std::fill(output, output + csr.num_rows, T{0});
    return Status::Ok;
  }

  const int dimension = embeddings.dimension;
  const std::int64_t stride =
      embeddings.stride == 0 ? dimension : embeddings.stride;
  std::vector<double> sum(static_cast<std::size_t>(dimension));
  double* FM_FUSED_RESTRICT sum_ptr = sum.data();

  for (std::int64_t row = 0; row < csr.num_rows; ++row) {
    const std::int64_t begin = OffsetToInt64(csr.row_ptr[row]);
    const std::int64_t end = OffsetToInt64(csr.row_ptr[row + 1]);
    std::fill(sum_ptr, sum_ptr + dimension, 0.0);

    double squared_sum = 0.0;
    double weighted_square_sum = 0.0;
    constexpr std::int64_t kPrefetchDistance = 8;

    for (std::int64_t entry = begin; entry < end; ++entry) {
      if (entry + kPrefetchDistance < end) {
        const std::int64_t next_feature =
            IndexToInt64(csr.indices[entry + kPrefetchDistance]);
        PrefetchRead(embeddings.data + next_feature * stride);
      }

      const std::int64_t feature = IndexToInt64(csr.indices[entry]);
      const double weight = static_cast<double>(csr.weights[entry]);
      const double weight_squared = weight * weight;
      const T* FM_FUSED_RESTRICT embedding =
          embeddings.data + feature * stride;

      FM_FUSED_VECTORIZE
      for (int d = 0; d < dimension; ++d) {
        const double value = static_cast<double>(embedding[d]);
        const double weighted = weight * value;
        sum_ptr[d] += weighted;
        weighted_square_sum += weight_squared * value * value;
      }
    }

    FM_FUSED_VECTORIZE
    for (int d = 0; d < dimension; ++d) {
      squared_sum += sum_ptr[d] * sum_ptr[d];
    }

    if (output != nullptr) {
      const double pair_sum =
          0.5 * options.pair_scale *
          (squared_sum - weighted_square_sum);
      output[row] = static_cast<T>(pair_sum);
    }

    if (grad_output != nullptr) {
      const double upstream_scale =
          static_cast<double>(grad_output[row]) * options.pair_scale;
      if (grad_embeddings != nullptr) {
        ComputeRowGradients<T, Index, Offset, true>(
            csr, embeddings, begin, end, stride, sum_ptr,
            upstream_scale, grad_weights, grad_embeddings);
      } else {
        ComputeRowGradients<T, Index, Offset, false>(
            csr, embeddings, begin, end, stride, sum_ptr,
            upstream_scale, grad_weights, nullptr);
      }
    }
  }
  return Status::Ok;
}

template <class T, class Index, class Offset>
Status BackwardImpl(const CsrInput<T, Index, Offset>& csr,
                    const EmbeddingTable<T>& embeddings,
                    const T* grad_output,
                    T* grad_weights, T* grad_embeddings,
                    const RunOptions& options) {
  if (grad_output == nullptr) {
    return Status::InvalidArgument;
  }
  if (options.validate) {
    const Status status =
        ValidateInputs(csr, embeddings, options.check_finite);
    if (status != Status::Ok) {
      return status;
    }
  }
  if (options.pair_scale == 0.0) {
    return Status::Ok;
  }

  const int dimension = embeddings.dimension;
  const std::int64_t stride =
      embeddings.stride == 0 ? dimension : embeddings.stride;
  std::vector<double> sum(static_cast<std::size_t>(dimension));
  double* FM_FUSED_RESTRICT sum_ptr = sum.data();

  for (std::int64_t row = 0; row < csr.num_rows; ++row) {
    const std::int64_t begin = OffsetToInt64(csr.row_ptr[row]);
    const std::int64_t end = OffsetToInt64(csr.row_ptr[row + 1]);
    AccumulateRowSums(csr, embeddings, begin, end, stride, sum_ptr);

    const double upstream_scale =
        static_cast<double>(grad_output[row]) * options.pair_scale;
    if (grad_embeddings != nullptr) {
      ComputeRowGradients<T, Index, Offset, true>(
          csr, embeddings, begin, end, stride, sum_ptr,
          upstream_scale, grad_weights, grad_embeddings);
    } else {
      ComputeRowGradients<T, Index, Offset, false>(
          csr, embeddings, begin, end, stride, sum_ptr,
          upstream_scale, grad_weights, nullptr);
    }
  }
  return Status::Ok;
}

}  // namespace detail

template <class T, class Index = std::int32_t, class Offset = std::int64_t>
Status Forward(const CsrInput<T, Index, Offset>& csr,
               const EmbeddingTable<T>& embeddings,
               T* output,
               const RunOptions& options = RunOptions{}) {
  return detail::ForwardImpl(csr, embeddings, output, options);
}

template <class T, class Index = std::int32_t, class Offset = std::int64_t>
Status ForwardBackward(const CsrInput<T, Index, Offset>& csr,
                       const EmbeddingTable<T>& embeddings,
                       const T* grad_output,
                       T* output,
                       T* grad_weights,
                       T* grad_embeddings,
                       const RunOptions& options = RunOptions{}) {
  return detail::ForwardBackwardImpl(csr, embeddings, grad_output, output,
                                     grad_weights, grad_embeddings, options);
}

template <class T, class Index = std::int32_t, class Offset = std::int64_t>
Status Backward(const CsrInput<T, Index, Offset>& csr,
                const EmbeddingTable<T>& embeddings,
                const T* grad_output,
                T* grad_weights,
                T* grad_embeddings,
                const RunOptions& options = RunOptions{}) {
  return detail::BackwardImpl(csr, embeddings, grad_output, grad_weights,
                              grad_embeddings, options);
}

}  // namespace fm_fused
