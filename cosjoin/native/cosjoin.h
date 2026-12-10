#ifndef COSJOIN_H
#define COSJOIN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Exact cosine similarity join over CSR sparse vectors.
 *
 * The engine is single-threaded and deterministic.  Every pair (i, j) with
 * i < j whose cosine similarity is >= threshold is reported exactly once.
 * Zero-norm rows are ignored (they can never satisfy a positive threshold).
 *
 * Array dtype codes:
 *   ptr_dtype / idx_dtype: 0 = int32, 1 = int64
 *   data_dtype:            0 = float64, 1 = float32
 *
 * Input indices must be sorted ascending within each row (the Python adapter
 * guarantees this for scipy sparse matrices).  Row pointers have length n+1
 * and indices/data have length indptr[n].
 */

#define CJ_DTYPE_INT32 0
#define CJ_DTYPE_INT64 1
#define CJ_DTYPE_FLOAT64 0
#define CJ_DTYPE_FLOAT32 1

typedef struct cj_edge {
    int32_t i;
    int32_t j;
    double score;
} cj_edge;

typedef struct cj_result {
    cj_edge *edges;      /* owned by the library; release with cj_free_result */
    int64_t count;       /* number of reported edges */
    int64_t candidates;  /* distinct pairs sent to exact verification */
    int64_t touches;     /* posting-list entries scanned with row id > query */
    int64_t prefix_keys; /* total prefix features selected across queries */
    int64_t bound_rejected; /* candidates rigorously rejected by score bound */
    int64_t bound_survived; /* candidates that passed the bound and were merged */
    int32_t n;
    int32_t n_features;
    double threshold;
    double build_seconds;
    double join_seconds;
    double total_seconds;
    int error_code;      /* 0 on success */
    char error_message[256];
} cj_result;

int cj_run_csr(const void *indptr, int ptr_dtype,
               const void *indices, int idx_dtype,
               const void *data, int data_dtype,
               int64_t n, int64_t n_features,
               double threshold,
               cj_result *out);

void cj_free_result(cj_result *result);

/* Returns a static version string. */
const char *cj_version(void);

#ifdef __cplusplus
}
#endif

#endif /* COSJOIN_H */
