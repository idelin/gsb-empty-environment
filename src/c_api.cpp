// SPDX-License-Identifier: MIT

#include "tensor_reorder/tensor_reorder_c.h"

#include "tensor_reorder/tensor_reorder.hpp"

namespace {

tr_status_t map_status(tensor_reorder::status_code code) {
  using tensor_reorder::status_code;
  switch (code) {
    case status_code::ok: return TR_OK;
    case status_code::invalid_dtype: return TR_INVALID_DTYPE;
    case status_code::invalid_ndim: return TR_INVALID_NDIM;
    case status_code::invalid_shape: return TR_INVALID_SHAPE;
    case status_code::invalid_stride: return TR_INVALID_STRIDE;
    case status_code::invalid_permutation: return TR_INVALID_PERMUTATION;
    case status_code::null_data: return TR_NULL_DATA;
    case status_code::overlapping_buffers: return TR_OVERLAPPING_BUFFERS;
    case status_code::overflow: return TR_OVERFLOW;
    case status_code::bad_workspace: return TR_BAD_WORKSPACE;
    case status_code::out_of_memory: return TR_OUT_OF_MEMORY;
    case status_code::internal_error: return TR_INTERNAL_ERROR;
  }
  return TR_INTERNAL_ERROR;
}

tensor_reorder::dtype map_dtype(tr_dtype_t dt) {
  switch (dt) {
    case TR_F32: return tensor_reorder::dtype::float32;
    case TR_I16: return tensor_reorder::dtype::int16;
    case TR_I8: return tensor_reorder::dtype::int8;
  }
  return tensor_reorder::dtype::float32;
}

}  // namespace

extern "C" tr_status_t tr_permute(const tr_tensor_t* src, const int* perm,
                                  void* dst) {
  if (src == nullptr) {
    return TR_INVALID_DTYPE;
  }
  tensor_reorder::tensor_view view{};
  view.dtype = map_dtype(src->dtype);
  view.ndim = src->ndim;
  for (int i = 0; i < TR_MAX_DIMS; ++i) {
    view.shape[i] = src->shape[i];
    view.stride[i] = src->stride[i];
  }
  view.data = src->data;
  const tensor_reorder::status st = tensor_reorder::permute(view, perm, dst);
  return map_status(st.code);
}

extern "C" const char* tr_status_string(tr_status_t status) {
  return tensor_reorder::status_message(static_cast<tensor_reorder::status_code>(
      static_cast<int>(status)));
}

extern "C" int tr_version(void) {
  return 10000;  // 1.0.0
}
