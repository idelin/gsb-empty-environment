#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FM_FUSED_C_API_VERSION 1

enum fm_fused_status {
  FM_FUSED_OK = 0,
  FM_FUSED_INVALID_ARGUMENT = 1,
  FM_FUSED_DIMENSION_OUT_OF_RANGE = 2,
  FM_FUSED_INDEX_OUT_OF_RANGE = 3,
  FM_FUSED_NON_FINITE_INPUT = 4,
  FM_FUSED_UNSUPPORTED_TYPE = 5,
};

int fm_fused_version(void);

int fm_fused_f32_forward(int64_t num_rows,
                         const int64_t* row_ptr,
                         const int32_t* indices,
                         const float* weights,
                         int64_t vocab_size,
                         int dimension,
                         int64_t embedding_stride,
                         double pair_scale,
                         const float* embeddings,
                         float* output,
                         int validate);

int fm_fused_f32_forward_backward(int64_t num_rows,
                                  const int64_t* row_ptr,
                                  const int32_t* indices,
                                  const float* weights,
                                  int64_t vocab_size,
                                  int dimension,
                                  int64_t embedding_stride,
                                  double pair_scale,
                                  const float* embeddings,
                                  const float* grad_output,
                                  float* output,
                                  float* grad_weights,
                                  float* grad_embeddings,
                                  int validate);

int fm_fused_f32_backward(int64_t num_rows,
                         const int64_t* row_ptr,
                         const int32_t* indices,
                         const float* weights,
                         int64_t vocab_size,
                         int dimension,
                         int64_t embedding_stride,
                         double pair_scale,
                         const float* embeddings,
                         const float* grad_output,
                         float* grad_weights,
                         float* grad_embeddings,
                         int validate);

int fm_fused_f64_forward(int64_t num_rows,
                         const int64_t* row_ptr,
                         const int32_t* indices,
                         const double* weights,
                         int64_t vocab_size,
                         int dimension,
                         int64_t embedding_stride,
                         double pair_scale,
                         const double* embeddings,
                         double* output,
                         int validate);

int fm_fused_f64_forward_backward(int64_t num_rows,
                                  const int64_t* row_ptr,
                                  const int32_t* indices,
                                  const double* weights,
                                  int64_t vocab_size,
                                  int dimension,
                                  int64_t embedding_stride,
                                  double pair_scale,
                                  const double* embeddings,
                                  const double* grad_output,
                                  double* output,
                                  double* grad_weights,
                                  double* grad_embeddings,
                                  int validate);

int fm_fused_f64_backward(int64_t num_rows,
                         const int64_t* row_ptr,
                         const int32_t* indices,
                         const double* weights,
                         int64_t vocab_size,
                         int dimension,
                         int64_t embedding_stride,
                         double pair_scale,
                         const double* embeddings,
                         const double* grad_output,
                         double* grad_weights,
                         double* grad_embeddings,
                         int validate);

#ifdef __cplusplus
}
#endif
