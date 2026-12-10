#ifndef KNN_ENGINE_H
#define KNN_ENGINE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Metric ids. */
#define KNN_METRIC_IP 0  /* inner product: larger score is closer */
#define KNN_METRIC_L2 1  /* squared Euclidean distance: smaller is closer */

/* Return code. */
#define KNN_OK 0
#define KNN_ERR_ARGS -1
#define KNN_ERR_NOMEM -2

/*
 * Strict exact batch Top-K search over a float32 matrix.
 *
 * base  : n rows of d float32, row-major (n*d), read-only.
 * query : m rows of d float32, row-major (m*d), read-only.
 * k     : neighbors per query (1 <= k <= n).
 * metric: KNN_METRIC_IP or KNN_METRIC_L2.
 *
 * Tie break is deterministic and matches a stable descending sort of the
 * score with index ascending: for equal metric value the smaller base
 * index comes first.
 *
 * out_idx : m*k int64, filled with base indices in best-first order
 *           (matches numpy's default intp index dtype on 64-bit hosts).
 * out_val : optional m*k float32, filled with the ordering metric value
 *           (raw inner product for IP, squared L2 for L2), same order.
 *
 * The routine is single-threaded and performs no allocation beyond a small
 * per-call top-K workspace. Returns KNN_OK or a negative error code.
 */
int knn_batch_search_f32(const float *base, int n, int d,
                         const float *query, int m, int k, int metric,
                         int64_t *out_idx, float *out_val);

/* Human readable backend/version description. */
const char *knn_version_string(void);

/* 1 if the built library contains a NEON kernel, 0 otherwise. */
int knn_has_neon(void);

#ifdef __cplusplus
}
#endif

#endif /* KNN_ENGINE_H */
