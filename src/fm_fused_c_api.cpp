#include "fm_fused/fm_fused_c.h"

#include "fm_fused/fm_fused.hpp"

#include <exception>

namespace {

fm_fused::RunOptions MakeOptions(double pair_scale, int validate) noexcept {
  fm_fused::RunOptions options;
  options.pair_scale = pair_scale;
  options.validate = validate != 0;
  options.check_finite = validate != 0;
  return options;
}

template <class T>
fm_fused::CsrInput<T, std::int32_t, std::int64_t> MakeCsr(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const T* weights) noexcept {
  return fm_fused::CsrInput<T, std::int32_t, std::int64_t>{
      num_rows, row_ptr, indices, weights};
}

template <class T>
fm_fused::EmbeddingTable<T> MakeEmbedding(
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, const T* embeddings) noexcept {
  return fm_fused::EmbeddingTable<T>{
      vocab_size, dimension, embedding_stride, embeddings};
}

int ToCStatus(fm_fused::Status status) noexcept {
  return static_cast<int>(status);
}

}  // namespace

extern "C" int fm_fused_version(void) { return FM_FUSED_C_API_VERSION; }

extern "C" int fm_fused_f32_forward(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const float* weights,
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, double pair_scale,
    const float* embeddings, float* output, int validate) {
  try {
    const auto csr = MakeCsr<float>(num_rows, row_ptr, indices, weights);
    const auto table =
        MakeEmbedding<float>(vocab_size, dimension, embedding_stride,
                            embeddings);
    return ToCStatus(fm_fused::Forward(
        csr, table, output, MakeOptions(pair_scale, validate)));
  } catch (...) {
    return FM_FUSED_INVALID_ARGUMENT;
  }
}

extern "C" int fm_fused_f32_forward_backward(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const float* weights,
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, double pair_scale,
    const float* embeddings, const float* grad_output, float* output,
    float* grad_weights, float* grad_embeddings, int validate) {
  try {
    const auto csr = MakeCsr<float>(num_rows, row_ptr, indices, weights);
    const auto table =
        MakeEmbedding<float>(vocab_size, dimension, embedding_stride,
                            embeddings);
    return ToCStatus(fm_fused::ForwardBackward(
        csr, table, grad_output, output, grad_weights, grad_embeddings,
        MakeOptions(pair_scale, validate)));
  } catch (...) {
    return FM_FUSED_INVALID_ARGUMENT;
  }
}

extern "C" int fm_fused_f64_forward(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const double* weights,
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, double pair_scale,
    const double* embeddings, double* output, int validate) {
  try {
    const auto csr = MakeCsr<double>(num_rows, row_ptr, indices, weights);
    const auto table =
        MakeEmbedding<double>(vocab_size, dimension, embedding_stride,
                              embeddings);
    return ToCStatus(fm_fused::Forward(
        csr, table, output, MakeOptions(pair_scale, validate)));
  } catch (...) {
    return FM_FUSED_INVALID_ARGUMENT;
  }
}

extern "C" int fm_fused_f32_backward(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const float* weights,
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, double pair_scale,
    const float* embeddings, const float* grad_output,
    float* grad_weights, float* grad_embeddings, int validate) {
  try {
    const auto csr = MakeCsr<float>(num_rows, row_ptr, indices, weights);
    const auto table =
        MakeEmbedding<float>(vocab_size, dimension, embedding_stride,
                            embeddings);
    return ToCStatus(fm_fused::Backward(
        csr, table, grad_output, grad_weights, grad_embeddings,
        MakeOptions(pair_scale, validate)));
  } catch (...) {
    return FM_FUSED_INVALID_ARGUMENT;
  }
}

extern "C" int fm_fused_f64_forward_backward(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const double* weights,
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, double pair_scale,
    const double* embeddings, const double* grad_output, double* output,
    double* grad_weights, double* grad_embeddings, int validate) {
  try {
    const auto csr = MakeCsr<double>(num_rows, row_ptr, indices, weights);
    const auto table =
        MakeEmbedding<double>(vocab_size, dimension, embedding_stride,
                              embeddings);
    return ToCStatus(fm_fused::ForwardBackward(
        csr, table, grad_output, output, grad_weights, grad_embeddings,
        MakeOptions(pair_scale, validate)));
  } catch (...) {
    return FM_FUSED_INVALID_ARGUMENT;
  }
}

extern "C" int fm_fused_f64_backward(
    std::int64_t num_rows, const std::int64_t* row_ptr,
    const std::int32_t* indices, const double* weights,
    std::int64_t vocab_size, int dimension,
    std::int64_t embedding_stride, double pair_scale,
    const double* embeddings, const double* grad_output,
    double* grad_weights, double* grad_embeddings, int validate) {
  try {
    const auto csr = MakeCsr<double>(num_rows, row_ptr, indices, weights);
    const auto table =
        MakeEmbedding<double>(vocab_size, dimension, embedding_stride,
                              embeddings);
    return ToCStatus(fm_fused::Backward(
        csr, table, grad_output, grad_weights, grad_embeddings,
        MakeOptions(pair_scale, validate)));
  } catch (...) {
    return FM_FUSED_INVALID_ARGUMENT;
  }
}
