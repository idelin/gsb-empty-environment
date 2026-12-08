/* SPDX-License-Identifier: MIT
 *
 * Stable C ABI for embedders (runtimes, language bindings).  Strides are in
 * elements and may be zero (broadcast) or negative (reverse view).  perm[k] is
 * the source axis for output axis k and must be a permutation of [0, ndim).
 * The destination is compact C-contiguous storage.
 */

#ifndef TENSOR_REORDER_C_H
#define TENSOR_REORDER_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_MAX_DIMS 8
#define TR_MAX_SCRATCH_BYTES (2u * 1024u * 1024u)

typedef enum tr_status {
  TR_OK = 0,
  TR_INVALID_DTYPE = 1,
  TR_INVALID_NDIM = 2,
  TR_INVALID_SHAPE = 3,
  TR_INVALID_STRIDE = 4,
  TR_INVALID_PERMUTATION = 5,
  TR_NULL_DATA = 6,
  TR_OVERLAPPING_BUFFERS = 7,
  TR_OVERFLOW = 8,
  TR_BAD_WORKSPACE = 9,
  TR_OUT_OF_MEMORY = 10,
  TR_INTERNAL_ERROR = 11
} tr_status_t;

typedef enum tr_dtype {
  TR_F32 = 0,
  TR_I16 = 1,
  TR_I8 = 2
} tr_dtype_t;

typedef struct tr_tensor {
  tr_dtype_t dtype;
  int ndim;
  int64_t shape[TR_MAX_DIMS];
  int64_t stride[TR_MAX_DIMS];
  const void* data;
} tr_tensor_t;

/* Returns TR_OK on success; validates and performs overlap detection before
 * writing any destination byte.  Uses at most TR_MAX_SCRATCH_BYTES of temp
 * memory internally. */
tr_status_t tr_permute(const tr_tensor_t* src, const int* perm, void* dst);

const char* tr_status_string(tr_status_t status);

/* Encoded library version: major*10000 + minor*100 + patch. */
int tr_version(void);

#ifdef __cplusplus
}
#endif

#endif /* TENSOR_REORDER_C_H */
